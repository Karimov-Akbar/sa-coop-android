package com.sacoop.launcher;

import java.util.List;
import java.util.Locale;
import java.util.Random;

/** «A1 Android: главная»: the menu, the logo, what is new, the update's bar, the start; a character on the right. */
final class MainPage extends Page {
    // the PC launcher's characters of the loading screens (kHeroes): their file, right gap, width and height in its
    // units. The design's frame shows the first one 0.6089 of that (its width in both; the PC's picture ends at that
    // frame's bottom, so here it stands on this one's); the others keep their sizes to it, as on the PC
    private static final String[] HERO = {"screen11.png", "screen15.png", "screen07.png", "screen09.png", "screen14.png",
                                          "screen01.png", "screen02.png", "screen04.png"};
    private static final float[][] SIZE = {{0, 520, 651}, {0, 581, 651}, {40, 389, 647}, {40, 404, 651},
                                           {0, 584, 652}, {0, 520, 651}, {0, 520, 651}, {0, 448, 651}};
    private static final float K = 0.6089f, BOTTOM = 412f;
    private static final long STAYS = 15000, FADES = 1000, BANNER = 4500;  // ms, as the PC's

    private final Random random = new Random();
    private int hero = random.nextInt(HERO.length), next = -1;
    private long heroAt = System.currentTimeMillis() + STAYS;
    private boolean readAhead;

    private static final int SETTINGS = 0, HELP = 1, UPDATES = 2, START = 3;

    MainPage() {
        focus = START;  // the design's selected item
    }

    @Override
    void shown() {
        heroAt = System.currentTimeMillis() + STAYS;
        next = -1;
        if (!readAhead) {  // the others decoded off the screen's thread: a dissolve starts without a hitch
            readAhead = true;
            Ui ui = app.activity.screen.ui;
            app.run(() -> {
                for (String h : HERO) ui.picture(h);
            });
        }
    }

    @Override
    void draw(Ui ui) {
        ui.cover("main.png", -ui.left, -ui.above, ui.W + ui.left + ui.right, Ui.H + 2 * ui.above);
        heroes(ui);

        // the menu in one row at the top
        float x = 0;
        if (ui.item(Tr.t("Настройки", "Options"), x, 6, Ui.ROW, focus == SETTINGS)) open(new SettingsPage(), SETTINGS);
        x += 48.08f + ui.width(ui.menu, Ui.ROW, Tr.t("Настройки", "Options"));
        if (ui.item(Tr.t("Помощь", "Help"), x, 6, Ui.ROW, focus == HELP)) open(new HelpPage(), HELP);

        ui.image("logo.png", 40, 62, 220, 65, 255);
        news(ui);
        status(ui);

        if (ui.item(Tr.t("Начать игру", "Start game"), 44, Ui.H - 29.6f - ui.itemHeight(Ui.ITEM), Ui.ITEM, focus == START)) {
            if (app.data.state == GameData.State.READY) open(new StartPage(), START);
            else open(new InstallPage(), START);
        }
        banner(ui);
    }

    private void open(Page p, int item) {
        focus = item;
        app.sound("select");
        app.activity.screen.open(p);
    }

    /** «Новости»: the newest release's version and the titles of its first list, the link to every update */
    private void news(Ui ui) {
        float x = 40, y = 138;
        Releases.Release r = app.latest();
        List<Releases.Section> text = r != null ? r.sections() : null;
        ui.text(ui.menu, Ui.CARD, 1.2f, r != null ? Tr.t("Что нового в ", "What's new in ") + r.version : Tr.t("Что нового", "What's new"), x, y, Ui.GRAY, 0);
        y += Ui.CARD * 1.2f + 10;
        if (r == null) {
            String s = app.releasesState == 0 ? Tr.t("Загружаем новости...", "Loading the news...")
                                              : Tr.t("Не удалось загрузить новости.", "Could not load the news.");
            ui.body(s, x, y, Ui.DIM);
            y += Ui.BODY * 1.45f;
        } else if (!text.isEmpty()) {
            List<String> items = text.get(0).items;
            for (int i = 0; i < Math.min(3, items.size()); ++i) {
                ui.rect(x + 12, y + Ui.BODY * 1.45f / 2 - 1.5f, 3, 3, Ui.GRAY);
                ui.body(ui.fit(ui.text, Ui.BODY, Releases.title(items.get(i)), 285 - 24), x + 24, y, Ui.GRAY);
                y += Ui.BODY * 1.45f;
            }
        }
        y += 10;
        if (ui.link(Tr.t("Все обновления", "All updates"), x, y, false, focus == UPDATES)) open(new UpdatesPage(), UPDATES);
    }

