/* All callbacks, including Vulkan submission and Gyr task polling, run
 * on the NativeActivity main looper except AAudio mixing on its audio thread. */
#define VK_USE_PLATFORM_ANDROID_KHR
#include <android/choreographer.h>
#include <android/configuration.h>
#include <android/input.h>
#include <android/looper.h>
#include <android/log.h>
#include <android/native_activity.h>
#include <vulkan/vulkan.h>

#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/timerfd.h>
#include <unistd.h>

/* Layout and callback ABI of std/win/events.mobile.gyr. */
struct display {
	uint32_t width, height;
	float scale, top, left, bottom, right;
	bool active, dark, reduce, contrast, fullscreen;
};
typedef void (*display_fn)(const struct display *);
typedef void (*touch_fn)(uintptr_t, uint32_t, uint32_t, float, float, uint64_t);

typedef void (*key_fn)(uint16_t, uint64_t, bool);
typedef void (*text_fn)(const uint8_t *, size_t);
typedef void (*preedit_fn)(const uint8_t *, size_t, size_t);
extern void gyr_frame(void);

static ANativeActivity *activity;
static ANativeWindow *window;
static int view_width, view_height;
static ARect content, insets;
static bool have_insets;
static key_fn key;
static text_fn text_input;
static preedit_fn marked_text;
static void (*redraw)(void);
static bool started, resumed, focused, multi_window, scheduled;
static float density = 1.f;
static unsigned tap_count;
static display_fn display;
static touch_fn touch;
static VkSurfaceKHR surface;
static void schedule(void);

static bool active(void)
{
	return window && resumed && focused;
}

/* The other pane may hold input focus. Before multi-resume Android can
 * even pause a visible pane without stopping it. Keep it drawable. */
static bool drawable(void)
{
	return active() || (window && started && multi_window);
}

static void update_display(void)
{
	if (!display || !window)
		return;
	int w = view_width ? view_width : ANativeWindow_getWidth(window);
	int h = view_height ? view_height : ANativeWindow_getHeight(window);
	AConfiguration *cfg = AConfiguration_new();
	AConfiguration_fromAssetManager(cfg, activity->assetManager);
	int dpi = AConfiguration_getDensity(cfg);
	density = dpi > 0 ? dpi / 160.f : 1.f;
	struct display d = {
		.width = w, .height = h, .scale = density,
		.active = active(), .fullscreen = !multi_window,
		.dark = AConfiguration_getUiModeNight(cfg) == ACONFIGURATION_UI_MODE_NIGHT_YES,
	};
	AConfiguration_delete(cfg);
	if (have_insets) {
		d.top = insets.top;
		d.left = insets.left;
		d.right = insets.right;
		d.bottom = insets.bottom;
	} else if (content.right > content.left && content.bottom > content.top && content.right <= w && content.bottom <= h) {
		d.top = content.top;
		d.left = content.left;
		d.right = w - content.right;
		d.bottom = h - content.bottom;
	}
	display(&d);
	schedule();
}

/* NativeActivity keeps the Activity instance alive until onDestroy.
 * Local JNI references made by a frame must be released in that frame. */
static bool exception(JNIEnv *env)
{
	if (!(*env)->ExceptionCheck(env))
		return false;
	(*env)->ExceptionDescribe(env);
	(*env)->ExceptionClear(env);
	return true;
}

static jmethodID method(JNIEnv *env, const char *name, const char *signature)
{
	jclass cls = (*env)->GetObjectClass(env, activity->clazz);
	if (exception(env))
		return NULL;
	jmethodID id = (*env)->GetMethodID(env, cls, name, signature);
	(*env)->DeleteLocalRef(env, cls);
	return exception(env) ? NULL : id;
}

static void java_key(JNIEnv *env, jclass cls, jint code, jlong mods, jboolean down)
{
	if (key) {
		key((uint16_t)code, (uint64_t)mods, down != 0);
		schedule();
	}
}

