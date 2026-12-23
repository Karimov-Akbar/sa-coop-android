package com.sacoop.launcher;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;

import java.io.BufferedInputStream;
import java.io.DataInputStream;
import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/**
 * The graphics mods of «Моды графики»: a folder each in files/graphics with the game's own folders in it (texdb, models,
 * data...), on while it holds a file ".on". The loader gives the game their files in place of the APK's
 * (src/android-loader, shared/lib/player-files); of two with the same file the first by name does.
 * One comes from a folder the player shows in the system's picker: since Android 11 no other app may put files into
 * Android/data. It is copied under a name with a dot, which neither the list nor the loader takes, and gets its own only
 * when it is whole; what is left of a broken copying goes at the next start.
 * The loader writes into ".on" how the first start with a mod went (PlayerModStart there): one the game fell with goes off
 * here by itself.
 */
final class GraphicsMods {
    static final class Mod {
        final File dir;
        final String name;
        final boolean hand;  // files itself: the game's folders the player put there without the launcher
        final Set<String> files = new HashSet<>();  // of the game, as it asks for them
        boolean on;
        long size;
        String needs = "";  // ".dxt": the textures this phone takes, when the mod has them for other phones only

        Mod(File dir, String name, boolean hand) {
            this.dir = dir;
            this.name = name;
            this.hand = hand;
        }
    }

    // PlayerFiles.h of the loader has the same ones
    private static final List<String> FOLDERS = Arrays.asList("anim", "audio", "data", "models", "texdb", "text", "textures");
    private static final int DEPTH = 6;  // of folders in one of those, as the loader goes
    // one copying or clearing at a time in this process: a launcher opened again while the last one's still works
    private static final Object DISK = new Object();

    private final App app;
    private final File files, root;
    volatile String copying;      // the mod's name, null when none is copied
    volatile long done, total;    // of its bytes
    volatile String note = "";    // what came of the last adding or removing
    volatile boolean bad;         // it failed
    volatile int changes;         // a page's list is old when this is another
    volatile String added = "";   // the mod the page chooses then
    private volatile boolean cancelled;

    private static final class Stop extends IOException {
        Stop(String why) {
            super(why);
        }
    }

    private static final class Doc {
        String id, path;
        boolean folder;
        long size;
    }

    GraphicsMods(App app, File files) {
        this.app = app;
        this.files = files;
        root = new File(files, "graphics");
        app.run(() -> {
            synchronized (DISK) {
                clear();
            }
        });
    }

    // ---------------------------------------------------------------- the mods there are
    /** in the loader's order: by name (strcmp), then what lies in files itself, as some mods' own instructions put it */
    List<Mod> list() {
        List<Mod> out = new ArrayList<>();
        for (File f : folders()) out.add(read(new Mod(f, f.getName(), false)));
        Mod hand = read(hand());
        if (!hand.files.isEmpty() || !hand.on) out.add(hand);  // off, its files may wait in the open folder (OpenFolder)
        return out;
    }

    private Mod hand() {
        return new Mod(files, Tr.t("Из папки files", "From the files folder"), true);
    }

    /** how the first start with it went, in the loader's words (PlayerFiles.h). One in the folder is on while it has this file. */
    private File mark(Mod m) {
        return m.hand ? new File(app.coopDir, "files.on") : new File(m.dir, ".on");
    }

    /** a path under Android/data/<package> of what the row «Из папки files» turns on and off */
    static boolean byHand(String path) {
        String[] p = path.toLowerCase(Locale.ROOT).split("/", 3);
        return p.length == 3 && p[0].equals("files") && FOLDERS.contains(p[1]);
    }

    private File[] folders() {
        File[] all = root.listFiles(f -> f.isDirectory() && !f.getName().startsWith("."));
        if (all == null) all = new File[0];
        Arrays.sort(all, (a, b) -> a.getName().compareTo(b.getName()));
        return all;
    }

