package com.sacoop.launcher;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.GeneralSecurityException;
import java.security.PublicKey;
import java.security.Signature;
import java.util.Base64;

/**
 * The mod's own update, as the PC launcher's: the newest release's mod.list (tools/mod_list.py) names its libcoop.so with
 * the version, the protocol, the size and the hash, and is signed with the APK's key, so a file put into a release by
 * somebody else never runs. The file goes to files/packs/mod with a note (mod.txt); the loader gives it to AML instead of
 * the APK's copy when it is not older (src/android-loader, ModSource.h). The APK itself (this launcher, the loader, the
 * game's patched files) cannot change so: a mod that needs a newer one says which (tools/apk_level.py).
 */
final class ModUpdate {
    enum State { NONE, AVAILABLE, WORKING, DONE, FAILED, NEW_APK }

    /** a build of the mod: the one that will run, or the newest release's */
    static final class Mod {
        String version, sha256 = "", url = "";
        int protocol, apkLevel;
        long size;

        Mod(String version, int protocol) {
            this.version = version;
            this.protocol = protocol;
        }
    }

    // not through api.github.com: it answers 60 questions an hour to an address, and a carrier's phones share theirs
    private static final String LIST = Releases.LATEST + "mod.list", TEST_LIST = Releases.ASSETS + "test/mod.list";
    private static final long MOST = 64L << 20;

    private final App app;
    private final File folder;  // /data/user/<n>/<package>/files/packs/mod
    volatile State state = State.NONE;
    volatile Mod installed, latest;
    volatile long done;
    private volatile boolean closed;
    private Thread worker;
    private static final Object DISK = new Object();  // one at a time in this process, as GameData's

    ModUpdate(App app, File files) {
        this.app = app;
        folder = new File(files, "packs/mod");
        installed = read();
    }

    private File lib() {
        return new File(folder, "libcoop.so");
    }

    private File note() {
        return new File(folder, "mod.txt");
    }

    /** what the loader will take: the update put in here, or the APK's own (one of an APK since replaced is dropped) */
    private Mod read() {
        Mod own = new Mod(BuildInfo.VERSION, BuildInfo.PROTOCOL);
        if (!note().isFile()) return own;
        try {
            String[] f = new String(Files.readAllBytes(note().toPath()), StandardCharsets.UTF_8).trim().split(" ");
            Mod m = new Mod(f[0], Integer.parseInt(f[1]));
            m.size = Long.parseLong(f[2]);
            m.sha256 = f[3];
            int newer = Releases.compare(m.version, own.version);
            if (lib().length() == m.size && (newer > 0 || (newer == 0 && Long.parseLong(f[4]) == app.apkTime()))) return m;
        } catch (IOException | RuntimeException ignored) {
        }
        //noinspection ResultOfMethodCallIgnored
        note().delete();
        //noinspection ResultOfMethodCallIgnored
        lib().delete();
        return own;
    }

    /**
     * mod.list: "mod <version> <protocol> <apk level> <bytes> <sha256> <url>", then "sign <base64>" of that line. Null
     * when it is not signed with this key or names anything but a file of this repository's releases.
     */
    static Mod parse(String text, PublicKey key) {
        return parse(text, key, "mod", MOST);
    }

    /** the same for apk.list, whose line begins with "apk" (ApkUpdate) */
    static Mod parse(String text, PublicKey key, String kind, long most) {
        String[] lines = text.split("\r?\n");
        if (key == null || lines.length < 2 || !lines[1].startsWith("sign ")) return null;
        try {
            Signature s = Signature.getInstance("SHA256withRSA");
            s.initVerify(key);
            s.update(lines[0].getBytes(StandardCharsets.UTF_8));
            if (!s.verify(Base64.getDecoder().decode(lines[1].substring(5).trim()))) return null;
            String[] f = lines[0].split(" ");
            if (f.length != 7 || !f[0].equals(kind) || !f[1].matches("\\d{1,4}(\\.\\d{1,4}){1,3}")) return null;
            Mod m = new Mod(f[1], Integer.parseInt(f[2]));
            m.apkLevel = Integer.parseInt(f[3]);
            m.size = Long.parseLong(f[4]);
            m.sha256 = f[5];
            m.url = f[6];
            return m.size > 0 && m.size <= most && m.sha256.matches("[0-9a-f]{64}") && m.url.startsWith(Releases.ASSETS) ? m : null;
        } catch (GeneralSecurityException | RuntimeException e) {
            return null;
        }
    }