static void java_text(JNIEnv *env, jclass cls, jbyteArray bytes)
{
	if (!text_input)
		return;
	jsize n = (*env)->GetArrayLength(env, bytes);
	jbyte *data = (*env)->GetByteArrayElements(env, bytes, NULL);
	if (data) {
		text_input((const uint8_t *)data, (size_t)n);
		(*env)->ReleaseByteArrayElements(env, bytes, data, JNI_ABORT);
		schedule();
	}
}

static void java_preedit(JNIEnv *env, jclass cls, jbyteArray bytes, jint cursor)
{
	if (!marked_text)
		return;
	jsize n = (*env)->GetArrayLength(env, bytes);
	jbyte *data = (*env)->GetByteArrayElements(env, bytes, NULL);
	if (data) {
		marked_text((const uint8_t *)data, (size_t)n, (size_t)cursor);
		(*env)->ReleaseByteArrayElements(env, bytes, data, JNI_ABORT);
		schedule();
	}
}

static void java_insets(JNIEnv *env, jclass cls, jint left, jint top, jint right, jint bottom)
{
	insets = (ARect){left, top, right, bottom};
	have_insets = true;
	update_display();
}

static void java_bounds(JNIEnv *env, jclass cls, jint width, jint height)
{
	view_width = width;
	view_height = height;
	update_display();
}

static void java_multi_window(JNIEnv *env, jclass cls, jboolean enabled)
{
	multi_window = enabled;
	update_display();
}

static void bind_callbacks(JNIEnv *env, jobject instance)
{
	const JNINativeMethod methods[] = {
		{"key", "(IJZ)V", (void *)java_key},
		{"text", "([B)V", (void *)java_text},
		{"preedit", "([BI)V", (void *)java_preedit},
		{"insets", "(IIII)V", (void *)java_insets},
		{"bounds", "(II)V", (void *)java_bounds},
		{"multiWindow", "(Z)V", (void *)java_multi_window},
	};
	jclass cls = (*env)->GetObjectClass(env, instance);
	if (cls) {
		(*env)->RegisterNatives(env, cls, methods, sizeof methods / sizeof methods[0]);
		(*env)->DeleteLocalRef(env, cls);
	}
}

static void setting(const char *name, bool value)
{
	JNIEnv *env = activity->env;
	jmethodID id = method(env, name, "(Z)V");
	if (id)
		(*env)->CallVoidMethod(env, activity->clazz, id, value);
	exception(env);
}

void gyr_android_keyboard(bool visible) { setting("keyboard", visible); }
void gyr_android_status_bar(bool light) { setting("statusBar", light); }
void gyr_android_handle_back(bool enabled) { setting("handleBack", enabled); }
void gyr_android_finish(void) { ANativeActivity_finish(activity); }

void gyr_android_editor_mode(int32_t mode)
{
	JNIEnv *env = activity->env;
	jmethodID id = method(env, "editorMode", "(I)V");
	if (id)
		(*env)->CallVoidMethod(env, activity->clazz, id, mode);
	exception(env);
}

static bool send_bytes(const char *name, const uint8_t *bytes, size_t n, bool result)
{
	if (n > INT32_MAX)
		return false;
	JNIEnv *env = activity->env;
	jmethodID id = method(env, name, result ? "([B)Z" : "([B)V");
	if (!id)
		return false;
	jbyteArray data = (*env)->NewByteArray(env, (jsize)n);
	if (exception(env))
		return false;
	if (n)
		(*env)->SetByteArrayRegion(env, data, 0, (jsize)n, (const jbyte *)bytes);
	bool ok = !exception(env);
	if (ok && result)
		ok = (*env)->CallBooleanMethod(env, activity->clazz, id, data);
	else if (ok)
		(*env)->CallVoidMethod(env, activity->clazz, id, data);
	(*env)->DeleteLocalRef(env, data);
	return !exception(env) && ok;
}