    /**
     * After the game's last start: what it was started with for the first time and did not get to its world goes off, and
     * the page says so. True then. `players`: the player closed that game, the new ones are tried again.
     */
    boolean fellAtStart(boolean players) {
        List<Mod> all = new ArrayList<>(), fell = new ArrayList<>();
        for (File f : folders()) all.add(new Mod(f, f.getName(), false));
        all.add(hand());
        long crash = new File(files.getParentFile(), "aml_crashlog.txt").lastModified();
        for (Mod m : all) {
            File mark = mark(m);
            int start;
            try (FileInputStream in = new FileInputStream(mark)) {
                start = in.read();
            } catch (IOException e) {
                continue;  // off
            }
            // From the menu ('m') the world may have felt it, or the player left: before Android 11 only the crash tells
            boolean fault = !players && (start == 's' || crash > mark.lastModified());
            if (start != 's' && (start != 'm' || !fault)) continue;
            turn(m, false);
            if (fault) fell.add(m);
            else turn(m, true);
        }
        if (fell.isEmpty()) return false;
        added = fell.get(0).name;
        tell(fell.size() > 1
                 ? Tr.t("Игра с новыми модами не запустилась, поэтому они выключены. Включайте их по одному.",
                        "The game did not start with the new mods, so they are off. Turn them on one at a time.")
             : fell.get(0).hand
                 ? Tr.t("Игра не запустилась с файлами из папки files, поэтому они выключены.",
                        "The game did not start with the files from the files folder, so they are off.")
                 : Tr.f("Игра с модом «%s» не запустилась, поэтому он выключен.", "The game did not start with the mod \"%s\", so it is off.", added), true);
        return true;
    }

    int switchedOn() {
        int n = 0;
        for (Mod m : list()) if (m.on) ++n;
        return n;
    }

    /** the mod higher in the list whose files the game takes in place of the same ones of `m`, null without one */
    static Mod over(List<Mod> mods, Mod m) {
        for (Mod x : mods) {
            if (x == m || !m.on) break;
            if (x.on && !Collections.disjoint(x.files, m.files)) return x;
        }
        return null;
    }

    private Mod read(Mod m) {
        m.on = m.hand ? app.ini.getBool("files", "replace", true) : mark(m).exists();
        File[] in = m.dir.listFiles(File::isDirectory);
        if (in != null)
            for (File f : in)
                if (FOLDERS.contains(f.getName().toLowerCase(Locale.ROOT))) walk(m, f, f.getName().toLowerCase(Locale.ROOT));
        for (String f : m.files) {
            String[] p = f.split("/");  // texdb/gta3/gta3.txt, gta3.etc.dat: a set of textures, whole in one of the kinds
            if (p.length != 3 || !p[0].equals("texdb") || !p[2].startsWith(p[1] + ".") || !p[2].matches(".*\\.(txt|dat)")) continue;
            String kind = Arrays.asList("player", "playerhi", "menu").contains(p[1]) ? "pvr" : chip();
            String set = "texdb/" + p[1] + "/" + p[1] + ".";
            if (!kind.isEmpty() && !m.files.contains(set + kind + ".dat") && !m.files.contains(set + "rename.dat")) m.needs = "." + kind;
        }
        return m;
    }

    /** the kind of textures this phone takes: "dxt", "etc" or "pvr", as the game found it (the loader's SacoopPlayerRan); ""
     *  before its first start */
    private String chip() {
        try (FileInputStream in = new FileInputStream(new File(files, "coop/chip.txt"))) {
            String s = App.readAll(in).trim();
            return s.matches("dxt|etc|pvr") ? s : "";
        } catch (IOException e) {
            return "";
        }
    }

    /** what the loader takes: not the script, nothing hidden */
    private static void walk(Mod m, File f, String path) {
        File[] in = f.listFiles();
        if (in == null) {
            m.files.add(path);
            m.size += f.length();
        } else if (!path.equals("data/script")) {
            for (File x : in)
                if (!x.getName().startsWith(".")) walk(m, x, path + "/" + x.getName().toLowerCase(Locale.ROOT));
        }
    }

    static String weight(long n) {
        return n >= 1L << 30 ? MainPage.gb(n) : Math.max(1, n >> 20) + Tr.t(" МБ", " MB");
    }

    /** false: the phone's storage did not let it */
    boolean turn(Mod m, boolean on) {
        File mark = mark(m);
        if (m.hand) {
            //noinspection ResultOfMethodCallIgnored
            mark.delete();  // turned on again, it has a first start again
            app.ini.setBool("files", "replace", on);
            if (!app.ini.save()) return false;
            m.on = on;
            app.note("the files folder " + (on ? "on" : "off"));
            return true;
        }
        try {
            //noinspection ResultOfMethodCallIgnored
            if (on) mark.createNewFile();
            else mark.delete();
        } catch (IOException ignored) {
        }
        m.on = mark.exists();
        app.note("graphics mod " + m.name + (m.on ? " on" : " off"));
        return m.on == on;
    }

