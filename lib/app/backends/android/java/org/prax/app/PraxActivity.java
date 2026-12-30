package org.prax.app;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Insets;
import android.graphics.PixelFormat;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.Display;
import android.view.InputDevice;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceControl;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;
import android.window.SystemOnBackInvokedCallbacks;

import java.io.File;
import java.util.TimeZone;
import java.util.function.Consumer;

/**
 * The activity of a Prax application: it loads the program's library, which its manifest names as org.prax.library, and
 * hands the system's callbacks to the application backend (app_android.cpp), which runs the program's main() on a
 * thread of its own. The program's window is the activity's content, a surface that fills it.
 *
 * <p>The methods that the backend calls run on any thread, and post to the main thread what must run there.
 */
public final class PraxActivity extends Activity implements SurfaceHolder.Callback2 {
    // The commands, as AndroidCommand has them (android_lifecycle.h).
    private static final int COMMAND_START = 0;
    private static final int COMMAND_RESUME = 1;
    private static final int COMMAND_PAUSE = 2;
    private static final int COMMAND_STOP = 3;
    private static final int COMMAND_DESTROY = 4;
    private static final int COMMAND_GAINED_FOCUS = 7;
    private static final int COMMAND_LOST_FOCUS = 8;

    // The extras of the intent that starts a debuggable application (tools/build/android.py): the program's arguments,
    // its environment, each NAME=value, and the port of this device that its output goes to.
    private static final String EXTRA_ARGUMENTS = "org.prax.arguments";
    private static final String EXTRA_ENVIRONMENT = "org.prax.environment";
    private static final String EXTRA_OUTPUT = "org.prax.output";

    // The highest ratio of HDR to SDR white to ask for where the system does not say the display's, before API 36. The
    // display gives no more than it has.
    private static final float HIGHEST_RATIO = 16;

    // A process runs its program once: main() has returned or is about to once the first activity is destroyed.
    private static boolean started;

    private ContentView content;

    // Whether the program goes back, and what the system calls as the user does, from API 33. An earlier one sends a key.
    private boolean goesBack;
    private BackCallback backCallback;

    private HeadroomListener headroomListener;

    // The layer that the program draws to, from API 34, and its surface. The program's thread uses the layer too.
    private final InputManager.InputDeviceListener devices = new InputManager.InputDeviceListener() {
        @Override
        public void onInputDeviceAdded(int device) {
            reportConfiguration(getResources().getConfiguration());
        }

        @Override
        public void onInputDeviceRemoved(int device) {
            reportConfiguration(getResources().getConfiguration());
        }

        @Override
        public void onInputDeviceChanged(int device) {
            reportConfiguration(getResources().getConfiguration());
        }
    };
    private SurfaceControl layer;
    private Surface layerSurface;

    static native void nativeStart(PraxActivity activity, Context application, String[] arguments,
            String[] environment, int outputPort);
    static native void nativeCommand(int command);
    static native void nativeSurface(Surface surface, int width, int height);
    static native void nativeRedraw();
    static native void nativeConfiguration(float density, float fontScale, int widthDp, int heightDp, boolean night,
            int rotation, float refreshRate, float headroom, float potentialHeadroom, boolean wideGamut,
            boolean extendedRange, int touchPoints, boolean mouse, String languages, String timeZone);
    static native void nativeInsets(int left, int top, int right, int bottom, int ime);
    static native void nativeLowMemory();
    static native void nativeMotion(int action, int actionButton, int buttons, int meta, float horizontal,
            float vertical, int count, int[] ids, int[] tools, float[] values, long time);
    static native void nativeKey(int action, int keyCode, int meta, int repeat, int character, String text,
            boolean types, long time);
    static native void nativeText(int kind, String text, int selectionStart, int selectionEnd);

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (started) {
            // The process outlived the program's activity, and the program's state with it. The system starts the
            // application again in a process of its own.
            startActivity(Intent.makeRestartActivityTask(getComponentName()));
            Runtime.getRuntime().exit(0);
        }
        started = true;
        String library = libraryName();
        System.loadLibrary(library);