void gyr_android_title(const uint8_t *v, size_t n) { send_bytes("title", v, n, false); }
void gyr_android_clipboard_set(const uint8_t *v, size_t n) { send_bytes("clipboardSet", v, n, false); }
bool gyr_android_open_url(const uint8_t *v, size_t n) { return send_bytes("openUrl", v, n, true); }
bool gyr_android_share(const uint8_t *v, size_t n) { return send_bytes("share", v, n, true); }
bool gyr_android_granted(const uint8_t *v, size_t n) { return send_bytes("granted", v, n, true); }
bool gyr_android_request(const uint8_t *v, size_t n) { return send_bytes("request", v, n, true); }
bool gyr_android_pick(const uint8_t *v, size_t n) { return send_bytes("pick", v, n, true); }
bool gyr_android_save(const uint8_t *v, size_t n) { return send_bytes("saveState", v, n, false); }

static int64_t receive_bytes(const char *name, uint8_t *out, size_t cap)
{
	JNIEnv *env = activity->env;
	jmethodID id = method(env, name, "()[B");
	if (!id)
		return -1;
	jbyteArray data = (*env)->CallObjectMethod(env, activity->clazz, id);
	if (exception(env) || !data)
		return -1;
	jsize n = (*env)->GetArrayLength(env, data);
	if (n && (size_t)n <= cap)
		(*env)->GetByteArrayRegion(env, data, 0, n, (jbyte *)out);
	(*env)->DeleteLocalRef(env, data);
	return exception(env) || (size_t)n > cap ? -1 : n;
}

size_t gyr_android_clipboard_get(uint8_t *out, size_t cap)
{
	int64_t n = receive_bytes("clipboardGet", out, cap);
	return n < 0 ? 0 : (size_t)n;
}

int64_t gyr_android_restore(uint8_t *out, size_t cap) { return receive_bytes("savedState", out, cap); }

static int32_t number(const char *name)
{
	JNIEnv *env = activity->env;
	jmethodID id = method(env, name, "()I");
	jint value = id ? (*env)->CallIntMethod(env, activity->clazz, id) : -1;
	return exception(env) ? -1 : value;
}

int32_t gyr_android_permission_status(void) { return number("permissionStatus"); }
int32_t gyr_android_picker_status(void) { return number("pickerStatus"); }
int32_t gyr_android_open_document(void) { return number("openDocument"); }

static bool action(const char *name, const char *signature, ...)
{
	JNIEnv *env = activity->env;
	jmethodID id = method(env, name, signature);
	if (!id)
		return false;
	va_list args;
	va_start(args, signature);
	bool result = (*env)->CallBooleanMethodV(env, activity->clazz, id, args);
	va_end(args);
	return !exception(env) && result;
}

bool gyr_android_share_document(void) { return action("shareDocument", "()Z"); }
bool gyr_android_haptics_supported(void) { return action("hapticsSupported", "()Z"); }
bool gyr_android_feedback(uint32_t kind, float strength) { return action("feedback", "(IF)Z", (jint)kind, strength); }
bool gyr_android_haptic(void) { return action("haptic", "()Z"); }
bool gyr_android_vibrate(int32_t ms) { return action("vibrate", "(I)Z", ms); }
bool gyr_android_audio_start(int32_t rate) { return action("audioStart", "(I)Z", rate); }
bool gyr_android_sensor(int32_t which, bool enable) { return action("sensor", "(IZ)Z", which, enable); }

void gyr_android_audio_stop(void)
{
	JNIEnv *env = activity->env;
	jmethodID id = method(env, "audioStop", "()V");
	if (id)
		(*env)->CallVoidMethod(env, activity->clazz, id);
	exception(env);
}

int32_t gyr_android_audio_write(const int16_t *samples, size_t n)
{
	if (!n)
		return 0;
	if (n > 8192)
		n = 8192;
	JNIEnv *env = activity->env;
	jmethodID id = method(env, "audioWrite", "([S)I");
	if (!id)
		return -1;
	jshortArray data = (*env)->NewShortArray(env, (jsize)n);
	if (exception(env))
		return -1;
	(*env)->SetShortArrayRegion(env, data, 0, (jsize)n, samples);
	int32_t written = exception(env) ? -1 : (*env)->CallIntMethod(env, activity->clazz, id, data);
	(*env)->DeleteLocalRef(env, data);
	return exception(env) ? -1 : written;
}

