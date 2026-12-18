package com.sacoop.launcher;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * The game's data as the small APK's launcher gets it (tools/android_patch.py --slim): data.list names the archives
 * ("bundles") of a release, each with its size, SHA-256, address and the files in it; an archive's name holds a hash
 * of its files, so an archive of unchanged files is the same one and is not downloaded again. The files go under
 * packs/game/assets, where the loader and the mod find them. Plain Java, checked on a PC too
 * (E:/GTA COOP Tests/unit/BundlesTest.java).
 *
 * <pre>
 * game 2.11.311
 * bundle texdb-1-0123456789ab 419430400 &lt;sha256&gt; https://github.com/.../texdb-1-0123456789ab.zip
 * file 283541504 game/assets/texdb/gta3.img
 * ...
 * </pre>
 */
final class Bundles {
    static final class Item {
        final String path;
        final long size;

        Item(String path, long size) {
            this.path = path;
            this.size = size;
        }
    }

    static final class Bundle {
        String name, sha256, url;
        long size;
        final List<Item> files = new ArrayList<>();

        long unpacked() {
            long n = 0;
            for (Item i : files) n += i.size;
            return n;
        }
    }

    static final class Listing {
        String game = "";
        final List<Bundle> bundles = new ArrayList<>();
    }

    /** data.list checked: only this repository's addresses, paths inside packs/game, plain names */
    static Listing parse(String text, String urlPrefix) throws IOException {
        Listing l = new Listing();
        Bundle cur = null;
        Set<String> paths = new HashSet<>();
        for (String raw : text.split("\n")) {
            String line = raw.trim();
            if (line.isEmpty() || line.startsWith("#")) continue;
            String[] f = line.split(" ", line.startsWith("file ") ? 3 : 6);
            try {
                switch (f[0]) {
                    case "game":
                        l.game = f[1];
                        break;
                    case "bundle": {
                        cur = new Bundle();
                        cur.name = f[1];
                        cur.size = Long.parseLong(f[2]);
                        cur.sha256 = f[3].toLowerCase(Locale.ROOT);
                        cur.url = f[4];
                        if (!cur.name.matches("[a-z0-9.-]{1,80}") || cur.size <= 0 || !cur.sha256.matches("[0-9a-f]{64}")
                            || !cur.url.startsWith(urlPrefix))
                            throw new IOException("bad bundle " + cur.name);
                        l.bundles.add(cur);
                        break;
                    }
                    case "file": {
                        Item i = new Item(f[2], Long.parseLong(f[1]));
                        if (cur == null || i.size < 0 || !i.path.startsWith("game/assets/") || i.path.contains("..") || i.path.contains("\\")
                            || i.path.contains("//") || i.path.endsWith("/") || !paths.add(i.path.toLowerCase(Locale.ROOT)))
                            throw new IOException("bad file " + f[2]);
                        cur.files.add(i);
                        break;
                    }
                    default:
                        break;  // a later version's line
                }
            } catch (ArrayIndexOutOfBoundsException | NumberFormatException e) {
                throw new IOException("bad line " + line);
            }
        }
        for (Bundle b : l.bundles)
            if (b.files.isEmpty()) throw new IOException("an empty bundle " + b.name);
        if (l.bundles.isEmpty()) throw new IOException("no bundles");
        return l;
    }

    private static File mark(File root, Bundle b) {
        return new File(root, b.name + ".ok");
    }

    /** every file of the archive is here, unpacked from an archive with this hash */
    static boolean present(File root, Bundle b) {
        File ok = mark(root, b);
        if (!ok.isFile()) return false;
        try (InputStream in = new FileInputStream(ok)) {
            byte[] buf = new byte[64];
            int n = in.read(buf);
            if (n != 64 || !new String(buf, StandardCharsets.US_ASCII).equals(b.sha256)) return false;
        } catch (IOException e) {
            return false;
        }
        for (Item i : b.files) {
            File f = new File(root, i.path);
            if (!f.isFile() || f.length() != i.size) return false;
        }
        return true;
    }

    /** the checked archive into its files: only the ones the list names, at their sizes; then the mark */
    static void unpack(File zip, File root, Bundle b) throws IOException {
        Map<String, Item> want = new HashMap<>();
        for (Item i : b.files) want.put(i.path, i);
        try (ZipFile z = new ZipFile(zip)) {
            byte[] buf = new byte[1 << 18];
            for (Enumeration<? extends ZipEntry> e = z.entries(); e.hasMoreElements(); ) {
                ZipEntry entry = e.nextElement();
                if (entry.isDirectory()) continue;
                Item i = want.remove(entry.getName());
                if (i == null || entry.getSize() != i.size) throw new IOException("not in the list: " + entry.getName());
                File out = new File(root, i.path), tmp = new File(root, i.path + ".part");
                File dir = out.getParentFile();
                if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("no folder " + dir);
                long total = 0;
                try (InputStream in = z.getInputStream(entry); OutputStream o = new FileOutputStream(tmp)) {
                    for (int n; (n = in.read(buf)) > 0; ) {
                        total += n;
                        if (total > i.size) throw new IOException("longer than the list: " + i.path);
                        o.write(buf, 0, n);
                    }
                }
                if (total != i.size) throw new IOException("shorter than the list: " + i.path);
                if (out.exists() && !out.delete()) throw new IOException("not replaced: " + i.path);
                if (!tmp.renameTo(out)) throw new IOException("not renamed: " + i.path);
            }
        }
        if (!want.isEmpty()) throw new IOException("not in the archive: " + want.keySet().iterator().next());
        File ok = mark(root, b);
        try (OutputStream o = new FileOutputStream(ok)) {
            o.write(b.sha256.getBytes(StandardCharsets.US_ASCII));
        }
    }

    /** files no archive of the list has any more (an updated skin pack): their count; the marks of old archives too */
    static int prune(File root, Listing l) {
        Set<String> keep = new HashSet<>(), names = new HashSet<>();
        for (Bundle b : l.bundles) {
            names.add(b.name + ".ok");
            for (Item i : b.files) keep.add(i.path.toLowerCase(Locale.ROOT));
        }
        File[] top = root.listFiles();
        int gone = 0;
        if (top != null)
            for (File f : top)
                if (f.isFile() && f.getName().endsWith(".ok") && !names.contains(f.getName()) && f.delete()) ++gone;
        return gone + prune(root, new File(root, "game"), keep);
    }

    private static int prune(File root, File dir, Set<String> keep) {
        File[] list = dir.listFiles();
        if (list == null) return 0;
        int gone = 0;
        for (File f : list) {
            if (f.isDirectory()) {
                gone += prune(root, f, keep);
                continue;
            }
            String rel = f.getPath().substring(root.getPath().length() + 1).replace('\\', '/').toLowerCase(Locale.ROOT);
            if (!keep.contains(rel) && f.delete()) ++gone;
        }
        return gone;
    }

    static String sha256(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[1 << 18];
            for (int n; (n = in.read(buf)) > 0; ) md.update(buf, 0, n);
            StringBuilder s = new StringBuilder();
            for (byte x : md.digest()) s.append(String.format(Locale.ROOT, "%02x", x & 0xFF));
            return s.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }

    private Bundles() {}
}