    /** an update of the mod in the status line: the label, the value, its share, then a tap's answer; false when there is none */
    private boolean update(Ui ui, float x, float top, float w) {
        ModUpdate m = app.mod;
        String label, value;
        float frac = 0;
        int colour = Ui.SELECTED;
        switch (m.state) {
            case WORKING:
                label = Tr.t("Обновление ", "Updating to ") + m.latest.version;
                value = sizes(m.done, m.latest.size);
                frac = (float) m.done / m.latest.size;
                break;
            case DONE:
                label = Tr.t("Мод обновлён", "The mod is updated");
                value = m.installed.version;
                frac = 1;
                break;
            case AVAILABLE:
                label = Tr.f("Вышла версия %s", "Version %s is out", m.latest.version);
                value = Tr.t("Обновить", "Update");
                break;
            case NEW_APK:
                label = Tr.f("Вышел APK %s", "APK %s is out", m.latest.version);
                value = Tr.t("Открыть", "Open");
                break;
            case FAILED:
                label = Tr.t("Не удалось обновить", "Update failed");
                value = Tr.t("Повторить", "Try again");
                colour = Ui.ERROR;
                break;
            default:
                return false;
        }
        ui.status(label, value, frac, x, top, w, false, colour);
        if (m.state == ModUpdate.State.WORKING || m.state == ModUpdate.State.DONE || !ui.hit(x, top - 6, w, ui.statusHeight(false) + 10)) return true;
        app.sound("select");
        if (m.state == ModUpdate.State.NEW_APK) app.openUrl("https://github.com/" + Releases.REPO + "/releases/latest");
        else m.start();
        return true;
    }

    /** the launcher's own update in the same line, once the mod's is in: the player's tap starts it */
    private boolean apkUpdate(Ui ui, float x, float top, float w) {
        ApkUpdate a = app.apk;
        String label, value = "";
        float frac = 0;
        int colour = Ui.SELECTED;
        switch (a.state) {
            case AVAILABLE:
                label = Tr.f("Вышел APK %s", "APK %s is out", a.latest.version);
                value = Tr.t("Обновить", "Update");
                break;
            case WORKING:
            case ASKING:
                label = Tr.t("Обновление ", "Updating to ") + a.latest.version;
                value = sizes(a.done, a.latest.size);
                frac = (float) a.done / a.latest.size;
                break;
            case FAILED:
            case REFUSED:
                label = Tr.t("Не удалось обновить", "Update failed");
                value = a.state == ApkUpdate.State.FAILED ? Tr.t("Повторить", "Try again") : Tr.t("Открыть", "Open");
                colour = Ui.ERROR;
                break;
            default:
                return false;
        }
        ui.status(label, value, frac, x, top, w, false, colour);
        // ASKING too: the system's question may have been closed without an answer
        if (a.state == ApkUpdate.State.WORKING || !ui.hit(x, top - 6, w, ui.statusHeight(false) + 10)) return true;
        app.sound("select");
        if (a.state == ApkUpdate.State.REFUSED) app.openUrl("https://github.com/" + Releases.REPO + "/releases/latest");
        else a.start();
        return true;
    }

    /** the PC launcher's banner over the page once the mod is updated: the game's own «mission passed» */
    private void banner(Ui ui) {
        if (app.mod.state != ModUpdate.State.DONE) return;
        long now = System.currentTimeMillis();
        if (app.bannerUntil == 0) {
            app.bannerUntil = now + BANNER;
            app.sound("mission");
        }
        if (now >= app.bannerUntil) return;
        ui.wakeAt(app.bannerUntil);
        // over the character, clear of the left column
        String passed = Tr.t("Миссия пройдена!", "Mission passed!");
        float cx = Math.min((390 + ui.W) / 2, ui.W - ui.width(ui.pricedown, 38, passed) / 2 - 8);
        ui.centred(ui.pricedown, 38, passed, cx, 128, Ui.GOLD);
        ui.centred(ui.pricedown, 26, "SA:COOP " + app.mod.installed.version + Tr.t(" обновлён", " updated"), cx, 178, Ui.WHITE);
        ui.centred(ui.pricedown, 22, Tr.t("Респект +", "Respect +"), cx, 214, Ui.WHITE);
    }

