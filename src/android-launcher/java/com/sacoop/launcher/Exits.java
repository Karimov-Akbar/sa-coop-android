package com.sacoop.launcher;

import android.annotation.TargetApi;
import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;

import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * The app's last ends as Android keeps them (ApplicationExitInfo, Android 11 and newer), for the logs' archive:
 * crashes/exits.txt names each with its reason, and a crash's or a hang's own report lies beside it: debuggerd's
 * protobuf for a crash of the game's code (Android 12 and newer), a text for the rest. AML's crash log keeps the last
 * crash alone, and the mod writes the reports' stacks into coop.log only at the game's next start: a player who collects
 * the logs right after a crash had neither (12.12.2026). A class of its own: older Androids do not have ApplicationExitInfo.
 */
@TargetApi(30)
final class Exits {
    private static final long MOST = 16 << 20;  // bytes of one report

    static void into(ZipOutputStream z, Context c) throws IOException {
        ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        List<ApplicationExitInfo> all;
        try {
            all = am.getHistoricalProcessExitReasons(null, 0, 0);
        } catch (RuntimeException e) {
            return;  // a system that does not tell: the other logs go
        }
        if (all.isEmpty()) return;
        SimpleDateFormat day = new SimpleDateFormat("yyyy-MM-dd HH-mm-ss", Locale.ROOT);
        StringBuilder text = new StringBuilder();
        for (ApplicationExitInfo x : all) {
            String when = day.format(new Date(x.getTimestamp()));
            text.append(when).append("  ").append(x.getProcessName()).append(" (").append(x.getPid()).append("): ").append(reason(x.getReason()))
                    .append(", status ").append(x.getStatus()).append(", importance ").append(x.getImportance())
                    .append(", ").append(x.getPss() / 1024).append(" MB");
            if (x.getDescription() != null) text.append(", ").append(x.getDescription());
            text.append('\n');
            boolean nativeCrash = x.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE;
            if (!nativeCrash && x.getReason() != ApplicationExitInfo.REASON_CRASH && x.getReason() != ApplicationExitInfo.REASON_ANR) continue;
            try (InputStream in = x.getTraceInputStream()) {
                if (in == null) continue;
                z.putNextEntry(new ZipEntry("crashes/" + when + " " + x.getPid() + (nativeCrash ? ".pb" : ".txt")));
                byte[] buf = new byte[1 << 16];
                long left = MOST;
                for (int n; left > 0 && (n = in.read(buf)) > 0; left -= n) z.write(buf, 0, n);
                z.closeEntry();
            } catch (IOException e) {  // one report that will not read takes no other log with it
                text.append("    its report: ").append(e).append('\n');
            }
        }
        z.putNextEntry(new ZipEntry("crashes/exits.txt"));
        z.write(text.toString().getBytes(StandardCharsets.UTF_8));
        z.closeEntry();
    }

    private static String reason(int r) {
        String[] names = {"unknown", "exit self", "signalled", "LOW MEMORY", "CRASH (Java)", "CRASH (native)", "ANR (hung)",
                          "initialisation failure", "permission change", "too many resources", "user requested", "user stopped",
                          "dependency died", "other", "frozen", "package state change", "package updated"};
        return r >= 0 && r < names.length ? names[r] : "reason " + r;
    }

    private Exits() {}
}
