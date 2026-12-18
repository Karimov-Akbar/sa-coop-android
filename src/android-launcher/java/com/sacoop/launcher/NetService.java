package com.sacoop.launcher;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;

/**
 * Keeps the game's process going while it plays online and is out of sight (the user's choice of 14.12, «Держать связь»):
 * Android froze the threads of a game put in the background, the host heard nothing for 3 s and the session timed out.
 * The mod starts it in the game's own process when its session goes online, with the game on the screen (a service of
 * this kind cannot start from the background), and stops it when the session ends (shared/platform/keepalive). Its
 * notification says so; a tap on it brings the game back through the app's icon.
 */
public final class NetService extends Service {
    private static final String CHANNEL = "sacoop_online";
    private static final int ID = 1;

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String text = intent != null ? intent.getStringExtra("text") : null;
        if (text == null || text.isEmpty()) text = "SA:COOP";
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        Notification.Builder b;
        if (Build.VERSION.SDK_INT >= 26) {
            if (nm != null) nm.createNotificationChannel(new NotificationChannel(CHANNEL, "SA:COOP", NotificationManager.IMPORTANCE_LOW));
            b = new Notification.Builder(this, CHANNEL);
        } else {
            b = new Notification.Builder(this);
        }
        b.setSmallIcon(getApplicationInfo().icon).setContentTitle(text).setOngoing(true).setShowWhen(false);
        Intent open = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (open != null)
            b.setContentIntent(PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT));
        try {
            if (Build.VERSION.SDK_INT >= 29) startForeground(ID, b.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
            else startForeground(ID, b.build());
        } catch (RuntimeException e) {  // not allowed now (the game already out of sight): the session goes on as before
            stopSelf();
        }
        return START_NOT_STICKY;
    }

    /** Android 15 ends a data sync service after 6 hours in a day: it goes, the session stays */
    @Override
    public void onTimeout(int startId) {
        stopSelf();
    }

    /** the same of Android 15 (API 35, built here against 34: an override all the same at run time) */
    public void onTimeout(int startId, int fgsType) {
        stopSelf();
    }
}
