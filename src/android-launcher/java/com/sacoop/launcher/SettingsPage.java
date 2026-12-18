package com.sacoop.launcher;

import java.util.Locale;

/**
 * «A5 Android: настройки» with every setting of the phone's coop.ini, in the PC launcher's sections: the game, the
 * picture, chat and voice, the launcher. The sections stand in a line over the rows (one row that went through them, as
 * on the PC, hid that there are more). A tap changes a value (the nickname opens the keyboard); the mod reads them at the
 * game's start.
 */
final class SettingsPage extends Page {
    private int section;
    private boolean editingNick;
    private String nick;
    private String noteTitle, note;  // beside the rows: what the chosen one's name does not say
    private int mods;  // graphics mods switched on

    @Override
    void shown() {
        nick = app.nick();
        mods = app.graphics.switchedOn();
    }

    @Override
    void draw(Ui ui) {
        if (ui.W >= 850) ui.corner("back5.jpg");  // on a 16:9 screen the sections' line takes its place
        ui.title(Tr.t("Настройки", "Settings"));
        noteTitle = note = null;
        CoopIni ini = app.ini;
        String[] sections = {Tr.t("Игра", "Game"), Tr.t("Графика", "Picture"), Tr.t("Чат и голос", "Chat, voice"), Tr.t("Лаунчер", "Launcher")};
        float y = 104, w = 597, x = 48;
        for (int k = 0; k < sections.length; ++k) {
            if (ui.link(sections[k], x, 72, false, section == k)) {
                section = k;
                focus = 0;
                app.sound("select");
            }
            x += ui.width(ui.menu, Ui.SMALL, sections[k]) + 36;
        }
        int i = 0;
        switch (section) {
            case 0: {
                if (editingNick ? ui.typedRow(Tr.t("Ник", "Nickname"), nick, 0, y, w) : row(ui, i, Tr.t("Ник", "Nickname"), nick, y)) editNick();
                ++i;
                y += ui.rowHeight();
                if (row(ui, i++, Tr.t("Язык", "Language"), Tr.en ? "English" : "Русский", y)) {
                    Tr.en = !Tr.en;
                    ini.setBool("game", "english", Tr.en);
                    ini.save();
                }
                y += ui.rowHeight();
                y = toggle(ui, i++, Tr.t("Ники над головами", "Names over heads"), "game", "name_tags", true, y);
                boolean blip = ini.getBool("game", "partner_blip", true), arrow = ini.getBool("game", "partner_arrow", true);
                if (row(ui, i++, Tr.t("Метки игроков", "Players' marks"), !blip ? Tr.t("Нет", "None") : arrow ? Tr.t("Стрелки", "Arrows") : Tr.t("Точки", "Dots"), y)) {
                    // none -> arrows -> dots -> none, as on the PC
                    if (!blip) { ini.setBool("game", "partner_blip", true); ini.setBool("game", "partner_arrow", true); }
                    else if (arrow) ini.setBool("game", "partner_arrow", false);
                    else ini.setBool("game", "partner_blip", false);
                    ini.save();
                }
                y += ui.rowHeight();
                String[] colours = {"", "red", "green", "white", "yellow"};
                String[] colourNames = {Tr.t("Синий", "Blue"), Tr.t("Красный", "Red"), Tr.t("Зелёный", "Green"), Tr.t("Белый", "White"), Tr.t("Жёлтый", "Yellow")};
                String mine = ini.get("player", "mark_colour", "").toLowerCase(Locale.ROOT);
                int c = 0;
                for (int k = 0; k < colours.length; ++k) if (colours[k].equals(mine)) c = k;
                if (row(ui, i++, Tr.t("Цвет моей метки", "My mark's colour"), colourNames[c], y)) {
                    ini.set("player", "mark_colour", colours[(c + 1) % colours.length]);
                    ini.save();
                }
                y += ui.rowHeight();
                y = toggle(ui, i++, Tr.t("GPS к метке", "GPS to the target"), "game", "gps", true, y);
                break;
            }
            case 1: {
                about(i, "SkyGFX", Tr.t("Погода, блики и отражения как на PS2. Если игра с ним вылетает, выключите его.", "The PS2's weather, glares and reflections. Turn it off if the game crashes with it."));
                y = toggle(ui, i++, "SkyGFX", "skygfx", "enabled", true, y);
                if (ini.getBool("skygfx", "enabled", true)) {
                    about(i, Tr.t("Цвета SkyGFX", "SkyGFX colours"), Tr.t("Цвета как на PS2, как на ПК, обычные для телефона или без фильтра.", "The colours of the PS2, of the PC, the phone's own, or no filter."));
                    y = cycle(ui, i++, Tr.t("Цвета SkyGFX", "SkyGFX colours"), "skygfx", "filter", new float[] {1, 2, 0, 3},
                              new String[] {"PS2", Tr.t("ПК", "PC"), Tr.t("Телефон", "Phone"), Tr.t("Без фильтра", "No filter")}, 1, y);
                }
                about(i, Tr.t("Моды графики", "Graphics mods"), Tr.t("Здесь можно добавить PC Assets, другие текстуры и модели.", "Add PC Assets, other textures and models here."));
                if (row(ui, i++, Tr.t("Моды графики", "Graphics mods"), mods == 0 ? Tr.t("Нет", "None") : Tr.t("Вкл.: ", "On: ") + mods, y))
                    app.activity.screen.open(new GraphicsPage());
                y += ui.rowHeight();
                boolean noPause = ini.getBool("game", "no_pause_menu", true);
                about(i, Tr.t("Пауза в сети", "Pause online"), Tr.t("«Мир идёт»: пока у вас открыта карта или меню, игра напарников не останавливается.", "«Runs»: while your map or menu is open the partners' game goes on."));
                if (row(ui, i++, Tr.t("Пауза в сети", "Pause online"), noPause ? Tr.t("Мир идёт", "Runs") : Tr.t("Обычная", "As usual"), y)) {
                    ini.setBool("game", "no_pause_menu", !noPause);
                    ini.save();
                }
                y += ui.rowHeight();
                break;
            }
            case 2: {
                boolean own = ini.getBool("chat", "keyboard", true);
                if (row(ui, i++, Tr.t("Клавиатура чата", "Chat keyboard"), own ? Tr.t("Своя", "Own") : Tr.t("Телефона", "Phone's"), y)) {
                    ini.setBool("chat", "keyboard", !own);
                    ini.save();
                }
                y += ui.rowHeight();
                y = cycle(ui, i++, Tr.t("Строк чата", "Chat lines"), "chat", "lines", new float[] {5, 8, 10, 12, 15, 20}, null, 8, y);
                y = cycle(ui, i++, Tr.t("Размер чата", "Chat size"), "chat", "size", new float[] {0.75f, 1f, 1.25f, 1.5f},
                          new String[] {Tr.t("Мелкий", "Small"), Tr.t("Обычный", "Normal"), Tr.t("Крупный", "Large"), Tr.t("Огромный", "Huge")}, 1f, y);
                y = toggle(ui, i++, Tr.t("Голосовой чат", "Voice chat"), "voice", "enabled", true, y);
                about(i, Tr.t("По расстоянию", "By distance"), Tr.t("Чем дальше напарник, тем тише его голос. При «До 60 м» дальше 60 метров его не слышно.", "The farther a partner, the quieter the voice. With «To 60 m» nothing is heard farther away."));
                y = cycle(ui, i++, Tr.t("По расстоянию", "By distance"), "voice", "proximity", new float[] {0, 1, 2},
                          new String[] {Tr.t("Одинаково", "One volume"), Tr.t("Тише", "Quieter"), Tr.t("До 60 м", "To 60 m")}, 1, y);
                y = cycle(ui, i++, Tr.t("Громкость голоса", "Voice volume"), "voice", "volume", new float[] {0.5f, 1f, 1.5f, 2f, 3f}, null, 1f, y);
                y = cycle(ui, i++, Tr.t("Чувствительность", "Microphone gain"), "voice", "mic_gain", new float[] {0.5f, 1f, 2f, 4f}, null, 1f, y);
                break;
            }
            default: {
                boolean auto = app.launcherBool("auto_update", true);
                about(i, Tr.t("Обновлять мод", "Update the mod"), Tr.t("«Сам»: новая версия мода ставится при запуске лаунчера. «Спрашивать»: только по кнопке «Обновить» на главной.", "«Auto»: a new version of the mod goes in when the launcher starts. «Ask»: only by «Update» on the main page."));
                if (row(ui, i++, Tr.t("Обновлять мод", "Update the mod"), auto ? Tr.t("Сам", "Auto") : Tr.t("Спрашивать", "Ask"), y))
                    app.setLauncher("auto_update", auto ? "0" : "1");
                y += ui.rowHeight();
                if (!app.data.inApk()) {  // the full APK has nothing big to download
                    about(i, Tr.t("Качать по", "Download over"), Tr.t("Для игры и паков. Сам мод весит несколько мегабайт и качается по любой сети.", "For the game and the packs. The mod itself is a few megabytes and comes over any network."));
                    boolean mobile = app.launcherBool("mobile_data", false);
                    if (row(ui, i++, Tr.t("Качать по", "Download over"), mobile ? Tr.t("Любой сети", "Any network") : "Wi-Fi", y))
                        app.setLauncher("mobile_data", mobile ? "0" : "1");
                    y += ui.rowHeight();
                }
                boolean snd = app.launcherBool("sounds", true);
                if (row(ui, i++, Tr.t("Звуки меню", "Menu sounds"), snd ? Tr.t("Вкл.", "On") : Tr.t("Выкл.", "Off"), y))
                    app.setLauncher("sounds", snd ? "0" : "1");
                y += ui.rowHeight();
                y = cycle(ui, i++, Tr.t("Громкость звуков", "Sound volume"), "launcher", "volume", new float[] {0.25f, 0.5f, 0.7f, 1f},
                          new String[] {"25%", "50%", "70%", "100%"}, 0.7f, y);
                row(ui, i++, Tr.t("Версия мода", "Mod version"), app.mod.installed.version, y);
                break;
            }
        }
        ui.note(noteTitle, note, w);
    }

