package com.sacoop.launcher;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

/**
 * The list of open games (common/api/lobby of the PC mod, format 2): the hosts' announcements on the topic
 * sacoop-lobby-2 of four ntfy servers, a request on the game's own topic and the host's sealed answer. The list is read
 * here; the request's key and the answer go through Native (the same C++ as the PC launcher's).
 */
final class Lobby {
    static final String TOPIC = "sacoop-lobby-2";
    static final int KEPT_SEC = 330;
    static int protocol = BuildInfo.PROTOCOL;  // the installed mod's (App.modChanged): its game is the one that joins
    static final String[] SERVERS = {"https://ntfy.sh", "https://ntfy.envs.net", "https://ntfy.hostux.net", "https://ntfy.mzte.de"};

    static final class Game {
        String id = "", language = "ru", version = "", host = "", mission = "", modVersion = "";
        byte[] pub, commit;
        int players = 1, max = 2, protocol;

        boolean compatible() {
            return protocol == Lobby.protocol;
        }
    }

    // ---------------------------------------------------------------- the list
    static List<Game> collect(List<String> messages) {
        Map<String, Game> games = new LinkedHashMap<>();
        List<String[]> ends = new ArrayList<>();
        for (String text : messages) {
            String[] f = text.split(" ", -1);
            if (f.length == 3 && f[0].equals("GONE") && isHex(f[1], 16) && isHex(f[2], 32)) {
                ends.add(new String[] {f[1], f[2]});
                continue;
            }
            Game g = parse(f);
            if (g != null) games.put(g.id, g);  // the later message of the same game: its players now
        }
        List<Game> list = new ArrayList<>();
        for (Game g : games.values()) {
            boolean ended = false;
            for (String[] e : ends)
                if (e[0].equals(g.id) && java.util.Arrays.equals(commitOf(unhex(e[1])), g.commit)) ended = true;
            if (!ended) list.add(g);
        }
        Collections.sort(list, (a, b) -> a.compatible() != b.compatible() ? (a.compatible() ? -1 : 1) : b.players - a.players);
        return list;
    }

    private static Game parse(String[] f) {
        if (f.length != 10 || !f[0].equals("GAME") || !isHex(f[1], 16) || !isHex(f[2], 64) || !isHex(f[3], 16)) return null;
        Game g = new Game();
        g.id = f[1].toLowerCase(Locale.ROOT);
        g.pub = unhex(f[2]);
        g.commit = unhex(f[3]);
        if (!idOf(g.pub, g.commit).equals(g.id)) return null;  // another key with somebody's id
        try {
            g.players = Integer.parseInt(f[4]);
            g.max = Integer.parseInt(f[5]);
        } catch (NumberFormatException e) {
            return null;
        }
        if (g.max < 2 || g.max > 4 || g.players < 1 || g.players > g.max) return null;
        g.language = f[6].equals("en") ? "en" : "ru";
        g.version = text(f[7], 16);
        g.host = text(f[8], 64);
        g.mission = text(f[9], 96);
        if (g.version == null || g.host == null || g.mission == null || g.host.isEmpty()) return null;
        int slash = g.version.indexOf('/');
        g.modVersion = slash < 0 ? g.version : g.version.substring(0, slash);
        try {
            g.protocol = slash < 0 ? 0 : Integer.parseInt(g.version.substring(slash + 1));
        } catch (NumberFormatException e) {
            g.protocol = 0;
        }
        return g;
    }

    static String idOf(byte[] pub, byte[] commit) {
        byte[] both = new byte[pub.length + commit.length];
        System.arraycopy(pub, 0, both, 0, pub.length);
        System.arraycopy(commit, 0, both, pub.length, commit.length);
        return hex(hmac("sacoop-lobby-id", both), 8);
    }

    private static byte[] commitOf(byte[] secret) {
        byte[] mac = hmac("sacoop-lobby-end", secret), out = new byte[8];
        System.arraycopy(mac, 0, out, 0, 8);
        return out;
    }

    private static byte[] hmac(String key, byte[] data) {
        try {
            Mac m = Mac.getInstance("HmacSHA512");
            m.init(new SecretKeySpec(key.getBytes(StandardCharsets.US_ASCII), "HmacSHA512"));
            return m.doFinal(data);
        } catch (Exception e) {
            return new byte[64];
        }
    }

    private static final class Message {
        final long time;
        final String text;

        Message(long time, String text) {
            this.time = time;
            this.text = text;
        }
    }

    /**
     * The messages of a topic on every server at once (6 s each), the oldest first by the servers' clocks
     * (nat::SignalReplies::ByTime): a server that missed the last one would put an older one after it.
     */
    static List<String> poll(String topic, String since) {
        List<Message> all = Collections.synchronizedList(new ArrayList<>());
        CountDownLatch done = new CountDownLatch(SERVERS.length);
        for (String base : SERVERS)
            new Thread(() -> {
                try {
                    Http.Response r = Http.request("GET", base + "/" + topic + "/json?poll=1&since=" + since, null, 6000);
                    if (r.status == 200)
                        for (String line : r.body.split("\n")) {
                            String t = messageText(line);
                            if (t != null && all.size() < 1024) all.add(new Message(messageTime(line), t));
                        }
                } finally {
                    done.countDown();
                }
            }).start();
        try {
            done.await(8, TimeUnit.SECONDS);
        } catch (InterruptedException ignored) {
        }
        List<Message> sorted;
        synchronized (all) {
            sorted = new ArrayList<>(all);
        }
        Collections.sort(sorted, (a, b) -> Long.compare(a.time, b.time));
        List<String> texts = new ArrayList<>();
        for (Message m : sorted) texts.add(m.text);
        return texts;
    }

