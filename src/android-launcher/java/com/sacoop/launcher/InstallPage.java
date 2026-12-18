package com.sacoop.launcher;

/** «A2 Android: установка игры»: the game's data coming from the releases, its checks, the pause. */
final class InstallPage extends Page {
    @Override
    void shown() {
        GameData d = app.data;
        if (d.state == GameData.State.NEEDED && app.launcherBool("auto_download", true)) d.start();
    }

    @Override
    void draw(Ui ui) {
        GameData d = app.data;
        ui.corner("back3.jpg");
        ui.title(Tr.t("Установка", "Installation"));

        String label, value = MainPage.sizes(d.done, d.total);
        int colour = Ui.SELECTED;
        switch (d.state) {
            case CHECKING: label = Tr.t("Проверяем файлы", "Checking the files"); value = ""; break;
            case READY: label = Tr.t("Игра скачана", "The game is downloaded"); value = ""; break;
            case NEEDED: label = Tr.t("Нужно скачать игру", "Download the game"); value = MainPage.gb(d.total); break;
            case PAUSED: label = Tr.t("Пауза", "Paused"); break;
            case WAITING_WIFI: label = Tr.t("Ждём Wi-Fi", "Waiting for Wi-Fi"); break;
            case NO_SPACE: label = Tr.t("Не хватает места", "Not enough space"); colour = Ui.ERROR; break;
            case FAILED: label = Tr.t("Не скачалось", "Download failed"); colour = Ui.ERROR; value = ""; break;
            default: label = Tr.t("Скачиваем игру", "Downloading");
        }
        ui.status(label, value, d.state == GameData.State.READY ? 1f : d.fraction(), 60, 96, 436, true, colour);
        float y = 150, w = 621;
        long free = d.free();
        String[][] rows = {{Tr.t("Версия игры", "Game version"), d.gameVersion},
                           {Tr.t("Проверка файла", "File check"), "SHA-256"},
                           {Tr.t("Обрыв связи", "Lost connection"), Tr.t("Докачаем", "Resumed")},
                           {Tr.t("Свободно", "Free"), free < 0 ? "?" : MainPage.gb(free)}};
        for (String[] r : rows) {
            ui.row(r[0], r[1], 0, y, w, false);
            y += ui.rowHeight();
        }

        String action;
        switch (d.state) {
            case DOWNLOADING:
            case WAITING_WIFI: action = Tr.t("Пауза", "Pause"); break;
            case PAUSED: action = Tr.t("Продолжить", "Continue"); break;
            case READY: action = Tr.t("Играть", "Play"); break;
            case FAILED: action = Tr.t("Ещё раз", "Try again"); break;
            case CHECKING: action = ""; break;
            default: action = Tr.t("Скачать", "Download");
        }
        if (!action.isEmpty() && ui.item(action, 0, 320, Ui.ITEM, false)) {
            app.sound("select");
            switch (d.state) {
                case DOWNLOADING:
                case WAITING_WIFI: d.pause(); break;
                case READY: app.activity.screen.reset(new MainPage()); app.activity.screen.open(new StartPage()); break;
                case FAILED: d.check(); break;
                default: d.start();
            }
        }
        String note = d.state == GameData.State.WAITING_WIFI
                      ? Tr.t("Качаем только по Wi-Fi. Другую сеть можно разрешить в настройках, раздел «Лаунчер».",
                             "Only over Wi-Fi. Other networks can be allowed in the settings, «Launcher».")
                      : d.state == GameData.State.NO_SPACE ? Tr.t("Освободите место на телефоне и нажмите «Скачать».",
                                                                 "Free some space on the phone and tap «Download».")
                      : d.state == GameData.State.FAILED ? d.error : "";
        if (!note.isEmpty()) ui.bodyWrapped(note, 60, 364, ui.W - 60 - Ui.BACK_W, d.state == GameData.State.WAITING_WIFI ? Ui.DIM : Ui.ERROR);
    }
}
