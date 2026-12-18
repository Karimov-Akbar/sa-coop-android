package com.sacoop.launcher;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Calendar;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * The game's saves of slots 1-8 (files/GTASAsfN.b) and the copies of them made before each hosted game, as the PC
 * launcher's (entities/saves). The menu's resume point (slot 10) is not among them, as in the mod's shared/game/Saves.
 */
final class Saves {
    static final class Slot {
        final int number;
        boolean exists;
        long time;
        String title = "";  // the last story mission passed, English as in the list of open games

        Slot(int number) {
            this.number = number;
        }
    }

    static final class Copy {
        final File folder, file;
        final long time;  // of the save it was made from

        Copy(File folder, File file, long time) {
            this.folder = folder;
            this.file = file;
            this.time = time;
        }
    }

    private static final int KEPT = 10;

    private static String name(int slot) {
        return "GTASAsf" + slot + ".b";
    }

    static List<Slot> list(File files) {
        List<Slot> out = new ArrayList<>();
        for (int n = 1; n <= 8; ++n) {
            Slot s = new Slot(n);
            File f = new File(files, name(n));
            byte[] head = new byte[25];
            if (f.length() > 0x200 && readHead(f, head) && new String(head, 0, 5, java.nio.charset.StandardCharsets.US_ASCII).equals("BLOCK")) {
                s.exists = true;
                s.time = f.lastModified();
                s.title = title(head);
            }
            out.add(s);
        }
        return out;
    }

    private static boolean readHead(File f, byte[] head) {
        try (InputStream in = new FileInputStream(f)) {
            int at = 0;
            for (int n; at < head.length && (n = in.read(head, at, head.length - at)) > 0; ) at += n;
            return at == head.length;
        } catch (IOException e) {
            return false;
        }
    }

    /** a phone's save is named by the GXT key of the last story mission passed: eight 16-bit letters after "BLOCK" and the version */
    private static String title(byte[] head) {
        StringBuilder key = new StringBuilder();
        for (int i = 9; i + 1 < head.length; i += 2) {
            int c = (head[i] & 0xFF) | (head[i + 1] & 0xFF) << 8;
            if (c == 0) break;
            if (c < 0x21 || c > 0x7E) return "";
            key.append((char) c);
        }
        return Native.OK && key.length() > 0 ? Native.missionTitle(key.toString()) : "";
    }

    /** the number of the newest one, -1 (a new game) without any: the mod's own choice (NewestOwn) */
    static int newest(List<Slot> list) {
        int best = -1;
        long time = 0;
        for (Slot s : list)
            if (s.exists && s.time > time) {
                best = s.number;
                time = s.time;
            }
        return best;
    }

    /** "Wrong Side of the Tracks, сегодня в 02:14. ", "" for a new game */
    static String about(int slot, List<Slot> list) {
        if (slot < 1) return "";
        Slot s = list.get(slot - 1);
        return (s.title.isEmpty() ? "" : s.title + ", ") + when(s.time) + ". ";
    }

    /** "сегодня в 02:14", "12 декабря в 02:14" */
    static String when(long time) {
        Calendar t = Calendar.getInstance(), now = Calendar.getInstance();
        t.setTimeInMillis(time);
        String clock = new SimpleDateFormat("HH:mm", Locale.ROOT).format(new Date(time));
        if (t.get(Calendar.YEAR) == now.get(Calendar.YEAR) && t.get(Calendar.DAY_OF_YEAR) == now.get(Calendar.DAY_OF_YEAR))
            return Tr.t("сегодня в ", "today at ") + clock;
        return new SimpleDateFormat("d MMMM", new Locale(Tr.en ? "en" : "ru")).format(new Date(time)) + Tr.t(" в ", " at ") + clock;
    }

    // ---------------------------------------------------------------- the copies
    private static File root(File coop) {
        return new File(coop, "backups");
    }

