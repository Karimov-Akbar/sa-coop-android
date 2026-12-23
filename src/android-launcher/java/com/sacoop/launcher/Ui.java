package com.sacoop.launcher;

import android.content.res.AssetManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;

import java.io.InputStream;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Drawing in the units of the design (the Figma frames «A1 Android» ... «A5 Android», 915x412): the screen's height is
 * 412 units, its width what the phone gives, but no less than 16:9's 732: on a tablet the page is smaller, with black above
 * and under it. Immediate mode, as the PC launcher's Ui: a page draws its items every
 * frame, and an item answers the tap that landed on it.
 */
final class Ui {
    // colours of the design (SA:COOP/menu/*, bg/*)
    static final int NORMAL = 0xFF4A5A6B, SELECTED = 0xFFACCBF1, GRAY = 0xFFE1E1E1, DIM = 0x99FFFFFF, WHITE = 0xFFFFFFFF,
                     BAR = 0xFF707070, BLACK = 0xFF000000, ERROR = 0xFFC83232, GOLD = 0xFF906210;
    static final float H = 412f, MIN_W = 732f;
    static final float ITEM = 23.1f, ROW = 18.48f, CARD = 16.5f, SMALL = 15f, LABEL = 13.8f, BODY = 16f, INPUT = 21f;

