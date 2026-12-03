package com.rottr.recomp;

import android.content.ContentResolver;
import android.net.Uri;
import android.util.Log;
import android.view.Surface;

/** JNI bridge to the native Vulkan renderer. Call from the UI thread. */
public final class NativeBridge {
    private static final String TAG = "ROTTR-NativeBridge";
    private static final boolean sNativeAvailable;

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
    private static native void nativeSetStagesDone(int count);
    private static native void nativeTrimMemory(int level);
}
