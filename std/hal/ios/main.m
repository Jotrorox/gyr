// The iOS app entry point. UIKit owns the main thread. Its callbacks feed
// std.win's queue, and each display tick gives the Gyr executor one turn.
// All references into UIKit are borrowed and stay on this thread.
#import <UIKit/UIKit.h>
#import <CoreHaptics/CoreHaptics.h>
#import <QuartzCore/CAMetalLayer.h>

#include "bridge.h"
#include <math.h>
#include <string.h>

extern void gyr_frame(void);

static GyrDisplayFn display;
static GyrTouchFn touch;
static GyrKeyFn key;
static GyrTextFn text;
static GyrLaunchFn launch;
static NSMutableArray<NSURL *> *pendingURLs;

static void commitText(NSString *s)
{
	if (text && s.length) {
		NSData *bytes = [s dataUsingEncoding:NSUTF8StringEncoding];
		if (bytes.length)
			text(bytes.bytes, bytes.length);
	}
}

static void openURL(NSURL *url)
{
	if (!launch) {
		// The cold-start URL arrives before Gyr opens its window.
		if (!pendingURLs)
			pendingURLs = [NSMutableArray array];
		if (pendingURLs.count < 32)
			[pendingURLs addObject:url];
		return;
	}
	NSString *name = url.isFileURL ? url.path : url.absoluteString;
	NSData *bytes = [name dataUsingEncoding:NSUTF8StringEncoding];
	if (bytes.length)
		launch(bytes.bytes, bytes.length, !url.isFileURL);
}

@interface GyrView : UIView <UIKeyInput>
@property(nonatomic) CGRect keyboardFrame;
@end

@implementation GyrView
+ (Class)layerClass { return CAMetalLayer.class; }

// Keep the end frame in screen coordinates. Convert it on every display
// update, including rotations that change the view while editing.
- (void)didMoveToWindow
{
	[super didMoveToWindow];
	NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
	[center removeObserver:self name:UIKeyboardWillChangeFrameNotification object:nil];
	[center removeObserver:self name:UIKeyboardWillHideNotification object:nil];
	self.keyboardFrame = CGRectZero;
	if (self.window) {
		[center addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillChangeFrameNotification object:nil];
		[center addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillHideNotification object:nil];
	}
}

- (void)keyboardChanged:(NSNotification *)note
{
	self.keyboardFrame = [note.name isEqualToString:UIKeyboardWillHideNotification]
		? CGRectZero : [note.userInfo[UIKeyboardFrameEndUserInfoKey] CGRectValue];
}

- (void)layoutSubviews
{
	[super layoutSubviews];
	CGFloat scale = MAX(self.traitCollection.displayScale, 1);
	if (self.contentScaleFactor != scale)
		self.contentScaleFactor = scale;
	CGSize size = self.bounds.size;
	CAMetalLayer *layer = (CAMetalLayer *)self.layer;
	CGSize pixels = CGSizeMake(MAX(round(size.width * scale), 1), MAX(round(size.height * scale), 1));
	if (!CGSizeEqualToSize(layer.drawableSize, pixels))
		layer.drawableSize = pixels;
}

- (void)sendTouches:(NSSet<UITouch *> *)touches event:(UIEvent *)event
{
	if (!touch)
		return;
	for (UITouch *t in touches) {
		CGPoint p = [t locationInView:self];
		touch((uintptr_t)(__bridge void *)t, (uint32_t)t.phase, (uint32_t)t.tapCount,
		      p.x * self.contentScaleFactor, p.y * self.contentScaleFactor, event.modifierFlags);
	}
}

- (void)touchesBegan:(NSSet *)ts withEvent:(UIEvent *)e     { [self sendTouches:ts event:e]; }
- (void)touchesMoved:(NSSet *)ts withEvent:(UIEvent *)e     { [self sendTouches:ts event:e]; }
- (void)touchesEnded:(NSSet *)ts withEvent:(UIEvent *)e     { [self sendTouches:ts event:e]; }
- (void)touchesCancelled:(NSSet *)ts withEvent:(UIEvent *)e { [self sendTouches:ts event:e]; }

// Only become the text input responder on an explicit set_keyboard call.
// The Gyr app owns the text buffer, so keep deletion enabled.
- (BOOL)canBecomeFirstResponder { return YES; }
- (BOOL)hasText { return YES; }
- (void)tapKey:(UIKeyboardHIDUsage)code
{
	if (key) {
		key(code, 0, true);
		key(code, 0, false);
	}
}