    final AssetManager assets;
    final Typeface gothic, menu, text, pricedown, input;  // input: the design's thin face of codes and nicknames (Jost, OFL)
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
    private final Paint edge = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
    private final Paint pic = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.ANTI_ALIAS_FLAG);
    private final Map<String, Bitmap> pictures = new ConcurrentHashMap<>();  // read ahead on another thread too
    private final Set<String> noPicture = ConcurrentHashMap.newKeySet();

    Canvas c;
    float scale = 1f, W = 915f;
    // the camera's cutout on the sides (pixels, then units): items stay clear of it, full pictures go to the edge
    int insetL, insetR;
    float left, right, above;  // above: the black over the page on a screen narrower than 16:9
    // input in units: the finger's place while down, and the tap a page has not taken yet
    boolean down;
    float downX, downY, curX, curY, tapX = -1, tapY = -1;
    boolean dragged;
    boolean wantFrame;  // an animation runs: draw the next frame too
    long wake;          // else the time of the next frame (a caret's blink, a list to ask again), none: Long.MAX_VALUE

    Ui(AssetManager assets) {
        this.assets = assets;
        gothic = Typeface.createFromAsset(assets, "sacoop/launcher/fonts/sa-gothic.ttf");
        menu = Typeface.createFromAsset(assets, "sacoop/launcher/fonts/sa-menu.ttf");
        text = Typeface.createFromAsset(assets, "sacoop/launcher/fonts/sa-text.ttf");
        pricedown = Typeface.createFromAsset(assets, "sacoop/launcher/fonts/sa-pricedown.ttf");
        input = Typeface.createFromAsset(assets, "sacoop/launcher/fonts/jost.ttf");
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeJoin(Paint.Join.ROUND);
        edge.setColor(BLACK);
    }

    void begin(Canvas canvas, int pxW, int pxH) {
        c = canvas;
        scale = Math.min(pxH / H, (pxW - insetL - insetR) / MIN_W);
        left = insetL / scale;
        right = insetR / scale;
        above = (pxH / scale - H) / 2;
        W = pxW / scale - left - right;
        wantFrame = false;
        wake = Long.MAX_VALUE;
        canvas.drawColor(BLACK);
        canvas.save();
        canvas.scale(scale, scale);
        canvas.translate(left, above);
    }

    void end() {
        c.restore();
        tapX = tapY = -1;  // a tap no item took is gone
    }

    /** draw again at that time (System.currentTimeMillis) at the latest */
    void wakeAt(long time) {
        wake = Math.min(wake, time);
    }

    /** the typing caret's blink: shown now, and the frame of its next change asked for */
    boolean caret() {
        long now = System.currentTimeMillis();
        wakeAt(now - now % 500 + 500);
        return now / 500 % 2 == 0;
    }

    /** the pictures let go at once: the game needs the memory, the collector might not run for long */
    void close() {
        for (Bitmap b : pictures.values()) b.recycle();
        pictures.clear();
    }

    // ---------------------------------------------------------------- input
    void touchDown(float px, float py) {
        down = true;
        dragged = false;
        downX = curX = px / scale - left;
        downY = curY = py / scale - above;
    }

    void touchMove(float px, float py) {
        curX = px / scale - left;
        curY = py / scale - above;
        if (Math.abs(curX - downX) > 12 || Math.abs(curY - downY) > 12) dragged = true;
    }

    void touchUp(float px, float py) {
        down = false;
        if (!dragged) {
            tapX = downX;
            tapY = downY;
        }
    }

    /** the tap landed in this box: taken */
    boolean hit(float x, float y, float w, float h) {
        if (tapX < x || tapX >= x + w || tapY < y || tapY >= y + h) return false;
        tapX = tapY = -1;
        return true;
    }

    /** a finger is on this box now */
    boolean pressing(float x, float y, float w, float h) {
        return down && !dragged && downX >= x && downX < x + w && downY >= y && downY < y + h;
    }

    // ---------------------------------------------------------------- text
    String upper(String s) {
        return s.toUpperCase(Tr.locale());
    }

    private void font(Typeface f, float size) {
        fill.setTypeface(f);
        fill.setTextSize(size);
        edge.setTypeface(f);
        edge.setTextSize(size);
    }

    float width(Typeface f, float size, String s) {
        font(f, size);
        return fill.measureText(f == menu ? upper(s) : s);
    }

    /**
     * Text in a CSS line box: top is the box's top, lh its line height (times the size), the glyphs in the middle as a
     * browser puts them. The edge is the design's black outline (eight shadows of that offset). Returns the width.
     */
    float text(Typeface f, float size, float lh, String s, float x, float top, int colour, float edgeW) {
        if (f == menu) s = upper(s);
        font(f, size);
        Paint.FontMetrics m = fill.getFontMetrics();
        float asc = -m.ascent, desc = m.descent;
        float base = top + (lh * size - (asc + desc)) / 2 + asc;
        if (edgeW > 0) {
            edge.setStrokeWidth(edgeW * 2);
            c.drawText(s, x, base, edge);
        }
        fill.setColor(colour);
        c.drawText(s, x, base, fill);
        return fill.measureText(s);
    }

    /** text around cx with a bold black edge (the game's big messages) */
    void centred(Typeface f, float size, String s, float cx, float top, int colour) {
        text(f, size, 1.2f, s, cx - width(f, size, s) / 2, top, colour, size / 11);
    }

    /** text cut to a width with an ellipsis */
    /** the size a text of the launcher's own stays in that width at, down to 0.6 of it: a word is longer in another language */
    float shrunk(Typeface f, float size, String s, float maxW) {
        float k = 1;
        while (k > 0.6f && width(f, size * k, s) > maxW) k -= 0.01f;  // measured each time: letters do not shrink evenly
        return size * k;
    }

    String fit(Typeface f, float size, String s, float maxW) {
        if (width(f, size, s) <= maxW) return s;
        for (int n = s.length() - 1; n > 0; --n) {
            String t = s.substring(0, n).trim() + "…";
            if (width(f, size, t) <= maxW) return t;
        }
        return "…";
    }

    // ---------------------------------------------------------------- pictures
    Bitmap picture(String name) {
        Bitmap b = pictures.get(name);
        if (b != null || noPicture.contains(name)) return b;
        try (InputStream in = assets.open("sacoop/launcher/images/" + name)) {
            b = BitmapFactory.decodeStream(in);
        } catch (Exception e) {
            b = null;
        }
        if (b == null) noPicture.add(name);
        else pictures.putIfAbsent(name, b);
        return pictures.get(name);
    }

    void image(String name, float x, float y, float w, float h, int alpha) {
        Bitmap b = picture(name);
        if (b == null) return;
        pic.setAlpha(alpha);
        c.drawBitmap(b, null, new RectF(x, y, x + w, y + h), pic);
    }

    /** object-fit: cover, as the design's frames fill their pictures */
    void cover(String name, float x, float y, float w, float h) {
        Bitmap b = picture(name);
        if (b == null) return;
        float s = Math.max(w / b.getWidth(), h / b.getHeight());
        float sw = w / s, sh = h / s;
        int sx = (int) ((b.getWidth() - sw) / 2), sy = (int) ((b.getHeight() - sh) / 2);
        pic.setAlpha(255);
        c.drawBitmap(b, new Rect(sx, sy, sx + (int) sw, sy + (int) sh), new RectF(x, y, x + w, y + h), pic);
    }

    void rect(float x, float y, float w, float h, int colour) {
        fill.setColor(colour);
        fill.setStyle(Paint.Style.FILL);
        c.drawRect(x, y, x + w, y + h, fill);
    }

    // ---------------------------------------------------------------- the design's components
    /** «Screen title»: Title, menu/selected, edge 0.9, at 36,18 */
    void title(String s) {
        text(gothic, 43.92f, 0.922f, s, 36, 18, SELECTED, 0.9f);
    }

    /** the menu's picture in the top right corner (Image/Background, 230.4 units square); on a narrower screen (16:9)
     *  smaller, clear of the rows (597 units wide), and none when too little is left of it */
    void corner(String name) {
        float size = Math.min(230.4f, W + right - 610);
        if (size >= 90) cover(name, W + right - size, 0, size, size);
    }

    /** «Menu item» of a size (23.1 the design's, 18.48 the small one): its height, and a tap as true via hitItem */
    float itemHeight(float size) {
        return size * 1.15f + 2 * 9.2f * size / ITEM;
    }

    /** a menu item at x,top: menu/normal, selected (or under the finger) menu/selected with the cross on its left */
    boolean item(String label, float x, float top, float size, boolean selected) {
        float k = size / ITEM, pl = 60.1f * k, h = itemHeight(size), full = size;
        size = shrunk(menu, size, label, W - x - pl - 12);
        top += (full - size) * 1.15f / 2;
        float w = pl + width(menu, size, label);
        boolean on = selected || pressing(x, top, w, h);
        text(menu, size, 1.15f, label, x + pl, top + 9.2f * k, on ? SELECTED : NORMAL, 3f * k);
        if (on) image("cross.png", x, top + 0.2f * k, 48f * k, 78.1f * k, 255);
        return hit(x, top, Math.max(w, 200), h);
    }

    /** «Назад» in the bottom right corner, where the game's own menus have it: pages keep clear of BACK_W x BACK_H there */
    static final float BACK_W = 150, BACK_H = 44;

    void back() {
        String s = Tr.t("Назад", "Back");
        item(s, W - 20 - 48 - width(menu, ROW, s), H - BACK_H, ROW, pressing(W - BACK_W, H - BACK_H - 4, BACK_W + right, BACK_H + 4));
    }

    boolean backTapped() {
        return hit(W - BACK_W, H - BACK_H - 4, BACK_W + right, BACK_H + 4);
    }

    float rowHeight() {
        return ROW * 1.15f + 2 * 7.36f;
    }

    /** «Menu row»: a label on the left, its value on the right, the row w wide from x; true when tapped */
    boolean row(String label, String value, float x, float top, float w, boolean selected) {
        return row(label, value, menu, 0, x, top, w, selected);
    }

    /** a row typed into: the value as it is typed, its small letters too (the menu's face has none), with the caret */
    boolean typedRow(String label, String value, float x, float top, float w) {
        return row(label, value + (caret() ? "_" : " "), input, 0, x, top, w, true);
    }

    /** ... in another face, the value in a colour of its own unless 0 */
    boolean row(String label, String value, Typeface face, int valueColour, float x, float top, float w, boolean selected) {
        float h = rowHeight();
        boolean on = selected || pressing(x, top, w, h);
        int colour = on ? SELECTED : NORMAL;
        // A long value is set smaller, down to 0.7, then the label with it: «Красный», «Телефона», «Русский» lost their ends
        // beside long labels (19.12, 21.12). Cut is only what a player typed or a file is named, past 0.6 of the size
        float room = w - 96 - 24, lw = width(menu, ROW, label), full = width(face, ROW, value);
        float size = lw + full <= room ? ROW : Math.max(ROW * (room - lw) / full, ROW * 0.7f);
        float k = 1;
        while (k > 0.6f && width(menu, ROW * k, label) + width(face, size * k, value) > room) k -= 0.01f;  // not even: another font's «Ç»
        size *= k;
        text(menu, ROW * k, 1.15f, label, x + 48, top + 7.36f + (ROW - ROW * k) * 1.15f / 2, colour, 2.4f * k);
        String v = fit(face, size, value, room - width(menu, ROW * k, label));
        float vw = width(face, size, v);
        text(face, size, 1.15f, v, x + w - 48 - vw, top + 7.36f + (ROW - size) * 1.15f / 2, valueColour != 0 ? valueColour : colour, face == menu ? 1.2f : 0);
        if (on) image("cross.png", x - 0.08f, top + 0.16f, 38.4f, 62.48f, 255);
        return hit(x, top, w, h);
    }

    /** a small link («Все обновления», «Обновить») from x, or ending at x; true when tapped */
    boolean link(String s, float x, float top, boolean right, boolean focused) {
        return link(s, x, top, right, focused, SMALL);
    }

    boolean link(String s, float x, float top, boolean right, boolean focused, float size) {
        float w = width(menu, size, s), x0 = right ? x - w : x;
        boolean on = focused || pressing(x0 - 16, top - 10, w + 32, 37);
        text(menu, size, 1.15f, s, x0, top + (SMALL - size) * 1.15f / 2, on ? SELECTED : NORMAL, 3);
        return hit(x0 - 16, top - 10, w + 32, 37);
    }

    /** the PC's note beside a page's rows: what the row's name does not say; under the corner picture, right of rows w wide */
    void note(String title, String s, float w) {
        float x = w + 25, room = Math.min(290, W - x - 12);
        if (s == null || room < 170) return;  // a 16:9 screen has no place for it
        // beside an 18:9 screen's rows it is narrow: smaller letters, and higher when it would reach «Назад»
        float body = room < 240 ? BODY * 0.82f : BODY, name = shrunk(menu, LABEL, title, room);
        float top = Math.min(236, H - BACK_H - 8 - LABEL * 1.3f - 2 - bodyWrapped(s, x, 0, room, 0, body));
        text(menu, name, 1.3f, title, x, top, SELECTED, 0);
        bodyWrapped(s, x, top + LABEL * 1.3f + 2, room, GRAY, body);
    }

    /** «Status»: a label and a value over a loading bar; big as on «Установка», small as on the main page */
    void status(String label, String value, float frac, float x, float top, float w, boolean big, int labelColour) {
        float size = big ? LABEL : 11.04f, border = big ? 3f : 2.4f, barH = big ? 15f : 12f, gap = big ? 8f : 6.4f;
        float vw = value.isEmpty() ? 0 : width(menu, size, value) + 10;
        text(menu, size, 1.3f, fit(menu, size, label, w - vw), x, top, labelColour, 0);
        if (vw > 0) text(menu, size, 1.3f, value, x + w - vw + 10, top, GRAY, 0);
        float y = top + size * 1.3f + gap;
        rect(x, y, w, barH, BLACK);
        rect(x + border, y + border, w - 2 * border, barH - 2 * border, BAR);
        if (frac > 0) rect(x + border, y + border, (w - 2 * border) * Math.min(1f, frac), barH - 2 * border, GRAY);
    }

    float statusHeight(boolean big) {
        return big ? LABEL * 1.3f + 8f + 15f : 11.04f * 1.3f + 6.4f + 12f;
    }

    /** «Input field»: a label, the value in white with the caret while focused, an underline; true when tapped. `kept`: the
     *  right end of the value's line left for a link of the page */
    boolean input(String label, String value, float x, float top, float w, float kept, boolean focused, boolean secret) {
        text(menu, LABEL, 1.3f, label, x, top, focused ? SELECTED : NORMAL, 0);
        float vy = top + LABEL * 1.3f + 6;
        // String.repeat is Android 13's: the game runs from Android 9
        String shown = value;
        if (secret) {
            StringBuilder dots = new StringBuilder();
            for (int i = 0; i < value.length(); ++i) dots.append('•');
            shown = dots.toString();
        }
        // a long value smaller first (a whole code beside the link in its line), only then cut
        float room = w - kept - 20, size = Math.max(0.75f, Math.min(1, room / Math.max(1, width(input, INPUT, shown)))) * INPUT;
        shown = fit(input, size, shown, room);
        float vw = text(input, size, 1.3f * INPUT / size, shown, x, vy, WHITE, 0);
        float uy = vy + INPUT * 1.3f + 6;
        if (focused && caret()) rect(x + vw + 3, uy - 6, 11, 3, SELECTED);
        rect(x, uy, w, 3, focused ? SELECTED : NORMAL);
        return hit(x, top, w, uy + 3 - top + 6);
    }

    float inputHeight() {
        return LABEL * 1.3f + 6 + INPUT * 1.3f + 6 + 3;
    }

    /** SA:COOP/Body: SA Text 16, line height 1.45 */
    float body(String s, float x, float top, int colour) {
        float size = shrunk(text, BODY, s, W - x - 12);
        return text(text, size, 1.45f, s, x, top + (BODY - size) * 1.45f / 2, colour, 0);
    }

    /** body text wrapped to a width; returns its height */
    float bodyWrapped(String s, float x, float top, float w, int colour) {
        return bodyWrapped(s, x, top, w, colour, BODY);
    }

    /** Chinese has no spaces: a line may end between its characters, but not before a comma or after an opening bracket (the
     *  mod's i18n::MayBreak) */
    private static boolean mayBreak(char before, char after) {
        return (ideograph(before) || ideograph(after)) && before != ' ' && after != ' ' && "，。、；：？！）》」』】”’…·,.;:?!)%\"".indexOf(after) < 0
               && "（《「『【“‘(\"".indexOf(before) < 0;
    }

    private static boolean ideograph(char c) {
        return c >= 0x2E80 && c <= 0x9FFF || c >= 0xF900 && c <= 0xFAFF || c >= 0xFF00 && c <= 0xFFEF;
    }

    /** ... in letters of that size; colour 0: only measured */
    float bodyWrapped(String s, float x, float top, float w, int colour, float size) {
        float y = top, lh = size * 1.45f;
        String line = "";
        for (int at = 0, end; at < s.length(); at = end) {
            end = at + 1;  // the next piece: a word with the space after it, or up to where Chinese may be broken
            while (end < s.length() && s.charAt(end - 1) != ' ' && !mayBreak(s.charAt(end - 1), s.charAt(end))) ++end;
            String t = line + s.substring(at, end);
            if (width(text, size, t.trim()) > w && !line.isEmpty()) {
                if (colour != 0) text(text, size, 1.45f, line.trim(), x, y, colour, 0);
                y += lh;
                line = s.substring(at, end);
            } else {
                line = t;
            }
        }
        if (!line.trim().isEmpty()) {
            if (colour != 0) text(text, size, 1.45f, line.trim(), x, y, colour, 0);
            y += lh;
        }
        return y - top;
    }
}
