package com.rottr.recomp;

import android.app.Activity;
import android.graphics.Color;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.SurfaceView;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** Full-screen Vulkan surface with a text report of what the boot process has really done. */
public final class BootScreen extends FrameLayout implements SurfaceHolder.Callback {
    private final TextView report;
    private final SurfaceView surfaceView;
    private ScrollView reportScroll;
    private final StringBuilder lines = new StringBuilder();
    private String vulkanLine = "Vulkan presentation test starting (not game rendering)";
    private TextView performance;
    private final Runnable performancePoll = new Runnable() {
        @Override public void run() {
            performance.setText("Guest IPS: " + NativeBridge.guestIps());
            if (NativeBridge.guestSwapchainActive()) reportScroll.setVisibility(View.GONE);
            postDelayed(this, 1000);
        }
    };

    public BootScreen(Activity activity, Runnable onBack) {
        super(activity);
        setBackgroundColor(Color.BLACK);
        setFocusableInTouchMode(true);
        requestFocus();

        surfaceView = new SurfaceView(activity);
        surfaceView.getHolder().addCallback(this);
        surfaceView.getHolder().setFixedSize(1280, 720);
        surfaceView.setOnTouchListener((view, event) -> {
            int action = event.getActionMasked();
            int index = event.getActionIndex();
            float scaleX = 1280.0f / Math.max(1, view.getWidth());
            float scaleY = 720.0f / Math.max(1, view.getHeight());
            if (action == android.view.MotionEvent.ACTION_DOWN
                    || action == android.view.MotionEvent.ACTION_POINTER_DOWN) {
                NativeBridge.touchDown(event.getPointerId(index),
                        (int) (event.getX(index) * scaleX), (int) (event.getY(index) * scaleY));
            } else if (action == android.view.MotionEvent.ACTION_MOVE) {
                for (int i = 0; i < event.getPointerCount(); ++i) {
                    NativeBridge.touchMove(event.getPointerId(i),
                            (int) (event.getX(i) * scaleX), (int) (event.getY(i) * scaleY));
                }
            } else if (action == android.view.MotionEvent.ACTION_UP
                    || action == android.view.MotionEvent.ACTION_POINTER_UP) {
                NativeBridge.touchUp(event.getPointerId(index),
                        (int) event.getX(index), (int) event.getY(index));
            } else if (action == android.view.MotionEvent.ACTION_CANCEL) {
                for (int i = 0; i < event.getPointerCount(); ++i) {
                    NativeBridge.touchUp(event.getPointerId(i),
                            (int) event.getX(i), (int) event.getY(i));
                }
            }
            return true;
        });
        addView(surfaceView, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));

