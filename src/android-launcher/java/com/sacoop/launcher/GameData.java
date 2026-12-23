package com.sacoop.launcher;

import android.content.Context;
import android.net.ConnectivityManager;
import android.os.StatFs;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * The game's data outside the APK (a small APK, the data downloaded here): data.list of the mod's version names the
 * archives (Bundles), they go to files/packs of the app's own storage, where the loader lets the game find the files
 * (packs/game/assets/<name>: its hook of the game's NvAPKOpenFromPack, asked for what the APK does not hold,
 * src/android-loader). An archive comes as cache/<name>.part, goes on after a break (Download), is checked whole and
 * only then unpacked. An APK with the data inside needs nothing of this.
 */
final class GameData {
    enum State { CHECKING, READY, NEEDED, DOWNLOADING, PAUSED, WAITING_WIFI, NO_SPACE, FAILED }

    private final App app;
    final File root;  // /data/user/<n>/<package>/files/packs: the app's own storage, no FUSE layer under the streaming
    volatile State state = State.CHECKING;
    volatile long total, done;  // bytes of the archives still missing, and of those come so far
    volatile String gameVersion = "2.11.311", error = "";
    volatile boolean paused;
    private volatile boolean closed;
    private Boolean inApk;
    // what is to come, for the worker and for a check that ends while it works (an update of the mod brings another list):
    // under this object's lock
    private List<Bundles.Bundle> missing = new ArrayList<>();
    private Bundles.Listing listing;
    private Thread worker;  // null when nothing is downloaded
    // one download at a time in this process: a launcher opened again while the last one's still reads must not write to
    // the same parts
    private static final Object DISK = new Object();

    GameData(App app, File files) {
        this.app = app;
        root = new File(files, "packs");
    }

    /** the APK holds the game's data itself (the full APK of 0.3.5 and the test builds) */
    boolean inApk() {
        if (inApk == null) {
            try {
                String[] t = app.activity.getAssets().list("texdb");
                inApk = t != null && t.length > 0;
            } catch (IOException e) {
                inApk = false;
            }
        }
        return inApk;
    }

    /** the launcher goes: its download stops where it is and goes on with the next one */
    synchronized void close() {
        closed = true;
        if (worker != null) worker.interrupt();
    }

    /** archives copied here by cable are taken as if downloaded (after the same SHA-256 check) */
    private File side() {
        return new File(app.coopDir, "data");
    }

    long free() {
        try {
            //noinspection ResultOfMethodCallIgnored
            root.mkdirs();
            return new StatFs(root.getPath()).getAvailableBytes();
        } catch (Exception e) {
            return -1;
        }
    }

    /** what is missing, from data.list of the mod's version; it only starts here, the answer comes to `state` */
    void check() {
        if (inApk()) {
            state = State.READY;
            return;
        }
        synchronized (this) {
            if (worker == null) state = State.CHECKING;
        }
        app.run(() -> {
            Bundles.Listing l = list();
            if (l == null) {
                synchronized (this) {
                    if (worker != null) return;  // the list it has is as good
                    error = Tr.t("Нет связи с GitHub. Проверьте интернет.", "No connection to GitHub. Check the internet.");
                    state = State.FAILED;
                }
                app.redraw();
                return;
            }
            List<Bundles.Bundle> need = new ArrayList<>();
            for (Bundles.Bundle b : l.bundles)
                if (!Bundles.present(root, b)) need.add(b);
            synchronized (this) {
                if (!l.game.isEmpty()) gameVersion = l.game;
                listing = l;
                missing = need;
                if (worker == null) {
                    total = sum(need);
                    done = 0;
                    if (need.isEmpty()) Bundles.prune(root, l);
                    state = need.isEmpty() ? State.READY : State.NEEDED;
                }  // else the worker takes the new list after the archive it is at
            }
            if (!need.isEmpty()) app.note("data missing: " + need.size() + " archives, " + (sum(need) >> 20) + " MB");
            app.redraw();
        });
    }

    private static long sum(List<Bundles.Bundle> list) {
        long n = 0;
        for (Bundles.Bundle b : list) n += b.size;
        return n;
    }

    /** data.list of the mod's own version (the update's once it is put in), or before it is out the one kept beside the
     *  archives, or copied from a computer (Android/data/.../coop/data); without the network the one from last time */
    private Bundles.Listing list() {
        File kept = new File(root, "data.list");
        try {
            String text = null;
            for (String url : new String[] {Releases.ASSETS + "v" + app.mod.installed.version + "/data.list", Releases.ASSETS + "data/data.list"}) {
                Http.Response r = Http.request("GET", url, null, 15000);
                if (r.status == 200) {
                    text = r.body;
                    break;
                }
                if (r.status != 404) throw new IOException("HTTP " + r.status);
            }
            if (text == null) {
                try (InputStream in = new FileInputStream(new File(side(), "data.list"))) {
                    text = App.readAll(in);
                }
            }
            Bundles.Listing l = Bundles.parse(text, Releases.ASSETS);
            //noinspection ResultOfMethodCallIgnored
            root.mkdirs();
            try (OutputStream o = new FileOutputStream(kept)) {
                o.write(text.getBytes(StandardCharsets.UTF_8));
            }
            return l;
        } catch (IOException | RuntimeException e) {
            try (InputStream in = new FileInputStream(kept)) {
                return Bundles.parse(App.readAll(in), Releases.ASSETS);
            } catch (IOException | RuntimeException x) {
                return null;
            }
        }
    }

