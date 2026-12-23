package com.sacoop.launcher;

import java.util.ArrayList;
import java.util.List;

/**
 * «A3 Android: подключиться»: a code (or an address) typed in or pasted, and the list of open games: a tap on one asks its
 * host to let us in, and the host's yes brings its code and password, sealed for this request alone. Without a code the
 * mod looks for a game nearby (a friend's hotspot, our own Wi-Fi), as its SA:COOP window does.
 */
final class ConnectPage extends Page {
    private static final int NONE = -1, CODE = 0, PASSWORD = 1, JOIN = 2, LIST = 10;
    private static final long REFRESH_MS = 20000, ANSWER_MS = 3000;

    private String code = "", password = "";
    private int editing = NONE;
    private volatile List<Lobby.Game> games = new ArrayList<>();
    private volatile int listState;  // 0 asking, 1 known, -1 failed
    private long refreshed;
    private boolean sending;         // a request on its way to the servers
    private Lobby.Request request;   // sent: its answer is looked for
    private long lastCheck;
    private String note = "";
    private int noteColour = Ui.SELECTED;
    private float scroll;
    String[] link;  // the invite link's id and key (LauncherActivity.joinLink): its host is asked after the player's yes
    private long linkShown;

    ConnectPage() {
        focus = CODE;  // the design's lit field
    }

    @Override
    void shown() {
        code = app.ini.get("net", "host", "");
        password = app.ini.get("net", "password", "");
        refresh();
    }

    /** Any web page opens the launcher with a link at one tap, and Android asks nothing (the PC's browser does, 15.12): the
     *  request goes after a yes. One in the first second is a tap meant for that page. */
    private void linkQuestion(Ui ui) {
        long now = System.nanoTime() / 1000000;
        if (linkShown == 0) linkShown = now;
        ui.title(Tr.t("Вход по ссылке", "Joining by link"));
        ui.bodyWrapped(Tr.t("Попроситься в игру по ссылке?", "Ask to join by this link?") + " "
                       + Tr.t("Хост увидит ваш ник и решит, впускать ли вас.", "The host will see your nickname and decide whether to let you in."),
                       60, 100, ui.W - 120, Ui.GRAY);
        boolean yes = ui.item(Tr.t("Да", "Yes"), 0, 170, Ui.ITEM, false), no = ui.item(Tr.t("Нет", "No"), 0, 222, Ui.ITEM, false);
        if (no) app.activity.screen.back();
        if (!yes || now - linkShown < 1000) return;
        Lobby.Game g = new Lobby.Game();
        g.id = link[0];
        g.pub = Lobby.unhex(link[1]);
        link = null;
        ask(g);
    }

    /** the link carries no nickname of the host's */
    private static String who(Lobby.Game g) {
        return g.host.isEmpty() ? Tr.t("Хост", "The host") : g.host;
    }

    private void refresh() {
        refreshed = System.currentTimeMillis();
        app.run(() -> {
            List<String> messages = Lobby.poll(Lobby.TOPIC, Lobby.KEPT_SEC + "s");
            games = Lobby.collect(messages);
            listState = !messages.isEmpty() || Lobby.anyServer("GET", "/v1/health", null) ? 1 : -1;
            app.redraw();
        });
    }

