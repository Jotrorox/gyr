// The app owns one audio session. Gyr owns the AudioQueues and their
// callbacks. Only the main thread touches these borrowed queue handles.
#if GYR_AUDIO
#import <AVFAudio/AVFAudio.h>
#import <AudioToolbox/AudioToolbox.h>
#include "bridge.h"

static AudioQueueRef outputQueue, inputQueue;
static bool foreground, interrupted;
static id interruptionObserver, resumeObserver;

// Values shared with audio.record.permission. Never call a microphone API
// in a bundle that lacks a purpose string, even to determine authorization.
enum { MissingDescription, Undetermined, Denied, Granted };

uint32_t gyr_ios_microphone(bool request)
{
#if GYR_MICROPHONE
	if (![[NSBundle.mainBundle objectForInfoDictionaryKey:@"NSMicrophoneUsageDescription"] length])
		return MissingDescription;
	static bool pending;
	void (^complete)(BOOL) = ^(BOOL granted) {
		(void)granted;
		dispatch_async(dispatch_get_main_queue(), ^{ pending = false; });
	};
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 170000
	if (@available(iOS 17.0, *)) {
		AVAudioApplicationRecordPermission p = AVAudioApplication.sharedInstance.recordPermission;
		if (p == AVAudioApplicationRecordPermissionGranted)
			return Granted;
		if (p != AVAudioApplicationRecordPermissionUndetermined)
			return Denied;
		if (request && !pending) {
			pending = true;
			[AVAudioApplication requestRecordPermissionWithCompletionHandler:complete];
		}
		return Undetermined;
	}
#endif
#if __IPHONE_OS_VERSION_MIN_REQUIRED < 170000
	{
		AVAudioSession *session = AVAudioSession.sharedInstance;
		if (session.recordPermission == AVAudioSessionRecordPermissionGranted)
			return Granted;
		if (session.recordPermission != AVAudioSessionRecordPermissionUndetermined)
			return Denied;
		if (request && !pending) {
			pending = true;
			[session requestRecordPermission:complete];
		}
	}
#endif
	return Undetermined;
#else
	(void)request;
	return MissingDescription;
#endif
}

static bool activate(bool recording)
{
	AVAudioSession *session = AVAudioSession.sharedInstance;
	AVAudioSessionCategory category = recording ? AVAudioSessionCategoryPlayAndRecord : AVAudioSessionCategoryAmbient;
	AVAudioSessionCategoryOptions options = recording ?
		AVAudioSessionCategoryOptionDefaultToSpeaker | AVAudioSessionCategoryOptionMixWithOthers : 0;
	return [session setCategory:category withOptions:options error:nil] && [session setActive:YES error:nil];
}

static void pauseQueues(void)
{
	if (outputQueue)
		AudioQueuePause(outputQueue);
	if (inputQueue)
		AudioQueuePause(inputQueue);
}

bool gyr_ios_audio_resume(void)
{
	if (!foreground || (!outputQueue && !inputQueue) || !activate(inputQueue != NULL))
		return false;
	if ((outputQueue && AudioQueueStart(outputQueue, NULL) != noErr) ||
	    (inputQueue && AudioQueueStart(inputQueue, NULL) != noErr)) {
		pauseQueues();
		return false;
	}
	interrupted = false;
	return true;
}

void gyr_ios_audio_active(bool active)
{
	foreground = active;
	if (!outputQueue && !inputQueue)
		return;
	if (!active) {
		pauseQueues();
		[AVAudioSession.sharedInstance setActive:NO error:nil];
	} else if (!interrupted) {
		gyr_ios_audio_resume();
	}
}

static void interruption(bool began, bool shouldResume)
{
	if (!outputQueue && !inputQueue)
		return;
	if (began) {
		interrupted = true;
		pauseQueues();
	} else if (shouldResume && interrupted) {
		interrupted = false;
		if (foreground)
			gyr_ios_audio_resume();
	}
}

static void observeInterruptions(void)
{
	NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
	NSOperationQueue *main = NSOperationQueue.mainQueue;
	AVAudioSession *session = AVAudioSession.sharedInstance;
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 270000
	if (@available(iOS 27.0, *)) {
		interruptionObserver = [center addObserverForName:AVAudioSessionDidBecomeInactiveNotification
			object:session queue:main usingBlock:^(NSNotification *note) {
			AVAudioSessionDeactivationContext *context = note.userInfo[AVAudioSessionDeactivationContextKey];
			if (context.source == AVAudioSessionDeactivationSourceSystem)
				interruption(true, false);
		}];
		resumeObserver = [center addObserverForName:AVAudioSessionResumptionRecommendationNotification
			object:session queue:main usingBlock:^(NSNotification *note) {
			AVAudioSessionResumptionContext *context = note.userInfo[AVAudioSessionResumptionContextKey];
			interruption(false, context.recommendation == AVAudioSessionResumptionRecommendationShouldResume);
		}];
		return;
	}
#endif
#if __IPHONE_OS_VERSION_MIN_REQUIRED < 270000
	interruptionObserver = [center addObserverForName:AVAudioSessionInterruptionNotification
		object:session queue:main usingBlock:^(NSNotification *note) {
		NSInteger type = [note.userInfo[AVAudioSessionInterruptionTypeKey] integerValue];
		NSUInteger options = [note.userInfo[AVAudioSessionInterruptionOptionKey] unsignedIntegerValue];
		interruption(type == AVAudioSessionInterruptionTypeBegan, options & AVAudioSessionInterruptionOptionShouldResume);
	}];
#endif
}

bool gyr_ios_audio_prepare(bool input)
{
	if (!foreground || interrupted || (input && gyr_ios_microphone(false) != Granted))
		return false;
	if (!activate(input || inputQueue)) {
		if (outputQueue || inputQueue)
			activate(inputQueue != NULL);
		else
			[AVAudioSession.sharedInstance setActive:NO error:nil];
		return false;
	}
	if (!interruptionObserver)
		observeInterruptions();
	return true;
}

// A zero handle also rolls back a failed queue creation. Restore playback
// mode when the recorder closes, and deactivate after the last close.
void gyr_ios_audio_queue(bool input, uintptr_t handle)
{
	if (input)
		inputQueue = (AudioQueueRef)handle;
	else
		outputQueue = (AudioQueueRef)handle;
	if (!outputQueue && !inputQueue) {
		NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
		[center removeObserver:interruptionObserver];
		if (resumeObserver)
			[center removeObserver:resumeObserver];
		interruptionObserver = resumeObserver = nil;
		interrupted = false;
		[AVAudioSession.sharedInstance setActive:NO error:nil];
	} else if (input && !inputQueue && foreground && !interrupted) {
		activate(false);
	}
}
#endif
