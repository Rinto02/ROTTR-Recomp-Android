package com.rottr.recomp;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.content.Intent;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.PowerManager;
import android.provider.Settings;
import android.util.Log;
import android.view.InputDevice;
import android.view.View;
import android.view.WindowManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.text.InputType;
import android.widget.Toast;

import org.json.JSONObject;

/** Hosts the launcher and the boot screen. */
public class MainActivity extends Activity {
    private static final String TAG = "ROTTR-MainActivity";
    private static final int REQUEST_GAME_FOLDER = 4101;
    private static final String PREFS = "rottr_launcher";
    private Uri gameFolder;
    private LauncherScreen launcher;
    private boolean storagePromptShown;
    private boolean bootScreenVisible;
    private boolean censusRunning;
    private AlertDialog censusDialog;
    private PowerManager.WakeLock wakeLock;
    private InputManager inputManager;
    private final InputManager.InputDeviceListener inputDeviceListener =
            new InputManager.InputDeviceListener() {
                @Override public void onInputDeviceAdded(int deviceId) {
                    refreshPhysicalControllerConnection();
                }
                @Override public void onInputDeviceRemoved(int deviceId) {
                    refreshPhysicalControllerConnection();
                }
                @Override public void onInputDeviceChanged(int deviceId) {
                    refreshPhysicalControllerConnection();
                }
            };

    @Override protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        NativeBridge.setVibrationContext(this);
        LogUtils.init(this);
        LogUtils.i(TAG, "onCreate entered; native library loaded=" + NativeBridge.isNativeAvailable());
        if (NativeBridge.isNativeAvailable()) {
            java.io.File dxvkCache = new java.io.File(getFilesDir(), "dxvk-shader-cache");
            if (dxvkCache.isDirectory() || dxvkCache.mkdirs())
                NativeBridge.setDxvkShaderCachePath(dxvkCache.getAbsolutePath());
            else
                LogUtils.e(TAG, "Could not create DXVK shader cache directory: " + dxvkCache);
            java.io.File saveDirectory = new java.io.File(getFilesDir(), "saves");
            if (saveDirectory.isDirectory() || saveDirectory.mkdirs())
                NativeBridge.setSaveDirectory(saveDirectory.getAbsolutePath());
            else
                LogUtils.e(TAG, "Could not create save directory: " + saveDirectory);
            // S38: the render scale is applied when rendering starts.
            NativeBridge.setRenderScale(getSharedPreferences(PREFS, MODE_PRIVATE)
                    .getInt("render_scale", 100));
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        hideSystemBars();
        String saved = getSharedPreferences(PREFS, MODE_PRIVATE).getString("game_folder", null);
        if (saved != null) gameFolder = Uri.parse(saved);
        // Draw into the camera-cutout area too, so there is no black bar in landscape.
        WindowManager.LayoutParams window = getWindow().getAttributes();
        window.layoutInDisplayCutoutMode =
                WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(window);
        showLauncher();
        // Without this access, logs cannot go to Internal storage/ROTTR-logs.
        if (!LogUtils.isRootStorageAvailable()) showRootStoragePrompt();
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
    }

    private void hideSystemBars() {
        getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
    }

    private void showLauncher() {
        NativeBridge.releaseGameImage();
        releaseWakeLock();
        GameExecutionService.stop(this);  // S44: stop foreground service
        bootScreenVisible = false;
        launcher = new LauncherScreen(this, new LauncherScreen.Listener() {
            @Override public void onChooseGameFolder() { chooseGameFolder(); }
            @Override public void onPlay() { onPlayPressed(); }
            @Override public void onAnalyze() { analyzeGameFolder(); }
            @Override public void onSettings() { showAppSettings(); }
            @Override public void onStorageCheck() { checkStorage(); }
        }, gameFolder);
        setContentView(launcher);
        LogUtils.i(TAG, "ROTTR launcher screen displayed");
    }

    private void chooseGameFolder() {
        try {
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                    | Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                    | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
            startActivityForResult(intent, REQUEST_GAME_FOLDER);
        } catch (Throwable error) {
            LogUtils.exception("open game folder picker", error);
            Toast.makeText(this, "Unable to open Android folder picker", Toast.LENGTH_LONG).show();
        }
    }