bool gyr_android_sample(int32_t which, float *xyz)
{
	JNIEnv *env = activity->env;
	jmethodID id = method(env, "sample", "(I)[F");
	if (!id)
		return false;
	jfloatArray data = (*env)->CallObjectMethod(env, activity->clazz, id, which);
	if (exception(env) || !data)
		return false;
	(*env)->GetFloatArrayRegion(env, data, 0, 3, xyz);
	(*env)->DeleteLocalRef(env, data);
	return !exception(env);
}

/* Shared std.mobile ABI. Device identifiers and user-assigned names
 * never leave the activity. */
size_t gyr_mobile_device_info(uint32_t field, uint8_t *out, size_t cap)
{
	if (field == 1) {
		if (cap < 7)
			return 0;
		memcpy(out, "Android", 7);
		return 7;
	}
	int64_t n = receive_bytes(field == 0 ? "model" : "version", out, cap);
	return n < 0 ? 0 : (size_t)n;
}

bool gyr_mobile_simulator(void) { return action("simulator", "()Z"); }
float gyr_mobile_battery_level(void) { return number("batteryLevel") / 10000.f; }
uint32_t gyr_mobile_battery_state(void) { return number("batteryState"); }
bool gyr_mobile_low_power_mode(void) { return action("powerSaving", "()Z"); }
uint32_t gyr_mobile_orientation(bool ui) { return number(ui ? "interfaceOrientation" : "orientation"); }
float gyr_mobile_brightness(void) { return number("brightness") / 10000.f; }
bool gyr_mobile_set_brightness(float level) { return action("setBrightness", "(F)Z", level); }
bool gyr_mobile_restore_brightness(void) { return gyr_mobile_set_brightness(-1.f); }
bool gyr_mobile_keep_screen_awake(bool enabled) { return action("keepScreenAwake", "(Z)Z", enabled); }
uint32_t gyr_mobile_motion_status(bool gyro) { return action("hasSensor", "(I)Z", (jint)gyro) ? 4 : 0; }

struct motion_sample {
	uint64_t timestamp_us;
	float x, y, z;
};

bool gyr_mobile_motion(bool gyro, struct motion_sample *out)
{
	JNIEnv *env = activity->env;
	jmethodID id = method(env, "motionTime", "(I)J");
	jlong time = id ? (*env)->CallLongMethod(env, activity->clazz, id, (jint)gyro) : 0;
	float xyz[3];
	if (exception(env) || time <= 0 || !gyr_android_sample(gyro, xyz))
		return false;
	/* SensorManager reports m/s² opposite to Core Motion's gravity vector. */
	float scale = gyro ? 1.f : -1.f / 9.80665f;
	*out = (struct motion_sample){(uint64_t)time, xyz[0] * scale, xyz[1] * scale, xyz[2] * scale};
	return true;
}

void gyr_mobile_stop_motion(void)
{
	gyr_android_sensor(0, false);
	gyr_android_sensor(1, false);
}

uintptr_t gyr_android_open(display_fn d, touch_fn t, key_fn k, text_fn input_text,
			   preedit_fn preedit, void (*paint)(void))
{
	if (!window || display)
		return 0;
	display = d;
	touch = t;
	key = k;
	text_input = input_text;
	marked_text = preedit;
	redraw = paint;
	update_display();
	return 1;
}

void gyr_android_close(void)
{
	display = NULL;
	touch = NULL;
	key = NULL;
	text_input = NULL;
	marked_text = NULL;
	redraw = NULL;
}

/* NativeActivity has no terminal. Emit traps synchronously before exit_group. */
void gyr_android_log(int fd, const char *text, size_t count)
{
	while (count) {
		int n = count > 3800 ? 3800 : (int)count;
		__android_log_print(fd == 2 ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, "Gyr", "%.*s", n, text);
		text += n;
		count -= n;
	}
}