    // ---------------------------------------------------------------- downloading
    synchronized void start() {
        paused = false;
        if (missing.isEmpty() && worker == null) {
            state = State.READY;
            return;
        }
        state = State.DOWNLOADING;
        if (worker != null) return;  // it waits out the pause
        worker = new Thread(() -> {
            synchronized (DISK) {
                State end = closed ? State.PAUSED : download();
                synchronized (this) {
                    if (end != State.READY) {
                        worker = null;
                        state = end;
                    }
                }
            }
            app.redraw();
        }, "sacoop-download");
        worker.start();
    }

    void pause() {
        paused = true;
        state = State.PAUSED;
    }

    private boolean metered() {
        ConnectivityManager cm = (ConnectivityManager) app.activity.getSystemService(Context.CONNECTIVITY_SERVICE);
        return cm != null && cm.isActiveNetworkMetered();
    }

    /** the player's pause over and a network we may use (mobile data only when allowed); false: the launcher is gone */
    private boolean mayGoOn() {
        while (!closed) {
            if (!paused) {
                if (app.launcherBool("mobile_data", false) || !metered()) {
                    state = State.DOWNLOADING;
                    return true;
                }
                state = State.WAITING_WIFI;
                app.redraw();
            } else {
                state = State.PAUSED;
            }
            if (!sleep(paused ? 300 : 2000)) return false;
        }
        return false;
    }

    /** every archive of the list, and of the one that came meanwhile; the state it ends in (PAUSED: the launcher is gone) */
    private State download() {
        while (true) {
            List<Bundles.Bundle> list;
            synchronized (this) {
                list = missing;
            }
            State bad = download(list);
            if (bad != null) return bad;
            synchronized (this) {
                if (list != missing) continue;
                missing = new ArrayList<>();
                Bundles.prune(root, listing);
                worker = null;  // in the same step: a check that ends next finds nothing at work
                state = State.READY;
                return State.READY;
            }
        }
    }

    /** null when it is all here or another list came */
    private State download(List<Bundles.Bundle> list) {
        total = sum(list);
        long base = 0;
        for (Bundles.Bundle b : list) {
            synchronized (this) {
                if (list != missing) return null;
            }
            if (!Bundles.present(root, b)) {  // else of the list before
                done = base;
                State bad = take(b, base);
                if (bad != null) return bad;
            }
            base += b.size;
            done = base;
            app.redraw();
        }
        return null;
    }

    /** one archive here, checked and unpacked: null; else the state to stop in */
    private State take(Bundles.Bundle b, long base) {
        if (!mayGoOn()) return State.PAUSED;
        File copied = new File(side(), b.name + ".zip");
        if (copied.isFile() && copied.length() == b.size) {
            try {
                if (Bundles.sha256(copied).equals(b.sha256)) {
                    Bundles.unpack(copied, root, b);
                    return null;
                }
            } catch (IOException ignored) {
            }
        }
        File part = new File(root, "cache/" + b.name + ".part");
        long have = part.isFile() ? part.length() : 0;
        long need = b.size - Math.min(have, b.size) + b.unpacked() + (64L << 20);
        if (free() >= 0 && free() < need) return State.NO_SPACE;
        int tries = 0;
        while (!fetch(b, part, base)) {
            // a lost connection: the part stays, the next try goes on from its end
            if (!paused && ++tries > 30) {
                app.note("not downloaded: " + b.name);
                error = Tr.t("Не удалось скачать: ", "Could not download: ") + b.name;
                return State.FAILED;
            }
            if (!paused && !sleep(Math.min(30000, 2000L * tries))) return State.PAUSED;
            if (!mayGoOn()) return State.PAUSED;  // Wi-Fi may be gone meanwhile
        }
        try {
            Bundles.unpack(part, root, b);
            return null;
        } catch (IOException e) {
            app.note("not unpacked: " + b.name + ", " + e);
            error = Tr.t("Не удалось распаковать: ", "Could not unpack: ") + e.getMessage();
            return State.FAILED;
        } finally {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
        }
    }

    private static boolean sleep(long ms) {
        try {
            Thread.sleep(ms);
            return true;
        } catch (InterruptedException e) {
            return false;
        }
    }

    private boolean fetch(Bundles.Bundle b, File part, long base) {
        long[] shown = {0};
        return Download.fetch(b.url, part, b.size, b.sha256, have -> {
            done = base + have;
            long now = System.currentTimeMillis();
            if (now - shown[0] > 200) {
                shown[0] = now;
                app.redraw();
            }
            return !paused && !closed;
        });
    }

    float fraction() {
        return total > 0 ? (float) done / total : 0f;
    }
}
