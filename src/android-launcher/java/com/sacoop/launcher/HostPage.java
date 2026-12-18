package com.sacoop.launcher;

import java.util.List;

/**
 * «Создать игру», the PC launcher's page: the save, and the settings of the SA:COOP window (coop.ini [server], [net]
 * password, [lobby] public). Before the game starts its saves are copied (Saves.backup).
 */
final class HostPage extends Page {
    private static final int SAVE = 0, PLAYERS = 1, PASSWORD = 2, LISTED = 3, FIRE = 4, LIFE = 5, TELEPORT = 6, CHEATS = 7, START = 8;
    private static final float WIDE = 597;

    private List<Saves.Slot> slots;
    private boolean editing;
    private String error = "";

    HostPage() {
        focus = START;  // the settings stay from the last game
    }

    @Override
    void shown() {
        slots = Saves.list(app.files());
    }

    private int slot() {
        return app.hostSlot != 0 ? app.hostSlot : Saves.newest(slots);
    }

    @Override
    void draw(Ui ui) {
        ui.corner("back6.jpg");
        ui.title(Tr.t("Создать игру", "Host a game"));
        CoopIni ini = app.ini;
        int players = Math.max(2, Math.min(4, ini.getInt("server", "max_players", 2)));
        String password = ini.get("net", "password", "");
        boolean listed = ini.getBool("lobby", "public", false);

        if (row(ui, SAVE, Tr.t("Сохранение", "Save"), slot() > 0 ? Tr.t("Слот ", "Slot ") + slot() : Tr.t("Новая игра", "New game")))
            app.activity.screen.open(new SavesPage());
        if (row(ui, PLAYERS, Tr.t("Игроков", "Players"), String.valueOf(players)))
            set("server", "max_players", String.valueOf(players == 4 ? 2 : players + 1));
        String label = Tr.t("Пароль", "Password");
        if (editing ? ui.typedRow(label, password, 0, y(ui, PASSWORD), WIDE)
                    : row(ui, PASSWORD, label, password.isEmpty() ? Tr.t("Нет", "None") : "••••")) {
            app.edit(password, 32, false, t -> ini.set("net", "password", t.trim()), () -> {
                editing = false;
                ini.save();
            });
            editing = true;
        }
        if (row(ui, LISTED, Tr.t("В списке игр", "In the games list"), listed ? Tr.t("Да", "Yes") : Tr.t("Нет", "No")))
            set("lobby", "public", listed ? "0" : "1");
        String on = Tr.t("Вкл.", "On"), off = Tr.t("Выкл.", "Off"), may = Tr.t("Можно", "Yes"), mayNot = Tr.t("Нельзя", "No");
        toggle(ui, FIRE, Tr.t("Урон по своим", "Friendly fire"), "friendly_fire", false, on, off);
        toggle(ui, LIFE, Tr.t("Общая жизнь", "Shared life"), "shared_life", false, on, off);
        toggle(ui, TELEPORT, Tr.t("/tp и /tphere", "/tp and /tphere"), "partner_teleport", true, may, mayNot);
        toggle(ui, CHEATS, Tr.t("Чит-коды", "Cheat codes"), "partner_cheats", true, may, mayNot);

        if (ui.item(Tr.t("Создать", "Host"), 0, y(ui, START), Ui.ITEM, focus == START)) {
            focus = START;
            Saves.backup(app.files(), app.coopDir);
            if (!app.startGame("host", null, ini.get("net", "password", ""), slot())) {
                error = App.notWritten();
                app.sound("error");
            }
        }
        if (!error.isEmpty()) ui.body(ui.fit(ui.text, Ui.BODY, error, ui.W - 270 - Ui.BACK_W), 270, y(ui, START) + 13, Ui.ERROR);
        note(ui);
    }

    /** only where the row's name does not say it all, as on the PC */
    private void note(Ui ui) {
        switch (focus) {
            case SAVE:
                ui.note(Tr.t("Сохранение", "Save"), Saves.about(slot(), slots) + Tr.t("Перед каждой игрой лаунчер делает копию сохранений. Вернуть её можно в списке слотов.",
                        "Before each game the launcher copies the saves. A copy can be put back in the list of slots."), WIDE);
                break;
            case PLAYERS: ui.note(Tr.t("Игроков", "Players"), Tr.t("Считая вас.", "You count too."), WIDE); break;
            case PASSWORD:
                ui.note(Tr.t("Пароль", "Password"), Tr.t("Без пароля войдёт любой, у кого есть код.", "Without a password anyone with the code gets in."), WIDE);
                break;
            case LISTED:
                ui.note(Tr.t("В списке игр", "In the games list"), Tr.t("Игру увидят все в лаунчере. Войдёт только тот, кого вы примете.",
                        "Everybody sees the game in the launcher. Only the one you let in joins."), WIDE);
                break;
            case LIFE:
                ui.note(Tr.t("Общая жизнь", "Shared life"), Tr.t("Если напарник погибнет, ваша сюжетная миссия провалится.",
                        "If a partner dies, your story mission fails."), WIDE);
                break;
            case TELEPORT:
                ui.note(Tr.t("/tp и /tphere", "/tp and /tphere"), Tr.t("Команды чата: /tp переносит к игроку, /tphere зовёт его к себе.",
                        "Chat commands: /tp goes to a player, /tphere brings one over."), WIDE);
                break;
            case CHEATS: ui.note(Tr.t("Чит-коды", "Cheat codes"), Tr.t("Запрет действует и на вас.", "The ban holds for you too."), WIDE); break;
            default: break;
        }
    }

    private static float y(Ui ui, int i) {
        return 66 + i * ui.rowHeight();
    }

    private boolean row(Ui ui, int i, String label, String value) {
        if (!ui.row(label, value, 0, y(ui, i), WIDE, focus == i)) return false;
        focus = i;
        app.sound("select");
        return true;
    }

    private void toggle(Ui ui, int i, String label, String key, boolean def, String yes, String no) {
        boolean on = app.ini.getBool("server", key, def);
        if (row(ui, i, label, on ? yes : no)) set("server", key, on ? "0" : "1");
    }

    private void set(String section, String key, String value) {
        app.ini.set(section, key, value);
        app.ini.save();
    }

    @Override
    boolean back() {
        if (!editing) return false;
        app.stopEdit();
        return true;
    }
}
