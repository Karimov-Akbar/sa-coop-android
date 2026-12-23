package com.sacoop.launcher;

import java.util.ArrayList;
import java.util.List;

/** «Сохранения», the PC launcher's page: the save a hosted game starts with, and the copies of its earlier states. */
final class SavesPage extends Page {
    private List<Saves.Slot> slots;
    private List<Saves.Copy> copies = new ArrayList<>();
    private int chosen;  // 1-8, -1 a new game
    private String note = "";
    private int noteColour = Ui.SELECTED;

    @Override
    void shown() {
        slots = Saves.list(app.files());
        choose(app.hostSlot != 0 ? app.hostSlot : Saves.newest(slots));
    }

    private void choose(int slot) {
        chosen = slot;
        copies = slot > 0 ? Saves.versions(app.files(), app.coopDir, slot) : new ArrayList<>();
    }

    @Override
    void draw(Ui ui) {
        ui.corner("back7.jpg");
        ui.title(Tr.t("Сохранения", "Saves"));
        // a narrow screen (16:9) gives the rows less: the copies need their place beside them
        float y = 66, w = ui.W >= 850 ? 597 : 440;
        for (int n = 1; n <= 9; ++n) {
            int slot = n <= 8 ? n : -1;
            Saves.Slot s = n <= 8 ? slots.get(n - 1) : null;
            String label = s != null ? Tr.t("Слот ", "Slot ") + n : Tr.t("Новая игра", "New game");
            String value = s == null ? "" : !s.exists ? Tr.t("Пусто", "Empty") : s.title.isEmpty() ? Saves.when(s.time) : s.title;
            // a mission's title in the text's face, as in the list of open games: the menu's is too wide for it
            if (ui.row(label, value, s != null && s.exists ? ui.text : ui.menu, 0, 0, y, w, chosen == slot)) {
                if (s != null && !s.exists) {
                    app.sound("error");
                } else if (slot == chosen) {  // a second tap on it: the choice is made
                    app.activity.screen.back();
                } else {
                    app.sound("select");
                    note = "";
                    app.hostSlot = slot;
                    choose(slot);
                }
            }
            y += ui.rowHeight();
        }
        if (chosen > 0) details(ui, w + 25);
        if (!note.isEmpty()) ui.body(ui.fit(ui.text, Ui.BODY, note, ui.W - 60 - Ui.BACK_W), 60, 388, noteColour);
    }

    /** what the chosen slot holds, and its copies made before the earlier games: a tap puts one back */
    private void details(Ui ui, float x) {
        float y = 234, room = ui.W - x - 12;  // three copies end above «Назад»
        Saves.Slot s = slots.get(chosen - 1);
        ui.body(ui.fit(ui.text, Ui.BODY, Tr.t("Сохранён ", "Saved ") + Saves.when(s.time), room), x, y, Ui.GRAY);
        y += Ui.BODY * 1.45f + 4;
        if (copies.isEmpty()) return;
        ui.text(ui.menu, 11.04f, 1.3f, ui.fit(ui.menu, 11.04f, Tr.t("Резервные копии", "Backups"), room), x, y, Ui.DIM, 0);
        y += 24;
        for (int i = 0; i < Math.min(3, copies.size()); ++i) {
            Saves.Copy c = copies.get(i);
            if (ui.hit(x - 10, y - 4, room + 10, 27)) {
                boolean ok = Saves.restore(app.files(), app.coopDir, chosen, c);
                app.sound(ok ? "select" : "error");
                note = ok ? Tr.t("Слот ", "Slot ") + chosen + Tr.t(" восстановлен. Прежнее сохранение тоже есть в копиях.", " is restored. The previous save is among the backups too.")
                          : Tr.t("Не удалось восстановить копию.", "Could not restore the backup.");
                noteColour = ok ? Ui.SELECTED : Ui.ERROR;
                app.hostSlot = chosen;
                shown();
                return;
            }
            boolean on = ui.pressing(x - 10, y - 4, room + 10, 27);
            ui.body(ui.fit(ui.text, Ui.BODY, Tr.t("Восстановить: ", "Restore: ") + Saves.when(c.time), room), x, y, on ? Ui.SELECTED : Ui.GRAY);
            y += 27;
        }
    }
}
