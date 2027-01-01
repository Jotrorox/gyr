package org.gyr;

import android.app.NativeActivity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Configuration;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioTrack;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Build;
import android.os.PowerManager;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.text.InputType;
import android.view.HapticFeedbackConstants;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** Platform services for the native window. Calls in both directions are
 * serialized by the activity looper. Byte arrays carry ordinary UTF-8. */
@SuppressWarnings("deprecation")
public final class GyrActivity extends NativeActivity implements SensorEventListener {
    private static final int REQUEST_PERMISSION = 1, PICK_DOCUMENT = 2;
    private static final String STATE = "org.gyr.saved";
    private byte[] state;
    private Editor editor;
    private int editorMode;
    private boolean interceptBack, restoreKeyboard, lightText = true;
    private BackCallback back;
    private int permissionResult, pickerResult;
    private Uri document;
    private AudioTrack audio;
    private SensorManager sensors;
    private boolean resumed;
    private final boolean[] requested = new boolean[2];
    private final float[][] samples = new float[2][];
    private final long[] sampleTimes = new long[2];
    private float brightnessOverride = -1;
    private boolean keepAwake;

    private static native void key(int usage, long flags, boolean down);
    private static native void text(byte[] utf8);
    private static native void preedit(byte[] utf8, int cursor);
    private static native void insets(int left, int top, int right, int bottom);
    private static native void bounds(int width, int height);
    private static native void multiWindow(boolean enabled);

    private static String string(byte[] bytes) {
        return new String(bytes, StandardCharsets.UTF_8);
    }

    private static void commit(CharSequence value) {
        if (value != null && value.length() != 0)
            text(value.toString().getBytes(StandardCharsets.UTF_8));
    }

    private static void press(int code) {
        key(code, 0, true);
        key(code, 0, false);
    }

    // Android keycodes to USB usages shared by the mobile event queue.
    private static int usage(int code) {
        if (code >= KeyEvent.KEYCODE_A && code <= KeyEvent.KEYCODE_Z)
            return 4 + code - KeyEvent.KEYCODE_A;
        if (code >= KeyEvent.KEYCODE_1 && code <= KeyEvent.KEYCODE_9)
            return 30 + code - KeyEvent.KEYCODE_1;
        switch (code) {
        case KeyEvent.KEYCODE_0: return 39;
        case KeyEvent.KEYCODE_ENTER: return 40;
        case KeyEvent.KEYCODE_ESCAPE: return 41;
        case KeyEvent.KEYCODE_DEL: return 42;
        case KeyEvent.KEYCODE_TAB: return 43;
        case KeyEvent.KEYCODE_SPACE: return 44;
        case KeyEvent.KEYCODE_MOVE_HOME: return 74;
        case KeyEvent.KEYCODE_FORWARD_DEL: return 76;
        case KeyEvent.KEYCODE_MOVE_END: return 77;
        case KeyEvent.KEYCODE_DPAD_RIGHT: return 79;
        case KeyEvent.KEYCODE_DPAD_LEFT: return 80;
        case KeyEvent.KEYCODE_DPAD_DOWN: return 81;
        case KeyEvent.KEYCODE_DPAD_UP: return 82;
        default: return 0;
        }
    }

    private static boolean handleKey(KeyEvent event) {
        int code = usage(event.getKeyCode());
        int cp = event.getUnicodeChar();
        boolean printable = cp >= 32 && cp != 127 && !event.isCtrlPressed() && !event.isMetaPressed();
        if (code == 0 && !printable) return false;
        boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
        long mods = (event.isCapsLockOn() ? 1 : 0) | (event.isShiftPressed() ? 2 : 0)
            | (event.isCtrlPressed() ? 4 : 0) | (event.isAltPressed() ? 8 : 0)
            | (event.isMetaPressed() ? 16 : 0);
        if (code != 0) key(code, mods << 16, down);
        if (down && printable && Character.isValidCodePoint(cp)) commit(new String(Character.toChars(cp)));
        return true;
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        return handleKey(event) || super.dispatchKeyEvent(event);
    }

