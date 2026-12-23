package com.sacoop.launcher;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** The port's releases on GitHub: «Что нового» of the main page, the page of updates, the mod's own update. */
final class Releases {
    static final String REPO = "Karimov-Akbar/sa-coop-android";
    // files are taken from the repository's own releases only: a list read from elsewhere could name any address (09.12)
    static final String ASSETS = "https://github.com/" + REPO + "/releases/download/";
    static final String LATEST = "https://github.com/" + REPO + "/releases/latest/download/";  // the newest one's files

    // GitHub's list, and the repository's feed for when it refuses: it takes 60 questions an hour from one address, and the
    // players behind an operator or a VPN share theirs (16.12). The feed has no such limit, and the last ten releases
    static final String API = "https://api.github.com/repos/" + REPO + "/releases?per_page=30";
    static final String FEED = "https://github.com/" + REPO + "/releases.atom";

    private static final Pattern TAG = Pattern.compile("v?(\\d{1,5}(?:\\.\\d{1,5})+)"), DATE = Pattern.compile("(\\d{4}-\\d{2}-\\d{2}).*"),
                                 HEADING = Pattern.compile("#{1,6}\\s+(\\S.*)"), ITEM = Pattern.compile("[-*+]\\s+(\\S.*)"),
                                 RUSSIAN = Pattern.compile("[а-яёА-ЯЁ]");
    private static final int MOST = 20000;  // letters of a text read: the longest release of the mod has 10 thousand

    static final class Section {
        String title = "";
        final List<String> items = new ArrayList<>();
    }

    static final class Release {
        String version = "", date = "", url = "";
        final List<Section> ru = new ArrayList<>(), en = new ArrayList<>();

        /** the text in the launcher's language, in the other when it has none in this one */
        List<Section> sections() {
            List<Section> own = Tr.russian() ? ru : en;
            return !own.isEmpty() ? own : Tr.russian() ? en : ru;
        }
    }

    /** GitHub's answer to /repos/.../releases: the published versions, newest first; tags that are none (the game's data,
     *  the testers' builds) are left out */
    static List<Release> parse(String json) throws JSONException {
        List<Release> out = new ArrayList<>();
        JSONArray all = new JSONArray(json);
        for (int i = 0; i < all.length() && out.size() < 30; ++i) {
            JSONObject r = all.getJSONObject(i);
            String tag = r.optString("tag_name");
            Matcher version = TAG.matcher(tag), date = DATE.matcher(r.optString("published_at"));
            if (r.optBoolean("draft") || r.optBoolean("prerelease") || !version.matches() || !date.matches()) continue;
            Release rel = new Release();
            rel.version = version.group(1);
            rel.date = date.group(1);
            rel.url = "https://github.com/" + REPO + "/releases/tag/" + tag;
            read(rel, r.optString("body"));
            out.add(rel);
        }
        out.sort((a, b) -> compare(b.version, a.version));
        return out;
    }

    /**
     * The feed as GitHub's list would be, for parse and for keeping. `kept` is the last answer, null without one: the dates
     * come from it (the feed has a release's last change, 07.12 for 0.3.5 of 04.12), and the releases the feed leaves out.
     */
    static String fromFeed(String xml, String kept) throws JSONException {
        JSONArray out = new JSONArray(), old = kept != null ? new JSONArray(kept) : new JSONArray();
        Set<String> tags = new HashSet<>();
        for (String entry : xml.split("<entry>")) {
            String tag = between(entry, "/releases/tag/", "\"");
            if (!TAG.matcher(tag).matches() || !tags.add(tag)) continue;
            JSONObject r = new JSONObject();
            r.put("tag_name", tag);
            r.put("published_at", between(entry, "<updated>", "<"));
            for (int i = 0; i < old.length(); ++i)
                if (old.getJSONObject(i).optString("tag_name").equals(tag)) r.put("published_at", old.getJSONObject(i).optString("published_at"));
            r.put("body", fromHtml(between(entry, "<content type=\"html\">", "</content>")));
            out.put(r);
        }
        if (tags.isEmpty()) throw new JSONException("no releases in the feed");
        for (int i = 0; i < old.length(); ++i)
            if (!tags.contains(old.getJSONObject(i).optString("tag_name"))) out.put(old.getJSONObject(i));
        return out.toString();
    }