    @Override
    void draw(Ui ui) {
        if (link != null) {
            linkQuestion(ui);
            return;
        }
        ui.title(Tr.t("Подключиться", "Join"));
        String pasteLabel = Tr.t("Вставить", "Paste");
        if (ui.link(pasteLabel, 490, 102, true, false)) paste();
        if (ui.input(Tr.t("Код приглашения", "Invite code"), code, 60, 74, 430, ui.width(ui.menu, Ui.SMALL, pasteLabel),
                     editing == CODE || (editing == NONE && focus == CODE), false))
            edit(CODE);
        float passW = Math.min(335, ui.W - 520 - 30);  // 16:9 screens are narrower than the design's
        if (ui.input(Tr.t("Пароль", "Password"), password, 520, 74, passW, 0, editing == PASSWORD, true)) edit(PASSWORD);
        boolean nearby = code.trim().isEmpty();
        if (ui.item(nearby ? Tr.t("Найти игру рядом", "Find a game nearby") : Tr.t("Подключиться", "Connect"), 0, 140, Ui.ITEM, focus == JOIN))
            join(code.trim());

        float listW = Math.min(855, ui.W - 30);
        ui.text(ui.menu, Ui.CARD, 1.2f, Tr.t("Открытые игры", "Open games"), 60, 196, Ui.GRAY, 0);
        if (ui.link(Tr.t("Обновить", "Refresh"), listW, 196, true, false)) {
            app.sound("select");
            listState = 0;
            refresh();
        }
        long now = System.currentTimeMillis();
        boolean waiting = sending || request != null;
        if (!waiting && now - refreshed >= REFRESH_MS) refresh();
        ui.wakeAt(waiting ? now + 500 : refreshed + REFRESH_MS);
        list(ui, listW, waiting);

        if (request != null) answer(request);
        if (!note.isEmpty()) ui.body(ui.fit(ui.text, Ui.BODY, note, ui.W - 60 - Ui.BACK_W), 60, 380, noteColour);
    }

    private void list(Ui ui, float listW, boolean waiting) {
        float top = 232, bottom = Ui.H - Ui.BACK_H - 4, rowH = 46;
        List<Lobby.Game> list = games;
        if (list.isEmpty()) {
            String s = listState == 0 ? Tr.t("Загружаем список...", "Loading the list...")
                     : listState < 0 ? Tr.t("Не удалось загрузить список: нет связи с его сервером.", "Could not load the list: no connection to its server.")
                                     : Tr.t("Открытых игр пока нет.", "There are no open games yet.");
            ui.body(s, 60, top + 10, Ui.DIM);
            return;
        }
        // drag the list when it is longer than its room
        float room = bottom - top, full = list.size() * rowH;
        if (ui.down && ui.dragged && ui.downY >= top && ui.downY < bottom) {
            scroll -= ui.curY - ui.downY;
            ui.downY = ui.curY;
        }
        scroll = Math.max(0, Math.min(full - room, scroll));
        ui.c.save();
        ui.c.clipRect(0, top - 6, ui.W, bottom);
        for (int i = 0; i < list.size(); ++i) {
            float y = top + i * rowH - scroll;
            if (y + rowH < top || y > bottom) continue;
            Lobby.Game g = list.get(i);
            boolean sel = focus == LIST + i || ui.pressing(0, y, listW, rowH);
            int colour = !g.compatible() ? 0xFF2E3742 : sel ? Ui.SELECTED : Ui.NORMAL;
            float mid = y + rowH / 2;
            ui.text(ui.input, Ui.INPUT, 1.3f, ui.fit(ui.input, Ui.INPUT, g.host, 210), 60, mid - Ui.INPUT * 1.3f / 2, colour, 0);
            String mission = g.compatible() ? (g.mission.isEmpty() ? "-" : g.mission)
                                            : Tr.t("Другая версия мода: ", "Different mod version: ") + g.modVersion;
            float mw = listW - 60 - 220 - 150 - 80;
            ui.text(ui.text, Ui.BODY, 1.45f, ui.fit(ui.text, Ui.BODY, mission, mw - 10), 280, mid - Ui.BODY * 1.45f / 2, colour, 0);
            ui.text(ui.menu, Ui.CARD, 1.2f, g.players + Tr.t(" из ", " of ") + g.max, 280 + mw, mid - Ui.CARD * 1.2f / 2, colour, 0);
            ui.text(ui.menu, Ui.CARD, 1.2f, g.language.toUpperCase(), 280 + mw + 150, mid - Ui.CARD * 1.2f / 2, colour, 0);
            if (sel) ui.image("cross.png", 14, y - 5, 34, 56, 255);
            if (ui.hit(0, Math.max(y, top), listW, Math.min(y + rowH, bottom) - Math.max(y, top)) && !waiting) {
                focus = LIST + i;
                if (!g.compatible()) fail(Tr.t("Другая версия мода: ", "Different mod version: ") + g.modVersion);
                else if (g.players >= g.max) fail(Tr.t("В этой игре нет свободных мест.", "This game is full."));
                else ask(g);
            }
        }
        ui.c.restore();
    }

