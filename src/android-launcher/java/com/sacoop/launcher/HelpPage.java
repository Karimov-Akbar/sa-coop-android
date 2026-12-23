package com.sacoop.launcher;

import android.net.Uri;

/** «A4 Android: помощь»: the logs in one archive, the network check, the questions of the mod's site, the community's places. */
final class HelpPage extends Page {
    private volatile String note = "";
    private volatile int noteColour = Ui.SELECTED;
    private volatile boolean busy;

    @Override
    void draw(Ui ui) {
        ui.corner("back4.jpg");
        ui.title(Tr.t("Помощь", "Help"));
        float y = 66, h = ui.itemHeight(Ui.ITEM), lh = Ui.BODY * 1.45f;
        String[] items = {Tr.t("Собрать логи", "Collect logs"), Tr.t("Проверить связь", "Check the connection"),
                          Tr.t("Вопросы и ответы", "Questions and answers"), Tr.t("Сообщество", "Community")};
        String[] notes = {Tr.t("Сохраняет архив с логами в «Загрузки». Его можно сразу отправить в Telegram.", "Saves an archive with the logs to Downloads. You can send it to Telegram right away."),
                          Tr.t("Показывает, сможет ли друг войти к вам по коду и что этому мешает.", "Shows whether a friend can join you by code and what is in the way."),
                          Tr.t("Открывает сайт мода.", "Opens the mod's website."),
                          Tr.t("Telegram, GitHub и LibertyCity.", "Telegram, GitHub and LibertyCity.")};
        for (int i = 0; i < items.length; ++i) {
            if (ui.item(items[i], 0, y, Ui.ITEM, focus == i)) {
                focus = i;
                app.sound("select");
                if (i == 0) logs();
                else if (i == 1) app.activity.screen.open(new NetworkPage());
                else if (i == 2) app.openUrl("https://karimov-akbar.github.io/sa-coop-landing/faq");
                else app.activity.screen.open(new CommunityPage());
            }
            ui.body(notes[i], 60, y + h - 4, Ui.DIM);
            y += h + lh + 8;
        }
        if (!note.isEmpty()) ui.body(ui.fit(ui.text, Ui.BODY, note, ui.W - 60 - Ui.BACK_W), 60, 380, noteColour);
    }

    private void logs() {
        if (busy) return;
        busy = true;
        note = Tr.t("Собираем логи...", "Collecting the logs...");
        noteColour = Ui.SELECTED;
        app.run(() -> {
            try {
                String[] where = new String[1];
                Uri uri = Logs.save(app, where);
                boolean saved = where[0] != null;
                noteColour = saved ? Ui.SELECTED : Ui.ERROR;
                note = saved ? Tr.f("Готово: архив в %s.", "Done: the archive is in %s.", where[0])
                             : Tr.t("Логов нет: вы ещё не запускали игру с модом.", "There are no logs: you have not run the game with the mod yet.");
                if (uri != null) app.post(() -> Logs.share(app, uri));
            } catch (Exception e) {
                noteColour = Ui.ERROR;
                note = Tr.t("Не удалось сохранить архив: ", "Could not save the archive: ") + e.getMessage();
            }
            busy = false;
            app.redraw();
        });
    }
}
