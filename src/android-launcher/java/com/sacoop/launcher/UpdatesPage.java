package com.sacoop.launcher;

import android.graphics.Typeface;

import java.util.ArrayList;
import java.util.List;

/**
 * «Обновления», as the site's page of them: the releases as the game lists its saves, the newest first and open, a tap
 * opens another or closes this one. An open one shows its notes from GitHub in the launcher's language.
 */
final class UpdatesPage extends Page {
    private static final int TEXT = 0, BOLD = 1, CODE = 2, HEAD = 3;  // the notes' styles
    private static final float X = 48, LINE = Ui.BODY * 1.45f;        // the rows' labels and the notes start at X

    /** a piece of the notes in its place, from the notes' top */
    private static final class Run {
        String s;
        int style;
        boolean apart;  // a space before it
        float x, y, w;

        Run(String s, int style, boolean apart) {
            this.s = s;
            this.style = style;
            this.apart = apart;
        }
    }

    private String open;  // the version shown, "" when all are closed; null: the newest
    private float scroll;
    // the open one's notes laid out once: every frame of a scroll draws them, measuring all their words is too slow there
    private Releases.Release laid;
    private boolean laidEn;
    private float laidW, height;
    private final List<Run> runs = new ArrayList<>();
    private final List<Float> marks = new ArrayList<>();  // the items' first lines

    @Override
    void shown() {
        if (app.releasesFailed) app.fetchReleases();
    }

    @Override
    void draw(Ui ui) {
        ui.corner("back7.jpg");
        ui.title(Tr.t("Обновления", "Updates"));
        List<Releases.Release> all = app.releases;
        // clear of the corner's picture and, on a narrow screen (16:9), of «Назад»: the name is shorter there
        float top = 66, bottom = Ui.H - 8, w = Math.min(716, ui.W - Ui.BACK_W), rowH = ui.rowHeight();
        String name = w >= 716 ? ": SA:COOP Android " : ": SA:COOP ";
        if (all.isEmpty()) {
            ui.bodyWrapped(app.releasesState == 0 ? Tr.t("Загружаем список...", "Loading the list...")
                                                  : Tr.t("Список не загрузился. Проверьте интернет и откройте страницу ещё раз.",
                                                         "The list did not load. Check the Internet and open this page again."),
                           X, top + 10, w - X, Ui.DIM);
            return;
        }
        Releases.Release shown = null;
        for (Releases.Release r : all)
            if (open == null ? r == all.get(0) : r.version.equals(open)) shown = r;
        if (shown != null) lay(ui, shown, w - 2 * X);

        float full = all.size() * rowH + (shown != null ? height : 0);
        if (ui.down && ui.dragged && ui.downY >= top) {
            scroll -= ui.curY - ui.downY;
            ui.downY = ui.curY;
        }
        scroll = Math.max(0, Math.min(full - (bottom - top), scroll));
        boolean here = ui.tapY >= top && ui.tapY < bottom;  // not on what is scrolled away under the title
        ui.c.save();
        ui.c.clipRect(0, top, ui.W, bottom);
        float y = top - scroll;
        for (int i = 0; i < all.size(); ++i) {
            Releases.Release r = all.get(i);
            if (y + rowH > top && y < bottom && 
                ui.row((i + 1) + name + r.version, Releases.day(r.date), ui.text, 0, 0, y, w, focus == i) && here) {
                boolean close = r == shown;
                app.sound(close ? "back" : "select");
                focus = i;
                open = close ? "" : r.version;
                scroll = close ? scroll : i * rowH;  // its notes from their first line
            }
            y += rowH;
            if (r != shown) continue;
            notes(ui, r, y, top, bottom, here);
            y += height;
        }
        ui.c.restore();
    }

    private void notes(Ui ui, Releases.Release r, float y, float top, float bottom, boolean here) {
        for (float m : marks) ui.rect(X + 2, y + m + LINE / 2 - 1.5f, 3, 3, Ui.GRAY);
        for (Run n : runs) {
            if (y + n.y + LINE < top || y + n.y > bottom) continue;
            if (n.style == CODE) ui.rect(n.x - 3, y + n.y + 2, n.w + 6, LINE - 4, 0xFF1B2129);
            ui.text(face(ui, n.style), size(n.style), LINE / size(n.style), n.s, n.x, y + n.y, n.style == TEXT ? Ui.GRAY : Ui.SELECTED, 0);
        }
        float link = y + height - 34;
        if (link + 27 > top && link < bottom && ui.link(Tr.t("Подробно на GitHub", "Details on GitHub"), X, link, false, false) && here) {
            app.sound("select");
            app.openUrl(r.url);
        }
    }