    /** the feed's text (HTML, escaped for XML) with the marks read() knows */
    private static String fromHtml(String s) {
        return plain(plain(s).replaceAll("<h[1-6][^>]*>\\s*", "\n## ").replaceAll("<li(?:\\s[^>]*)?>\\s*(?:<p[^>]*>\\s*)?", "\n- ")
                             .replaceAll("</?strong[^>]*>", "**").replaceAll("</?code[^>]*>", "`").replaceAll("<[^>]*>", ""));
    }

    private static String plain(String s) {
        return s.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&#39;", "'").replace("&amp;", "&");
    }

    private static String between(String s, String from, String to) {
        int a = s.indexOf(from), b = a < 0 ? -1 : s.indexOf(to, a + from.length());
        return b < 0 ? "" : s.substring(a + from.length(), b);
    }

    /**
     * The lists of a release's text by their headings, as the site's page reads them (sectionsOf of its latest.ts):
     * headings of any level, items that start their line. The installation and headings with no items are left out.
     */
    private static void read(Release r, String body) {
        List<Section> all = new ArrayList<>();
        for (String line : (body.length() > MOST ? body.substring(0, MOST) : body).split("\\r?\\n")) {
            line = ("x" + line).trim().substring(1);  // its end alone: a list inside a list starts with spaces
            Matcher m = HEADING.matcher(line);
            if (m.matches()) {
                Section s = new Section();
                s.title = m.group(1);
                all.add(s);
            } else if (!all.isEmpty() && (m = ITEM.matcher(line)).matches()) {
                all.get(all.size() - 1).items.add(m.group(1));
            }
        }
        for (Section s : all) {
            String l = s.title.toLowerCase(Locale.ROOT);
            if (s.items.isEmpty() || l.startsWith("установк") || l.startsWith("install")) continue;
            (RUSSIAN.matcher(s.title).find() ? r.ru : r.en).add(s);
        }
    }

    /** "**Title.** text" gives "Title", an item without one its first sentence */
    static String title(String item) {
        int end = item.startsWith("**") ? item.indexOf("**", 2) : item.indexOf(". ");
        String s = (end < 0 ? item : item.substring(0, end)).replace("**", "").replace("`", "").trim();
        while (s.endsWith(".") || s.endsWith(":")) s = s.substring(0, s.length() - 1);
        return s;
    }

    private static final String[] MONTHS = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

    /** "2026-12-04": 04.12.2026, in English Dec 4, 2026 */
    static String day(String date) {
        int month = number(date.substring(5, 7));
        if (!Tr.lang.equals("en") || month < 1 || month > 12) return date.substring(8) + "." + date.substring(5, 7) + "." + date.substring(0, 4);
        return MONTHS[month - 1] + " " + number(date.substring(8)) + ", " + date.substring(0, 4);
    }

    /** a < b: -1, equal 0, a > b: 1 ("0.3.10" is newer than "0.3.9") */
    static int compare(String a, String b) {
        String[] x = a.split("\\."), y = b.split("\\.");
        for (int i = 0; i < Math.max(x.length, y.length); ++i) {
            int p = i < x.length ? number(x[i]) : 0, q = i < y.length ? number(y[i]) : 0;
            if (p != q) return p < q ? -1 : 1;
        }
        return 0;
    }

    private static int number(String s) {
        int n = 0;
        for (int i = 0; i < s.length() && Character.isDigit(s.charAt(i)); ++i) n = n * 10 + (s.charAt(i) - '0');
        return n;
    }

    private Releases() {}
}