        requestWindowFeature(Window.FEATURE_NO_TITLE);
        content = new ContentView(this);
        content.getHolder().addCallback(this);
        fillScreen();
        setContentView(content);
        takeBack(false);
        if (Build.VERSION.SDK_INT >= 34) {
            headroomListener = new HeadroomListener(this);
        }
        getSystemService(InputManager.class).registerInputDeviceListener(devices, null);
        content.setOnApplyWindowInsetsListener((view, insets) -> {
            reportInsets(insets);
            return insets;
        });
        content.requestFocus();

        String[] arguments = {};
        String[] environment = {};
        int outputPort = 0;
        // Any application may start this one with extras of its own, which only a debuggable application heeds.
        Intent intent = getIntent();
        if ((getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0 && intent != null) {
            arguments = orEmpty(intent.getStringArrayExtra(EXTRA_ARGUMENTS));
            environment = orEmpty(intent.getStringArrayExtra(EXTRA_ENVIRONMENT));
            outputPort = intent.getIntExtra(EXTRA_OUTPUT, 0);
        }
        String[] all = new String[arguments.length + 1];
        all[0] = library;
        System.arraycopy(arguments, 0, all, 1, arguments.length);
        // The directories that the libraries find by the environment, as on any Unix-like system.
        String[] variables = new String[environment.length + 3];
        variables[0] = "HOME=" + directory(getFilesDir());
        variables[1] = "XDG_CACHE_HOME=" + directory(getCacheDir());
        variables[2] = "TMPDIR=" + directory(new File(getCacheDir(), "tmp"));
        System.arraycopy(environment, 0, variables, 3, environment.length);
        reportConfiguration(getResources().getConfiguration());
        nativeStart(this, getApplicationContext(), all, variables, outputPort);
    }

    @Override
    protected void onStart() {
        super.onStart();
        nativeCommand(COMMAND_START);
    }

    @Override
    protected void onResume() {
        super.onResume();
        nativeCommand(COMMAND_RESUME);
    }

    @Override
    protected void onPause() {
        nativeCommand(COMMAND_PAUSE);
        super.onPause();
    }

    @Override
    protected void onStop() {
        nativeCommand(COMMAND_STOP);
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        if (headroomListener != null) {
            headroomListener.unregister();
        }
        getSystemService(InputManager.class).unregisterInputDeviceListener(devices);
        nativeCommand(COMMAND_DESTROY);
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        nativeCommand(focused ? COMMAND_GAINED_FOCUS : COMMAND_LOST_FOCUS);
    }

    @Override
    public void onConfigurationChanged(Configuration configuration) {
        super.onConfigurationChanged(configuration);
        reportConfiguration(configuration);
    }

    @Override
    public void onLowMemory() {
        super.onLowMemory();
        nativeLowMemory();
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        // surfaceChanged follows with the size.
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        if (Build.VERSION.SDK_INT < 34) {
            nativeSurface(holder.getSurface(), width, height);
            return;
        }
        // The view's surface is a layer that the view keeps to itself, so the program draws to a layer of its own in
        // the view, whose brightness it can say (setHeadroom).
        closeLayer();
        SurfaceControl opened = new SurfaceControl.Builder()
                .setName("prax")
                .setParent(content.getSurfaceControl())
                .setFormat(PixelFormat.RGBA_8888)
                .setBufferSize(width, height)
                .setOpaque(true)
                .build();
        try (SurfaceControl.Transaction transaction = new SurfaceControl.Transaction()) {
            transaction.setLayer(opened, 1).setVisibility(opened, true).apply();
        }
        synchronized (this) {
            layer = opened;
        }
        layerSurface = new Surface(opened);
        nativeSurface(layerSurface, width, height);
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        // Returns once the program is through with the surface.
        nativeSurface(null, 0, 0);
        closeLayer();
    }

