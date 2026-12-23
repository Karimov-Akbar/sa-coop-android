package com.sacoop.launcher;

import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageInstaller;
import android.os.Build;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * The launcher's own update (23.12): what the mod's update cannot bring, the loader, the launcher and AML, comes only with
 * an APK. The newest release's apk.list (tools/mod_list.py --apk), signed as mod.list, names its small APK; on the
 * player's tap it is downloaded and given to the system, which asks the player and puts it over this one: the saves, the
 * settings and the downloaded data stay. Only for a small APK: over a full one the game's data would go with it, so there
 * the release's page is all there is (ModUpdate, NEW_APK).
 */
final class ApkUpdate {
    enum State { NONE, AVAILABLE, WORKING, ASKING, FAILED, REFUSED }

    private static final long MOST = 160L << 20;

    private final App app;
    private final File part;
    private final String action;
    volatile State state = State.NONE;
    volatile ModUpdate.Mod latest;
    volatile long done;
    private volatile boolean closed;
    private Thread worker;

    /** the system's word on the installation; success never comes here: this process is gone by then */
    private final BroadcastReceiver answer = new BroadcastReceiver() {
        @Override
        public void onReceive(Context c, Intent i) {
            int status = i.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
            if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                Intent ask = i.getParcelableExtra(Intent.EXTRA_INTENT);
                try {
                    app.activity.startActivity(ask);
                } catch (RuntimeException e) {
                    refused("the system's question did not open: " + e);
                }
            } else if (status == PackageInstaller.STATUS_FAILURE_ABORTED) {  // the player said no
                state = State.AVAILABLE;
            } else if (status != PackageInstaller.STATUS_SUCCESS) {
                refused(status + " " + i.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE));
            }
            app.redraw();
        }
    };

    ApkUpdate(App app) {
        this.app = app;
        part = new File(app.activity.getCacheDir(), "update.apk");
        action = app.activity.getPackageName() + ".APK_UPDATE";
        IntentFilter f = new IntentFilter(action);
        if (Build.VERSION.SDK_INT >= 33) app.activity.registerReceiver(answer, f, Context.RECEIVER_NOT_EXPORTED);
        else app.activity.registerReceiver(answer, f);
    }

    void close() {
        closed = true;
        app.activity.unregisterReceiver(answer);
    }

    void check() {
        if (app.data.inApk()) return;
        app.run(() -> {
            Http.Response r = Http.request("GET", Releases.LATEST + "apk.list", null, 15000);
            ModUpdate.Mod m = r.status == 200 ? ModUpdate.parse(r.body, app.apkKey(), "apk", MOST) : null;
            if (m == null) return;
            if (Releases.compare(m.version, BuildInfo.VERSION) <= 0) {
                //noinspection ResultOfMethodCallIgnored
                part.delete();  // of the update that is in now
                return;
            }
            latest = m;
            state = State.AVAILABLE;
            app.note("the APK " + m.version + " is out, here is " + BuildInfo.VERSION);
            app.redraw();
        });
    }

    synchronized void start() {
        if (latest == null || state == State.WORKING || (worker != null && worker.isAlive())) return;
        state = State.WORKING;
        done = 0;
        worker = new Thread(this::work, "sacoop-apk");
        worker.start();
    }

    private void work() {
        ModUpdate.Mod m = latest;
        long[] shown = {0};
        boolean whole = false;
        // a part of another release fails the check of its hash and is dropped: the next try takes it from the start
        for (int tries = 1; tries <= 5 && !whole && !closed; ++tries) {
            whole = Download.fetch(m.url, part, m.size, m.sha256, have -> {
                done = have;
                long now = System.currentTimeMillis();
                if (now - shown[0] > 100) {
                    shown[0] = now;
                    app.redraw();
                }
                return !closed;
            });
            if (!whole && !closed) android.os.SystemClock.sleep(2000L * tries);
        }
        if (closed) return;
        if (!whole) {
            app.note("the APK's update did not come");
            state = State.FAILED;
        } else {
            try {
                install(m);
            } catch (IOException | RuntimeException e) {
                refused(e.toString());
            }
        }
        app.redraw();
    }

    private void install(ModUpdate.Mod m) throws IOException {
        PackageInstaller installer = app.activity.getPackageManager().getPackageInstaller();
        PackageInstaller.SessionParams p = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        p.setAppPackageName(app.activity.getPackageName());
        p.setSize(m.size);
        int id = installer.createSession(p);
        try (PackageInstaller.Session s = installer.openSession(id)) {
            try (InputStream in = new FileInputStream(part); OutputStream out = s.openWrite("base.apk", 0, m.size)) {
                byte[] buf = new byte[1 << 17];
                for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
                s.fsync(out);
            }
            // mutable: the system adds its answer to it
            int flags = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
            state = State.ASKING;
            s.commit(PendingIntent.getBroadcast(app.activity, id, new Intent(action).setPackage(app.activity.getPackageName()), flags).getIntentSender());
        } catch (IOException | RuntimeException e) {
            installer.abandonSession(id);
            throw e;
        }
    }

    /** the system does not take it: from here on the release's page */
    private void refused(String why) {
        app.note("the APK's update was not put in: " + why);
        state = State.REFUSED;
    }
}
