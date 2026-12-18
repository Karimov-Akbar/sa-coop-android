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
 * 412 units, its width what the phone gives. Immediate mode, as the PC launcher's Ui: a page draws its items every
 * frame, and an item answers the tap that landed on it.
 */
final class Ui {
    // colours of the design (SA:COOP/menu/*, bg/*)
    static final int NORMAL = 0xFF4A5A6B, SELECTED = 0xFFACCBF1, GRAY = 0xFFE1E1E1, DIM = 0x99FFFFFF, WHITE = 0xFFFFFFFF,
                     BAR = 0xFF707070, BLACK = 0xFF000000, ERROR = 0xFFC83232, GOLD = 0xFF906210;
    static final float H = 412f;
    static final float ITEM = 23.1f, ROW = 18.48f, CARD = 16.5f, SMALL = 15f, LABEL = 13.8f, BODY = 16f, INPUT = 21f;

    final AssetManager assets;
    final Typeface gothic, menu, text, pricedown, input;  // input: the design's thin face of codes and nicknames (Jost, OFL)
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
    private final Paint edge = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
    private final Paint pic = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.ANTI_ALIAS_FLAG);
    private final Map<String, Bitmap> pictures = new ConcurrentHashMap<>();  // read ahead on another thread too
    private final Set<String> noPicture = ConcurrentHashMap.newKeySet();
    private static final Locale RU = new Locale("ru");

    Canvas c;
    float scale = 1f, W = 915f;
    // the camera's cutout on the sides (pixels, then units): items stay clear of it, full pictures go to the edge
    int insetL, insetR;
    float left, right;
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
        scale = pxH / H;
        left = insetL / scale;
        right = insetR / scale;
        W = pxW / scale - left - right;
        wantFrame = false;
        wake = Long.MAX_VALUE;
        canvas.drawColor(BLACK);
        canvas.save();
        canvas.scale(scale, scale);
        canvas.translate(left, 0);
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
        downY = curY = py / scale;
    }

    void touchMove(float px, float py) {
        curX = px / scale - left;
        curY = py / scale;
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
        return s.toUpperCase(RU);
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
        float k = size / ITEM, pl = 60.1f * k, h = itemHeight(size);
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
        text(menu, ROW, 1.15f, label, x + 48, top + 7.36f, colour, 2.4f);
        String v = fit(face, ROW, value, w - 96 - width(menu, ROW, label) - 24);
        float vw = width(face, ROW, v);
        text(face, ROW, 1.15f, v, x + w - 48 - vw, top + 7.36f, valueColour != 0 ? valueColour : colour, face == menu ? 1.2f : 0);
        if (on) image("cross.png", x - 0.08f, top + 0.16f, 38.4f, 62.48f, 255);
        return hit(x, top, w, h);
    }

    /** a small link («Все обновления», «Обновить») from x, or ending at x; true when tapped */
    boolean link(String s, float x, float top, boolean right, boolean focused) {
        float w = width(menu, SMALL, s), x0 = right ? x - w : x;
        boolean on = focused || pressing(x0 - 16, top - 10, w + 32, 37);
        text(menu, SMALL, 1.15f, s, x0, top, on ? SELECTED : NORMAL, 3);
        return hit(x0 - 16, top - 10, w + 32, 37);
    }

    /** the PC's note beside a page's rows: what the row's name does not say; under the corner picture, right of rows w wide */
    void note(String title, String s, float w) {
        float x = w + 25, room = Math.min(290, W - x - 12);
        if (s == null || room < 170) return;  // a 16:9 screen has no place for it
        text(menu, LABEL, 1.3f, fit(menu, LABEL, title, room), x, 236, SELECTED, 0);
        bodyWrapped(s, x, 236 + LABEL * 1.3f + 2, room, GRAY);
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
        return text(text, BODY, 1.45f, s, x, top, colour, 0);
    }

    /** body text wrapped to a width; returns its height */
    float bodyWrapped(String s, float x, float top, float w, int colour) {
        float y = top, lh = BODY * 1.45f;
        StringBuilder line = new StringBuilder();
        for (String word : s.split(" ")) {
            String t = line.length() == 0 ? word : line + " " + word;
            if (width(text, BODY, t) > w && line.length() > 0) {
                body(line.toString(), x, y, colour);
                y += lh;
                line = new StringBuilder(word);
            } else {
                line = new StringBuilder(t);
            }
        }
        if (line.length() > 0) {
            body(line.toString(), x, y, colour);
            y += lh;
        }
        return y - top;
    }
}
