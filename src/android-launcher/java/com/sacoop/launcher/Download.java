package com.sacoop.launcher;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.net.HttpURLConnection;
import java.net.URL;

/** One file of a release: it goes on from its part after a break (HTTP Range) and counts only whole, by its SHA-256. */
final class Download {
    interface Progress {
        /** bytes of the file so far; false to stop here: the part stays for the next time */
        boolean at(long have);
    }

    /** true when `part` is the whole file now; false to try again (a break, a stop, a file broken on the way) */
    static boolean fetch(String url, File part, long size, String sha256, Progress progress) {
        File dir = part.getParentFile();
        if (dir != null) {
            //noinspection ResultOfMethodCallIgnored
            dir.mkdirs();
        }
        long have = part.isFile() ? part.length() : 0;
        if (have > size) {
            //noinspection ResultOfMethodCallIgnored
            part.delete();
            have = 0;
        }
        HttpURLConnection c = null;
        try {
            if (have < size) {
                c = (HttpURLConnection) new URL(url).openConnection();
                c.setConnectTimeout(15000);
                c.setReadTimeout(30000);
                c.setRequestProperty("User-Agent", Http.AGENT);
                if (have > 0) c.setRequestProperty("Range", "bytes=" + have + "-");
                int code = c.getResponseCode();
                if (code == 200) have = 0;  // the server sent it whole
                else if (code != 206) return false;
                try (InputStream in = c.getInputStream(); RandomAccessFile out = new RandomAccessFile(part, "rw")) {
                    out.setLength(have);
                    out.seek(have);
                    byte[] buf = new byte[1 << 17];
                    for (int n; (n = in.read(buf)) > 0; ) {
                        if (have + n > size) return false;  // more than the list says: not this file
                        out.write(buf, 0, n);
                        have += n;
                        if (!progress.at(have)) return false;
                    }
                    out.getFD().sync();  // renamed before its bytes are on the disk, a phone switched off now would keep zeros
                }
            }
            if (part.length() != size) return false;
            if (!Bundles.sha256(part).equals(sha256)) {
                //noinspection ResultOfMethodCallIgnored
                part.delete();  // broken on the way: from the start
                return false;
            }
            return true;
        } catch (IOException e) {
            return false;
        } finally {
            if (c != null) c.disconnect();
        }
    }

    private Download() {}
}