    void remove(Mod m) {
        // out of the list at once, off the phone in its own time
        boolean gone = m.dir.renameTo(new File(root, "." + System.nanoTime()));
        tell(gone ? Tr.f("Мод «%s» удалён.", "The mod \"%s\" has been removed.", m.name)
                  : Tr.f("Не удалось удалить «%s».", "Could not remove \"%s\".", m.name), !gone);
        app.note("graphics mod " + m.name + (gone ? " removed" : " not removed"));
        app.run(() -> {
            synchronized (DISK) {
                clear();
            }
        });
    }

    private void tell(String text, boolean bad) {
        this.bad = bad;
        note = text;
        ++changes;
        app.redraw();
    }

    /** everything with a dot: copied in part, or thrown away */
    private void clear() {
        File[] old = root.listFiles(f -> f.getName().startsWith("."));
        if (old != null) for (File f : old) delete(f);
    }

    private static void delete(File f) {
        File[] in = f.listFiles();
        if (in != null) for (File x : in) delete(x);
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }

    // ---------------------------------------------------------------- one more
    /** the folder the player showed */
    void add(Uri tree) {
        if (copying != null) return;
        copying = "";
        done = total = 0;
        cancelled = false;
        note = "";
        app.run(() -> {
            synchronized (DISK) {
                try {
                    String name = added = copy(tree);
                    tell(Tr.f("Мод «%s» добавлен и включён.", "The mod \"%s\" has been added and turned on.", name), false);
                    app.note("graphics mod " + name + " added, " + (total >> 20) + " MB");
                } catch (Exception e) {
                    clear();
                    String why = e instanceof Stop ? e.getMessage()
                                                   : Tr.t("Не удалось скопировать мод: ", "Could not copy the mod: ") + e.getMessage();
                    tell(why, !cancelled);
                    app.note("graphics mod not added: " + (e instanceof Stop ? why : e));
                } finally {
                    copying = null;
                    app.redraw();
                }
            }
        });
        app.redraw();
    }

    void cancel() {
        cancelled = true;
    }

