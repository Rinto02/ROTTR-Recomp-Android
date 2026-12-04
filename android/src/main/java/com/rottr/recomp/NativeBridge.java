package com.rottr.recomp;

import android.content.ContentResolver;
import android.net.Uri;
import android.util.Log;
import android.view.Surface;
import android.content.Context;
import android.os.Build;
import android.os.VibrationEffect;
import android.os.Vibrator;

/** JNI bridge to the native Vulkan renderer. Call from the UI thread. */
public final class NativeBridge {
    private static final String TAG = "ROTTR-NativeBridge";
    private static final boolean sNativeAvailable;
    private static volatile Vibrator sVibrator;
    private static int sLastVibrationLeft = -1;
    private static int sLastVibrationRight = -1;

    static {
        boolean loaded;
        try {
            System.loadLibrary("rottr_android");
            loaded = true;
        } catch (UnsatisfiedLinkError error) {
            Log.e(TAG, "Failed to load librottr_android.so", error);
            loaded = false;
        }
        sNativeAvailable = loaded;
        Log.i(TAG, "Native library available: " + sNativeAvailable);
    }

    private NativeBridge() {}

    public static boolean isNativeAvailable() { return sNativeAvailable; }

    /** Reports the actual host/guest CPU backend state; does not start a game. */
    public static String x64RuntimeStatus() {
        return sNativeAvailable ? nativeX64RuntimeStatus() : "Native library unavailable\\n";
    }

    /** Starts Vulkan rendering on the surface. Returns false if Vulkan could not start. */
    public static boolean setSurface(Surface surface) {
        return sNativeAvailable && nativeSetSurface(surface);
    }

    public static void initTouchControls(int width, int height) {
        if (sNativeAvailable) nativeInitTouchControls(width, height);
    }

    public static void touchDown(int pointerId, int x, int y) {
        if (sNativeAvailable) nativeTouchDown(pointerId, x, y);
    }

    public static void touchMove(int pointerId, int x, int y) {
        if (sNativeAvailable) nativeTouchMove(pointerId, x, y);
    }

    public static void touchUp(int pointerId, int x, int y) {
        if (sNativeAvailable) nativeTouchUp(pointerId, x, y);
    }

    public static void gamepadButton(int button, boolean pressed) {
        if (sNativeAvailable) nativeGamepadButton(button, pressed);
    }

    public static void gamepadTrigger(boolean left, boolean pressed) {
        if (sNativeAvailable) nativeGamepadTrigger(left, pressed);
    }

    public static void gamepadAxes(int leftTrigger, int rightTrigger,
                                   int thumbLX, int thumbLY, int thumbRX, int thumbRY) {
        if (sNativeAvailable) nativeGamepadAxes(leftTrigger, rightTrigger,
                thumbLX, thumbLY, thumbRX, thumbRY);
    }

    public static void setPhysicalControllerConnected(boolean connected) {
        if (sNativeAvailable) nativeSetPhysicalControllerConnected(connected);
    }

    public static void setVibrationContext(Context context) {
        sVibrator = (Vibrator) context.getApplicationContext()
                .getSystemService(Context.VIBRATOR_SERVICE);
    }