- (void)deleteBackward { [self tapKey:UIKeyboardHIDUsageKeyboardDeleteOrBackspace]; }
- (void)insertText:(NSString *)s
{
	if ([s isEqualToString:@"\n"] || [s isEqualToString:@"\r"])
		[self tapKey:UIKeyboardHIDUsageKeyboardReturnOrEnter];
	else
		commitText(s);
}
@end

@interface GyrController : UIViewController
@property(nonatomic) UIStatusBarStyle barStyle;
@end

@implementation GyrController
- (UIStatusBarStyle)preferredStatusBarStyle { return self.barStyle; }
- (BOOL)canBecomeFirstResponder { return YES; }

- (BOOL)sendPresses:(NSSet<UIPress *> *)presses down:(BOOL)down
{
	BOOL handled = NO;
	for (UIPress *press in presses) {
		UIKey *k = press.key;
		if (!key || !k)
			continue;
		key(k.keyCode, k.modifierFlags, down);
		handled = YES;
		// UIKeyInput handles text itself while the keyboard is visible.
		if (down && !self.view.isFirstResponder && !(k.modifierFlags & (UIKeyModifierCommand | UIKeyModifierControl)))
			commitText(k.characters);
	}
	return handled && !self.view.isFirstResponder;
}

- (void)pressesBegan:(NSSet *)ps withEvent:(UIPressesEvent *)e
{
	if (![self sendPresses:ps down:YES])
		[super pressesBegan:ps withEvent:e];
}
- (void)pressesEnded:(NSSet *)ps withEvent:(UIPressesEvent *)e
{
	if (![self sendPresses:ps down:NO])
		[super pressesEnded:ps withEvent:e];
}
- (void)pressesCancelled:(NSSet *)ps withEvent:(UIPressesEvent *)e
{
	if (![self sendPresses:ps down:NO])
		[super pressesCancelled:ps withEvent:e];
}
@end

// A single scene can be disconnected and later reconnected while the app
// remains alive. Keep its view (and the layer borrowed by gpu) across both.
static GyrController *controller;

bool gyr_ios_haptics_supported(void)
{
#if TARGET_OS_SIMULATOR
	return false;
#else
	return CHHapticEngine.capabilitiesForHardware.supportsHaptics;
#endif
}

// Keep the generator we prepared. All three notification types share one.
static UIFeedbackGenerator *feedback[GYR_HAPTIC_SUCCESS + 1];

static UIFeedbackGenerator *makeFeedback(uint32_t slot, UIView *view)
{
	if (slot >= GYR_HAPTIC_LIGHT && slot <= GYR_HAPTIC_RIGID) {
		static const UIImpactFeedbackStyle styles[] = {
			[GYR_HAPTIC_LIGHT] = UIImpactFeedbackStyleLight,
			[GYR_HAPTIC_MEDIUM] = UIImpactFeedbackStyleMedium,
			[GYR_HAPTIC_HEAVY] = UIImpactFeedbackStyleHeavy,
			[GYR_HAPTIC_SOFT] = UIImpactFeedbackStyleSoft,
			[GYR_HAPTIC_RIGID] = UIImpactFeedbackStyleRigid,
		};
		UIImpactFeedbackStyle style = styles[slot];
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 170500
		if (@available(iOS 17.5, *))
			return [UIImpactFeedbackGenerator feedbackGeneratorWithStyle:style forView:view];
#endif
		return [[UIImpactFeedbackGenerator alloc] initWithStyle:style];
	}
	// A custom intensity uses an unstyled impact generator.
	Class type = slot == GYR_HAPTIC_SELECTION ? UISelectionFeedbackGenerator.class :
		slot == GYR_HAPTIC_SUCCESS ? UINotificationFeedbackGenerator.class : UIImpactFeedbackGenerator.class;
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 170500
	if (@available(iOS 17.5, *))
		return [type feedbackGeneratorForView:view];
#else
	(void)view;
#endif
	return [type new];
}

static void resetHaptics(void)
{
	for (size_t i = 0; i < sizeof(feedback) / sizeof(feedback[0]); i++) {
		if (!feedback[i])
			continue;
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 170500
		if (@available(iOS 17.5, *))
			[controller.view removeInteraction:feedback[i]];
#endif
		feedback[i] = nil;
	}
}