/* The compiler emits the reason, site prefix and offset separately.
 * Emit a single logcat record so the driver's trap relay sees one line. */
void gyr_android_trap(int fd, const char *text, size_t count)
{
	static char line[512];
	static size_t used;
	size_t n = count < sizeof line - used ? count : sizeof line - used;
	memcpy(line + used, text, n);
	used += n;
	if (used == sizeof line || memchr(text, '\n', count)) {
		gyr_android_log(fd, line, used);
		used = 0;
	}
}

uintptr_t gyr_android_envp(void)
{
	return (uintptr_t)environ;
}

uintptr_t gyr_android_extensions(void)
{
	static const char *names[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
	return (uintptr_t)names;
}

uint64_t gyr_android_surface(uint64_t instance)
{
	VkAndroidSurfaceCreateInfoKHR info = {
		.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
		.window = window,
	};
	if (!window || vkCreateAndroidSurfaceKHR((VkInstance)instance, &info, NULL, &surface) != VK_SUCCESS)
		return 0;
	return (uint64_t)surface;
}

bool gyr_android_surface_current(uint64_t handle)
{
	return (VkSurfaceKHR)handle == surface;
}

uint64_t gyr_android_extent(void)
{
	return (uint64_t)view_width << 32 | (uint32_t)view_height;
}

void gyr_android_redraw(bool lost)
{
	if (lost)
		surface = VK_NULL_HANDLE;
	if (redraw)
		redraw();
	schedule();
}

/* Keep display callbacks only while a task is ready (including a GPU
 * fence). Idle programs sleep in the activity looper, with at most one
 * timer and the executor's epoll descriptor as additional wake sources. */
static bool parked;
static int timer_fd = -1, io_fd = -1;

static void unpark(void)
{
	if (io_fd >= 0)
		ALooper_removeFd(ALooper_forThread(), io_fd);
	if (timer_fd >= 0) {
		ALooper_removeFd(ALooper_forThread(), timer_fd);
		close(timer_fd);
	}
	io_fd = timer_fd = -1;
	parked = false;
}

static int wake_frame(int fd, int events, void *data)
{
	/* Remove this watch until the next round drains it. Leaving a ready
	 * epoll fd registered would spin the looper waiting for vsync. */
	schedule();
	return 0;
}

static bool watch(int fd)
{
	return ALooper_addFd(ALooper_forThread(), fd, ALOOPER_POLL_CALLBACK,
			     ALOOPER_EVENT_INPUT, wake_frame, NULL) == 1;
}

void gyr_android_park(int64_t us, int fd)
{
	if (us > 0) {
		timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
		struct itimerspec when = {.it_value = {us / 1000000, us % 1000000 * 1000}};
		if (timer_fd < 0 || timerfd_settime(timer_fd, 0, &when, NULL) || !watch(timer_fd)) {
			unpark();
			return;
		}
	}
	if (fd >= 0) {
		if (!watch(fd)) {
			unpark();
			return;
		}
		io_fd = fd;
	}
	parked = true;
}

static void frame(int64_t time, void *data)
{
	(void)time;
	(void)data;
	scheduled = false;
	unpark();
	if (drawable()) {
		gyr_frame();
		if (!parked)
			schedule();
	}
}

static void schedule(void)
{
	if (!drawable() || scheduled)
		return;
	scheduled = true;
#if __ANDROID_API__ >= 29
	AChoreographer_postFrameCallback64(AChoreographer_getInstance(), frame, NULL);
#else
	/* long is 64 bits on arm64-v8a. */
	AChoreographer_postFrameCallback(AChoreographer_getInstance(), frame, NULL);
#endif
}

static void start(ANativeActivity *a)
{
	started = true;
	schedule();
}

static void stop(ANativeActivity *a)
{
	started = false;
	unpark();
}

#if GYR_AAUDIO
#include <aaudio/AAudio.h>

/* The main looper owns the stream. Closing AAudio drains callbacks
 * before the Gyr mixer releases its storage. No JNI on the audio thread. */
static AAudioStream *playback;
static void (*render_audio)(float *, size_t);

static aaudio_data_callback_result_t mix(AAudioStream *stream, void *user, void *data, int32_t frames)
{
	render_audio(data, (size_t)frames * 2);
	return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void gyr_android_playback_close(uintptr_t stream)
{
	if (!playback || stream != (uintptr_t)playback)
		return;
	AAudioStream_requestStop(playback);
	AAudioStream_close(playback);
	playback = NULL;
}

uintptr_t gyr_android_playback(int32_t rate, void (*fill)(float *, size_t))
{
	AAudioStreamBuilder *builder;
	if (playback || AAudio_createStreamBuilder(&builder) != AAUDIO_OK)
		return 0;
	AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
	AAudioStreamBuilder_setChannelCount(builder, 2);
	AAudioStreamBuilder_setSampleRate(builder, rate);
	AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
	AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_GAME);
	AAudioStreamBuilder_setDataCallback(builder, mix, NULL);
	aaudio_result_t result = AAudioStreamBuilder_openStream(builder, &playback);
	AAudioStreamBuilder_delete(builder);
	if (result != AAUDIO_OK)
		return 0;
	render_audio = fill;
	if (resumed && AAudioStream_requestStart(playback) != AAUDIO_OK)
		gyr_android_playback_close((uintptr_t)playback);
	return (uintptr_t)playback;
}

static void playback_active(bool enabled)
{
	if (!playback)
		return;
	if (enabled)
		AAudioStream_requestStart(playback);
	else
		AAudioStream_requestPause(playback);
}
#else
static void playback_active(bool enabled) { (void)enabled; }
#endif

static void resume(ANativeActivity *a)
{
	resumed = true;
	playback_active(true);
	update_display();
	schedule();
}

static void pause_app(ANativeActivity *a)
{
	resumed = false;
	playback_active(false);
	unpark();
	update_display();
}

static void focus(ANativeActivity *a, int value)
{
	focused = value;
	if (!value)
		tap_count = 0;
	update_display();
	schedule();
}

static void attach(ANativeActivity *a, ANativeWindow *w)
{
	bool replaced = window != w;
	if (replaced)
		surface = VK_NULL_HANDLE;
	window = w;
	update_display();
	if (replaced && redraw)
		redraw();
	schedule();
}

static void repaint(ANativeActivity *a, ANativeWindow *w)
{
	if (w == window)
		gyr_android_redraw(false);
}

static void detach(ANativeActivity *a, ANativeWindow *w)
{
	/* NativeActivity can replace the surface while keeping the Gyr
	 * executor and its Vulkan device alive, e.g. after going Home. */
	surface = VK_NULL_HANDLE;
	window = NULL;
	content = (ARect){0};
}

static void layout(ANativeActivity *a, const ARect *rect)
{
	content = *rect;
	update_display();
}

static void config_changed(ANativeActivity *a)
{
	update_display();
}

/* Keep the click count on both edges. A swipe or an extra contact
 * breaks the sequence, so lifting after a scroll never selects a word. */
static unsigned taps(AInputEvent *event, int action)
{
	static float x, y;
	static int64_t last_up;
	if (!AMotionEvent_getPointerCount(event))
		return 1;
	float px = AMotionEvent_getX(event, 0), py = AMotionEvent_getY(event, 0);
	float dx = px - x, dy = py - y, distance = dx * dx + dy * dy;
	int64_t time = AMotionEvent_getEventTime(event);
	if (action == AMOTION_EVENT_ACTION_DOWN) {
		float radius = 24 * density;
		tap_count = tap_count && tap_count < 3 && time - last_up <= 300000000 &&
			    distance <= radius * radius ? tap_count + 1 : 1;
		x = px;
		y = py;
	} else if (action == AMOTION_EVENT_ACTION_CANCEL || AMotionEvent_getPointerCount(event) > 1 ||
		   distance > 64 * density * density || time - AMotionEvent_getDownTime(event) > 500000000) {
		tap_count = 0;
	} else if (action == AMOTION_EVENT_ACTION_UP) {
		last_up = time;
	}
	return tap_count ? tap_count : 1;
}

static int motion(AInputEvent *event)
{
	int action = AMotionEvent_getAction(event);
	int kind = action & AMOTION_EVENT_ACTION_MASK;
	size_t index = (unsigned)action >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
	unsigned phase;
	switch (kind) {
	case AMOTION_EVENT_ACTION_DOWN:
	case AMOTION_EVENT_ACTION_POINTER_DOWN: phase = 0; break;
	case AMOTION_EVENT_ACTION_MOVE: phase = 1; break;
	case AMOTION_EVENT_ACTION_UP:
	case AMOTION_EVENT_ACTION_POINTER_UP: phase = 3; break;
	case AMOTION_EVENT_ACTION_CANCEL: phase = 4; break;
	default: return 0;
	}
	unsigned clicks = taps(event, kind);
	for (size_t i = 0; i < AMotionEvent_getPointerCount(event); i++) {
		if ((phase == 0 || phase == 3) && i != index)
			continue;
		/* Android pointer IDs start at zero. Gyr reserves zero for no contact. */
		touch(1u + AMotionEvent_getPointerId(event, i), phase, clicks,
		      AMotionEvent_getX(event, i), AMotionEvent_getY(event, i), 0);
	}
	return 1;
}

static int input(int fd, int events, void *data)
{
	AInputQueue *queue = data;
	AInputEvent *event;
	while (AInputQueue_getEvent(queue, &event) >= 0) {
		if (AInputQueue_preDispatchEvent(queue, event))
			continue;
		int handled = touch && AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION && motion(event);
		AInputQueue_finishEvent(queue, event, handled);
		if (handled)
			schedule();
	}
	return 1;
}

static void input_created(ANativeActivity *a, AInputQueue *queue)
{
	AInputQueue_attachLooper(queue, ALooper_forThread(), ALOOPER_POLL_CALLBACK, input, queue);
}

static void input_destroyed(ANativeActivity *a, AInputQueue *queue)
{
	AInputQueue_detachLooper(queue);
}

static void destroy(ANativeActivity *a)
{
	started = resumed = focused = multi_window = false;
	unpark();
	detach(a, window);
	activity = NULL;
}

void ANativeActivity_onCreate(ANativeActivity *a, void *state, size_t size)
{
	activity = a;
	view_width = view_height = 0;
	have_insets = false;
	bind_callbacks(a->env, a->clazz);
	if (a->internalDataPath) {
		setenv("HOME", a->internalDataPath, 1);
		setenv("TMPDIR", a->internalDataPath, 1);
	}
	ANativeActivityCallbacks *cb = a->callbacks;
	cb->onStart = start;
	cb->onStop = stop;
	cb->onResume = resume;
	cb->onPause = pause_app;
	cb->onWindowFocusChanged = focus;
	cb->onNativeWindowCreated = attach;
	cb->onNativeWindowResized = attach;
	cb->onNativeWindowRedrawNeeded = repaint;
	cb->onNativeWindowDestroyed = detach;
	cb->onContentRectChanged = layout;
	cb->onConfigurationChanged = config_changed;
	cb->onInputQueueCreated = input_created;
	cb->onInputQueueDestroyed = input_destroyed;
	cb->onDestroy = destroy;
}

int64_t gyr_android_read_asset(const char *name, uint8_t *out, size_t cap)
{
	AAsset *asset = AAssetManager_open(activity->assetManager, name, AASSET_MODE_STREAMING);
	if (!asset)
		return -ENOENT;
	int64_t len = AAsset_getLength64(asset);
	if (len < 0 || (uint64_t)len > cap)
		len = -ERANGE;
	for (int64_t i = 0; i < len;) {
		size_t n = len - i > 65536 ? 65536 : (size_t)(len - i);
		int got = AAsset_read(asset, out + i, n);
		if (got <= 0) {
			len = -EIO;
			break;
		}
		i += got;
	}
	AAsset_close(asset);
	return len;
}
