package com.sacoop.launcher;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.ActivityNotFoundException;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Process;
import android.os.SystemClock;
import android.provider.Settings;
import android.text.Editable;
import android.text.InputFilter;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

/**
 * SA:COOP's launcher on the phone (the user's choice of 12.12: an Android screen before the game, as the PC's
 * SA-COOP.exe): the app's icon opens this, and it opens the game's own activity when the player starts a game. It runs in
 * a process of its own (":launcher", tools/android_patch.py), so every game it starts is a new one.
 */
public final class LauncherActivity extends Activity {
    static final String GAME_ACTIVITY = "com.rockstargames.gtasa.GameActivity";

    Screen screen;
    private App app;
    private EditText field;
    private App.Change onChange;
    private Runnable onDone;
    private boolean installShown;

    boolean inFront;
    private static boolean watched;
    private int oldGame;  // the process of a game the player had quit, ended here

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        String[] link = joinLink(getIntent());
        if (link == null && isJoinUri(getIntent())) {  // an old link (code and password in it) or a broken one
            App.settings(this);  // the language: before the launcher itself, which a running game leaves closed
            Toast.makeText(this, Tr.t("Эта ссылка не работает. Попросите у хоста новую.", "This link does not work. Ask the host for a new one."),
                           Toast.LENGTH_LONG).show();
        }
        if (!gameQuit() && gameIsOpen()) {  // the game goes on
            if (link != null) linkForGame(link);
            if (isTaskRoot()) {
                openGame();
                return;
            }
            if (link != null) gameToFront();  // a messenger may open the link inside its own task, the game stays behind it
            finish();
            return;
        }
        endOldGame();
        // it fell the last time: the game opens without it, so the player is not left outside; the next start tries again
        File fell = new File(getFilesDir(), "launcher-fell");
        if (fell.delete()) {
            openGame();
            return;
        }
        watchCrashes(App.coopDir(this), fell);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(lp);
        // the keyboard goes over the page: every field the pages have is in the upper half, resizing would shrink it all
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING);
        app = new App(this);
        app.note("launcher " + BuildInfo.VERSION + "/" + BuildInfo.PROTOCOL + ", Android " + Build.VERSION.RELEASE + " (" + Build.VERSION.SDK_INT + "), "
                 + Build.MANUFACTURER + " " + Build.MODEL);
        screen = new Screen(this, app);
        FrameLayout root = new FrameLayout(this);
        root.addView(screen, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        // the phone's keyboard types into this one, out of sight: the page draws the field itself
        field = new EditText(this);
        field.setAlpha(0f);
        field.setBackground(null);
        field.setImeOptions(EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN);
        field.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);  // no offers to keep a game's password
        field.setSingleLine(true);
        field.addTextChangedListener(new TextWatcher() {
            @Override
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}

            @Override
            public void onTextChanged(CharSequence s, int start, int before, int count) {}

            @Override
            public void afterTextChanged(Editable s) {
                if (onChange != null) onChange.changed(s.toString());
                screen.invalidate();
            }
        });
        field.setOnEditorActionListener((v, action, event) -> {
            stopEdit();
            return true;
        });
        root.addView(field, new FrameLayout.LayoutParams(1, 1));
        setContentView(root);
        hideBars();
        // Android 16 sends Back only here to apps made for it (the game's targetSdk 36): onBackPressed stays for the rest
        if (Build.VERSION.SDK_INT >= 33)
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                                                                       this::goBack);
        screen.open(new MainPage());
        // a process ended above was a game that still ran: no crash
        if (app.graphics.fellAtStart(oldGame != 0 || gameEndedWell())) {
            //noinspection ResultOfMethodCallIgnored
            skyGfxMark().delete();  // a new mod fell, not SkyGFX
            screen.open(new GraphicsPage());
        }
        if (link != null) {  // the invite link: the join page asks the player, then its host, as a game of the list
            ConnectPage page = new ConnectPage();
            page.link = link;
            screen.open(page);
        }
        askNotifications();
        app.fetchReleases();
        app.run(() -> Lobby.sendEnd(new File(App.coopDir(this), "open_game.txt")));
        app.mod.check();
        app.data.check();
        app.apk.check();
        screen.postDelayed(this::maybeInstall, 300);
    }

    private static boolean isJoinUri(Intent i) {
        Uri u = i != null && Intent.ACTION_VIEW.equals(i.getAction()) ? i.getData() : null;
        return u != null && "sacoop".equals(u.getScheme()) && "join".equals(u.getHost());
    }

    /**
     * The invite link sacoop://join?g=<id>&k=<key> (15.12, a request to join): the game's id in the list's lobby (16 hex
     * digits) and its host's key for this run of the server (64), taken in lower case as the mod writes them. Nothing of it
     * goes into coop.ini; anything else, the old links with a code and a password too, is no link.
     */
    static String[] joinLink(Intent i) {
        if (!isJoinUri(i)) return null;
        Uri u = i.getData();
        String g = u.getQueryParameter("g"), k = u.getQueryParameter("k");
        if (g == null || k == null) return null;
        // the site's page takes either case: the mod and the lobby's topics write them in lower case
        g = g.toLowerCase(java.util.Locale.ROOT);
        k = k.toLowerCase(java.util.Locale.ROOT);
        if (!g.matches("[0-9a-f]{16}") || !k.matches("[0-9a-f]{64}")) return null;
        return new String[] {g, k};
    }

    /** a link while a game is open: to the mod (join_link.txt), whose SA:COOP window asks the host and shows the answer */
    private void linkForGame(String[] link) {
        File dir = App.coopDir(this), tmp = new File(dir, "join_link.tmp"), to = new File(dir, "join_link.txt");
        try (FileOutputStream o = new FileOutputStream(tmp)) {
            o.write((link[0] + " " + link[1]).getBytes(StandardCharsets.US_ASCII));
        } catch (IOException e) {
            return;
        }
        //noinspection ResultOfMethodCallIgnored
        tmp.renameTo(to);
    }

    /** Android 13 shows the online game's notification (NetService) only with this permission: asked once */
    private void askNotifications() {
        File asked = new File(getFilesDir(), "asked-notifications");
        if (Build.VERSION.SDK_INT < 33 || asked.exists()
            || checkSelfPermission("android.permission.POST_NOTIFICATIONS") == PackageManager.PERMISSION_GRANTED)
            return;
        try {
            //noinspection ResultOfMethodCallIgnored
            asked.createNewFile();
        } catch (IOException ignored) {
        }
        requestPermissions(new String[] {"android.permission.POST_NOTIFICATIONS"}, 1);
    }

    /** the player quit the game by its menu (the mod's features/quit): the system is closing its activity, that process goes */
    private boolean gameQuit() {
        int pid = getIntent().getIntExtra("game_quit", 0);
        ActivityManager.RunningAppProcessInfo p = pid != 0 ? gameProcess() : null;
        return p != null && p.pid == pid;
    }

    private static boolean isGame(ComponentName c) {
        return c != null && GAME_ACTIVITY.equals(c.getClassName());
    }

    /** a running game's activity: the icon brings it back by itself, but the installer's «Open» and other launchers may ask
     *  in another way, and the system then opens this one over it */
    private boolean gameIsOpen() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (am == null) return false;
        for (ActivityManager.AppTask t : am.getAppTasks()) {
            try {
                ActivityManager.RecentTaskInfo i = t.getTaskInfo();
                if (isGame(i.baseActivity) || isGame(i.topActivity)) return true;
            } catch (RuntimeException ignored) {  // a task gone meanwhile
            }
        }
        return false;
    }

    private void gameToFront() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (am == null) return;
        for (ActivityManager.AppTask t : am.getAppTasks()) {
            try {
                ActivityManager.RecentTaskInfo i = t.getTaskInfo();
                if (!isGame(i.baseActivity) && !isGame(i.topActivity)) continue;
                t.moveToFront();
                return;
            } catch (RuntimeException ignored) {  // a task gone meanwhile
            }
        }
    }

    private ActivityManager.RunningAppProcessInfo gameProcess() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        List<ActivityManager.RunningAppProcessInfo> all = am != null ? am.getRunningAppProcesses() : null;
        if (all != null)
            for (ActivityManager.RunningAppProcessInfo p : all)
                if (p.processName.equals(getPackageName())) return p;
        return null;
    }

    /**
     * The game's quit leaves its process alive with the game and the mod in it (GameActivityBase only stops its thread,
     * 12.12), and a game started there goes on where it was: without the launcher's choice, with the mod's old file. No
     * game is open here (gameIsOpen), so that process goes. Its number stays for the mod, which tells a quit from a crash
     * by it (shared/platform/exits).
     */
    private void endOldGame() {
        ActivityManager.RunningAppProcessInfo p = gameProcess();
        if (p == null) return;
        oldGame = p.pid;
        File f = new File(App.coopDir(this), "ended-game.txt");
        try {
            //noinspection ResultOfMethodCallIgnored
            f.getParentFile().mkdirs();
            Files.write(f.toPath(), (p.pid + "\n").getBytes(StandardCharsets.US_ASCII));
        } catch (IOException ignored) {
        }
        Process.killProcess(p.pid);
    }

    /** the process ended above is still going */
    boolean oldGameAlive() {
        ActivityManager.RunningAppProcessInfo p = oldGame != 0 ? gameProcess() : null;
        return p != null && p.pid == oldGame;
    }

    /**
     * The loader leaves SkyGFX out after a start with it that did not reach the game (its mark in mods). A start the player
     * swiped away was none of SkyGFX's fault: the mod tells that itself only in the start without it, so every second one
     * went without (12.12.2026).
     */
    private void forgetSwipedStart() {
        File mark = skyGfxMark();
        //noinspection ResultOfMethodCallIgnored
        if (mark.exists() && gameEndedWell()) mark.delete();
    }

    private File skyGfxMark() {
        return new File(App.coopDir(this).getParentFile().getParentFile(), "mods/.skygfx-starting");
    }

    /** the game's last end was no fault of its own: the player's doing, as the mod's exits::LastClosedByPlayer tells it, or
     *  the system's while the game was out of sight (a partner called to another app first). False when Android does not
     *  tell (before 11) */
    private boolean gameEndedWell() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (Build.VERSION.SDK_INT < 30 || am == null) return false;
        for (ApplicationExitInfo x : am.getHistoricalProcessExitReasons(getPackageName(), 0, 16)) {
            if (!getPackageName().equals(x.getProcessName())) continue;  // the launcher's own
            int r = x.getReason();  // OTHER: some phones' swipe
            return r == ApplicationExitInfo.REASON_EXIT_SELF || r == ApplicationExitInfo.REASON_USER_REQUESTED
                   || r == ApplicationExitInfo.REASON_USER_STOPPED
                   || (r == ApplicationExitInfo.REASON_OTHER && String.valueOf(x.getDescription()).contains("Swipe"))
                   || x.getImportance() >= ActivityManager.RunningAppProcessInfo.IMPORTANCE_CACHED;
        }
        return false;
    }

    /** the game's own activity in place of this one */
    void openGame() {
        // an old game's process must be gone, not going: the system would start the game in it and lose it with it
        for (int i = 0; i < 50 && oldGameAlive(); ++i) SystemClock.sleep(20);
        forgetSwipedStart();
        Intent i = new Intent(Intent.ACTION_MAIN);
        i.addCategory(Intent.CATEGORY_LAUNCHER);
        i.setClassName(getPackageName(), GAME_ACTIVITY);
        startActivity(i);
        finish();
    }

    /** an exception nobody caught goes to launcher.log with its stack, then where it went before; for the whole process,
     *  so it must not hold this activity */
    private static void watchCrashes(File coopDir, File fell) {
        if (watched) return;
        watched = true;
        Thread.UncaughtExceptionHandler before = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, e) -> {
            StringWriter w = new StringWriter();
            e.printStackTrace(new PrintWriter(w));
            App.note(coopDir, "the launcher fell, " + thread.getName() + ": " + w);
            try {
                //noinspection ResultOfMethodCallIgnored
                fell.createNewFile();
            } catch (IOException ignored) {
            }
            if (before != null) before.uncaughtException(thread, e);
        });
    }

    /** a phone without the game's data opens on «Установка» once its list is read */
    private void maybeInstall() {
        GameData.State s = app.data.state;
        if (s == GameData.State.CHECKING) {
            screen.postDelayed(this::maybeInstall, 300);
            return;
        }
        if (!installShown && s != GameData.State.READY) {
            installShown = true;
            screen.open(new InstallPage());
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideBars();
    }

    @SuppressWarnings("deprecation")
    private void hideBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (app != null) app.close();  // this process stays for a while: the pictures go now, the game needs the memory
    }

    @Override
    protected void onResume() {
        super.onResume();
        inFront = true;
    }

    @Override
    protected void onPause() {
        super.onPause();
        inFront = false;
    }

    private void goBack() {
        if (app != null && app.open.starting) app.open.cancel();
        else if (editing()) stopEdit();
        else if (!screen.back()) finish();
    }

    @SuppressWarnings("deprecation")
    @Override
    public void onBackPressed() {
        goBack();
    }

    private boolean kept;

    // ---------------------------------------------------------------- a folder of the phone
    private static final int FOLDER = 2, FILES = 3;  // the answers to pickFolder, askFiles

    /** the system's picker, for a graphics mod's folder; false on a phone without one */
    boolean pickFolder() {
        try {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), FOLDER);
            return true;
        } catch (ActivityNotFoundException e) {
            return false;
        }
    }

    /** the phone's settings, where the player gives «Доступ ко всем файлам» (OpenFolder); false on a phone without them */
    boolean askFiles() {
        if (Build.VERSION.SDK_INT < 30) return false;
        for (Intent i : new Intent[] {new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:" + getPackageName())),
                                      new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION)}) {
            try {
                startActivityForResult(i, FILES);
                return true;
            } catch (ActivityNotFoundException | SecurityException ignored) {
            }
        }
        return false;
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request == FILES && app != null) {  // the result says nothing, the access itself does
            if (!(screen.top() instanceof SettingsPage)) screen.open(new SettingsPage());
            app.open.asked();
            return;
        }
        Uri tree = request == FOLDER && result == RESULT_OK && data != null ? data.getData() : null;
        if (tree == null || app == null) return;
        // the phone may have closed this activity behind the picker: a new one is on its main page
        if (!(screen.top() instanceof GraphicsPage)) screen.open(new GraphicsPage());
        app.graphics.add(tree);
    }

    /** the screen stays on while the game downloads or a mod is copied, and only then */
    void keepOn(boolean on) {
        if (on == kept) return;
        kept = on;
        if (on) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    // ---------------------------------------------------------------- text input
    int edits;  // how many began: Screen tells a tap that began one from a tap elsewhere, which ends it

    /** a page's field typed into; `done` runs at its end, when another field's begins too: a page marks its field after this */
    void edit(String value, int max, boolean secret, App.Change change, Runnable done) {
        finishEdit();
        ++edits;
        field.setFilters(new InputFilter[] {new InputFilter.LengthFilter(max)});
        field.setInputType(InputType.TYPE_CLASS_TEXT | (secret ? InputType.TYPE_TEXT_VARIATION_PASSWORD : InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS));
        field.setText(value);
        field.setSelection(field.getText().length());
        onChange = change;
        onDone = done;
        field.requestFocus();
        InputMethodManager im = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        if (im != null) im.showSoftInput(field, InputMethodManager.SHOW_IMPLICIT);
    }

    private void finishEdit() {
        Runnable done = onDone;
        onChange = null;
        onDone = null;
        if (done != null) done.run();
    }

    void stopEdit() {
        if (!editing()) return;
        finishEdit();
        InputMethodManager im = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        if (im != null) im.hideSoftInputFromWindow(field.getWindowToken(), 0);
        field.clearFocus();
        screen.requestFocus();
        hideBars();
        screen.invalidate();
    }

    boolean editing() {
        return onChange != null || onDone != null;
    }
}
