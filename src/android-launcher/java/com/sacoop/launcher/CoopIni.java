package com.sacoop.launcher;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * An ini file of the mod (coop.ini in Android/data/<package>/files/coop) read and written as its lines: the player's
 * comments and the keys of later versions stay, as with the mod's own Ini.
 */
final class CoopIni {
    private final File file;
    private final List<String> lines = new ArrayList<>();

    CoopIni(File file) {
        this.file = file;
        load();
    }

    void load() {
        lines.clear();
        if (!file.isFile()) return;
        try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(file), StandardCharsets.UTF_8))) {
            for (String l; (l = r.readLine()) != null; ) lines.add(l);
        } catch (IOException ignored) {
            lines.clear();
        }
        if (!lines.isEmpty() && lines.get(0).startsWith("﻿")) lines.set(0, lines.get(0).substring(1));
    }

    private static String sectionOf(String line) {
        String t = line.trim();
        return t.startsWith("[") && t.endsWith("]") ? t.substring(1, t.length() - 1).trim().toLowerCase(Locale.ROOT) : null;
    }

    private static String keyOf(String line) {
        String t = line.trim();
        if (t.isEmpty() || t.startsWith(";") || t.startsWith("#")) return null;
        int eq = t.indexOf('=');
        return eq > 0 ? t.substring(0, eq).trim().toLowerCase(Locale.ROOT) : null;
    }

    /** the line of key in section, or -1; at[0] gets the last line of the section (or -1 when there is none) */
    private int find(String section, String key, int[] at) {
        String want = section.toLowerCase(Locale.ROOT), k = key.toLowerCase(Locale.ROOT);
        String cur = null;
        at[0] = -1;
        for (int i = 0; i < lines.size(); ++i) {
            String s = sectionOf(lines.get(i));
            if (s != null) {
                cur = s;
                if (cur.equals(want)) at[0] = i;
                continue;
            }
            if (want.equals(cur)) {
                if (!lines.get(i).trim().isEmpty()) at[0] = i;
                if (k.equals(keyOf(lines.get(i)))) return i;
            }
        }
        return -1;
    }

    String get(String section, String key, String def) {
        int i = find(section, key, new int[1]);
        if (i < 0) return def;
        String l = lines.get(i);
        String v = l.substring(l.indexOf('=') + 1).trim();
        int c = v.indexOf(" ;");
        return c >= 0 ? v.substring(0, c).trim() : v;
    }

    boolean getBool(String section, String key, boolean def) {
        String v = get(section, key, null);
        if (v == null || v.isEmpty()) return def;
        v = v.toLowerCase(Locale.ROOT);
        return v.equals("1") || v.equals("true") || v.equals("yes") || v.equals("on");
    }

    int getInt(String section, String key, int def) {
        try {
            return Integer.parseInt(get(section, key, "").trim());
        } catch (NumberFormatException e) {
            return def;
        }
    }

    float getFloat(String section, String key, float def) {
        try {
            return Float.parseFloat(get(section, key, "").trim());
        } catch (NumberFormatException e) {
            return def;
        }
    }

    void set(String section, String key, String value) {
        // a line break in a value would start a key of its own in the mod's reading (the security check of 09.12)
        StringBuilder clean = new StringBuilder();
        for (int i = 0; i < value.length(); ++i)
            if (value.charAt(i) >= ' ') clean.append(value.charAt(i));
        String line = key + " = " + clean;
        int[] last = new int[1];
        int i = find(section, key, last);
        if (i >= 0) {
            lines.set(i, line);
        } else if (last[0] >= 0) {
            lines.add(last[0] + 1, line);
        } else {
            if (!lines.isEmpty() && !lines.get(lines.size() - 1).trim().isEmpty()) lines.add("");
            lines.add("[" + section + "]");
            lines.add(line);
        }
    }

    void setBool(String section, String key, boolean v) {
        set(section, key, v ? "1" : "0");
    }

    boolean save() {
        File dir = file.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) return false;
        File tmp = new File(file.getPath() + ".tmp");
        try (Writer w = new OutputStreamWriter(new FileOutputStream(tmp), StandardCharsets.UTF_8)) {
            for (String l : lines) w.write(l + "\r\n");
        } catch (IOException e) {
            return false;
        }
        return tmp.renameTo(file) || (file.delete() && tmp.renameTo(file));
    }
}