    // The IME needs a focused editor. Vulkan still owns every visible pixel.
    private final class Editor extends View {
        Editor() {
            super(GyrActivity.this);
            setFocusableInTouchMode(true);
        }
        @Override public boolean onCheckIsTextEditor() { return true; }
        @Override public InputConnection onCreateInputConnection(EditorInfo info) {
            info.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS;
            info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_ACTION_DONE;
            if (editorMode == 1) {
                info.inputType |= InputType.TYPE_TEXT_FLAG_MULTI_LINE;
                info.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_ACTION_NONE;
            } else if (editorMode == 2) {
                info.inputType |= InputType.TYPE_TEXT_VARIATION_PASSWORD;
                info.imeOptions |= EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING;
            }
            return new BaseInputConnection(this, false) {
                private String composing = "";
                @Override public boolean setComposingText(CharSequence value, int cursor) {
                    composing = value.toString();
                    int at = cursor > 0 ? composing.length() : 0;
                    byte[] utf8 = composing.getBytes(StandardCharsets.UTF_8);
                    preedit(utf8, at == 0 ? 0 : utf8.length);
                    return true;
                }
                @Override public boolean finishComposingText() {
                    return commitText(composing, 1);
                }
                @Override public boolean commitText(CharSequence value, int cursor) {
                    if (!composing.isEmpty()) preedit(new byte[0], 0);
                    composing = "";
                    commit(value);
                    return true;
                }
                @Override public boolean deleteSurroundingText(int before, int after) {
                    for (int i = 0; i < Math.min(before, 128); i++) press(42);
                    for (int i = 0; i < Math.min(after, 128); i++) press(76);
                    return true;
                }
                @Override public boolean deleteSurroundingTextInCodePoints(int before, int after) {
                    return deleteSurroundingText(before, after);
                }
                @Override public boolean sendKeyEvent(KeyEvent event) {
                    return handleKey(event) || super.sendKeyEvent(event);
                }
                @Override public boolean performEditorAction(int action) {
                    press(40);
                    if (action == EditorInfo.IME_ACTION_DONE) keyboard(false);
                    return true;
                }
            };
        }
    }

    public void editorMode(int mode) {
        if (editorMode == mode) return;
        editorMode = mode;
        if (editor.hasFocus()) getSystemService(InputMethodManager.class).restartInput(editor);
    }

    public void keyboard(boolean visible) {
        InputMethodManager input = getSystemService(InputMethodManager.class);
        if (visible) {
            editor.requestFocus();
            input.showSoftInput(editor, InputMethodManager.SHOW_IMPLICIT);
        } else {
            input.hideSoftInputFromWindow(editor.getWindowToken(), 0);
            editor.clearFocus();
        }
    }

    // Keep references to newer platform interfaces out of older runtimes.
    private static final class BackCallback implements OnBackInvokedCallback {
        @Override public void onBackInvoked() { press(41); }
    }

