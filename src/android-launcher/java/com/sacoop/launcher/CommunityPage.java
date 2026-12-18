package com.sacoop.launcher;

/**
 * «Сообщество»: the mod's places as the site lists them (site.ts of the mod's site), opened in the phone's apps.
 * YouTube waits for its address: the site has none yet either.
 */
final class CommunityPage extends Page {
    @Override
    void draw(Ui ui) {
        String[][] links = {
            {Tr.t("Новости в Telegram", "News on Telegram"), "https://t.me/cavalier_mods"},
            {Tr.t("Группа в Telegram", "Telegram group"), "https://t.me/sacoop_forum"},
            {"GitHub", "https://github.com/" + Releases.REPO},
            {"LibertyCity", "https://libertycity.ru/files/249104-sacoop-dlja-android-prokhozhdenie.html"},
        };
        ui.corner("back4.jpg");
        ui.title(Tr.t("Сообщество", "Community"));
        float y = 84, h = ui.itemHeight(Ui.ITEM);
        for (int i = 0; i < links.length; ++i) {
            if (ui.item(links[i][0], 0, y, Ui.ITEM, focus == i)) {
                focus = i;
                app.sound("select");
                app.openUrl(links[i][1]);
            }
            y += h;
        }
    }
}
