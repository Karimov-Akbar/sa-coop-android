package com.sacoop.launcher;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetFileDescriptor;
import android.media.AudioAttributes;
import android.media.SoundPool;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.PublicKey;
import java.security.cert.CertificateFactory;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** What the pages share: coop.ini, the releases, the game's data, the menu's sounds, the work off the screen's thread. */
final class App {
    final LauncherActivity activity;
    final File coopDir;  // Android/data/<package>/files/coop: the mod's folder (aml->GetAndroidDataPath() + "coop")
    final CoopIni ini;
    final ModUpdate mod;
    final GameData data;
    final ApkUpdate apk;
    final GraphicsMods graphics;
    final OpenFolder open;
    long bannerUntil;  // «Миссия пройдена!» of an update put in: once, till then
    int hostSlot;  // the save a hosted game starts with: 1-8 as the game's menu numbers them, -1 a new game, 0 the newest own one
    private final Handler main = new Handler(Looper.getMainLooper());
    private final ExecutorService work = Executors.newCachedThreadPool();
    private SoundPool sounds;
    private final Map<String, Integer> soundIds = new HashMap<>();

    // the releases: newest first, from GitHub or the copy of the last answer
    volatile List<Releases.Release> releases = new ArrayList<>();
    volatile int releasesState;  // 0 asking, 1 known, -1 failed with nothing kept
    volatile boolean releasesFailed;  // the last asking: «Обновления» asks again

    App(LauncherActivity activity) {
        this.activity = activity;
        coopDir = coopDir(activity);
        ini = settings(activity);
        mod = new ModUpdate(this, activity.getFilesDir());  // the loader's folders (src/android-loader)
        Lobby.protocol = mod.installed.protocol;
        data = new GameData(this, activity.getFilesDir());
        apk = new ApkUpdate(this);
        graphics = new GraphicsMods(this, files());
        open = new OpenFolder(this, files().getParentFile());
        loadSounds();
    }

    /** coop.ini, and the launcher's language by it. A new player has no such file yet: it is made here with the phone's
     *  language (English for one the mod has not), and the mod reads the same. One who has the file keeps what it says:
     *  [game] english before 0.3.6.1, Russian with no word of it there, as before 16.12. */
    static CoopIni settings(Context c) {
        File file = new File(coopDir(c), "coop.ini");
        CoopIni ini = new CoopIni(file);
        if (!file.exists()) {
            Tr.use(Locale.getDefault().getLanguage());
            ini.set("player", "language", Tr.lang);
            ini.save();
        }
        Tr.use(ini.get("player", "language", ini.getBool("game", "english", false) ? "en" : "ru"));
        return ini;
    }

    /** Android/data/<package>/files: the game's saves lie there */
    File files() {
        return coopDir.getParentFile();
    }

    static File coopDir(Context c) {
        File files = c.getExternalFilesDir(null);
        return new File(files != null ? files : c.getFilesDir(), "coop");
    }

    void note(String line) {
        note(coopDir, line);
    }

