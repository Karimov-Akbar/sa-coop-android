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
        String[] items = {Tr.t("Собрать логи", "Collect the logs"), Tr.t("Проверить связь", "Check the network"),
                          Tr.t("Вопросы и ответы", "Questions and answers"), Tr.t("Сообщество", "Community")};
        String[] notes = {Tr.t("Архив логов в «Загрузках». Его можно сразу отправить в Telegram.", "The logs in one archive in Downloads, ready to send to Telegram."),
                          Tr.t("Покажет, сможет ли друг войти к вам по коду, и что мешает.", "Shows whether a friend can join you by the code, and what is in the way."),
                          Tr.t("Ответы с сайта мода.", "Answers from the mod's site."),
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
                note = saved ? Tr.t("Готово: архив в ", "Done: the archive is in ") + where[0] + "."
                             : Tr.t("Логов нет: игра с модом ещё не запускалась.", "No logs: the game has not run with the mod yet.");
                if (uri != null) app.post(() -> Logs.share(app, uri));
            } catch (Exception e) {
                noteColour = Ui.ERROR;
                note = Tr.t("Архив не сохранился: ", "The archive was not saved: ") + e.getMessage();
            }
            busy = false;
            app.redraw();
        });
    }
}