    private String copy(Uri tree) throws IOException {
        ContentResolver cr = app.activity.getContentResolver();
        String top = DocumentsContract.getTreeDocumentId(tree);
        List<Doc> todo = new ArrayList<>();
        for (Doc d : modFolders(cr, tree, top)) collect(cr, tree, d, 0, todo);
        if (todo.isEmpty()) throw new Stop(Tr.t("В этой папке нет файлов игры. Выберите папку, где лежит texdb, models или data.", "There are no game files in this folder. Choose the folder with texdb, models or data in it."));
        String name = freeName(displayName(cr, tree, top));
        copying = name;
        long all = 0;
        for (Doc d : todo) all += d.size;
        total = all;
        File to = new File(root, ".new");
        delete(to);
        if (!to.mkdirs()) throw new IOException(to.getName());
        long free = root.getUsableSpace();
        if (free < all + (64 << 20))
            throw new Stop(Tr.f("Не хватает места. Мод занимает %s, а свободно %s.", "Not enough space. The mod takes %s, but only %s is free.",
                                weight(all), weight(free)));
        long shown = 0;
        byte[] buf = new byte[1 << 18];
        for (Doc d : todo) {
            File f = new File(to, d.path);
            File dir = f.getParentFile();
            if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException(d.path);
            long size = 0;
            try (InputStream in = cr.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, d.id));
                 FileOutputStream out = new FileOutputStream(f)) {
                if (in == null) throw new FileNotFoundException(d.path);
                for (int n; (n = in.read(buf)) > 0; ) {
                    if (cancelled) throw new Stop(Tr.t("Копирование отменено.", "Copying has been cancelled."));
                    out.write(buf, 0, n);
                    size += n;
                    done += n;
                    if (System.currentTimeMillis() - shown > 200) {
                        shown = System.currentTimeMillis();
                        app.redraw();
                    }
                }
            }
            if (d.size > 0 && size != d.size) throw new IOException(d.path);
            if (d.path.toLowerCase(Locale.ROOT).endsWith(".img") && !whole(f))
                throw new Stop(Tr.f("Файл %s повреждён. Скачайте и распакуйте мод ещё раз.", "The file %s is damaged. Download and unpack the mod again.",
                                    d.path));
        }
        if (!new File(to, ".on").createNewFile() || !to.renameTo(new File(root, name))) throw new IOException(name);
        return name;
    }

    /** An archive of models as the game has them, to its last file. One cut short (the phone ran out of space while the mod
     *  was unpacked) would fell the game much later, when it asks for a model past the end. */
    static boolean whole(File f) throws IOException {
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(new FileInputStream(f), 1 << 16))) {
            if (in.readInt() != 0x56455232) return false;  // "VER2"
            long end = 0;
            byte[] name = new byte[24];
            for (int n = Integer.reverseBytes(in.readInt()); n > 0; --n) {
                long at = Integer.reverseBytes(in.readInt()) & 0xFFFFFFFFL;
                int size = Short.reverseBytes(in.readShort()) & 0xFFFF, inArchive = Short.reverseBytes(in.readShort()) & 0xFFFF;
                in.readFully(name);
                end = Math.max(end, at + (inArchive != 0 ? inArchive : size));
            }
            return end * 2048 - f.length() < 2048;  // in sectors of 2048; some tools leave the last one short
        } catch (EOFException e) {
            return false;
        }
    }

    /** the game's folders of the mod: in the folder shown or in one inside it (an archive's own folder, "Main Files") */
    private List<Doc> modFolders(ContentResolver cr, Uri tree, String top) throws IOException {
        List<Doc> level = new ArrayList<>(), found = new ArrayList<>();
        Doc first = new Doc();
        first.id = top;
        level.add(first);
        int asked = 0;
        for (int depth = 0; depth < 4 && found.isEmpty(); ++depth) {
            List<Doc> next = new ArrayList<>();
            int mods = 0;
            for (Doc d : level) {
                if (++asked > 300) break;  // the whole memory shown: the folder of a mod is not so far in
                boolean here = false;
                for (Doc c : children(cr, tree, d.id)) {
                    if (!c.folder) continue;
                    if (FOLDERS.contains(c.path.toLowerCase(Locale.ROOT))) {
                        found.add(c);
                        here = true;
                    } else {
                        next.add(c);
                    }
                }
                if (here) ++mods;
            }
            if (mods > 1) throw new Stop(Tr.t("В этой папке несколько модов. Выберите папку одного из них.",
                                              "There are several mods in this folder. Choose the folder of one of them."));
            level = next;
        }
        return found;
    }

    private void collect(ContentResolver cr, Uri tree, Doc folder, int depth, List<Doc> out) throws IOException {
        if (cancelled) throw new Stop(Tr.t("Копирование отменено.", "Copying has been cancelled."));
        if (folder.path.equalsIgnoreCase("data/script")) return;  // the loader leaves it: the mod needs the game's own script
        for (Doc d : children(cr, tree, folder.id)) {
            d.path = folder.path + "/" + d.path;
            if (!d.folder) out.add(d);
            else if (depth + 1 < DEPTH) collect(cr, tree, d, depth + 1, out);
        }
    }

    /** what lies in a folder of the picker's; the names come from another app: none that leads elsewhere */
    private static List<Doc> children(ContentResolver cr, Uri tree, String id) throws IOException {
        List<Doc> out = new ArrayList<>();
        String[] ask = {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE};
        try (Cursor c = cr.query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, id), ask, null, null)) {
            if (c == null) throw new IOException(Tr.t("папка не открылась", "the folder did not open"));
            while (c.moveToNext()) {
                Doc d = new Doc();
                d.id = c.getString(0);
                d.path = c.getString(1);
                if (d.id == null || d.path == null || d.path.isEmpty() || d.path.startsWith(".") || d.path.matches(".*[/\\\\\\x00].*")) continue;
                d.folder = Document.MIME_TYPE_DIR.equals(c.getString(2));
                d.size = c.isNull(3) ? 0 : c.getLong(3);
                out.add(d);
            }
        }
        return out;
    }

    private static String displayName(ContentResolver cr, Uri tree, String id) {
        try (Cursor c = cr.query(DocumentsContract.buildDocumentUriUsingTree(tree, id), new String[] {Document.COLUMN_DISPLAY_NAME}, null,
                                 null)) {
            return c != null && c.moveToFirst() && c.getString(0) != null ? c.getString(0) : "";
        }
    }

    /** a name for the mod's own folder: of the shown one, without what a file system may refuse, and not taken yet */
    private String freeName(String shown) {
        String name = shown.replaceAll("[^\\p{L}\\p{N} ._()-]", " ").trim().replaceAll("^\\.+", "");
        if (name.length() > 40) name = name.substring(0, 40);
        name = name.trim();
        if (name.isEmpty()) name = Tr.t("Мод", "Mod");
        String free = name;
        for (int i = 2; new File(root, free).exists(); ++i) free = name + " " + i;
        return free;
    }
}