    /** coop/launcher.log, for the logs' archive: what the launcher did, never a code, a password or an address */
    static synchronized void note(File coopDir, String line) {
        File f = new File(coopDir, "launcher.log");
        //noinspection ResultOfMethodCallIgnored
        coopDir.mkdirs();
        try (FileOutputStream o = new FileOutputStream(f, f.length() < (256 << 10))) {
            o.write((new SimpleDateFormat("[dd.MM HH:mm:ss] ", Locale.ROOT).format(new Date()) + line + "\n").getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
        }
    }

    /** another mod is in: the list of open games goes by its protocol, and the small APK may lack files of its version */
    void modChanged() {
        Lobby.protocol = mod.installed.protocol;
        data.check();
    }

    // ---------------------------------------------------------------- this APK
    private PackageInfo apk(int flags) throws PackageManager.NameNotFoundException {
        return activity.getPackageManager().getPackageInfo(activity.getPackageName(), flags);
    }

    /** when this APK was installed: another one put in since has its own mod */
    long apkTime() {
        try {
            return apk(0).lastUpdateTime;
        } catch (PackageManager.NameNotFoundException e) {
            return 0;
        }
    }

    /** the key this APK is signed with, null when the system does not tell */
    PublicKey apkKey() {
        try {
            byte[] cert = apk(PackageManager.GET_SIGNING_CERTIFICATES).signingInfo.getApkContentsSigners()[0].toByteArray();
            return CertificateFactory.getInstance("X.509").generateCertificate(new ByteArrayInputStream(cert)).getPublicKey();
        } catch (Exception e) {
            note("this APK's key is not known: " + e);
            return null;
        }
    }

    /** the APK's own mod, as the system unpacked it */
    File apkMod() {
        return new File(activity.getApplicationInfo().nativeLibraryDir, "libcoop.so");
    }

    void close() {
        mod.close();
        data.close();
        apk.close();
        graphics.cancel();
        open.cancel();
        sounds.release();
        activity.screen.ui.close();
    }

    // ---------------------------------------------------------------- threads
    void run(Runnable r) {
        work.execute(r);
    }

    void post(Runnable r) {
        main.post(r);
    }

    void redraw() {
        main.post(() -> activity.screen.invalidate());
    }

    // ---------------------------------------------------------------- settings
    boolean launcherBool(String key, boolean def) {
        return ini.getBool("launcher", key, def);
    }

    void setLauncher(String key, String value) {
        ini.set("launcher", key, value);
        ini.save();
    }

    String nick() {
        String n = ini.get("net", "nick", "Phone").trim();
        return n.isEmpty() ? "Phone" : n;
    }

    // ---------------------------------------------------------------- releases
    void fetchReleases() {
        releasesState = 0;
        releasesFailed = false;
        File cache = new File(activity.getFilesDir(), "launcher-releases.json");
        String last = null;
        if (cache.isFile()) {
            try {
                last = new String(java.nio.file.Files.readAllBytes(cache.toPath()), StandardCharsets.UTF_8);
                releases = Releases.parse(last);
                releasesState = 1;
            } catch (Exception e) {
                last = null;
            }
        }
        String kept = last;
        run(() -> {
            try {
                String json;
                try {
                    json = Http.get(Releases.API, 10000);
                    releases = Releases.parse(json);
                } catch (Exception e) {
                    json = Releases.fromFeed(Http.get(Releases.FEED, 10000), kept);
                    releases = Releases.parse(json);
                    note("the releases from the feed: " + e.getMessage());
                }
                releasesState = 1;
                try (FileOutputStream o = new FileOutputStream(cache)) {
                    o.write(json.getBytes(StandardCharsets.UTF_8));
                }
            } catch (Exception e) {
                releasesState = releases.isEmpty() ? -1 : 1;
                releasesFailed = true;
            }
            redraw();
        });
    }

    /** the newest release, or null */
    Releases.Release latest() {
        List<Releases.Release> r = releases;
        return r.isEmpty() ? null : r.get(0);
    }

    // ---------------------------------------------------------------- sounds (the PC launcher's menu sounds)
    private void loadSounds() {
        sounds = new SoundPool.Builder().setMaxStreams(3).setAudioAttributes(
            new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                .build()).build();
        for (String n : new String[] {"select", "back", "error", "start", "highlight", "mission"}) {
            try (AssetFileDescriptor fd = activity.getAssets().openFd("sacoop/launcher/sounds/" + n + ".wav")) {
                soundIds.put(n, sounds.load(fd, 1));
            } catch (IOException ignored) {
            }
        }
    }

    void sound(String name) {
        Integer id = soundIds.get(name);
        if (id == null || !launcherBool("sounds", true)) return;
        float v = Math.max(0f, Math.min(1f, ini.getFloat("launcher", "volume", 0.7f)));
        sounds.play(id, v, v, 1, 0, 1f);
    }

    // ---------------------------------------------------------------- the game
    /**
     * The game starts, the mod does the rest: launch.ini tells it what the player chose here (host with a save, join with
     * a code, alone), as the PC launcher's auto_connect does; the mod reads it once and deletes it. False when it could
     * not be written: the game stays closed.
     */
    boolean startGame(String mode, String code, String password, int slot) {
        activity.stopEdit();  // a field still typed into goes to coop.ini first
        if (graphics.copying != null) {  // the game's start ends this activity, and the copying with it: its page instead
            sound("error");
            activity.screen.open(new GraphicsPage());
            return true;
        }
        File launch = new File(coopDir, "launch.ini");
        //noinspection ResultOfMethodCallIgnored
        launch.delete();
        if (!mode.equals("single")) {
            CoopIni l = new CoopIni(launch);
            l.set("launch", "mode", mode);
            if (code != null) l.set("launch", "code", code);
            if (password != null) l.set("launch", "password", password);
            if (slot != 0) l.set("launch", "slot", String.valueOf(slot));
            if (!l.save()) {
                note("launch.ini could not be written");
                return false;
            }
        }
        int kind = code == null || code.isEmpty() || !Native.OK ? 0 : Native.codeKind(code);
        note("the game starts: " + mode + (!mode.equals("join") ? slot != 0 ? ", slot " + slot : ""
                                           : code == null || code.isEmpty() ? ", a game nearby" : kind == 1 ? ", by a code" : ", by an address"));
        sound("start");
        open.play(launch);
        return true;
    }

    /** why startGame said no */
    static String notWritten() {
        return Tr.t("Не удалось сохранить настройки. Проверьте свободное место на телефоне.", "Could not save the options. Check the free space on the phone.");
    }

    /** the clipboard's text, "" without any; on the player's tap only: Android tells of every look into it */
    String clipboard() {
        ClipboardManager m = (ClipboardManager) activity.getSystemService(Context.CLIPBOARD_SERVICE);
        ClipData c = m != null ? m.getPrimaryClip() : null;
        CharSequence t = c != null && c.getItemCount() > 0 ? c.getItemAt(0).coerceToText(activity) : null;
        return t != null ? t.toString() : "";
    }

    void openUrl(String url) {
        try {
            activity.startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
        } catch (Exception ignored) {
        }
    }

    // ---------------------------------------------------------------- text input
    interface Change {
        void changed(String text);
    }

    void edit(String value, int max, boolean secret, Change onChange, Runnable onDone) {
        activity.edit(value, max, secret, onChange, onDone);
    }

    void stopEdit() {
        activity.stopEdit();
    }

    static String readAll(InputStream in) throws IOException {
        return new String(Http.readAll(in, 1 << 20), StandardCharsets.UTF_8);
    }
}
