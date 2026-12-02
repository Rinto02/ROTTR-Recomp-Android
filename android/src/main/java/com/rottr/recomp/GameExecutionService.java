package com.rottr.recomp;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

import androidx.annotation.Nullable;
import androidx.core.app.NotificationCompat;

/**
 * Foreground service that keeps the game execution alive.
 * The service runs as long as the game is executing, and shows
 * a persistent notification so the user knows the game is running
 * in the background.
 */
public class GameExecutionService extends Service {
    private static final String TAG = "ROTTR-GameExecutionService";
    private static final String CHANNEL_ID = "rottr_game_execution";
    private static final int NOTIFICATION_ID = 4201;

    private NotificationManager notificationManager;

    @Override
    public void onCreate() {
        super.onCreate();
        Log.i(TAG, "GameExecutionService onCreate");
        notificationManager = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        createNotificationChannel();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        Log.i(TAG, "GameExecutionService onStartCommand");
        startForeground(NOTIFICATION_ID, buildNotification());
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        Log.i(TAG, "GameExecutionService onDestroy");
        stopForeground(true);
        super.onDestroy();
    }

    @Nullable
    @Override
    public IBinder onBind(Intent intent) {
        return null; // Not bindable
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel channel = new NotificationChannel(
                    CHANNEL_ID,
                    "ROTTR Game Execution",
                    NotificationManager.IMPORTANCE_LOW);
            channel.setDescription("Keeps the ROTTR game running in the background");
            channel.setShowBadge(false);
            channel.setLockscreenVisibility(Notification.VISIBILITY_PRIVATE);
            notificationManager.createNotificationChannel(channel);
        }
    }

    private Notification buildNotification() {
        String title = "Rise of the Tomb Raider";
        String text = "Game is running in the background";
        return new NotificationCompat.Builder(this, CHANNEL_ID)
                .setContentTitle(title)
                .setContentText(text)
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setPriority(NotificationCompat.PRIORITY_LOW)
                .setCategory(NotificationCompat.CATEGORY_SERVICE)
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setShowWhen(false)
                .build();
    }

    /** Starts the foreground service. */
    public static void start(Context context) {
        Intent intent = new Intent(context, GameExecutionService.class);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            context.startForegroundService(intent);
        } else {
            context.startService(intent);
        }
    }

    /** Stops the foreground service. */
    public static void stop(Context context) {
        Intent intent = new Intent(context, GameExecutionService.class);
        context.stopService(intent);
    }
}