    /** the note of row i, shown while it is the chosen one */
    private void about(int i, String title, String text) {
        if (focus != i) return;
        noteTitle = title;
        note = text;
    }

    private boolean row(Ui ui, int i, String label, String value, float y) {
        if (!ui.row(label, value, 0, y, 597, focus == i)) return false;
        focus = i;
        app.sound("select");
        return true;
    }

    private float toggle(Ui ui, int i, String label, String sec, String key, boolean def, float y) {
        boolean on = app.ini.getBool(sec, key, def);
        if (row(ui, i, label, on ? Tr.t("Вкл.", "On") : Tr.t("Выкл.", "Off"), y)) {
            app.ini.setBool(sec, key, !on);
            app.ini.save();
        }
        return y + ui.rowHeight();
    }

    /** a value out of a list: the next one on each tap; names for the values, or the number itself */
    private float cycle(Ui ui, int i, String label, String sec, String key, float[] values, String[] names, float def, float y) {
        float v = app.ini.getFloat(sec, key, def);
        int at = 0;
        for (int k = 0; k < values.length; ++k)
            if (Math.abs(values[k] - v) < Math.abs(values[at] - v)) at = k;
        String shown = names != null ? names[at] : (values[at] == (int) values[at] ? String.valueOf((int) values[at]) : String.valueOf(values[at]));
        if (row(ui, i, label, shown, y)) {
            float n = values[(at + 1) % values.length];
            app.ini.set(sec, key, n == (int) n ? String.valueOf((int) n) : String.valueOf(n));
            app.ini.save();
        }
        return y + ui.rowHeight();
    }

    private void editNick() {
        focus = 0;
        app.edit(nick, 20, false, t -> nick = t, () -> {
            editingNick = false;
            String n = nick.trim();
            if (n.isEmpty()) n = "Phone";
            nick = n;
            app.ini.set("net", "nick", n);
            app.ini.save();
        });
        editingNick = true;
    }

    @Override
    boolean back() {
        if (!editingNick) return false;
        app.stopEdit();
        return true;
    }
}
