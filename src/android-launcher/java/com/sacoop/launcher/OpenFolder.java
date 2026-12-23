package com.sacoop.launcher;

import android.os.Build;
import android.os.Environment;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;

/**
 * The open folder (19.12): Android_unprotected/data/<package> in the phone's memory, laid out as Android/data/<package>.
 * Since Android 11 file managers do not get into Android/data, so a player had no way to put a mod or a skin there
 * without a PC or root. The community's AML APKs have a folder of this name and layout, so their instructions fit.
 * The loader, AML and the mod know nothing of it: when the launcher opens and before a game starts, what is new there is
 * copied into Android/data, and what is gone there goes from Android/data too. coop/open_folder.txt lists what was copied.
 */
final class OpenFolder {
    static final String NAME = "Android_unprotected";
    private static final String[] MADE = {"mods", "configs", "cleo", "files/coop/skins"};  // for the player to see where things go
    private static final int DEPTH = 12;
    private static final String OLD = ".sacoop-old";  // a file of Android/data while one of the open folder is in its place
    // one at a time in this process: a launcher opened again while the last one's still copies
    private static final Object DISK = new Object();

    /** a file copied: what it was in the open folder and what it became in the game's */
    private static final class Copied {
        long size, time, toSize, toTime;
    }

    private static final class Stop extends IOException {
        Stop(String why) {
            super(why);
        }
    }

    private final App app;
    private final File game, list;
    private volatile boolean on;
    volatile boolean access;    // «Доступ ко всем файлам» as it was at the last look
    volatile boolean starting;  // a game waits for the copying
    volatile int count;         // files in the game out of the folder
    volatile String note = "";  // why something was not taken
    private volatile long done, total, since;
    private volatile boolean cancelled;
    private final Map<String, List<String>> told = new TreeMap<>();  // what was done in which folder, and to which files

    OpenFolder(App app, File game) {
        this.app = app;
        this.game = game;
        list = new File(app.coopDir, "open_folder.txt");
        on = offered() && app.launcherBool("open_folder", false);
        look();
        if (on || list.isFile()) bringSoon();
    }

    /** throws while the phone has no memory mounted */
    static File place(String app) {
        return new File(Environment.getExternalStorageDirectory(), NAME + "/data/" + app);
    }

    /** before Android 11 a file manager opens Android/data itself */
    static boolean offered() {
        return Build.VERSION.SDK_INT >= 30;
    }

    boolean on() {
        return on;
    }

    boolean copying() {
        return done < total;
    }

    void look() {
        try {
            access = offered() && Environment.isExternalStorageManager(Environment.getExternalStorageDirectory());
        } catch (RuntimeException e) {  // no memory mounted
            access = false;
        }
    }

    void turn(boolean want) {
        on = want;
        note = "";
        cancelled = false;
        app.setLauncher("open_folder", want ? "1" : "0");
        app.note("open folder " + (want ? "on" : "off"));
        bringSoon();
    }

    /** back from the phone's settings */
    void asked() {
        look();
        if (access) turn(true);
        else note = Tr.t("Без доступа ко всем файлам эта папка не работает.", "This folder does not work without access to all files.");
        app.redraw();
    }

    // ---------------------------------------------------------------- a game's start
    /** the game, once its folder has what the open one holds */
    void play(File launch) {
        if (!on && !list.isFile()) {
            app.activity.openGame();
            return;
        }
        starting = true;
        cancelled = false;
        since = System.currentTimeMillis();
        boolean files = files();
        app.run(() -> {
            bring(files);
            app.post(() -> {
                starting = false;
                app.redraw();
                // Android does not let an app out of sight open the game: the player taps again
                if (cancelled || !app.activity.inFront) {
                    //noinspection ResultOfMethodCallIgnored
                    launch.delete();
                    return;
                }
                if (!note.isEmpty()) Toast.makeText(app.activity, note, Toast.LENGTH_LONG).show();
                app.activity.openGame();
            });
        });
        app.redraw();
    }

    void cancel() {
        cancelled = true;
    }

    /** over the page while a game waits; a start with nothing new is over before it shows */
    void draw(Ui ui) {
        if (System.currentTimeMillis() < since + 300) {
            ui.wakeAt(since + 300);
            return;
        }
        float w = 436, x = (ui.W - w) / 2, y = 170;
        ui.rect(-ui.left, -ui.above, ui.W + ui.left + ui.right, Ui.H + 2 * ui.above, 0xF0000000);
        ui.status(Tr.t("Копируем моды", "Copying the mods"), total < (1 << 20) ? "" : MainPage.sizes(done, total),
                  total == 0 ? 0 : (float) done / total, x, y, w, true, Ui.SELECTED);
        if (ui.link(Tr.t("Отмена", "Cancel"), x, y + 58, false, false)) {
            app.sound("back");
            cancel();
        }
    }