    // ---------------------------------------------------------------- the notes' layout
    private void lay(Ui ui, Releases.Release r, float w) {
        if (laid == r && laidEn == Tr.en && laidW == w) return;
        laid = r;
        laidEn = Tr.en;
        laidW = w;
        runs.clear();
        marks.clear();
        float y = 4;
        if (r.version.equals(app.mod.installed.version))
            y = flow(ui, pieces("**" + Tr.t("Эта версия стоит у вас.", "This is the version you have.") + "**"), X, y, w) + 6;
        for (Releases.Section s : r.sections()) {
            List<Run> head = new ArrayList<>();
            for (String word : s.title.split("\\s+")) head.add(new Run(word, HEAD, true));
            y = flow(ui, head, X, y, w) + 4;
            for (String item : s.items) {
                marks.add(y);
                y = flow(ui, pieces(item), X + 16, y, w - 16) + 4;
            }
            y += 8;
        }
        height = y + 40;
    }

    /** an item's words: **bold** and `code` by their marks; a mark without its pair is dropped, the words after it are plain */
    private static List<Run> pieces(String s) {
        List<Run> out = new ArrayList<>();
        boolean bold = false, apart = false;
        for (int i = 0; i < s.length(); ) {
            int end;
            if (s.charAt(i) == '`') {
                end = s.indexOf('`', i + 1);
                if (end > i + 1) {
                    out.add(new Run(s.substring(i + 1, end), CODE, apart));
                    apart = false;
                }
                i = Math.max(i, end) + 1;
            } else if (s.startsWith("**", i)) {
                bold = !bold && s.indexOf("**", i + 2) > 0;
                i += 2;
            } else if (Character.isWhitespace(s.charAt(i))) {
                apart = true;
                ++i;
            } else {
                for (end = i + 1; end < s.length() && s.charAt(end) != '`' && !s.startsWith("**", end) && !Character.isWhitespace(s.charAt(end)); ) ++end;
                out.add(new Run(s.substring(i, end), bold ? BOLD : TEXT, apart));
                apart = false;
                i = end;
            }
        }
        return out;
    }

    /** the words put into lines w wide from x,y; returns the place under them. Pieces without a space between them keep
     *  together; a piece wider than a whole line (an address, a checksum) is cut */
    private float flow(Ui ui, List<Run> words, float x, float y, float w) {
        float at = 0;
        for (int i = 0; i < words.size(); ) {
            int end = i;
            float wide = 0;
            do {
                Run n = words.get(end);
                n.w = ui.width(face(ui, n.style), size(n.style), n.s);
                wide += n.w;
                ++end;
            } while (end < words.size() && !words.get(end).apart);
            float space = ui.width(face(ui, words.get(i).style), size(words.get(i).style), " ");
            if (at > 0 && at + space + wide > w) {
                at = 0;
                y += LINE;
            } else if (at > 0) {
                at += space;
            }
            for (; i < end; ++i) {
                Run n = words.get(i);
                while (at + n.w > w) {
                    if (n.w <= w && at > 0) {
                        at = 0;
                        y += LINE;
                        continue;
                    }
                    int fits = 1, over = Math.min(n.s.length(), 400);  // the letters of n that fill this line
                    while (over - fits > 1) {
                        int mid = (fits + over) / 2;
                        if (at + ui.width(face(ui, n.style), size(n.style), n.s.substring(0, mid)) <= w) fits = mid;
                        else over = mid;
                    }
                    if (n.s.length() <= 1) break;
                    if (Character.isHighSurrogate(n.s.charAt(fits - 1))) ++fits;
                    if (fits >= n.s.length()) break;
                    Run part = new Run(n.s.substring(0, fits), n.style, false);
                    part.w = ui.width(face(ui, n.style), size(n.style), part.s);
                    place(part, x + at, y);
                    n.s = n.s.substring(fits);
                    n.w = ui.width(face(ui, n.style), size(n.style), n.s);
                    at = 0;
                    y += LINE;
                }
                place(n, x + at, y);
                at += n.w;
            }
        }
        return y + LINE;
    }

    private void place(Run n, float x, float y) {
        n.x = x;
        n.y = y;
        runs.add(n);
    }

    private static Typeface face(Ui ui, int style) {
        return style == CODE ? ui.input : style == HEAD ? ui.menu : ui.text;
    }

    private static float size(int style) {
        return style == HEAD ? Ui.SMALL : Ui.BODY;
    }
}
