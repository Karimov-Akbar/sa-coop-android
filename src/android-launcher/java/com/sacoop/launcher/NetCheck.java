package com.sacoop.launcher;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.NetworkCapabilities;

import java.io.File;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * «Проверка связи»: what decides whether friends get in by the invite code, checked the way the mod's server goes about
 * it (the PC launcher's features/netcheck; Windows' firewall gives its place to the phone's network). Every check runs on
 * a thread of its own; the page reads the items as they come.
 */
final class NetCheck {
    static final int WAIT = 0, GOOD = 1, WARN = 2, BAD = 3;

    static final class Item {
        final String value;
        final int mark;

        Item(String value, int mark) {
            this.value = value;
            this.mark = mark;
        }
    }

    private static final Item ASKED = new Item("...", WAIT);
    volatile Item network = ASKED, internet = ASKED, upnp = ASKED, outer = ASKED, vpn = ASKED, zerotier = ASKED;
    volatile String summary = "";  // empty until every check has answered

    void run(App app) {
        ConnectivityManager cm = (ConnectivityManager) app.activity.getSystemService(Context.CONNECTIVITY_SERVICE);
        NetworkCapabilities c = cm != null ? cm.getNetworkCapabilities(cm.getActiveNetwork()) : null;
        boolean tunnel = c != null && c.hasTransport(NetworkCapabilities.TRANSPORT_VPN);
        boolean mobile = c != null && c.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) && !c.hasTransport(NetworkCapabilities.TRANSPORT_WIFI);
        network = c == null ? new Item(Tr.t("Нет", "None"), BAD) : mobile ? new Item(Tr.t("Мобильная", "Mobile"), WARN)
                            : c.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ? new Item("Wi-Fi", GOOD) : new Item(Tr.t("Есть", "Yes"), GOOD);
        vpn = tunnel ? new Item(Tr.t("Включён", "On"), WARN) : new Item(Tr.t("Нет", "None"), GOOD);

        AtomicInteger left = new AtomicInteger(Native.OK ? 3 : 1);
        Runnable done = () -> {
            if (left.decrementAndGet() == 0) {
                conclude();
                app.note("network check: " + network.value + ", internet " + internet.value + ", UPnP " + upnp.value + ", outside IP " + outer.value
                         + ", VPN " + vpn.value + ", ZeroTier " + zerotier.value);
            }
            app.redraw();
        };
        if (!Native.OK) {  // no C++ part: what it asks stays unknown
            upnp = outer = zerotier = new Item("?", WARN);
        }
        app.run(() -> {
            internet = Lobby.anyServer("GET", "/v1/health", null) ? new Item(Tr.t("Есть", "Yes"), GOOD) : new Item(Tr.t("Нет", "No"), BAD);
            done.run();
        });
        if (!Native.OK) return;
        app.run(() -> {
            String[] r = Native.checkUpnp();
            boolean opened = r != null && r.length == 2 && r[0].equals("1");
            upnp = opened ? new Item(Tr.t("Открыт", "Open"), GOOD) : new Item(Tr.t("Нет", "None"), WARN);
            app.redraw();
            int o = Native.checkOuter(r != null && r.length == 2 ? r[1] : "");
            if (mobile && o > 1) o = 2;  // a carrier's phones share its addresses
            outer = o == 1 || o == 4 ? new Item(Tr.t("Свой", "Own"), GOOD)
                  : o == 2 ? new Item(Tr.t("Общий", "Shared"), WARN)
                  : o == 3 ? new Item(Tr.t("Меняет порт", "Port changes"), WARN) : new Item(Tr.t("Не узнать", "Unknown"), WARN);
            done.run();
        });
        app.run(() -> {
            zerotier = Native.checkZeroTier(new File(app.coopDir, "zerotier").getPath() + "/") ? new Item(Tr.t("Доступен", "Yes"), GOOD)
                                                                                                : new Item(Tr.t("Недоступен", "No"), WARN);
            done.run();
        });
    }

    private void conclude() {
        String s;
        if (internet.mark == BAD)
            s = Tr.t("Нет интернета: войти по коду не выйдет. Рядом можно играть через точку доступа.",
                     "No Internet: the code cannot work. Nearby you can play through a hotspot.");
        else if (upnp.mark == GOOD && outer.mark == GOOD)
            s = Tr.t("Друзья смогут войти по коду.", "Friends can join by the code.");
        else if (zerotier.mark == GOOD)
            s = Tr.t("Напрямую друзья могут не подключиться. Тогда мод сам соединит вас через ZeroTier, ставить ничего не нужно.",
                     "Friends may not connect directly. Then the mod connects you through ZeroTier itself, nothing to install.");
        else
            s = Tr.t("Напрямую друзья могут не подключиться, а запасной путь через ZeroTier сейчас недоступен. Попробуйте другую сеть.",
                     "Friends may not connect directly, and the spare way through ZeroTier is out of reach now. Try another network.");
        if (vpn.mark == WARN) s += Tr.t(" Если игра по сети не идёт, выключите VPN.", " If the game over the network does not work, turn the VPN off.");
        summary = s;
    }
}