    // ---------------------------------------------------------------- what goes into the game
    /** Of a path under the folder, a folder's with '/' at its end. Not the saves and the game's settings, nothing of
     *  SA:COOP's but the skins, not what was turned off, hidden or copied in part. */
    static boolean takes(String path) {
        String p = path.toLowerCase(Locale.ROOT);
        boolean folder = p.endsWith("/");
        String name = p.substring(p.lastIndexOf('/', p.length() - 2) + 1);
        if (name.startsWith(".") || p.matches("(?s).*[\\x00-\\x1f].*")) return false;
        if (p.startsWith("files/coop/"))
            return "files/coop/skins/".startsWith(p) || p.startsWith("files/coop/skins/") || p.startsWith("files/coop/skinpacks/");
        if (p.startsWith("files/graphics/") || p.startsWith("cache/")) return false;  // «Моды графики» keeps its marks there
        if (folder) return true;
        if (p.indexOf('/') < 0) return false;  // beside mods and files: logs
        if (p.equals("mods/libcoop.so")) return false;  // the APK's own or the launcher's update
        if (p.indexOf('/', 6) < 0 && p.startsWith("files/") && name.matches("gtasa.*|.*\\.(b|set|cfg|log)")) return false;
        return !name.matches(".*\\.(off|bak|part|sacoop-old)");
    }

    private static void walk(File dir, String rel, int depth, Map<String, File> out) throws IOException {
        File[] in = dir.listFiles();
        if (in == null) throw new IOException("no list of " + rel);  // not an empty folder: nothing may go from the game for it
        for (File f : in) {
            String path = rel + f.getName();
            if (!f.isDirectory()) {
                if (takes(path)) out.put(path, f);
            } else if (depth < DEPTH && takes(path + "/")) {
                walk(f, path + "/", depth + 1, out);
            }
        }
    }

    // ---------------------------------------------------------------- the copying
    /** «Из папки files» is on; asked on the screen's thread, which writes the settings */
    private boolean files() {
        return app.ini.getBool("files", "replace", true);
    }

    private void bringSoon() {
        boolean files = files();
        app.run(() -> bring(files));
    }

    /** off the screen's thread */
    private void bring(boolean files) {
        synchronized (DISK) {
            List<String> not = new ArrayList<>();
            boolean want = on;
            look();
            try {
                // the access taken away or the memory not mounted: what was copied stays, the game starts as it did
                if (want && (!access || !Environment.MEDIA_MOUNTED.equals(Environment.getExternalStorageState())))
                    not.add(Tr.t("нет доступа к файлам, его можно включить в настройках лаунчера", "no access to files, you can turn it on in the launcher options"));
                else if (want || list.isFile()) bring(want, files, not);
            } catch (Exception e) {
                if (!cancelled) not.add(Tr.t("папка не открылась", "the folder did not open"));
                app.note("open folder: " + e);
            }
            // a line a folder: a line a file wrote the whole log over with one build of the game's files (22.12)
            for (Map.Entry<String, List<String>> x : told.entrySet())
                app.note("open folder: " + x.getKey() + ": " + (x.getValue().size() > 5 ? x.getValue().size() + " files" : String.join(", ", x.getValue())));
            told.clear();
            done = total = 0;
            note = not.isEmpty() ? "" : Tr.f("Не взято из %s: %s.", "Not taken from %s: %s.", NAME, String.join(", ", not.subList(0, Math.min(3, not.size())))
                                                 + (not.size() > 3 ? Tr.f(" и ещё %d", " and %d more", not.size() - 3) : ""));
            if (!note.isEmpty()) app.note(note);
        }
        app.redraw();
    }

