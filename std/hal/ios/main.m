// The iOS app entry point. UIKit owns the main thread. Its callbacks feed
// std.win's queue, and each display tick gives the Gyr executor one turn.
// All references into UIKit are borrowed and stay on this thread.
#import <UIKit/UIKit.h>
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
@end

@implementation GyrView
+ (Class)layerClass { return CAMetalLayer.class; }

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

static void updateDisplay(bool active)
{
	if (!display)
		return;
	UIView *view = controller.view;
	CGSize size = ((CAMetalLayer *)view.layer).drawableSize;
	CGFloat scale = view.contentScaleFactor;
	UIEdgeInsets safe = view.safeAreaInsets;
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
	if (visible)
		[controller.view becomeFirstResponder];
	else
		[controller becomeFirstResponder];
}

void gyr_ios_close(void)
{
	display = NULL;
	touch = NULL;
	key = NULL;
	text = NULL;
	launch = NULL;
	gyr_ios_keyboard(false);
}

void gyr_ios_status_bar(bool light)
{
	controller.barStyle = light ? UIStatusBarStyleLightContent : UIStatusBarStyleDarkContent;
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

@interface GyrSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@property(nonatomic, strong) CADisplayLink *link;
@end

@implementation GyrSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options
{
	if (!controller) {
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
	updateDisplay(true);
	self.link.paused = NO;
}

- (void)sceneWillResignActive:(UIScene *)scene
{
	self.link.paused = YES;
	updateDisplay(false);
}

- (void)sceneDidDisconnect:(UIScene *)scene
{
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
