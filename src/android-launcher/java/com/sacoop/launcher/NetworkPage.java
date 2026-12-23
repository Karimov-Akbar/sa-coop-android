package com.sacoop.launcher;

/** «Проверка связи», the PC launcher's page: NetCheck's answers as they come, then what they mean for the player. */
final class NetworkPage extends Page {
    private NetCheck check;

    @Override
    void shown() {
        if (check == null) start();
    }

    NetCheck check() {
        return check;
    }

    private void start() {
        check = new NetCheck();
        check.run(app);
    }

    @Override
    void draw(Ui ui) {
        ui.corner("back3.jpg");
        ui.title(Tr.t("Проверка связи", "Connection check"));
        NetCheck c = check;
        row(ui, 0, Tr.t("Сеть", "Network"), c.network);
        row(ui, 1, Tr.t("Интернет", "Internet"), c.internet);
        row(ui, 2, Tr.t("Порт через UPnP", "Port through UPnP"), c.upnp);
        row(ui, 3, Tr.t("Внешний IP", "External IP"), c.outer);
        row(ui, 4, "VPN", c.vpn);
        row(ui, 5, Tr.t("Узел ZeroTier", "ZeroTier node"), c.zerotier);
        boolean done = !c.summary.isEmpty();
        ui.bodyWrapped(done ? c.summary : Tr.t("Проверяем. Это займёт до 20 секунд.", "Checking. This takes up to 20 seconds."), 48, 288, Math.min(700, ui.W - 70),
                       done ? Ui.GRAY : Ui.DIM);
        if (done && ui.item(Tr.t("Проверить ещё раз", "Check again"), 0, 360, Ui.ITEM, true)) {
            app.sound("select");
            start();
        }
    }

    private void row(Ui ui, int i, String label, NetCheck.Item item) {
        int colour = item.mark == NetCheck.GOOD ? Ui.SELECTED : item.mark == NetCheck.WARN ? Ui.GOLD : item.mark == NetCheck.BAD ? Ui.ERROR : Ui.NORMAL;
        ui.row(label, item.value, ui.menu, colour, 0, 66 + i * ui.rowHeight(), 597, false);
    }
}