    @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQUEST_GAME_FOLDER || resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri selected = data.getData();
        try {
            int flags = data.getFlags() & (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            getContentResolver().takePersistableUriPermission(selected, flags);
            gameFolder = selected;
            GameFolder.invalidateCache(selected);
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString("game_folder", selected.toString()).apply();
            if (launcher != null) launcher.setFolder(selected);
            LogUtils.i(TAG, "Game folder selected: " + selected);
            Toast.makeText(this, "Game folder saved", Toast.LENGTH_SHORT).show();
        } catch (Throwable error) {
            LogUtils.exception("persist game folder permission", error);
            Toast.makeText(this, "Could not save folder permission", Toast.LENGTH_LONG).show();
        }
    }

    private void onPlayPressed() {
        LogUtils.i(TAG, "Play button pressed; game folder selected=" + (gameFolder != null));
        if (gameFolder == null) {
            new AlertDialog.Builder(this).setTitle("Select game folder")
                    .setMessage("Choose the folder containing your legally obtained Rise of the Tomb Raider game data before continuing.")
                    .setPositiveButton("Select folder", (d, w) -> chooseGameFolder())
                    .setNegativeButton("Cancel", null).show();
            return;
        }
        // S45: If census.json doesn't exist, run analysis first, then show boot screen.
        // This runs in the background so the UI doesn't block.
        java.io.File censusFile = LogUtils.getCensusFile();
        if (censusFile == null || !censusFile.isFile()) {
            LogUtils.i(TAG, "census.json not found; running automatic analysis before play");
            analyzeGameFolderThenPlay();
        } else {
            showBootScreen();
        }
    }

    private void analyzeGameFolderThenPlay() {
        if (gameFolder == null) return;
        if (censusRunning) {
            Toast.makeText(this, "Game analysis is already running", Toast.LENGTH_SHORT).show();
            return;
        }
        censusRunning = true;
        final Uri folder = gameFolder;
        censusDialog = new AlertDialog.Builder(this)
                .setTitle("Preparing game")
                .setMessage("Scanning the selected folder for game executables and DLLs. "
                        + "Large folders may take several minutes.")
                .setCancelable(false)
                .create();
        censusDialog.show();
        LogUtils.i(TAG, "Showing preparation progress while scanning " + folder);
        new Thread(() -> {
            Exception failure = null;
            try {
                LogUtils.i(TAG, "Starting automatic whole-folder PE census");
                String[] files = GameFolder.listPeFiles(getContentResolver(), folder);
                String json = NativeBridge.analyzeGameFiles(getContentResolver(), files);
                java.io.File directory = LogUtils.getLogDirectory();
                if (directory == null || (!directory.isDirectory() && !directory.mkdirs()))
                    throw new java.io.IOException("Diagnostics directory is unavailable");
                java.io.File output = new java.io.File(directory, "census.json");
                try (java.io.FileOutputStream stream = new java.io.FileOutputStream(output)) {
                    stream.write(json.getBytes(java.nio.charset.StandardCharsets.UTF_8));
                    stream.getFD().sync();
                }
                LogUtils.i(TAG, "Automatic PE census complete: report=" + output.getAbsolutePath());
            } catch (Exception error) {
                failure = error;
                LogUtils.exception("automatic analyze selected game folder", error);
            }
            final Exception result = failure;
            runOnUiThread(() -> {
                censusRunning = false;
                if (censusDialog != null) {
                    censusDialog.dismiss();
                    censusDialog = null;
                }
                if (isDestroyed()) return;
                if (result != null) {
                    new AlertDialog.Builder(this).setTitle("Census failed")
                            .setMessage("Could not analyze the selected game folder: "
                                    + result.getMessage())
                            .setPositiveButton("OK", null).show();
                    return;
                }
                if (!folder.equals(gameFolder)) {
                    Toast.makeText(this, "The selected game folder changed during analysis. Press Play again.",
                            Toast.LENGTH_LONG).show();
                    return;
                }
                showBootScreen();
            });
        }, "ROTTR-auto-census").start();
    }