    // The program is through with the layer's surface.
    private void closeLayer() {
        if (layer == null) {
            return;
        }
        layerSurface.release();
        try (SurfaceControl.Transaction transaction = new SurfaceControl.Transaction()) {
            transaction.reparent(layer, null).apply();
        }
        synchronized (this) {
            layer.release();
            layer = null;
        }
    }

    @Override
    public void surfaceRedrawNeeded(SurfaceHolder holder) {
        nativeRedraw();
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        return key(event) || super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent event) {
        motion(event);
        return true;
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if (!event.isFromSource(InputDevice.SOURCE_CLASS_POINTER)) {
            return super.dispatchGenericMotionEvent(event);
        }
        motion(event);
        return true;
    }

    /** Lays the window out under the system's bars and the display's cutout. */
    @SuppressWarnings("deprecation")
    private void fillScreen() {
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            getWindow().getAttributes().layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
            return;
        }
        content.setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }

    /** Puts the application in the background, on a system before API 33, which has no BackCallback. */
    @Override
    @SuppressWarnings("deprecation")
    public void onBackPressed() {
        moveTaskToBack(true);
    }

    /** Reports each change of how far past SDR white the display shows. Only a system of API 34 or later loads it. */
    private static final class HeadroomListener {
        private final Display display;
        private final Consumer<Display> listener;

        HeadroomListener(PraxActivity activity) {
            display = activity.getDisplay();
            listener = changed -> activity.reportConfiguration(activity.getResources().getConfiguration());
            if (display.isHdrSdrRatioAvailable()) {
                display.registerHdrSdrRatioChangedListener(activity.getMainExecutor(), listener);
            }
        }

        void unregister() {
            display.unregisterHdrSdrRatioChangedListener(listener);
        }
    }

    private void takeBack(boolean goes) {
        goesBack = goes;
        if (Build.VERSION.SDK_INT >= 33) {
            if (backCallback != null) {
                backCallback.unregister();
            }
            backCallback = new BackCallback(this, goes);
        }
    }

    /** Presses and releases a key that no keyboard sent. */
    void press(int code) {
        long now = SystemClock.uptimeMillis();
        key(new KeyEvent(now, now, KeyEvent.ACTION_DOWN, code, 0));
        key(new KeyEvent(now, now, KeyEvent.ACTION_UP, code, 0));
    }

    /**
     * What the system's back gesture does: a key for the program, or the application goes to the background, which the
     * system's own callback animates from API 36. The system would otherwise finish an activity that the launcher did
     * not start. Only a system of API 33 or later loads this class.
     */
    private static final class BackCallback {
        private final PraxActivity activity;
        private final OnBackInvokedCallback callback;

        BackCallback(PraxActivity activity, boolean goesBack) {
            this.activity = activity;
            if (goesBack) {
                callback = () -> activity.press(KeyEvent.KEYCODE_BACK);
            } else if (Build.VERSION.SDK_INT >= 36) {
                callback = SystemOnBackInvokedCallbacks.moveTaskToBackCallback(activity);
            } else {
                callback = () -> activity.moveTaskToBack(true);
            }
            activity.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, callback);
        }

        void unregister() {
            activity.getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(callback);
        }
    }

    /**
     * Hands a key to the program, unless it is one that the system acts on, such as the volume's, or the back key when
     * the program does not go back.
     */
    @SuppressWarnings("deprecation")
    boolean key(KeyEvent event) {
        int code = event.getKeyCode();
        switch (code) {
            case KeyEvent.KEYCODE_BACK:
                if (!goesBack) {
                    return false;
                }
                break;
            case KeyEvent.KEYCODE_VOLUME_UP:
            case KeyEvent.KEYCODE_VOLUME_DOWN:
            case KeyEvent.KEYCODE_VOLUME_MUTE:
            case KeyEvent.KEYCODE_POWER:
            case KeyEvent.KEYCODE_CAMERA:
                return false;
            default:
                break;
        }
        if (event.getAction() == KeyEvent.ACTION_MULTIPLE) {
            String characters = event.getCharacters();
            if (characters != null) {
                nativeText(ContentView.TEXT, characters, 0, 0);
            }
            return true;
        }
        String text = event.getAction() == KeyEvent.ACTION_DOWN ? content.typed(event) : null;
        boolean types = text != null && !event.isCtrlPressed() && !event.isMetaPressed();
        int character = event.getUnicodeChar(0) & ~KeyCharacterMap.COMBINING_ACCENT;
        nativeKey(event.getAction(), code, event.getMetaState(), event.getRepeatCount(), character, text, types,
                event.getEventTime());
        return true;
    }

    private static final int VALUES = 7;

    private static void motion(MotionEvent event) {
        int count = event.getPointerCount();
        int[] ids = new int[count];
        int[] tools = new int[count];
        float[] values = new float[count * VALUES];
        for (int i = 0; i < count; ++i) {
            ids[i] = event.getPointerId(i);
            tools[i] = event.getToolType(i);
            int at = i * VALUES;
            values[at] = event.getX(i);
            values[at + 1] = event.getY(i);
            values[at + 2] = event.getPressure(i);
            values[at + 3] = event.getTouchMajor(i);
            values[at + 4] = event.getTouchMinor(i);
            values[at + 5] = event.getAxisValue(MotionEvent.AXIS_TILT, i);
            values[at + 6] = event.getOrientation(i);
        }
        nativeMotion(event.getAction(), event.getActionButton(), event.getButtonState(), event.getMetaState(),
                event.getAxisValue(MotionEvent.AXIS_HSCROLL), event.getAxisValue(MotionEvent.AXIS_VSCROLL), count, ids,
                tools, values, event.getEventTime());
    }

    @SuppressWarnings("deprecation")
    private void reportInsets(WindowInsets insets) {
        if (Build.VERSION.SDK_INT >= 30) {
            Insets bars = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            nativeInsets(bars.left, bars.top, bars.right, bars.bottom,
                    insets.getInsets(WindowInsets.Type.ime()).bottom);
            return;
        }
        // The system's insets count the keyboard, and the stable ones do not.
        nativeInsets(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                insets.getSystemWindowInsetRight(), insets.getStableInsetBottom(),
                insets.getSystemWindowInsetBottom());
    }

    // The system says how well the touch screen tells fingers apart, by features that promise a number of them at least.
    private int touchPoints() {
        PackageManager packages = getPackageManager();
        if (packages.hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH_JAZZHAND))
            return 5;
        if (packages.hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH))
            return 2;
        return packages.hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN) ? 1 : 0;
    }

    private static boolean hasMouse() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device != null && !device.isVirtual() && device.supportsSource(InputDevice.SOURCE_MOUSE))
                return true;
        }
        return false;
    }

    @SuppressWarnings("deprecation")
    private void reportConfiguration(Configuration configuration) {
        Display display = getWindowManager().getDefaultDisplay();
        boolean night = (configuration.uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
        boolean wide = configuration.isScreenWideColorGamut();
        boolean ratio = Build.VERSION.SDK_INT >= 34 && display.isHdrSdrRatioAvailable();
        float headroom = 1;
        float potential = 1;
        if (ratio) {
            headroom = Math.max(1, display.getHdrSdrRatio());
            potential = Math.max(headroom, Build.VERSION.SDK_INT >= 36 ? display.getHighestHdrSdrRatio() : HIGHEST_RATIO);
        }
        nativeConfiguration(getResources().getDisplayMetrics().density, configuration.fontScale,
                configuration.screenWidthDp, configuration.screenHeightDp, night, display.getRotation(),
                display.getRefreshRate(), headroom, potential, wide, ratio || (wide && Build.VERSION.SDK_INT >= 34),
                touchPoints(), hasMouse(), configuration.getLocales().toLanguageTags(), TimeZone.getDefault().getID());
    }

    private String libraryName() {
        try {
            ActivityInfo info = getPackageManager().getActivityInfo(getComponentName(), PackageManager.GET_META_DATA);
            String name = info.metaData != null ? info.metaData.getString("org.prax.library") : null;
            if (name != null) {
                return name;
            }
        } catch (PackageManager.NameNotFoundException e) {
            throw new IllegalStateException(e);
        }
        throw new IllegalStateException("the manifest's activity has no org.prax.library");
    }

    private static String directory(File file) {
        file.mkdirs();
        return file.getPath();
    }

    private static String[] orEmpty(String[] strings) {
        return strings != null ? strings : new String[0];
    }

    // What the backend calls.

    void textInput(boolean editing, int kind, float left, float top, float right, float bottom) {
        runOnUiThread(() -> content.setTextInput(editing, kind, left, top, right, bottom));
    }

    void end() {
        runOnUiThread(this::finishAndRemoveTask);
    }

    boolean openUrl(String url) {
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
            return true;
        } catch (android.content.ActivityNotFoundException | SecurityException e) {
            return false;
        }
    }

    void setGoesBack(boolean goes) {
        runOnUiThread(() -> takeBack(goes));
    }

    /**
     * Says that the window's colors are drawn for a display that shows `drawn` times SDR white, and asks for one that
     * shows `asked` times it. A surface in extended range whose layer says neither is taken for one in absolute
     * luminance, and its SDR white shows dark.
     */
    synchronized void setHeadroom(float drawn, float asked) {
        if (Build.VERSION.SDK_INT < 34 || layer == null) {
            return;
        }
        try (SurfaceControl.Transaction transaction = new SurfaceControl.Transaction()) {
            transaction.setExtendedRangeBrightness(layer, drawn, asked).apply();
        }
    }

    void setAwake(boolean awake) {
        runOnUiThread(() -> content.setKeepScreenOn(awake));
    }

    void setOrientation(int orientation) {
        runOnUiThread(() -> setRequestedOrientation(orientation));
    }

    void haptic(int constant) {
        runOnUiThread(() -> content.performHapticFeedback(constant));
    }

    @SuppressWarnings("deprecation")
    void setHiddenBars(boolean status, boolean navigation) {
        runOnUiThread(() -> {
            if (Build.VERSION.SDK_INT < 30) {
                int flags = content.getSystemUiVisibility() & ~(View.SYSTEM_UI_FLAG_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
                flags |= status ? View.SYSTEM_UI_FLAG_FULLSCREEN : 0;
                flags |= navigation ? View.SYSTEM_UI_FLAG_HIDE_NAVIGATION : 0;
                flags |= status || navigation ? View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY : 0;
                content.setSystemUiVisibility(flags);
                return;
            }
            WindowInsetsController bars = getWindow().getInsetsController();
            if (bars == null) {
                return;
            }
            bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            int hidden = (status ? WindowInsets.Type.statusBars() : 0)
                    | (navigation ? WindowInsets.Type.navigationBars() : 0);
            bars.show(WindowInsets.Type.systemBars() & ~hidden);
            bars.hide(hidden);
        });
    }

    /** Returns the clipboard's text and its HTML, each null if it has none. */
    String[] clipboard() {
        ClipData data = getSystemService(ClipboardManager.class).getPrimaryClip();
        if (data == null || data.getItemCount() == 0) {
            return new String[2];
        }
        ClipData.Item item = data.getItemAt(0);
        CharSequence text = item.getText();
        if (text == null && item.getUri() != null) {
            text = item.getUri().toString();
        }
        return new String[] {text != null ? text.toString() : null, item.getHtmlText()};
    }

    void setClipboard(String text, String html) {
        ClipData data = html != null ? ClipData.newHtmlText(null, text != null ? text : "", html)
                : ClipData.newPlainText(null, text);
        getSystemService(ClipboardManager.class).setPrimaryClip(data);
    }
}
