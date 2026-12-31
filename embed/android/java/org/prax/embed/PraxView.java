package org.prax.embed;

import android.annotation.SuppressLint;
import android.content.Context;
import android.view.Choreographer;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import java.util.function.IntConsumer;

/**
 * A view of Android's that Prax draws. It gives the native view its surface, its touches and the display's frames, all on
 * the main thread, where the native view draws.
 */
@SuppressLint("ViewConstructor")
final class PraxView extends SurfaceView implements SurfaceHolder.Callback, Choreographer.FrameCallback {
    static {
        System.loadLibrary("embed_android");
    }

    private final IntConsumer counted;
    private long view;
    private int count = -1;
    private boolean requested;

    /** Hears the count from `counted` after each frame that changes it. */
    PraxView(Context context, IntConsumer counted) {
        super(context);
        this.counted = counted;
        view = create(context.getApplicationContext());
        getHolder().addCallback(this);
    }

    void setCount(int value) {
        setCount(view, value);
        requestFrame();
    }

    /** Frees the native view. The view draws nothing again. */
    void close() {
        Choreographer.getInstance().removeFrameCallback(this);
        destroy(view);
        view = 0;
    }

    /** The native view needs a frame. It calls this from any thread. */
    void wake() {
        post(this::requestFrame);
    }

    private void requestFrame() {
        if (requested || view == 0) {
            return;
        }
        requested = true;
        Choreographer.getInstance().postFrameCallback(this);
    }

    @Override
    public void doFrame(long time) {
        requested = false;
        if (frame(view, getResources().getDisplayMetrics().density)) {
            requestFrame();
        }
        int drawn = count(view);
        if (drawn != count) {
            count = drawn;
            counted.accept(drawn);
        }
    }

    @Override
    public void surfaceCreated(SurfaceHolder holder) {
        // surfaceChanged follows with the size.
    }

    @Override
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        surface(view, holder.getSurface(), width, height);
        requestFrame();
    }

    @Override
    public void surfaceDestroyed(SurfaceHolder holder) {
        // Returns once nothing presents to the surface, which Android then frees.
        if (view != 0) {
            surface(view, null, 0, 0);
        }
    }

    @Override
    @SuppressLint("ClickableViewAccessibility")
    public boolean onTouchEvent(MotionEvent event) {
        float density = getResources().getDisplayMetrics().density;
        int action = event.getActionMasked();
        // A press or a release is of one finger, and a move or a cancellation of every one.
        boolean one = action != MotionEvent.ACTION_MOVE && action != MotionEvent.ACTION_CANCEL;
        int first = one ? event.getActionIndex() : 0;
        int end = one ? first + 1 : event.getPointerCount();
        for (int i = first; i < end; ++i) {
            touch(view, action, event.getPointerId(i), event.getX(i) / density, event.getY(i) / density);
        }
        requestFrame();
        return true;
    }

    private native long create(Context application);
    private static native void destroy(long view);
    private static native void surface(long view, Surface surface, int width, int height);
    private static native boolean frame(long view, float density);
    private static native void touch(long view, int action, int id, float x, float y);
    private static native int count(long view);
    private static native void setCount(long view, int count);
}
