package com.sacoop.launcher;

import java.util.ArrayList;
import java.util.List;

/** «Моды графики»: the mods of GraphicsMods, each on or off, one more out of a folder, the chosen one off the phone. */
final class GraphicsPage extends Page {
    private static final float TOP = 66, W = 597;
    private static final int SEEN = 7;  // rows without scrolling

    private List<GraphicsMods.Mod> mods = new ArrayList<>();
    private boolean sure;  // «Удалить» tapped once
    private int changes = -1;
    private float scroll;

    @Override
    void shown() {
        changes = app.graphics.changes;
        mods = app.graphics.list();
        sure = false;
        for (int i = 0; i < mods.size(); ++i)
            if (mods.get(i).name.equals(app.graphics.added)) focus = i;
        app.graphics.added = "";
        focus = Math.max(0, Math.min(focus, mods.size() - 1));
    }

    @Override
    void draw(Ui ui) {
        GraphicsMods g = app.graphics;
        if (changes != g.changes) shown();
        ui.corner("back5.jpg");
        ui.title(Tr.t("Моды графики", "Graphics mods"));
        rows(ui);
        GraphicsMods.Mod m = focus < mods.size() ? mods.get(focus) : null;
        if (m != null)
            ui.note(m.name, m.hand ? Tr.t("Файлы, которые вы сами положили в папку files.", "The files you put into the files folder yourself.")
                            : m.files.isEmpty() ? Tr.t("В этой папке нет файлов игры.", "There are no game files in this folder.")
                                                : GraphicsMods.weight(m.size), W);
        float y = TOP + SEEN * ui.rowHeight() + 16;
        String name = g.copying;
        if (name != null) {
            ui.status(g.total == 0 ? Tr.t("Копируем мод", "Copying the mod") : name, g.total == 0 ? "" : MainPage.sizes(g.done, g.total),
                      g.total == 0 ? 0 : (float) g.done / g.total, 48, y, 436, true, Ui.SELECTED);
            if (ui.link(Tr.t("Отмена", "Cancel"), 516, y + 10, false, false)) {
                app.sound("back");
                g.cancel();
            }
            ui.body(Tr.t("Игру можно будет начать, когда мод скопируется.", "You can start the game when the mod has been copied."), 48, y + 46, Ui.DIM);
            return;
        }
        String add = Tr.t("Добавить", "Add");
        if (ui.link(add, 48, y, false, mods.isEmpty())) {
            app.sound("select");
            sure = false;
            g.note = "";
            if (!app.activity.pickFolder()) {
                g.bad = true;
                g.note = Tr.t("На этом телефоне нельзя выбрать папку. Скопируйте мод с компьютера в папку files/graphics.", "This phone cannot choose a folder. Copy the mod from a PC into files/graphics.");
            }
        }
        if (m != null && !m.hand) {
            String del = sure ? Tr.t("Точно удалить?", "Really remove it?") : Tr.t("Удалить", "Remove");
            if (ui.link(del, 48 + ui.width(ui.menu, Ui.SMALL, add) + 48, y, false, sure)) {
                app.sound("select");
                g.note = "";
                if (sure) g.remove(m);
                sure = !sure;
            }
        }
        GraphicsMods.Mod over = m != null ? GraphicsMods.over(mods, m) : null;
        boolean wrong = g.bad && !g.note.isEmpty();  // what went wrong goes first, «added» last
        if (!wrong && m != null && !m.needs.isEmpty()) {
            ui.bodyWrapped(Tr.f("Текстуры этого мода не подходят вашему телефону. Найдите версию мода с файлами %s.",
                                "The textures of this mod do not work on your phone. Look for its version with %s files.", m.needs),
                           48, y + 28, ui.W - 48 - Ui.BACK_W, Ui.ERROR);
        } else if (!wrong && over != null) {
            ui.bodyWrapped(Tr.f("%s меняет то же самое. Выключите его, если вам нужен этот мод.", "%s changes the same things. Turn it off if you want this mod.", over.name),
                           48, y + 28, ui.W - 48 - Ui.BACK_W, Ui.GRAY);
        } else if (!g.note.isEmpty()) {
            ui.bodyWrapped(g.note, 48, y + 28, ui.W - 48 - Ui.BACK_W, g.bad ? Ui.ERROR : Ui.SELECTED);
        }
    }

    private void rows(Ui ui) {
        int n = mods.size();
        if (n == 0) {
            ui.bodyWrapped(Tr.t("Модов пока нет. Скачайте мод, например PC Assets, распакуйте его и нажмите «Добавить». Потом выберите папку, где лежит texdb, models или data.", "There are no mods yet. Download one, for example PC Assets, unpack it and tap \"Add\". Then choose the folder with texdb, models or data in it."), 48, TOP + 8, W - 48, Ui.GRAY);
            return;
        }
        float h = ui.rowHeight(), bottom = TOP + SEEN * h;
        if (ui.down && ui.dragged && ui.downY >= TOP && ui.downY < bottom) {
            scroll -= ui.curY - ui.downY;
            ui.downY = ui.curY;
        }
        scroll = Math.max(0, Math.min((n - SEEN) * h, scroll));
        boolean here = ui.tapY >= TOP && ui.tapY < bottom;  // not on a row scrolled away under the title or the links
        String on = Tr.t("Вкл.", "On"), off = Tr.t("Выкл.", "Off");
        ui.c.save();
        ui.c.clipRect(0, TOP, ui.W, bottom);
        for (int i = 0; i < n; ++i) {
            float y = TOP + i * h - scroll;
            if (y + h <= TOP || y >= bottom) continue;
            GraphicsMods.Mod m = mods.get(i);
            String label = ui.fit(ui.menu, Ui.ROW, m.name, W - 96 - 24 - ui.width(ui.menu, Ui.ROW, off));
            if (!ui.row(label, m.on ? on : off, 0, y, W, focus == i) || !here) continue;
            focus = i;
            sure = false;
            app.graphics.note = "";
            app.sound(app.graphics.turn(m, !m.on) ? "select" : "error");
        }
        ui.c.restore();
    }
}
