package com.sacoop.launcher;

import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.provider.MediaStore;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * «Собрать логи»: the mod's logs in one archive in the phone's Downloads, then the share sheet (Telegram), and what
 * there is of the game's crashes: AML's crash log and Android's own reports (Exits). coop.ini stays out: it holds the
 * password. Invite codes are not in the logs (the mod never writes them).
 */
final class Logs {
    /** the files that go: the mod's logs and its server's, AML's crash log (the app's folder itself, over "files") */
    static List<File> collect(File coopDir) {
        List<File> out = new ArrayList<>();
        add(out, coopDir, 0);
        File dir = coopDir.getParentFile();
        for (int up = 0; up < 2 && dir != null; ++up, dir = dir.getParentFile()) {
            File[] top = dir.listFiles();
            if (top == null) continue;
            for (File f : top) {
                String n = f.getName().toLowerCase(Locale.ROOT);
                // the loader's own log tells which mods of the player's it put ours in place of (15.12: no way to know)
                if (f.isFile() && (n.startsWith("aml") || n.equals("sacoop-loader.log")) && f.length() < (8 << 20)) out.add(f);
            }
        }
        return out;
    }

    private static void add(List<File> out, File dir, int depth) {
        File[] list = dir.listFiles();
        if (list == null) return;
        for (File f : list) {
            String n = f.getName().toLowerCase(Locale.ROOT);
            if (f.isDirectory() && depth < 1 && !n.equals("skins") && !n.equals("voices")) add(out, f, depth + 1);
            else if (f.isFile() && (n.endsWith(".log") || n.endsWith(".txt")) && !n.startsWith("test_") && f.length() < (16 << 20)) out.add(f);
        }
    }

    /** the archive's content address (Android 10 and newer), else null with its folder named; nothing named: no logs yet */
    static Uri save(App app, String[] shownWhere) throws IOException {
        List<File> files = collect(app.coopDir);
        if (files.isEmpty()) return null;
        String name = "SA-COOP logs " + new SimpleDateFormat("yyyy-MM-dd HH-mm", Locale.ROOT).format(new Date()) + ".zip";
        if (Build.VERSION.SDK_INT >= 29) {
            ContentResolver cr = app.activity.getContentResolver();
            ContentValues v = new ContentValues();
            v.put(MediaStore.Downloads.DISPLAY_NAME, name);
            v.put(MediaStore.Downloads.MIME_TYPE, "application/zip");
            v.put(MediaStore.Downloads.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS);
            Uri uri = cr.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, v);
            if (uri == null) throw new IOException("no place in Downloads");
            try (OutputStream o = cr.openOutputStream(uri)) {
                if (o == null) throw new IOException("Downloads would not open");
                zip(app, files, app.coopDir.getParentFile(), o);
            }
            shownWhere[0] = Tr.t("«Загрузках»", "Downloads");
            return uri;
        }
        // Android 9 has no Downloads for apps without a permission the game does not ask: the app's own folder
        File out = new File(app.coopDir, name);
        try (OutputStream o = new FileOutputStream(out)) {
            zip(app, files, app.coopDir.getParentFile(), o);
        }
        shownWhere[0] = "Android/data/" + app.activity.getPackageName() + "/files/coop";
        return null;
    }

    private static void zip(App app, List<File> files, File base, OutputStream o) throws IOException {
        try (ZipOutputStream z = new ZipOutputStream(o)) {
            if (Build.VERSION.SDK_INT >= 30) Exits.into(z, app.activity);
            modsList(z, base);
            byte[] buf = new byte[1 << 16];
            for (File f : files) {
                String rel = base != null && f.getPath().startsWith(base.getPath()) ? f.getPath().substring(base.getPath().length() + 1) : f.getName();
                z.putNextEntry(new ZipEntry(rel.replace('\\', '/')));
                try (InputStream in = new FileInputStream(f)) {
                    for (int n; (n = in.read(buf)) > 0; ) z.write(buf, 0, n);
                }
                z.closeEntry();
            }
        }
    }

    /** the names and sizes in AML's mods folder (Android/data/<package>/mods): which mods the player has, not their files */
    private static void modsList(ZipOutputStream z, File files) throws IOException {
        File[] list = files != null && files.getParentFile() != null ? new File(files.getParentFile(), "mods").listFiles() : null;
        if (list == null) return;
        StringBuilder s = new StringBuilder();
        for (File f : list) s.append(f.getName()).append(f.isDirectory() ? "/" : "\t" + f.length()).append('\n');
        File[] scripts = new File(files.getParentFile(), "cleo").listFiles();
        if (scripts != null) for (File f : scripts) s.append("cleo/").append(f.getName()).append('\t').append(f.length()).append('\n');
        z.putNextEntry(new ZipEntry("mods.txt"));
        z.write(s.toString().getBytes(java.nio.charset.StandardCharsets.UTF_8));
        z.closeEntry();
    }

    static void share(App app, Uri uri) {
        Intent send = new Intent(Intent.ACTION_SEND);
        send.setType("application/zip");
        send.putExtra(Intent.EXTRA_STREAM, uri);
        send.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        try {
            app.activity.startActivity(Intent.createChooser(send, Tr.t("Отправить логи", "Send the logs")));
        } catch (Exception ignored) {
        }
    }

    private Logs() {}
}
