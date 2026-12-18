package com.sacoop.launcher;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;

/** HTTPS of the launcher: GitHub's releases and the signalling servers (ntfy) of the list of open games. */
final class Http {
    static final String AGENT = "SA-COOP-launcher";

    static final class Response {
        int status;
        String body = "";
    }

    static Response request(String method, String url, String body, int timeoutMs) {
        Response r = new Response();
        HttpURLConnection c = null;
        try {
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setRequestMethod(method);
            c.setConnectTimeout(timeoutMs);
            c.setReadTimeout(timeoutMs);
            c.setRequestProperty("User-Agent", AGENT);
            if (body != null) {
                byte[] b = body.getBytes(StandardCharsets.UTF_8);
                c.setDoOutput(true);
                c.setRequestProperty("Content-Type", "text/plain");
                c.setFixedLengthStreamingMode(b.length);
                try (OutputStream o = c.getOutputStream()) {
                    o.write(b);
                }
            }
            r.status = c.getResponseCode();
            try (InputStream in = r.status >= 400 ? c.getErrorStream() : c.getInputStream()) {
                if (in != null) r.body = new String(readAll(in, 4 << 20), StandardCharsets.UTF_8);
            }
        } catch (IOException e) {
            r.status = -1;
        } finally {
            if (c != null) c.disconnect();
        }
        return r;
    }

    static String get(String url, int timeoutMs) throws IOException {
        Response r = request("GET", url, null, timeoutMs);
        if (r.status != 200) throw new IOException("HTTP " + r.status + " " + url);
        return r.body;
    }

    static byte[] readAll(InputStream in, int limit) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        for (int n; (n = in.read(buf)) > 0; ) {
            out.write(buf, 0, n);
            if (out.size() > limit) throw new IOException("answer too long");
        }
        return out.toByteArray();
    }

    private Http() {}
}