    private void analyzeGameFolder() {
        if (gameFolder == null) {
            new AlertDialog.Builder(this).setTitle("Select game folder")
                    .setMessage("Choose the folder containing your legally obtained game data before analyzing it.")
                    .setPositiveButton("Select folder", (d, w) -> chooseGameFolder())
                    .setNegativeButton("Cancel", null).show();
            return;
        }
        if (censusRunning) {
            Toast.makeText(this, "Game analysis is already running", Toast.LENGTH_SHORT).show();
            return;
        }
        censusRunning = true;
        final Uri folder = gameFolder;
        new Thread(() -> {
            try {
                LogUtils.i(TAG, "Starting whole-folder PE census");
                String[] files = GameFolder.listPeFiles(getContentResolver(), folder);
                String json = NativeBridge.analyzeGameFiles(getContentResolver(), files);
                java.io.File directory = LogUtils.getLogDirectory();
                if (directory == null || (!directory.isDirectory() && !directory.mkdirs()))
                    throw new java.io.IOException("Diagnostics directory is unavailable");
                java.io.File output = new java.io.File(directory, "census.json");
                try (java.io.FileOutputStream stream = new java.io.FileOutputStream(output)) {
                    stream.write(json.getBytes(java.nio.charset.StandardCharsets.UTF_8));
                    stream.getFD().sync();
                }
                JSONObject parsed = new JSONObject(json);
                StringBuilder message = new StringBuilder()
                        .append("PE images analyzed: ").append(parsed.optInt("images_analyzed"))
                        .append("\nInstructions decoded: ")
                        .append(parsed.optLong("instructions_decoded"))
                        .append("\nUnresolved imports: ")
                        .append(parsed.getJSONArray("unresolved_imports").length())
                        .append("\n\nTop unsupported mnemonics:\n");
                org.json.JSONArray top = parsed.getJSONArray("unsupported_mnemonics_top");
                if (top.length() == 0) {
                    message.append("None detected.\n");
                } else {
                    for (int i = 0; i < top.length(); i++) {
                        JSONObject item = top.getJSONObject(i);
                        message.append(item.getString("mnemonic")).append(" - ")
                                .append(item.getLong("count")).append('\n');
                    }
                }
                message.append("\nFull report: ").append(output.getAbsolutePath());
                LogUtils.i(TAG, "PE census complete: files=" + files.length / 2
                        + ", report=" + output.getAbsolutePath());
                String result = message.toString();
                runOnUiThread(() -> new AlertDialog.Builder(this).setTitle("Game census")
                        .setMessage(result).setPositiveButton("OK", null).show());
            } catch (Exception error) {
                LogUtils.exception("analyze selected game folder", error);
                String message = "Could not analyze the selected game folder: "
                        + error.getMessage();
                runOnUiThread(() -> new AlertDialog.Builder(this).setTitle("Census failed")
                        .setMessage(message).setPositiveButton("OK", null).show());
            } finally {
                runOnUiThread(() -> censusRunning = false);
            }
        }, "ROTTR-static-census").start();
    }

    private void showBootScreen() {
        refreshPhysicalControllerConnection();
        acquireWakeLock();
        GameExecutionService.start(this);  // S44: start foreground service
        BootScreen boot = new BootScreen(this, this::showLauncher);
        bootScreenVisible = true;
        launcher = null;
        NativeBridge.setStagesDone(1);
        setContentView(boot);
        boot.addLine("CPU execution backend status:\n" + NativeBridge.x64RuntimeStatus());
        logMemoryStatus("boot");
        boot.addLine("Loading ROTTR.exe and available DLLs, then starting unbounded "
                + "x86-64 guest execution...");
        loadGameImage(boot, gameFolder);
    }

    private void loadGameImage(BootScreen boot, Uri folder) {
        new Thread(() -> {
            String report;
            boolean loaded = false;
            try {
                LogUtils.i(TAG, "Loading ROTTR.exe and starting unbounded guest execution");
                Uri exe = GameFolder.findFile(getContentResolver(), folder, "ROTTR.exe");
                if (exe == null) {
                    report = "ROTTR.exe was not found directly inside the selected folder.";
                } else {
                    LogUtils.i(TAG, "Found ROTTR.exe; opening executable for native PE mapping");
                    try (android.os.ParcelFileDescriptor file =
                                 getContentResolver().openFileDescriptor(exe, "r")) {
                        if (file == null) throw new java.io.IOException("file could not be opened");
                        LogUtils.i(TAG, "Starting native guest image load and execution");
                        java.io.File reportDirectory = LogUtils.getLogDirectory();
                        if (reportDirectory == null)
                            throw new java.io.IOException(
                                    "diagnostics directory is unavailable");
                        String result = NativeBridge.loadGameImage(
                                file.getFd(), getContentResolver(), folder,
                                reportDirectory.getAbsolutePath(),
                                getSharedPreferences(PREFS, MODE_PRIVATE)
                                        .getString("command_line", ""));
                        loaded = result.startsWith("1\n");
                        report = result.substring(result.indexOf('\n') + 1);
                        LogUtils.i(TAG, "Native guest image load finished; mapped="
                                + loaded + ", reportBytes=" + report.length());
                    }
                }
            } catch (Exception error) {
                LogUtils.exception("load ROTTR.exe and dependencies", error);
                report = "Could not load ROTTR.exe: " + error.getMessage()
                        + "\nTry selecting the game folder again.";
            }
            final String text = report;
            final boolean ok = loaded;
            runOnUiThread(() -> {
                // The user may have gone back while the file was being read.
                if (isDestroyed() || !boot.isAttachedToWindow()) return;
                if (ok) NativeBridge.setStagesDone(3);
                boot.addLine(text);
            });
        }, "ROTTR-pe-loader").start();
    }