    public void handleBack(boolean enabled) {
        if (interceptBack == enabled) return;
        interceptBack = enabled;
        if (Build.VERSION.SDK_INT >= 33) {
            if (enabled) {
                back = new BackCallback();
                getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, back);
            } else {
                getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(back);
                back = null;
            }
        }
    }

    @Override public void onBackPressed() {
        if (interceptBack) press(41);
        else super.onBackPressed();
    }

    public void statusBar(boolean light) {
        lightText = light;
        Window window = getWindow();
        if (Build.VERSION.SDK_INT >= 30) {
            int mask = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                     | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
            WindowInsetsController c = window.getInsetsController();
            if (c != null) c.setSystemBarsAppearance(light ? 0 : mask, mask);
        } else {
            int flags = View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                      | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION;
            if (!light) flags |= View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR | View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR;
            window.getDecorView().setSystemUiVisibility(flags);
        }
    }

    public void title(byte[] value) { setTitle(string(value)); }

    public void clipboardSet(byte[] value) {
        getSystemService(ClipboardManager.class).setPrimaryClip(ClipData.newPlainText("", string(value)));
    }

    public byte[] clipboardGet() {
        ClipData clip = getSystemService(ClipboardManager.class).getPrimaryClip();
        if (clip == null || clip.getItemCount() == 0) return null;
        CharSequence value = clip.getItemAt(0).getText();
        return value == null ? null : value.toString().getBytes(StandardCharsets.UTF_8);
    }

    private boolean launch(Intent intent) {
        try {
            startActivity(intent);
            return true;
        } catch (RuntimeException unavailable) { return false; }
    }

    public boolean openUrl(byte[] value) {
        return launch(new Intent(Intent.ACTION_VIEW, Uri.parse(string(value))).addCategory(Intent.CATEGORY_BROWSABLE));
    }

    public boolean share(byte[] value) {
        Intent send = new Intent(Intent.ACTION_SEND).setType("text/plain");
        send.putExtra(Intent.EXTRA_TEXT, string(value));
        return launch(Intent.createChooser(send, null));
    }

    // A snapshot is supplied while the executor is live. Android may save
    // the activity after frame callbacks have already stopped.
    public void saveState(byte[] value) { state = value; }
    public byte[] savedState() { return state; }
    @Override protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        if (state != null) out.putByteArray(STATE, state);
        out.putBoolean("gyr.back", interceptBack);
        out.putBoolean("gyr.light", lightText);
        out.putInt("gyr.editorMode", editorMode);
        out.putBooleanArray("gyr.sensors", requested);
        out.putInt("gyr.permission", permissionResult);
        out.putInt("gyr.picker", pickerResult);
        if (document != null) out.putString("gyr.document", document.toString());
        if (Build.VERSION.SDK_INT >= 30 && editor.getRootWindowInsets() != null)
            out.putBoolean("gyr.keyboard", editor.getRootWindowInsets().isVisible(WindowInsets.Type.ime()));
    }

    private String permission(byte[] name) { return "android.permission." + string(name); }
    public boolean granted(byte[] name) {
        return checkSelfPermission(permission(name)) == PackageManager.PERMISSION_GRANTED;
    }

    // 0 idle, 1 pending, 2 granted or selected, 3 denied or cancelled.
    public boolean request(byte[] name) {
        if (permissionResult == 1 || pickerResult == 1) return false;
        if (granted(name)) {
            permissionResult = 2;
            return true;
        }
        permissionResult = 1;
        try {
            requestPermissions(new String[]{permission(name)}, REQUEST_PERMISSION);
            return true;
        } catch (RuntimeException e) {
            permissionResult = 3;
            return false;
        }
    }
    public int permissionStatus() { return permissionResult; }
    @Override public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        super.onRequestPermissionsResult(code, names, results);
        if (code == REQUEST_PERMISSION)
            permissionResult = results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED ? 2 : 3;
    }

    public boolean pick(byte[] type) {
        if (permissionResult == 1 || pickerResult == 1) return false;
        document = null;
        pickerResult = 1;
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType(string(type));
        try {
            startActivityForResult(intent, PICK_DOCUMENT);
            return true;
        } catch (RuntimeException e) {
            pickerResult = 3;
            return false;
        }
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == PICK_DOCUMENT) {
            document = result == RESULT_OK && data != null ? data.getData() : null;
            pickerResult = document != null ? 2 : 3;
        }
    }
    public boolean shareDocument() {
        if (document == null) return false;
        String mime = getContentResolver().getType(document);
        Intent send = new Intent(Intent.ACTION_SEND).setType(mime == null ? "*/*" : mime);
        send.putExtra(Intent.EXTRA_STREAM, document);
        send.setClipData(ClipData.newRawUri("file", document));
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        return launch(Intent.createChooser(send, null));
    }
    public int pickerStatus() { return pickerResult; }
    public int openDocument() {
        if (document == null) return -1;
        try {
            ParcelFileDescriptor fd = getContentResolver().openFileDescriptor(document, "r");
            return fd == null ? -1 : fd.detachFd();
        } catch (IOException | RuntimeException e) { return -1; }
    }

    public byte[] model() { return Build.MODEL.getBytes(StandardCharsets.UTF_8); }
    public byte[] version() { return Build.VERSION.RELEASE.getBytes(StandardCharsets.UTF_8); }
    public boolean simulator() {
        return Build.HARDWARE.equals("ranchu") || Build.HARDWARE.equals("goldfish")
            || Build.PRODUCT.startsWith("sdk_gphone");
    }

    private Intent battery() {
        return registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
    }
    public int batteryLevel() {
        Intent status = battery();
        if (status == null) return -1;
        int level = status.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
        int scale = status.getIntExtra(BatteryManager.EXTRA_SCALE, -1);
        return level >= 0 && scale > 0 ? Math.round(level * 10000f / scale) : -1;
    }
    public int batteryState() {
        Intent status = battery();
        if (status == null) return 0;
        switch (status.getIntExtra(BatteryManager.EXTRA_STATUS, -1)) {
        case BatteryManager.BATTERY_STATUS_DISCHARGING: return 1;
        case BatteryManager.BATTERY_STATUS_CHARGING: return 2;
        case BatteryManager.BATTERY_STATUS_FULL: return 3;
        default: return 0;
        }
    }
    public boolean powerSaving() { return getSystemService(PowerManager.class).isPowerSaveMode(); }

    // Window-local settings never change the user's system preferences.
    private void updateDisplaySettings() {
        Window window = getWindow();
        WindowManager.LayoutParams params = window.getAttributes();
        params.screenBrightness = resumed ? brightnessOverride : -1;
        if (resumed && keepAwake) params.flags |= WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON;
        else params.flags &= ~WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON;
        window.setAttributes(params);
    }
    public int brightness() {
        if (brightnessOverride >= 0) return Math.round(brightnessOverride * 10000);
        int value = android.provider.Settings.System.getInt(getContentResolver(),
            android.provider.Settings.System.SCREEN_BRIGHTNESS, -1);
        return value < 0 ? -1 : Math.round(Math.min(value, 255) * 10000f / 255);
    }
    public boolean setBrightness(float value) {
        if (!resumed) return false;
        brightnessOverride = value;
        updateDisplaySettings();
        return true;
    }
    public boolean keepScreenAwake(boolean value) {
        if (!resumed) return false;
        keepAwake = value;
        updateDisplaySettings();
        return true;
    }
    public int interfaceOrientation() {
        int turn = getWindowManager().getDefaultDisplay().getRotation();
        int orientation = getResources().getConfiguration().orientation;
        if (orientation == Configuration.ORIENTATION_PORTRAIT) return turn >= 2 ? 2 : 1;
        if (orientation == Configuration.ORIENTATION_LANDSCAPE) return turn >= 2 ? 4 : 3;
        return 0;
    }
    public int orientation() {
        if (motionTime(0) == 0) return 0;
        float[] p = samples[0];
        if (Math.abs(p[2]) > 8) return p[2] > 0 ? 5 : 6;
        if (Math.abs(p[1]) > Math.abs(p[0])) return p[1] > 0 ? 1 : 2;
        return p[0] > 0 ? 3 : 4;
    }

    public boolean hapticsSupported() {
        Vibrator v = getSystemService(Vibrator.class);
        return v != null && v.hasVibrator();
    }
    // HapticFeedbackConstants respect the user's touch feedback settings.
    public boolean feedback(int kind, float strength) {
        int effect;
        switch (kind) {
        case 0: effect = HapticFeedbackConstants.CLOCK_TICK; break;
        case 1: case 4: effect = HapticFeedbackConstants.KEYBOARD_TAP; break;
        case 2: case 5: effect = HapticFeedbackConstants.VIRTUAL_KEY; break;
        case 3: effect = HapticFeedbackConstants.LONG_PRESS; break;
        case 6: effect = strength < 0.35f ? HapticFeedbackConstants.KEYBOARD_TAP :
                         strength < 0.7f ? HapticFeedbackConstants.VIRTUAL_KEY : HapticFeedbackConstants.LONG_PRESS;
                         break;
        case 7: effect = Build.VERSION.SDK_INT >= 30 ? HapticFeedbackConstants.CONFIRM : HapticFeedbackConstants.VIRTUAL_KEY; break;
        case 8: case 9: effect = Build.VERSION.SDK_INT >= 30 ? HapticFeedbackConstants.REJECT : HapticFeedbackConstants.LONG_PRESS; break;
        default: return false;
        }
        return editor.performHapticFeedback(effect);
    }

    public boolean haptic() {
        return editor.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
    }
    public boolean vibrate(int ms) {
        Vibrator v = getSystemService(Vibrator.class);
        if (ms <= 0 || !v.hasVibrator() || checkSelfPermission("android.permission.VIBRATE") != 0) return false;
        v.vibrate(VibrationEffect.createOneShot(ms, VibrationEffect.DEFAULT_AMPLITUDE));
        return true;
    }

    public boolean audioStart(int rate) {
        if (rate < 8000 || rate > 192000 || audio != null) return false;
        int channels = AudioFormat.CHANNEL_OUT_STEREO;
        int format = AudioFormat.ENCODING_PCM_16BIT;
        int size = AudioTrack.getMinBufferSize(rate, channels, format);
        if (size <= 0) return false;
        try {
            audio = new AudioTrack(AudioManager.STREAM_MUSIC, rate, channels, format, size * 2, AudioTrack.MODE_STREAM);
            audio.play();
            return true;
        } catch (RuntimeException e) {
            audioStop();
            return false;
        }
    }

    public int audioWrite(short[] pcm) {
        if (audio == null) return -1;
        return audio.write(pcm, 0, pcm.length, AudioTrack.WRITE_NON_BLOCKING);
    }
    public void audioStop() {
        if (audio != null) audio.release();
        audio = null;
    }

    private static int sensorType(int index) {
        return index == 0 ? Sensor.TYPE_ACCELEROMETER : Sensor.TYPE_GYROSCOPE;
    }
    public boolean hasSensor(int index) {
        return sensors.getDefaultSensor(sensorType(index)) != null;
    }
    // Status queries never subscribe. A first read starts the sensor.
    public long motionTime(int index) {
        if (!resumed || (!requested[index] && !sensor(index, true)) || samples[index] == null) return 0;
        return sampleTimes[index];
    }
    public boolean sensor(int index, boolean enable) {
        Sensor s = sensors.getDefaultSensor(sensorType(index));
        if (s == null) return false;
        samples[index] = null;
        sensors.unregisterListener(this, s);
        requested[index] = enable && (!resumed || sensors.registerListener(this, s, SensorManager.SENSOR_DELAY_GAME));
        return requested[index] == enable;
    }
    public float[] sample(int index) { return samples[index]; }
    @Override public void onSensorChanged(SensorEvent event) {
        int index = event.sensor.getType() == Sensor.TYPE_ACCELEROMETER ? 0 : 1;
        if (requested[index] && resumed) {
            if (samples[index] == null) samples[index] = new float[3];
            System.arraycopy(event.values, 0, samples[index], 0, 3);
            sampleTimes[index] = event.timestamp / 1000;
        }
    }
    @Override public void onAccuracyChanged(Sensor s, int accuracy) {}

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        multiWindow(isInMultiWindowMode());
        if (saved != null) {
            state = saved.getByteArray(STATE);
            lightText = saved.getBoolean("gyr.light", true);
            editorMode = saved.getInt("gyr.editorMode");
            restoreKeyboard = saved.getBoolean("gyr.keyboard");
            handleBack(saved.getBoolean("gyr.back"));
            boolean[] enabled = saved.getBooleanArray("gyr.sensors");
            if (enabled != null && enabled.length == requested.length)
                System.arraycopy(enabled, 0, requested, 0, enabled.length);
            permissionResult = saved.getInt("gyr.permission");
            pickerResult = saved.getInt("gyr.picker");
            String uri = saved.getString("gyr.document");
            if (uri != null) document = Uri.parse(uri);
        }
        sensors = getSystemService(SensorManager.class);
        editor = new Editor();
        addContentView(editor, new ViewGroup.LayoutParams(1, 1));
        Window window = getWindow();
        if (Build.VERSION.SDK_INT >= 30) window.setDecorFitsSystemWindows(false);
        // A Vulkan swapchain can keep reporting the old buffer size after
        // a rotation or a split-screen resize. Use the actual window layout.
        window.getDecorView().addOnLayoutChangeListener(new View.OnLayoutChangeListener() {
            @Override public void onLayoutChange(View view, int l, int t, int r, int b,
                    int oldL, int oldT, int oldR, int oldB) {
                if (r > l && b > t) bounds(r - l, b - t);
            }
        });
        window.setStatusBarColor(Color.TRANSPARENT);
        window.setNavigationBarColor(Color.TRANSPARENT);
        statusBar(lightText);
        editor.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override public WindowInsets onApplyWindowInsets(View view, WindowInsets value) {
                if (Build.VERSION.SDK_INT >= 30) {
                    android.graphics.Insets edges = value.getInsets(WindowInsets.Type.systemBars()
                        | WindowInsets.Type.displayCutout() | WindowInsets.Type.ime());
                    insets(edges.left, edges.top, edges.right, edges.bottom);
                } else {
                    insets(value.getSystemWindowInsetLeft(), value.getSystemWindowInsetTop(),
                           value.getSystemWindowInsetRight(), value.getSystemWindowInsetBottom());
                }
                return value;
            }
        });
        editor.requestApplyInsets();
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (focused && restoreKeyboard) {
            restoreKeyboard = false;
            keyboard(true);
        }
    }

    @Override public void onMultiWindowModeChanged(boolean enabled, android.content.res.Configuration config) {
        super.onMultiWindowModeChanged(enabled, config);
        multiWindow(enabled);
    }

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        if (brightnessOverride >= 0 || keepAwake) updateDisplaySettings();
        if (audio != null) audio.play();
        for (int i = 0; i < requested.length; i++) if (requested[i]) sensor(i, true);
    }
    @Override protected void onPause() {
        resumed = false;
        if (brightnessOverride >= 0 || keepAwake) updateDisplaySettings();
        samples[0] = samples[1] = null;
        sensors.unregisterListener(this);
        if (audio != null) audio.pause();
        super.onPause();
    }
    @Override protected void onDestroy() {
        handleBack(false);
        audioStop();
        super.onDestroy();
    }
}