bool gyr_ios_haptic(uint32_t effect, float intensity, bool prepare)
{
	if (effect > GYR_HAPTIC_ERROR || ![NSThread isMainThread] || !display || !gyr_ios_haptics_supported())
		return false;
	if (effect == GYR_HAPTIC_IMPACT && !(intensity > 0 && intensity <= 1))
		return false;
	UIView *view = controller.view;
	UIWindowScene *scene = view.window.windowScene;
	if (!scene || scene.activationState != UISceneActivationStateForegroundActive)
		return false;
	uint32_t slot = effect >= GYR_HAPTIC_SUCCESS ? GYR_HAPTIC_SUCCESS : effect;
	if (!feedback[slot])
		feedback[slot] = makeFeedback(slot, view);
	UIFeedbackGenerator *generator = feedback[slot];
	if (!generator)
		return false;
	if (prepare) {
		[generator prepare];
	} else if (effect == GYR_HAPTIC_SELECTION) {
		[(UISelectionFeedbackGenerator *)generator selectionChanged];
	} else if (effect >= GYR_HAPTIC_SUCCESS) {
		UINotificationFeedbackType type = effect == GYR_HAPTIC_SUCCESS ? UINotificationFeedbackTypeSuccess :
			effect == GYR_HAPTIC_WARNING ? UINotificationFeedbackTypeWarning : UINotificationFeedbackTypeError;
		[(UINotificationFeedbackGenerator *)generator notificationOccurred:type];
	} else if (effect == GYR_HAPTIC_IMPACT) {
		[(UIImpactFeedbackGenerator *)generator impactOccurredWithIntensity:intensity];
	} else {
		[(UIImpactFeedbackGenerator *)generator impactOccurred];
	}
	return true;
}

static void updateDisplay(bool active)
{
	if (!display)
		return;
	GyrView *view = (GyrView *)controller.view;
	CGSize size = ((CAMetalLayer *)view.layer).drawableSize;
	CGFloat scale = view.contentScaleFactor;
	UIEdgeInsets safe = view.safeAreaInsets;
	if (view.isFirstResponder && !CGRectIsEmpty(view.keyboardFrame)) {
		id<UICoordinateSpace> screen = view.window.windowScene.screen.coordinateSpace;
		CGRect keys = [view convertRect:view.keyboardFrame fromCoordinateSpace:screen];
		CGRect overlap = CGRectIntersection(view.bounds, keys);
		// A floating keyboard does not define an edge inset.
		if (!CGRectIsEmpty(overlap) && CGRectGetMaxY(overlap) >= CGRectGetMaxY(view.bounds))
			safe.bottom = MAX(safe.bottom, CGRectGetHeight(overlap));
	}
	GyrDisplay d = {
		(uint32_t)size.width, (uint32_t)size.height, scale,
		safe.top * scale, safe.left * scale, safe.bottom * scale, safe.right * scale,
		active, view.traitCollection.userInterfaceStyle == UIUserInterfaceStyleDark,
		UIAccessibilityIsReduceMotionEnabled(), UIAccessibilityDarkerSystemColorsEnabled(),
		CGSizeEqualToSize(view.window.bounds.size, view.window.windowScene.screen.bounds.size),
	};
	display(&d);
}

uintptr_t gyr_ios_open(GyrDisplayFn d, GyrTouchFn t, GyrKeyFn k, GyrTextFn input, GyrLaunchFn l)
{
	if (!controller.view.window || display)
		return 0;
	display = d;
	touch = t;
	key = k;
	text = input;
	launch = l;
	[controller.view layoutIfNeeded];
	updateDisplay(true);
	for (NSURL *url in pendingURLs)
		openURL(url);
	pendingURLs = nil;
	return (uintptr_t)(__bridge void *)controller.view.layer;
}

void gyr_ios_keyboard(bool visible)
{
	if (visible == controller.view.isFirstResponder)
		return;
	if (visible)
		[controller.view becomeFirstResponder];
	else
		[controller becomeFirstResponder];
}

void gyr_ios_close(void)
{
	gyr_ios_mobile_reset();
	resetHaptics();
	display = NULL;
	touch = NULL;
	key = NULL;
	text = NULL;
	launch = NULL;
	gyr_ios_keyboard(false);
}

void gyr_ios_status_bar(bool light)
{
	UIStatusBarStyle style = light ? UIStatusBarStyleLightContent : UIStatusBarStyleDarkContent;
	if (controller.barStyle == style)
		return;
	controller.barStyle = style;
	[controller setNeedsStatusBarAppearanceUpdate];
}

static NSString *stringOf(const uint8_t *bytes, size_t count)
{
	return [[NSString alloc] initWithBytes:bytes length:count encoding:NSUTF8StringEncoding];
}

void gyr_ios_title(const uint8_t *bytes, size_t count)
{
	controller.view.window.windowScene.title = stringOf(bytes, count);
}

bool gyr_ios_open_url(const uint8_t *bytes, size_t count)
{
	UIWindowScene *scene = controller.view.window.windowScene;
	NSURL *url = [NSURL URLWithString:stringOf(bytes, count)];
	if (!scene || !url.scheme.length || url.isFileURL)
		return false;
	[scene openURL:url options:nil completionHandler:nil];
	return true;
}

