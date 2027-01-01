/* Compile against the iOS SDK's actual AudioQueue ABI, supplying samples
 * ourselves. No recording device or privacy grant is involved. */
#include <AudioToolbox/AudioQueue.h>
#include <assert.h>
#include "bridge.h"
#include "record.h"

static float samples[1024] = {0.25f, -0.5f, 0.75f};
static AudioQueueBuffer buffer = {
	.mAudioDataBytesCapacity = sizeof samples, .mAudioData = samples, .mAudioDataByteSize = 3 * sizeof(float),
};
static AudioQueueRef const queue = (AudioQueueRef)&buffer;
static AudioQueueInputCallback receive;
static int attempts, enqueues, disposals, releases;

bool gyr_ios_audio_prepare(bool input)
{
	assert(input && !receive);
	return true;
}

void gyr_ios_audio_queue(bool input, uintptr_t handle)
{
	assert(input);
	if (handle)
		assert(handle == (uintptr_t)queue && receive);
	else {
		assert(!receive);
		releases++;
	}
}

OSStatus AudioQueueNewInput(const AudioStreamBasicDescription *format, AudioQueueInputCallback callback,
			    void *user, CFRunLoopRef loop, CFStringRef mode, UInt32 flags, AudioQueueRef *out)
{
	assert(format->mSampleRate == 44100 && format->mChannelsPerFrame == 1 && format->mBytesPerFrame == 4);
	assert(!user && !loop && !mode && !flags);
	receive = callback;
	*out = queue;
	return noErr;
}

OSStatus AudioQueueAllocateBuffer(AudioQueueRef q, UInt32 size, AudioQueueBufferRef *out)
{
	assert(q == queue && size == sizeof samples);
	*out = &buffer;
	return noErr;
}

OSStatus AudioQueueEnqueueBuffer(AudioQueueRef q, AudioQueueBufferRef b, UInt32 n, const AudioStreamPacketDescription *d)
{
	assert(q == queue && b == &buffer && !n && !d);
	enqueues++;
	return noErr;
}

OSStatus AudioQueueStart(AudioQueueRef q, const AudioTimeStamp *start)
{
	assert(q == queue && !start);
	if (!attempts++)
		return -1;
	AudioTimeStamp now = {0};
	receive(NULL, q, &buffer, &now, 3, NULL);
	return noErr;
}

OSStatus AudioQueueStop(AudioQueueRef q, Boolean immediate)
{
	assert(q == queue && immediate);
	return noErr;
}

OSStatus AudioQueueDispose(AudioQueueRef q, Boolean immediate)
{
	assert(q == queue && immediate && receive);
	disposals++;
	receive = NULL;
	return noErr;
}

int main(void)
{
	assert(record_probe() == 0);
	assert(attempts == 2 && disposals == 2 && releases == 2 && enqueues == 7);
	return 0;
}