    private void bring(boolean want, boolean files, List<String> not) throws IOException {
        Map<String, Copied> had = read();
        Map<String, File> now = new TreeMap<>();
        if (want) {
            File open = place(app.activity.getPackageName());
            for (String d : MADE) {
                File f = new File(open, d);
                if (!f.isDirectory() && !f.mkdirs()) throw new IOException("could not make " + d);
            }
            walk(open, "", 0, now);
            // the game does not read them then: no second copy of what may be a whole game (22.12: 7.5 GB)
            if (!files) now.keySet().removeIf(GraphicsMods::byHand);
        }
        for (String path : new ArrayList<>(had.keySet()))
            if (!now.containsKey(path)) takeOut(path, had);

        Map<String, long[]> todo = new TreeMap<>();
        boolean fresh = false;
        for (Map.Entry<String, File> x : now.entrySet()) {
            File from = x.getValue();
            Copied c = had.get(x.getKey());
            long size = from.length(), time = from.lastModified();
            // One not changed since is left alone, whatever became of its copy: the loader puts a port in place of a mod,
            // ModGuard turns one off that the game fell with, a mod writes its own settings
            if (c != null && c.size == size && c.time == time) {
                turnedOff(x.getKey(), from, had);
                continue;
            }
            todo.put(x.getKey(), new long[] {size, time});
            fresh |= Math.abs(System.currentTimeMillis() - time) < 10000;
        }
        if (fresh) {  // a file manager may be writing it still: looked at twice
            try {
                Thread.sleep(1500);
            } catch (InterruptedException e) {
                throw new IOException(e);
            }
            for (String path : new ArrayList<>(todo.keySet())) {
                File from = now.get(path);
                long[] was = todo.get(path);
                if (from.length() == was[0] && from.lastModified() == was[1]) continue;
                todo.remove(path);
                not.add(from.getName() + Tr.t(" (ещё копируется)", " (still being copied)"));
            }
        }
        long all = 0;
        for (long[] s : todo.values()) all += s[0];
        done = 0;
        total = all;
        if (all > 0 && game.getUsableSpace() < all + (64 << 20)) {
            not.add(Tr.t("не хватает места на телефоне", "not enough space on the phone"));
            todo.clear();
        }
        try {
            for (Map.Entry<String, long[]> x : todo.entrySet()) {
                try {
                    copy(x.getKey(), now.get(x.getKey()), x.getValue(), had);
                } catch (IOException e) {
                    if (cancelled) throw e;
                    not.add(now.get(x.getKey()).getName() + (e instanceof Stop ? e.getMessage() : Tr.t(" (не скопировался)", " (not copied)")));
                    app.note("open folder: " + x.getKey() + ": " + e);
                }
            }
        } finally {
            write(had);
            count = had.size();
        }
    }

    private void copy(String path, File from, long[] was, Map<String, Copied> had) throws IOException {
        File to = new File(game, path), dir = to.getParentFile(), part = new File(to.getPath() + ".part"), old = new File(to.getPath() + OLD);
        if (dir == null || !dir.isDirectory() && !dir.mkdirs()) throw new IOException("no folder for it");
        try {
            long size = 0, shown = 0;
            byte[] buf = new byte[1 << 18];
            try (FileInputStream in = new FileInputStream(from); OutputStream out = new FileOutputStream(part)) {
                for (int n; (n = in.read(buf)) > 0; ) {
                    if (cancelled) throw new Stop("cancelled");
                    out.write(buf, 0, n);
                    size += n;
                    done += n;
                    if (System.currentTimeMillis() - shown > 200) {
                        shown = System.currentTimeMillis();
                        app.redraw();
                    }
                }
            }
            if (size != was[0] || from.length() != was[0] || from.lastModified() != was[1])
                throw new Stop(Tr.t(" (ещё копируется)", " (still being copied)"));
            if (path.toLowerCase(Locale.ROOT).endsWith(".so") && !whole(part))
                throw new Stop(Tr.t(" (скачан не полностью)", " (not fully downloaded)"));
            // Android/data's own file of that name, the player's or a mod's: it steps aside and comes back when this one goes
            boolean over = !had.containsKey(path) && to.isFile() && !old.exists();
            if (over && !to.renameTo(old)) throw new IOException("the one there would not step aside");
            if (!part.renameTo(to) && !(to.delete() && part.renameTo(to))) {
                if (over) //noinspection ResultOfMethodCallIgnored
                    old.renameTo(to);
                throw new IOException("not renamed");
            }
            //noinspection ResultOfMethodCallIgnored
            new File(to.getPath() + ".off").delete();  // another build of it, or its second chance
            Copied c = new Copied();
            c.size = was[0];
            c.time = was[1];
            c.toSize = to.length();
            c.toTime = to.lastModified();
            had.put(path, c);
            append(path, c);
            tell(path, over ? "copied over the ones of Android/data" : "copied");
        } finally {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
        }
    }

    private void tell(String path, String what) {
        int at = path.lastIndexOf('/');
        told.computeIfAbsent(path.substring(0, at) + " " + what, k -> new ArrayList<>()).add(path.substring(at + 1));
    }

    /** its file is gone from the open folder: the copy goes too, one changed since (by the player, AML's updater) only steps
     *  aside, and what Android/data had in its place comes back */
    private void takeOut(String path, Map<String, Copied> had) throws IOException {
        Copied c = had.remove(path);
        File to = new File(game, path), off = new File(to.getPath() + ".off"), old = new File(to.getPath() + OLD);
        if (off.isFile() && off.length() == c.toSize) //noinspection ResultOfMethodCallIgnored
            off.delete();
        if (to.isFile()) {
            boolean ours = to.length() == c.toSize && to.lastModified() == c.toTime;
            if (!(ours ? to.delete() : to.renameTo(off))) {
                had.put(path, c);  // tried again the next time
                app.note("open folder: " + path + " could not be taken out");
                return;
            }
        }
        append(path, null);
        boolean back = old.isFile() && old.renameTo(to);
        tell(path, back ? "taken out, the ones of Android/data are back" : "taken out");
        for (File d = to.getParentFile(); d != null && !d.equals(game) && d.delete(); ) d = d.getParentFile();  // only an empty one goes
    }