    @Override public void onBackPressed() {
        if (bootScreenVisible) showLauncher();
        else super.onBackPressed();
    }

    private void showAppSettings() {
        EditText commandLine = new EditText(this);
        commandLine.setSingleLine(true);
        commandLine.setInputType(InputType.TYPE_CLASS_TEXT
                | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        commandLine.setHint("Arguments passed to ROTTR.exe");
        commandLine.setText(getSharedPreferences(PREFS, MODE_PRIVATE)
                .getString("command_line", ""));
        // S38: render scale, 25-100 % of the 1280x720 render buffer.
        EditText renderScale = new EditText(this);
        renderScale.setSingleLine(true);
        renderScale.setInputType(InputType.TYPE_CLASS_NUMBER);
        renderScale.setHint("Render scale percent (25-100)");
        renderScale.setText(Integer.toString(getSharedPreferences(PREFS, MODE_PRIVATE)
                .getInt("render_scale", 100)));
        LinearLayout fields = new LinearLayout(this);
        fields.setOrientation(LinearLayout.VERTICAL);
        fields.addView(commandLine);
        fields.addView(renderScale);
        new AlertDialog.Builder(this).setTitle("ROTTR launcher")
                .setMessage("Command-line arguments (leave empty for the default).\n"
                        + "Render scale: 25-100 % of 1280x720.\n\n"
                        + logStatus())
                .setView(fields)
                .setPositiveButton("Save", (dialog, which) -> {
                    int percent;
                    try {
                        percent = Integer.parseInt(renderScale.getText().toString().trim());
                    } catch (NumberFormatException error) {
                        Toast.makeText(this, "Render scale must be a number from 25 to 100",
                                Toast.LENGTH_LONG).show();
                        return;
                    }
                    if (percent < 25 || percent > 100) {
                        Toast.makeText(this, "Render scale must be between 25 and 100",
                                Toast.LENGTH_LONG).show();
                        return;
                    }
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                            .putString("command_line",
                                    commandLine.getText().toString().trim())
                            .putInt("render_scale", percent)
                            .apply();
                    NativeBridge.setRenderScale(percent);
                    LogUtils.i(TAG, "Render scale set to " + percent + "%");
                    Toast.makeText(this, "Settings saved", Toast.LENGTH_SHORT).show();
                })
                .setNegativeButton("Cancel", null)
                .setNeutralButton("Log access", (dialog, which) -> openLogAccessSettings())
                .show();
    }

    private void checkStorage() {
        if (!LogUtils.isRootStorageAvailable()) {
            storagePromptShown = false;
            showRootStoragePrompt();
            return;
        }
        new AlertDialog.Builder(this).setTitle("Storage")
                .setMessage(logStatus()).setPositiveButton("OK", null).show();
    }

    private String logStatus() {
        java.io.File file = LogUtils.getLogFile();
        String where = file == null ? "no log file is open" : file.getAbsolutePath();
        return (LogUtils.isRootStorageAvailable()
                ? "All files access: allowed" : "All files access: NOT allowed")
                + "\nCurrent log: " + where;
    }

    @Override protected void onStart() { super.onStart(); LogUtils.i(TAG, "onStart"); }
    @Override protected void onResume() {
        super.onResume();
        NativeBridge.resumeGameExecution();
        if (inputManager == null)
            inputManager = (InputManager) getSystemService(INPUT_SERVICE);
        if (inputManager != null) {
            inputManager.registerInputDeviceListener(inputDeviceListener, null);
            refreshPhysicalControllerConnection();
        }
        LogUtils.init(this);
        LogUtils.i(TAG, "onResume");
        if (LogUtils.isRootStorageAvailable()) {
            boolean moved = LogUtils.migrateToRootStorage(this);
            LogUtils.i(TAG, "Root diagnostics storage ready; migration=" + moved + ", file=" + LogUtils.getLogFile());
        } else {
            LogUtils.i(TAG, "All-files access not granted; using app-private diagnostics storage");
        }
        if (launcher != null) launcher.refreshStatus();
        logMemoryStatus("onResume");
    }

    @Override protected void onPause() {
        if (!NativeBridge.pauseGameExecution())
            LogUtils.e(TAG, "Could not safely pause guest threads before backgrounding");
        if (inputManager != null) {
            inputManager.unregisterInputDeviceListener(inputDeviceListener);
            inputManager = null;
        }
        setPhysicalControllerConnected(false);
        super.onPause();
    }

    private void refreshPhysicalControllerConnection() {
        if (inputManager == null) return;
        boolean connected = false;
        for (int deviceId : inputManager.getInputDeviceIds()) {
            InputDevice device = inputManager.getInputDevice(deviceId);
            if (device != null && (device.supportsSource(InputDevice.SOURCE_GAMEPAD)
                    || device.supportsSource(InputDevice.SOURCE_JOYSTICK)
                    || device.supportsSource(InputDevice.SOURCE_DPAD))) {
                connected = true;
                break;
            }
        }
        setPhysicalControllerConnected(connected);
    }

    private void setPhysicalControllerConnected(boolean connected) {
        NativeBridge.setPhysicalControllerConnected(connected);
    }

    private void showRootStoragePrompt() {
        if (storagePromptShown || isFinishing()) return;
        storagePromptShown = true;
        new AlertDialog.Builder(this).setTitle("Enable ROTTR crash logs")
                .setMessage("Allow access to all files to save diagnostics in Internal storage/ROTTR-logs.")
                .setPositiveButton("Open settings", (dialog, which) -> openLogAccessSettings())
                .setNegativeButton("Not now", null).show();
    }

    private void openLogAccessSettings() {
        try {
            Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
            intent.setData(Uri.parse("package:" + getPackageName()));
            startActivity(intent);
        } catch (Throwable error) {
            LogUtils.exception("open all-files-access settings for this app", error);
            try {
                // Some devices only offer the list of all apps.
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            } catch (Throwable fallback) {
                LogUtils.exception("open all-files-access list", fallback);
                Toast.makeText(this, "Open Settings > Apps > Special access > All files access",
                        Toast.LENGTH_LONG).show();
            }
        }
    }

    @Override protected void onPause() { LogUtils.i(TAG, "onPause"); super.onPause(); }
    @Override protected void onStop() { LogUtils.i(TAG, "onStop"); super.onStop(); }

    @Override public void onTrimMemory(int level) {
        super.onTrimMemory(level);
        try {
            NativeBridge.trimMemory(level);
        } catch (Throwable error) {
            LogUtils.exception("native trim memory", error);
        }
        logMemoryStatus("onTrimMemory level=" + level);
    }

    /** Logs available system memory alongside the native committed-guest heartbeat. */
    private void logMemoryStatus(String context) {
        try {
            ActivityManager manager = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
            if (manager == null) return;
            ActivityManager.MemoryInfo info = new ActivityManager.MemoryInfo();
            manager.getMemoryInfo(info);
            LogUtils.i(TAG, "Memory " + context + ": availMem="
                    + info.availMem + " lowMemory=" + info.lowMemory
                    + " totalMem=" + info.totalMem);
        } catch (Throwable error) {
            LogUtils.exception("log memory status", error);
        }
    }

    private void acquireWakeLock() {
        try {
            if (wakeLock != null && wakeLock.isHeld()) return;
            if (wakeLock == null) {
                PowerManager power = (PowerManager) getSystemService(POWER_SERVICE);
                if (power == null) return;
                wakeLock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "ROTTR:guest");
                wakeLock.setReferenceCounted(false);
            }
            wakeLock.acquire();
            LogUtils.i(TAG, "Partial wake lock acquired for guest execution");
        } catch (Throwable error) {
            LogUtils.exception("acquire partial wake lock", error);
        }
    }

    private void releaseWakeLock() {
        try {
            if (wakeLock != null && wakeLock.isHeld()) {
                wakeLock.release();
                LogUtils.i(TAG, "Partial wake lock released");
            }
        } catch (Throwable error) {
            LogUtils.exception("release partial wake lock", error);
        }
    }

    @Override protected void onDestroy() {
        LogUtils.i(TAG, "onDestroy");
        if (censusDialog != null) {
            censusDialog.dismiss();
            censusDialog = null;
        }
        releaseWakeLock();
        GameExecutionService.stop(this);  // S44: stop foreground service
        try {
            NativeBridge.releaseGameImage();
            NativeBridge.releaseSurface();
        } catch (Throwable error) {
            LogUtils.exception("release native game/surface state", error);
        }
        LogUtils.close();
        super.onDestroy();
    }
}