    /** what the mod wrote beside a save: the other players' copies in it, taken out after its load (app/patches of the mod) */
    private static File copiesNote(File coop, int slot) {
        return new File(coop, "copies_" + name(slot) + ".txt");
    }

    /**
     * The saves as they are now, in coop/backups/<time>: the last ten folders are kept. A copy's name holds its save's
     * time (GTASAsf3@1765500000000.b): a file's own time may not be kept by the phone's storage.
     */
    static void backup(File files, File coop) {
        File dir = new File(root(coop), new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()));
        boolean any = false;
        for (Slot s : list(files)) {
            if (!s.exists || !copy(new File(files, name(s.number)), new File(dir, "GTASAsf" + s.number + "@" + s.time + ".b"))) continue;
            any = true;
            File note = copiesNote(coop, s.number);
            if (note.isFile()) copy(note, new File(dir, note.getName()));
        }
        List<File> all = folders(coop);
        for (int i = any ? KEPT : 0; i < all.size() && (any || all.get(i).equals(dir)); ++i) remove(all.get(i));
    }

    /** the copies' folders, the newest first */
    private static List<File> folders(File coop) {
        File[] list = root(coop).listFiles((d, n) -> n.matches("\\d{8}-\\d{6}"));
        List<File> out = list == null ? new ArrayList<>() : new ArrayList<>(Arrays.asList(list));
        out.sort((a, b) -> b.getName().compareTo(a.getName()));
        return out;
    }

    /** the slot's earlier states, the newest first, each once; not the one that is in the slot now */
    static List<Copy> versions(File files, File coop, int slot) {
        List<Copy> out = new ArrayList<>();
        List<Long> seen = new ArrayList<>();
        seen.add(new File(files, name(slot)).lastModified());
        for (File dir : folders(coop)) {
            File[] list = dir.listFiles((d, n) -> n.matches("GTASAsf" + slot + "@\\d{1,15}\\.b"));
            if (list == null || list.length == 0) continue;
            String n = list[0].getName();
            long time = Long.parseLong(n.substring(n.indexOf('@') + 1, n.length() - 2));
            if (seen.contains(time)) continue;
            seen.add(time);
            out.add(new Copy(dir, list[0], time));
        }
        return out;
    }

    /** a copy back into its slot; what the slot holds now goes among the copies first */
    static boolean restore(File files, File coop, int slot, Copy c) {
        File note = copiesNote(coop, slot), noteCopy = new File(c.folder, note.getName());
        // the copy read before the backup: with ten folders there the oldest one goes, which may be this
        File tmp = new File(files, name(slot) + ".restored");
        if (!copy(c.file, tmp)) return false;
        File noteTmp = new File(coop, note.getName() + ".restored");
        boolean hasNote = noteCopy.isFile() && copy(noteCopy, noteTmp);
        backup(files, coop);
        if (!move(tmp, new File(files, name(slot)))) return false;
        //noinspection ResultOfMethodCallIgnored
        new File(files, name(slot)).setLastModified(c.time);
        if (hasNote) move(noteTmp, note);
        else //noinspection ResultOfMethodCallIgnored
            note.delete();
        return true;
    }

    private static boolean move(File from, File to) {
        return from.renameTo(to) || (to.delete() && from.renameTo(to));
    }

    private static boolean copy(File from, File to) {
        File dir = to.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) return false;
        try (InputStream in = new FileInputStream(from); OutputStream out = new FileOutputStream(to)) {
            byte[] buf = new byte[1 << 16];
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            return true;
        } catch (IOException e) {
            //noinspection ResultOfMethodCallIgnored
            to.delete();
            return false;
        }
    }

    private static void remove(File dir) {
        File[] list = dir.listFiles();
        if (list != null)
            for (File f : list) //noinspection ResultOfMethodCallIgnored
                f.delete();
        //noinspection ResultOfMethodCallIgnored
        dir.delete();
    }

    private Saves() {}
}
