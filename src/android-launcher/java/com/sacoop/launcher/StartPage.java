package com.sacoop.launcher;

/** «Начать игру», as the PC launcher's: host, join, or play alone. */
final class StartPage extends Page {
    @Override
    void draw(Ui ui) {
        ui.corner("back2.jpg");
        ui.title(Tr.t("Начать игру", "Start game"));
        float y = 84, h = ui.itemHeight(Ui.ITEM);
        String[] labels = {Tr.t("Создать игру", "Host a game"), Tr.t("Подключиться", "Join a game"), Tr.t("Играть одному", "Play alone")};
        String[] notes = {Tr.t("Вы хост. Друзья входят к вам по коду или из списка игр.", "You are the host. Friends join by your code or from the games list."),
                          Tr.t("По коду приглашения, по адресу или из списка открытых игр.", "By an invite code, by an address or from the list of open games."),
                          Tr.t("Игра без сети. Друзей можно позвать и потом в окне SA:COOP.", "Play offline. You can still invite friends later in the SA:COOP window.")};
        for (int i = 0; i < labels.length; ++i) {
            if (ui.item(labels[i], 0, y, Ui.ITEM, focus == i)) {
                focus = i;
                app.sound("select");
                if (i == 0) app.activity.screen.open(new HostPage());
                else if (i == 1) app.activity.screen.open(new ConnectPage());
                else app.startGame("single", null, null, 0);
            }
            ui.body(notes[i], 60, y + h, Ui.DIM);
            y += h + Ui.BODY * 1.45f + 10;
        }
    }
}