    private void ask(Lobby.Game g) {
        if (!Native.OK) {
            fail(Tr.t("В этой сборке заявки не работают. Войдите по коду хоста.", "Requests do not work in this build. Join with the host's code."));
            return;
        }
        app.sound("select");
        say(Tr.t("Заявка отправлена. Ждём ответа хоста ", "The request has been sent. Waiting for the host ") + (g.host.isEmpty() ? "" : " " + g.host) + ".",
            Ui.SELECTED);
        sending = true;
        String nick = app.nick();
        app.run(() -> {
            Lobby.Request r = Lobby.ask(g, nick);
            app.note(r != null ? "a request to an open game sent" : "a request to an open game: no server took it");
            app.post(() -> {
                sending = false;
                request = r;
                if (r == null) fail(Tr.t("Не удалось отправить заявку. Проверьте интернет.", "Could not send the request. Check the internet."));
                app.activity.screen.invalidate();
            });
        });
    }

    /** the request's answer looked for every 3 s; the host's yes starts the game with its code */
    private void answer(Lobby.Request r) {
        if (r.answer == -2) {
            long now = System.currentTimeMillis();
            if (now - lastCheck < ANSWER_MS) return;
            lastCheck = now;
            app.run(() -> {
                Lobby.check(r);
                app.redraw();
            });
            return;
        }
        request = null;
        app.note("the host " + (r.answer == 1 ? "let us in" : r.answer == 0 ? "refused" : "did not answer"));
        if (r.answer == 1) start(r.code, r.password);
        else if (r.answer == 0) fail(who(r.game) + Tr.t(" отклонил вашу заявку.", " declined your request."));
        else fail(who(r.game) + Tr.t(" не ответил. Попробуйте ещё раз или попросите код.", " did not answer. Try again or ask for the code."));
    }

    private void join(String c) {
        focus = JOIN;
        int kind = c.isEmpty() || !Native.OK ? 1 : Native.codeKind(c);
        if (kind == 3) {
            fail(Tr.t("Это код от старой версии мода. Попросите хоста обновить мод.", "This code is from an older version of the mod. Ask the host to update the mod."));
        } else if (kind == 0 && c.indexOf('.') < 0) {  // with a dot it may be a name of an address: the mod asks for it
            fail(Tr.t("Это не код приглашения. В нём 20 знаков, вставьте его целиком.", "This is not an invite code. A code has 20 characters. Paste all of it."));
        } else {
            start(c, password);
        }
    }

    private void start(String c, String pass) {
        app.ini.set("net", "host", c);
        app.ini.set("net", "password", pass);
        app.ini.save();
        if (!app.startGame("join", c, pass, 0)) fail(App.notWritten());
    }

    /** the code out of what was copied: a whole message may be, with the code among its words */
    private void paste() {
        String clip = app.clipboard(), found = "";
        if (!Native.OK && clip.length() <= 64) found = clip.trim();
        if (Native.OK)
            for (String word : clip.split("\\s+")) {
                word = word.replaceAll("^[^0-9A-Za-z]+|[^0-9A-Za-z]+$", "");
                if (word.length() > 64 || Native.codeKind(word) == 0) continue;
                found = word;
                break;
            }
        if (found.isEmpty()) {
            fail(Tr.t("В буфере обмена нет кода приглашения.", "There is no invite code in the clipboard."));
            return;
        }
        app.stopEdit();
        app.sound("select");
        code = found;
        note = "";
        focus = JOIN;
    }

    private void say(String s, int colour) {
        note = s;
        noteColour = colour;
    }

    private void fail(String s) {
        say(s, Ui.ERROR);
        app.sound("error");
    }

    private void edit(int which) {
        focus = which;
        app.sound("select");
        app.edit(which == CODE ? code : password, which == CODE ? 64 : 32, which == PASSWORD, t -> {
            if (which == CODE) code = t.trim();
            else password = t;
        }, () -> editing = NONE);
        editing = which;
    }

    @Override
    boolean back() {
        if (editing == NONE) return false;
        app.stopEdit();
        return true;
    }
}