    public static synchronized void vibrateFromGuest(int left, int right) {
        Vibrator vibrator = sVibrator;
        if (vibrator == null || !vibrator.hasVibrator()) return;
        left = Math.max(0, Math.min(65535, left));
        right = Math.max(0, Math.min(65535, right));
        if (left == sLastVibrationLeft && right == sLastVibrationRight) return;
        sLastVibrationLeft = left;
        sLastVibrationRight = right;
        int amplitude = (int) Math.round(Math.max(left, right) * 255.0 / 65535.0);
        if (amplitude == 0) {
            vibrator.cancel();
        } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            vibrator.vibrate(VibrationEffect.createWaveform(
                    new long[] {0, 1000}, new int[] {amplitude, amplitude}, 0));
        } else {
            vibrator.vibrate(new long[] {0, 1000}, 0);
        }
    }

    /** Current guest instruction rate, sampled by the boot-screen overlay. */
    public static long guestIps() {
        return sNativeAvailable ? nativeGuestIps() : 0;
    }

    public static boolean guestSwapchainActive() {
        return sNativeAvailable && nativeGuestSwapchainActive();
    }

    /** Stores DXVK's persistent shader cache in this app-private directory. */
    public static void setDxvkShaderCachePath(String path) {
        if (sNativeAvailable && path != null && !path.isEmpty())
            nativeSetDxvkShaderCachePath(path);
    }

    /** Render scale percentage (25-100); the host sizes its buffer from it. */
    public static void setRenderScale(int percent) {
        if (sNativeAvailable) nativeSetRenderScale(percent);
    }

    /** Stores saves and registry data in this app-private directory. */
    public static void setSaveDirectory(String path) {
        if (sNativeAvailable && path != null && !path.isEmpty())
            nativeSetSaveDirectory(path);
    }

    /** Stops rendering. The surface is no longer used once this returns. */
    public static void releaseSurface() {
        if (sNativeAvailable) nativeReleaseSurface();
    }

    /** Lights one block on the boot screen for each stage that really completed. */
    public static void setStagesDone(int count) {
        if (sNativeAvailable) nativeSetStagesDone(count);
    }

    /** Loads the selected executable/dependencies and starts the guest execution thread. */
    public static String loadGameImage(int fd, ContentResolver resolver, Uri gameFolder,
                                       String reportDirectory, String commandLineArguments) {
        return sNativeAvailable
                ? nativeLoadGameImage(fd, resolver, gameFolder, reportDirectory,
                        commandLineArguments)
                : "0\nNative library unavailable\n";
    }

    /** Decodes a supplied list of EXE/DLL files and returns a machine-readable census. */
    public static String analyzeGameFiles(ContentResolver resolver, String[] files) {
        if (!sNativeAvailable) throw new IllegalStateException("Native library unavailable");
        return nativeAnalyzeGameFiles(resolver, files);
    }

    public static void releaseGameImage() {
        if (sNativeAvailable) nativeReleaseGameImage();
    }

    /** Requests guest execution to stop and waits until its native thread has exited. */
    public static void stopGameExecution() {
        if (sNativeAvailable) nativeStopGameExecution();
    }

    public static boolean pauseGameExecution() {
        return !sNativeAvailable || nativePauseGameExecution();
    }

    public static void resumeGameExecution() {
        if (sNativeAvailable) nativeResumeGameExecution();
    }

    /** Releases caches (not game state) in response to Android onTrimMemory. */
    public static void trimMemory(int level) {
        if (sNativeAvailable) nativeTrimMemory(level);
    }

    private static native String nativeLoadGameImage(
            int fd, ContentResolver resolver, Uri gameFolder, String reportDirectory,
            String commandLineArguments);
    private static native String nativeAnalyzeGameFiles(ContentResolver resolver,
                                                        String[] files);
    private static native void nativeReleaseGameImage();
    private static native void nativeStopGameExecution();
    private static native boolean nativePauseGameExecution();
    private static native void nativeResumeGameExecution();
    private static native String nativeX64RuntimeStatus();
    private static native boolean nativeSetSurface(Surface surface);
    private static native void nativeReleaseSurface();
    private static native long nativeGuestIps();
    private static native boolean nativeGuestSwapchainActive();
    private static native void nativeSetDxvkShaderCachePath(String path);
    private static native void nativeSetRenderScale(int percent);
    private static native void nativeSetSaveDirectory(String path);
    private static native void nativeInitTouchControls(int width, int height);
    private static native void nativeTouchDown(int pointerId, int x, int y);
    private static native void nativeTouchMove(int pointerId, int x, int y);
    private static native void nativeTouchUp(int pointerId, int x, int y);
    private static native void nativeGamepadButton(int button, boolean pressed);
    private static native void nativeGamepadTrigger(boolean left, boolean pressed);
    private static native void nativeGamepadAxes(int leftTrigger, int rightTrigger,
                                                 int thumbLX, int thumbLY,
                                                 int thumbRX, int thumbRY);
    private static native void nativeSetPhysicalControllerConnected(boolean connected);
    private static native void nativeSetStagesDone(int count);
    private static native void nativeTrimMemory(int level);
}