    /** the mod a list names; null without network, without the list (releases up to 0.3.5) or with one that is not ours */
    private Mod ask(String list) {
        Http.Response r = Http.request("GET", list, null, 15000);
        if (r.status != 200) return null;
        Mod m = parse(r.body, app.apkKey());
        if (m == null) app.note("the release's mod.list is not signed with this APK's key: left alone");
        return m;
    }

    /**
     * Asks the newest release once, at the launcher's start; «Обновлять мод: Сам» puts a newer mod in at once. A testers'
     * APK asks the prerelease «test» too: its builds come to the testers till a release has their version.
     */
    void check() {
        app.run(() -> {
            Mod m = ask(LIST), test = BuildInfo.TEST ? ask(TEST_LIST) : null;
            if (test != null && (m == null || Releases.compare(test.version, m.version) > 0)) m = test;
            if (m == null || closed) return;
            int newer = Releases.compare(m.version, installed.version);
            if (newer < 0 || (newer == 0 && !anotherBuild(m))) return;
            latest = m;
            app.note("the mod " + m.version + " is out, here is " + installed.version + (newer == 0 ? " of another build" : ""));
            if (m.apkLevel > BuildInfo.APK_LEVEL) state = State.NEW_APK;
            else if (app.launcherBool("auto_update", true)) start();
            else state = State.AVAILABLE;
            app.redraw();
        });
    }

    /** the same version, other bytes: a release over a test build, or a release whose file was put right */
    private boolean anotherBuild(Mod m) {
        try {
            String have = !installed.sha256.isEmpty() ? installed.sha256 : Bundles.sha256(app.apkMod());
            return !have.equals(m.sha256);
        } catch (IOException e) {
            return false;  // the APK's own copy cannot be read: by the version alone
        }
    }

    synchronized void start() {
        if (latest == null || state == State.WORKING) return;
        state = State.WORKING;
        done = 0;
        worker = new Thread(() -> {
            synchronized (DISK) {
                if (!closed) work(latest);
            }
        }, "sacoop-update");
        worker.start();
    }

    /** the launcher goes: a download stops where it is, the next launcher goes on with it */
    void close() {
        closed = true;
        if (worker != null) worker.interrupt();
    }

    private void work(Mod m) {
        File part = new File(folder, m.sha256.substring(0, 16) + ".part");
        File[] old = folder.listFiles((d, n) -> n.endsWith(".part") && !n.equals(part.getName()));
        if (old != null)
            for (File f : old) //noinspection ResultOfMethodCallIgnored
                f.delete();
        long[] shown = {0};
        for (int tries = 1; tries <= 5 && !closed; ++tries) {
            boolean whole = Download.fetch(m.url, part, m.size, m.sha256, have -> {
                done = have;
                long now = System.currentTimeMillis();
                if (now - shown[0] > 100) {
                    shown[0] = now;
                    app.redraw();
                }
                return !closed;
            });
            try {
                if (whole) {
                    put(m, part);
                    return;
                }
                if (!closed) Thread.sleep(2000L * tries);
            } catch (InterruptedException e) {
                return;
            } catch (IOException e) {
                app.note("the mod's update was not put in: " + e);
                break;
            }
        }
        if (closed) return;
        app.note("the mod's update did not come");
        state = State.FAILED;
        app.redraw();
    }

    private void put(Mod m, File part) throws IOException {
        //noinspection ResultOfMethodCallIgnored
        note().delete();  // until the new file is in its place the loader takes the APK's
        Files.move(part.toPath(), lib().toPath(), StandardCopyOption.REPLACE_EXISTING);
        File tmp = new File(folder, "mod.txt.part");
        try (OutputStream o = new FileOutputStream(tmp)) {
            o.write((m.version + " " + m.protocol + " " + m.size + " " + m.sha256 + " " + app.apkTime() + "\n").getBytes(StandardCharsets.UTF_8));
        }
        Files.move(tmp.toPath(), note().toPath(), StandardCopyOption.REPLACE_EXISTING);
        app.note("the mod is " + m.version + " now, was " + installed.version);
        installed = m;
        state = State.DONE;
        app.modChanged();
        app.redraw();
    }
}