    /** ModGuard of the mod (CleoGuard for a script that starts by itself) renamed the copy the game fell with: the player sees the same name here and gives it its own back */
    private void turnedOff(String path, File from, Map<String, Copied> had) throws IOException {
        File to = new File(game, path), off = new File(to.getPath() + ".off");
        Copied c = had.get(path);
        if (!path.matches("(?i).*\\.(so|csa)") || to.exists() || !off.isFile() || off.length() != c.toSize) return;
        if (!from.renameTo(new File(from.getPath() + ".off"))) return;
        app.note("open folder: " + path + " is off there too, the game fell with it");
        takeOut(path, had);
    }

    /** a 64-bit library to the end of what the linker maps: one cut short would fell the game where it is loaded */
    static boolean whole(File f) throws IOException {
        try (RandomAccessFile in = new RandomAccessFile(f, "r")) {
            byte[] head = new byte[64];
            if (in.length() < 64) return false;
            in.readFully(head);
            ByteBuffer h = ByteBuffer.wrap(head).order(ByteOrder.LITTLE_ENDIAN);
            if (h.getInt(0) != 0x464C457F || head[4] != 2) return true;  // not ours to judge: AML does not load it, the mod tells of 32 bits
            long at = h.getLong(0x20);
            int size = h.getShort(0x36) & 0xFFFF, n = h.getShort(0x38) & 0xFFFF;
            if (size < 56 || at < 0 || at + (long) size * n > in.length()) return false;
            byte[] one = new byte[56];
            for (int i = 0; i < n; ++i) {
                in.seek(at + (long) size * i);
                in.readFully(one);
                ByteBuffer p = ByteBuffer.wrap(one).order(ByteOrder.LITTLE_ENDIAN);
                long end = p.getLong(0x08) + p.getLong(0x20);
                if (p.getInt(0) == 1 && p.getLong(0x20) != 0 && (end < 0 || end > in.length())) return false;  // PT_LOAD
            }
            return true;
        }
    }

    // ---------------------------------------------------------------- coop/open_folder.txt
    // a line for a file: its size and time in the open folder, the copy's, the path; "-" and the path: taken out. A line is
    // added after each file, so a launcher closed half way still knows its copies
    private Map<String, Copied> read() throws IOException {
        Map<String, Copied> out = new TreeMap<>();
        if (!list.isFile()) return out;
        try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(list), StandardCharsets.UTF_8))) {
            for (String l; (l = r.readLine()) != null; ) {
                String[] p = l.split("\t");
                String path = p[p.length - 1];
                if (("/" + path + "/").contains("/../")) continue;
                if (p.length == 2 && p[0].equals("-")) out.remove(path);
                if (p.length != 5) continue;
                try {
                    Copied c = new Copied();
                    c.size = Long.parseLong(p[0]);
                    c.time = Long.parseLong(p[1]);
                    c.toSize = Long.parseLong(p[2]);
                    c.toTime = Long.parseLong(p[3]);
                    out.put(path, c);
                } catch (NumberFormatException ignored) {
                }
            }
        }
        return out;
    }

    private static String line(String path, Copied c) {
        return c == null ? "-\t" + path + "\n" : c.size + "\t" + c.time + "\t" + c.toSize + "\t" + c.toTime + "\t" + path + "\n";
    }

    private void append(String path, Copied c) throws IOException {
        try (OutputStream o = new FileOutputStream(list, true)) {
            o.write(line(path, c).getBytes(StandardCharsets.UTF_8));
        }
    }

    private void write(Map<String, Copied> had) throws IOException {
        if (had.isEmpty() && !on) {
            //noinspection ResultOfMethodCallIgnored
            list.delete();
            return;
        }
        StringBuilder s = new StringBuilder();
        for (Map.Entry<String, Copied> x : had.entrySet()) s.append(line(x.getKey(), x.getValue()));
        File tmp = new File(list.getPath() + ".tmp");
        try (OutputStream o = new FileOutputStream(tmp)) {
            o.write(s.toString().getBytes(StandardCharsets.UTF_8));
        }
        if (!tmp.renameTo(list) && !(list.delete() && tmp.renameTo(list))) throw new IOException("the list was not written");
    }
}