        float density = getResources().getDisplayMetrics().density;
        report = new TextView(activity);
        report.setTextColor(Color.rgb(226, 232, 238));
        report.setTextSize(13);
        report.setShadowLayer(4, 0, 1, Color.BLACK);
        reportScroll = new ScrollView(activity);
        reportScroll.addView(report);
        LayoutParams textLp = new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT);
        textLp.setMargins((int) (40 * density), (int) (20 * density),
                (int) (140 * density), (int) (80 * density));
        addView(reportScroll, textLp);

        performance = new TextView(activity);
        performance.setTextColor(Color.rgb(110, 220, 255));
        performance.setTextSize(14);
        performance.setShadowLayer(4, 0, 1, Color.BLACK);
        performance.setBackgroundColor(Color.argb(150, 0, 0, 0));
        performance.setPadding(12, 6, 12, 6);
        LayoutParams performanceLp = new LayoutParams(LayoutParams.WRAP_CONTENT,
                LayoutParams.WRAP_CONTENT, Gravity.TOP | Gravity.END);
        performanceLp.setMargins(0, (int) (76 * density), (int) (24 * density), 0);
        addView(performance, performanceLp);

        Button back = new Button(activity);
        back.setText("Back");
        back.setOnClickListener(v -> onBack.run());
        LayoutParams backLp = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT,
                Gravity.TOP | Gravity.END);
        backLp.setMargins(0, (int) (16 * density), (int) (24 * density), 0);
        addView(back, backLp);

        Button stop = new Button(activity);
        stop.setText("Stop");
        stop.setOnClickListener(v -> {
            stop.setEnabled(false);
            stop.setText("Stopping...");
            new Thread(() -> {
                NativeBridge.stopGameExecution();
                post(() -> addLine("Guest execution stopped."));
            }, "ROTTR-stop-guest").start();
        });
        LayoutParams stopLp = new LayoutParams(LayoutParams.WRAP_CONTENT,
                LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.END);
        stopLp.setMargins(0, 0, (int) (24 * density), (int) (16 * density));
        addView(stop, stopLp);
        refresh();
    }

    public void addLine(String line) {
        lines.append(line).append('\n');
        LogUtils.i("ROTTR-Boot", line);
        refresh();
    }

    @Override public boolean dispatchKeyEvent(KeyEvent event) {
        int source = event.getSource();
        boolean controller = (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (source & InputDevice.SOURCE_DPAD) == InputDevice.SOURCE_DPAD;
        int button = xinputButtonForKey(event.getKeyCode());
        if (!controller && button == 0
                && event.getKeyCode() != KeyEvent.KEYCODE_BUTTON_L2
                && event.getKeyCode() != KeyEvent.KEYCODE_BUTTON_R2)
            return super.dispatchKeyEvent(event);
        if (event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_L2
                || event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_R2) {
            if (event.getAction() == KeyEvent.ACTION_DOWN) {
                NativeBridge.gamepadTrigger(
                        event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_L2, true);
                return true;
            }
            if (event.getAction() == KeyEvent.ACTION_UP) {
                NativeBridge.gamepadTrigger(
                        event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_L2, false);
                return true;
            }
        }
        if (button == 0) return super.dispatchKeyEvent(event);
        if (event.getAction() == KeyEvent.ACTION_DOWN) {
            NativeBridge.gamepadButton(button, true);
            return true;
        }
        if (event.getAction() == KeyEvent.ACTION_UP) {
            NativeBridge.gamepadButton(button, false);
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent event) {
        int source = event.getSource();
        boolean controller = (source & InputDevice.SOURCE_JOYSTICK)
                == InputDevice.SOURCE_JOYSTICK
                || (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD;
        InputDevice device = event.getDevice();
        if (!controller || device == null
                || (event.getAction() != MotionEvent.ACTION_MOVE
                    && event.getAction() != MotionEvent.ACTION_HOVER_MOVE)) {
            return super.dispatchGenericMotionEvent(event);
        }
        NativeBridge.setPhysicalControllerConnected(true);
        int leftX = normalizeStick(event, device, source, MotionEvent.AXIS_X, MotionEvent.AXIS_X);
        int leftY = -normalizeStick(event, device, source, MotionEvent.AXIS_Y, MotionEvent.AXIS_Y);
        int rightX = normalizeStick(event, device, source, MotionEvent.AXIS_RX, MotionEvent.AXIS_Z);
        int rightY = -normalizeStick(event, device, source, MotionEvent.AXIS_RY, MotionEvent.AXIS_RZ);
        int leftTrigger = normalizeTrigger(event, device, source,
                MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE);
        int rightTrigger = normalizeTrigger(event, device, source,
                MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS);
        NativeBridge.gamepadAxes(leftTrigger, rightTrigger, leftX, leftY, rightX, rightY);
        return true;
    }

    private static int xinputButtonForKey(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_DPAD_UP: return 0x0001;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 0x0002;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 0x0004;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x0008;
            case KeyEvent.KEYCODE_BUTTON_START: return 0x0010;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return 0x0020;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return 0x0040;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return 0x0080;
            case KeyEvent.KEYCODE_BUTTON_L1: return 0x0100;
            case KeyEvent.KEYCODE_BUTTON_R1: return 0x0200;
            case KeyEvent.KEYCODE_BUTTON_A: return 0x1000;
            case KeyEvent.KEYCODE_BUTTON_B: return 0x2000;
            case KeyEvent.KEYCODE_BUTTON_X: return 0x4000;
            case KeyEvent.KEYCODE_BUTTON_Y: return 0x8000;
            case KeyEvent.KEYCODE_W: return 0x0001;
            case KeyEvent.KEYCODE_S: return 0x0002;
            case KeyEvent.KEYCODE_A: return 0x0004;
            case KeyEvent.KEYCODE_D: return 0x0008;
            case KeyEvent.KEYCODE_ENTER: return 0x0010;
            case KeyEvent.KEYCODE_BACKSPACE: return 0x0020;
            case KeyEvent.KEYCODE_SPACE: return 0x1000;
            case KeyEvent.KEYCODE_LEFT_SHIFT: return 0x0100;
            case KeyEvent.KEYCODE_LEFT_CTRL: return 0x0200;
            default: return 0;
        }
    }

    private static int normalizeStick(MotionEvent event, InputDevice device, int source,
                                      int primaryAxis, int fallbackAxis) {
        int axis = device.getMotionRange(primaryAxis, source) != null
                ? primaryAxis : fallbackAxis;
        float value = event.getAxisValue(axis);
        InputDevice.MotionRange range = device.getMotionRange(axis, source);
        float min = range == null ? -1.0f : range.getMin();
        float max = range == null ? 1.0f : range.getMax();
        float center = (min + max) * 0.5f;
        float halfRange = value >= center ? max - center : center - min;
        float normalized = halfRange > 0 ? (value - center) / halfRange : 0;
        if (range != null && range.getFlat() > 0 && halfRange > 0
                && Math.abs(value - center) <= range.getFlat()) normalized = 0;
        normalized = Math.max(-1.0f, Math.min(1.0f, normalized));
        return Math.round(normalized * 32767.0f);
    }

    private static int normalizeTrigger(MotionEvent event, InputDevice device, int source,
                                        int primaryAxis, int fallbackAxis) {
        int axis = device.getMotionRange(primaryAxis, source) != null
                ? primaryAxis : fallbackAxis;
        float value = event.getAxisValue(axis);
        InputDevice.MotionRange range = device.getMotionRange(axis, source);
        float min = range == null ? 0.0f : range.getMin();
        float max = range == null ? 1.0f : range.getMax();
        float normalized = max > min ? (value - min) / (max - min) : 0;
        normalized = Math.max(0.0f, Math.min(1.0f, normalized));
        return Math.round(normalized * 255.0f);
    }

    private void refresh() {
        report.setText(vulkanLine + "\n\n" + lines);
    }

    @Override protected void onSizeChanged(int width, int height, int oldWidth, int oldHeight) {
        super.onSizeChanged(width, height, oldWidth, oldHeight);
        if (width <= 0 || height <= 0) return;
        int viewWidth;
        int viewHeight;
        if ((long) width * 9 > (long) height * 16) {
            viewHeight = height;
            viewWidth = height * 16 / 9;
        } else {
            viewWidth = width;
            viewHeight = width * 9 / 16;
        }
        FrameLayout.LayoutParams params =
                (FrameLayout.LayoutParams) surfaceView.getLayoutParams();
        if (params.width != viewWidth || params.height != viewHeight) {
            params.width = viewWidth;
            params.height = viewHeight;
            params.gravity = Gravity.CENTER;
            surfaceView.setLayoutParams(params);
        }
    }

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        post(performancePoll);
    }

    @Override protected void onDetachedFromWindow() {
        removeCallbacks(performancePoll);
        super.onDetachedFromWindow();
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {}

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        LogUtils.i("ROTTR-Boot", "Surface " + width + "x" + height);
        NativeBridge.initTouchControls(width, height);
        boolean running = NativeBridge.setSurface(holder.getSurface());
        vulkanLine = running ? "Vulkan presentation test running (ROTTR not rendering)"
                : "Vulkan: failed to start (see the log in ROTTR-logs)";
        LogUtils.i("ROTTR-Boot", vulkanLine);
        refresh();
    }

    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        NativeBridge.releaseSurface();
    }
}