void gyr_ios_clipboard_set(const uint8_t *bytes, size_t count)
{
	NSString *s = stringOf(bytes, count);
	if (s)
		UIPasteboard.generalPasteboard.string = s;
}

size_t gyr_ios_clipboard_get(uint8_t *out, size_t cap)
{
	NSString *s = UIPasteboard.generalPasteboard.string;
	const char *p = s.UTF8String;
	if (!p)
		return 0;
	size_t n = MIN(cap, [s lengthOfBytesUsingEncoding:NSUTF8StringEncoding]);
	while (n && (p[n] & 0xC0) == 0x80)
		n--;
	if (n)
		memcpy(out, p, n);
	return n;
}

// The single scene owns a copy of the snapshot. Never retain a Gyr
// buffer or assume UIKit will restore a session after a cold launch.
static NSData *snapshot;

bool gyr_ios_save(const uint8_t *bytes, size_t count)
{
	if (count > 65536)
		return false;
	snapshot = [NSData dataWithBytes:bytes length:count];
	return snapshot != nil;
}

int64_t gyr_ios_restore(uint8_t *out, size_t cap)
{
	if (!snapshot || snapshot.length > cap)
		return -1;
	[snapshot getBytes:out length:snapshot.length];
	return (int64_t)snapshot.length;
}

@interface GyrSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@property(nonatomic, strong) CADisplayLink *link;
@end

@implementation GyrSceneDelegate
- (NSUserActivity *)stateRestorationActivityForScene:(UIScene *)scene
{
	if (!snapshot)
		return nil;
	NSUserActivity *state = [[NSUserActivity alloc] initWithActivityType:@"org.gyr.scene"];
	state.eligibleForHandoff = NO;
	state.userInfo = @{@"snapshot": snapshot};
	return state;
}

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	if (!controller) {
		id saved = session.stateRestorationActivity.userInfo[@"snapshot"];
		if ([saved isKindOfClass:NSData.class] && [saved length] <= 65536)
			snapshot = saved;
		controller = [GyrController new];
		controller.view = [GyrView new];
		controller.view.multipleTouchEnabled = YES;
	}
	self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
	// Give the window visible content before the first Metal drawable.
	// An app waiting for its first touch may never present one otherwise.
	self.window.backgroundColor = UIColor.blackColor;
	self.window.rootViewController = controller;
	[self.window makeKeyAndVisible];
	[controller becomeFirstResponder];
	for (UIOpenURLContext *context in options.URLContexts)
		openURL(context.URL);
	self.link = [CADisplayLink displayLinkWithTarget:self selector:@selector(frame:)];
	self.link.paused = YES;
	[self.link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}

- (void)scene:(UIScene *)scene openURLContexts:(NSSet<UIOpenURLContext *> *)contexts
{
	for (UIOpenURLContext *context in contexts)
		openURL(context.URL);
}

- (void)frame:(CADisplayLink *)link
{
	if (self.window.windowScene.activationState != UISceneActivationStateForegroundActive)
		return;
	updateDisplay(true);
	gyr_frame();
}

- (void)sceneDidBecomeActive:(UIScene *)scene
{
	gyr_ios_mobile_active(self.window.windowScene);
#if GYR_AUDIO
	gyr_ios_audio_active(true);
#endif
	updateDisplay(true);
	self.link.paused = NO;
}

- (void)sceneWillResignActive:(UIScene *)scene
{
	self.link.paused = YES;
	gyr_ios_mobile_active(nil);
	resetHaptics();
#if GYR_AUDIO
	gyr_ios_audio_active(false);
#endif
	updateDisplay(false);
}

- (void)sceneDidDisconnect:(UIScene *)scene
{
	gyr_ios_mobile_active(nil);
	gyr_ios_mobile_reset();
	resetHaptics();
	[self.link invalidate];
	self.link = nil;
	self.window.rootViewController = nil;
	self.window = nil;
}
@end

@interface GyrAppDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation GyrAppDelegate
- (UISceneConfiguration *)application:(UIApplication *)application configurationForConnectingSceneSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	UISceneConfiguration *config = [UISceneConfiguration configurationWithName:@"Gyr" sessionRole:session.role];
	config.delegateClass = GyrSceneDelegate.class;
	return config;
}
@end

int main(int argc, char **argv)
{
	@autoreleasepool {
		[NSFileManager.defaultManager changeCurrentDirectoryPath:NSBundle.mainBundle.resourcePath];
		return UIApplicationMain(argc, argv, nil, NSStringFromClass(GyrAppDelegate.class));
	}
}