    /** «Status»: an update of the mod, the game's data coming, or ready */
    private void status(Ui ui) {
        float w = 348.8f, x = 40, top = Ui.H - 95.6f - ui.statusHeight(false);
        GameData d = app.data;
        if (d.state == GameData.State.READY && app.mod.state != ModUpdate.State.WORKING && apkUpdate(ui, x, top, w)) return;
        if ((d.state == GameData.State.READY || app.mod.state == ModUpdate.State.WORKING) && update(ui, x, top, w)) return;
        String label, value = "", page = null;
        float frac = 0;
        int colour = Ui.SELECTED;
        switch (d.state) {
            case DOWNLOADING:
            case PAUSED:
            case WAITING_WIFI:
                label = d.state == GameData.State.PAUSED ? Tr.t("Скачивание на паузе", "Download paused")
                                                         : Tr.t("Скачиваем игру", "Downloading the game");
                value = sizes(d.done, d.total);
                frac = d.fraction();
                break;
            case NEEDED:
            case NO_SPACE:
                label = Tr.t("Нужно скачать игру", "Download the game");
                value = gb(d.total);
                break;
            case FAILED:
                label = Tr.t("Ошибка: игра не скачана", "Error: game not downloaded");
                colour = Ui.ERROR;
                break;
            case CHECKING:
                label = Tr.t("Проверка файлов", "Checking files");
                break;
            default: {
                Releases.Release r = app.latest();
                // a release without mod.list (up to 0.3.5): its page
                if (r != null && Releases.compare(r.version, app.mod.installed.version) > 0) {
                    label = Tr.f("Вышла версия %s", "Version %s is out", r.version);
                    value = Tr.t("Открыть", "Open");
                    page = r.url;
                } else {
                    label = Tr.t("Готово к игре", "Ready to play");
                    value = app.mod.installed.version;
                    frac = 1;
                }
            }
        }
        ui.status(label, value, frac, x, top, w, false, colour);
        if (page != null && ui.hit(x, top - 6, w, ui.statusHeight(false) + 10)) {
            app.sound("select");
            app.openUrl(page);
        }
    }

    /** "2,8 ГБ", from ten on "12 ГБ", as the design writes them */
    static String gb(long bytes) {
        double g = bytes / 1073741824.0;
        return String.format(Tr.locale(), g < 10 ? "%.1f" : "%.0f", g) + Tr.t(" ГБ", " GB");
    }

    static String sizes(long done, long total) {
        String of = Tr.t(" из ", " of ");
        if (total < (1L << 30)) return (done >> 20) + of + (total >> 20) + Tr.t(" МБ", " MB");
        return String.format(Tr.locale(), "%.1f%s%.1f", done / 1073741824.0, of, total / 1073741824.0) + Tr.t(" ГБ", " GB");
    }

    /** one character, and while they change two of them dissolving, as on the PC (Painter::Mix there) */
    private void heroes(Ui ui) {
        long now = System.currentTimeMillis();
        if (next < 0 && now >= heroAt) {
            do next = random.nextInt(HERO.length); while (next == hero);
            heroAt = now;
        }
        float t = next < 0 ? 0 : (float) (now - heroAt) / FADES;
        if (t >= 1) {
            hero = next;
            next = -1;
            heroAt = now + STAYS;
            t = 0;
        }
        float e = t * t * (3 - 2 * t);  // smoothstep, as the PC's
        drawHero(ui, hero, (int) (255 * (1 - e)));
        if (next >= 0) {
            drawHero(ui, next, (int) (255 * e));
            ui.wantFrame = true;
        } else {
            ui.wakeAt(heroAt);
        }
    }

    private void drawHero(Ui ui, int i, int alpha) {
        float w = SIZE[i][1] * K, h = SIZE[i][2] * K;
        ui.image(HERO[i], ui.W + ui.right - SIZE[i][0] * K - w, BOTTOM - h, w, h, alpha);
    }
}
