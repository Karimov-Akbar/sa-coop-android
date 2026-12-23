package com.sacoop.launcher;

import java.util.Collections;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * The launcher's languages: [player] language of coop.ini, the same the mod's own windows read. Russian and English stand
 * in the code where a text is used, the others are found by the English one in Texts, which tools/build_launcher.py makes
 * of the mod's tables; a text that is not there shows in English.
 */
final class Tr {
    /** in the mod's order (common/lib/i18n), each named as its speakers write it */
    static final String[] CODES = {"ru", "en", "pt", "es", "zh", "id", "pl", "de", "uk", "tr", "fr"};
    static final String[] NAMES = {"Русский", "English", "Português", "Español", "中文", "Indonesia", "Polski", "Deutsch", "Українська", "Türkçe", "Français"};

    static String lang = "en";
    private static Map<String, String> own = Collections.emptyMap();

    /** by its code, no matter the case; one the launcher does not know: English */
    static void use(String code) {
        String c = code.toLowerCase(Locale.ROOT);
        if (c.equals("in")) c = "id";  // Indonesian's old code, Java's before Android 14
        boolean known = false;
        for (String k : CODES) known |= k.equals(c);
        lang = known ? c : "en";
        Map<String, String> m = new HashMap<>();
        String[] rows = Texts.of(lang);
        for (int i = 0; i + 1 < rows.length; i += 2) m.put(rows[i], rows[i + 1]);
        own = m;
    }

    static String name(String code) {
        for (int i = 0; i < CODES.length; ++i) if (CODES[i].equals(code)) return NAMES[i];
        return code.equals("it") ? "Italiano" : code;  // the list of open games has it, the texts have not
    }

    static String next() {
        for (int i = 0; i < CODES.length; ++i) if (CODES[i].equals(lang)) return CODES[(i + 1) % CODES.length];
        return CODES[1];
    }

    static boolean russian() {
        return lang.equals("ru");
    }

    /** for dates, numbers and capital letters (the Turkish i has a capital of its own) */
    static Locale locale() {
        return new Locale(lang);
    }

    static String t(String ru, String en) {
        if (russian()) return ru;
        String s = own.get(en);
        return s != null ? s : en;
    }

    /** a text with %s and %d in it */
    static String f(String ru, String en, Object... args) {
        return String.format(Locale.ROOT, t(ru, en), args);
    }

    private Tr() {}
}