    /**
     * Our game that fell (or was swiped away) while it stood in the list leaves it: the mod keeps the words of its end in
     * this file (lobby::KeepEnd) and takes the file away itself when it lives to send them.
     */
    static void sendEnd(File file) {
        if (!file.isFile() || file.length() > 256) return;
        try {
            String text = new String(Files.readAllBytes(file.toPath()), StandardCharsets.US_ASCII);
            String[] f = text.split(" ", -1);
            if (f.length != 3 || !f[0].equals("GONE") || !isHex(f[1], 16) || !isHex(f[2], 32)) return;
            //noinspection ResultOfMethodCallIgnored
            if (anyServer("POST", "/" + TOPIC, text)) file.delete();
        } catch (IOException ignored) {  // the mod's next start tries again
        }
    }

    /** one request to every server at once; true as soon as one took it (the others go on), false when none did */
    static boolean anyServer(String method, String path, String body) {
        AtomicInteger ok = new AtomicInteger(), done = new AtomicInteger();
        for (String base : SERVERS)
            new Thread(() -> {
                if (Http.request(method, base + path, body, 6000).status == 200) ok.incrementAndGet();
                done.incrementAndGet();
            }).start();
        try {
            while (ok.get() == 0 && done.get() < SERVERS.length) Thread.sleep(50);
        } catch (InterruptedException ignored) {
        }
        return ok.get() > 0;
    }

    /** the text of a message event in a line of ntfy's JSON, as MessageText in NatTraversal.cpp reads it */
    static String messageText(String line) {
        if (!line.contains("\"event\":\"message\"")) return null;
        int m = line.indexOf("\"message\":\"");
        if (m < 0) return null;
        int e = line.indexOf('"', m + 11);
        return e < 0 ? null : line.substring(m + 11, e);
    }

    static long messageTime(String line) {
        int t = line.indexOf("\"time\":"), e = t + 7;
        if (t < 0) return 0;
        while (e < line.length() && Character.isDigit(line.charAt(e))) ++e;
        return e == t + 7 || e > t + 25 ? 0 : Long.parseLong(line.substring(t + 7, e));
    }

    // ---------------------------------------------------------------- a request to join
    static final class Request {
        final Game game;
        final String nickname, reply;
        final String[] pair;  // the request's own key: private, public (hex)
        final long since = System.currentTimeMillis();
        volatile int answer = -2;  // -2 waiting, 1 yes, 0 no, -3 silent
        volatile String code = "", password = "";

        Request(Game game, String nickname, String reply, String[] pair) {
            this.game = game;
            this.nickname = nickname;
            this.reply = reply;
            this.pair = pair;
        }
    }

    static String askTopic(String id) {
        return "sacoop-ask-" + id;
    }

    static String replyTopic(String reply) {
        return "sacoop-reply-" + reply;
    }

    /** null when no server took it (or the native part is missing) */
    static Request ask(Game g, String nickname) {
        if (!Native.OK) return null;
        String[] pair = Native.newPair();
        if (pair == null || pair.length != 2) return null;
        byte[] r = new byte[12];
        new SecureRandom().nextBytes(r);
        String nick = nickname.length() > 20 ? nickname.substring(0, 20) : nickname;
        Request req = new Request(g, nick, hex(r, 12), pair);
        String text = "ASK " + hex(nick.getBytes(StandardCharsets.UTF_8), 64) + " " + req.reply + " " + pair[1];
        return anyServer("POST", "/" + askTopic(g.id), text) ? req : null;
    }

    /** one look for the host's answer; true when it came (or the wait is over) */
    static boolean check(Request req) {
        if (req.answer != -2) return true;
        for (String text : poll(replyTopic(req.reply), "90s")) {
            String[] out = Native.openAnswer(req.pair[0], req.pair[1], req.reply, hex(req.game.pub, 32), req.game.id, text);
            if (out == null || out.length != 3) continue;
            int res = Integer.parseInt(out[0]);
            if (res < 0) continue;  // another host's, or another request's
            req.code = out[1];
            req.password = out[2];
            req.answer = res;
            return true;
        }
        if (System.currentTimeMillis() - req.since > 75000) req.answer = -3;  // the host did not answer: as the PC's Silent
        return req.answer != -2;
    }

    // ---------------------------------------------------------------- hex
    static boolean isHex(String s, int len) {
        if (s.length() != len) return false;
        for (int i = 0; i < len; ++i)
            if (Character.digit(s.charAt(i), 16) < 0) return false;
        return true;
    }

    static byte[] unhex(String s) {
        byte[] b = new byte[s.length() / 2];
        for (int i = 0; i < b.length; ++i)
            b[i] = (byte) (Character.digit(s.charAt(2 * i), 16) << 4 | Character.digit(s.charAt(2 * i + 1), 16));
        return b;
    }

    static String hex(byte[] b, int max) {
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < Math.min(max, b.length); ++i) s.append(String.format(Locale.ROOT, "%02x", b[i] & 0xFF));
        return s.length() == 0 ? "-" : s.toString();
    }

    /** a name or a title: no control characters, nor the marks that turn text around (PlainText of Lobby.cpp) */
    private static String text(String hex, int max) {
        if (hex.equals("-")) return "";
        if (hex.length() % 2 != 0 || hex.length() / 2 > max) return null;
        for (int i = 0; i < hex.length(); ++i)
            if (Character.digit(hex.charAt(i), 16) < 0) return null;
        String s = new String(unhex(hex), StandardCharsets.UTF_8);
        for (int i = 0; i < s.length(); ++i) {
            char c = s.charAt(i);
            if (c < 32 || c == 127 || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)
                || c == 0x061C || c == 0xFEFF)
                return null;
        }
        return s;
    }

    private Lobby() {}
}
