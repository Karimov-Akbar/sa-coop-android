package com.sacoop.launcher;

/**
 * The launcher's C++ part (libsacooplauncher.so, src/android-launcher/jni): the request's Curve25519 key and the host's
 * sealed answer, made by the same common/api/lobby code as the PC launcher's. The list works without it.
 */
final class Native {
    static final boolean OK;

    static {
        boolean ok;
        try {
            System.loadLibrary("sacooplauncher");
            ok = true;
        } catch (Throwable t) {
            ok = false;
        }
        OK = ok;
    }

    /** a new key pair of the request: private and public, hex */
    static native String[] newPair();

    /**
     * The host's answer to our request: {"1", code, password} yes, {"0", "", ""} no, {"-1", "", ""} not the answer of
     * this host to this request (or a code that is no invite code, a password with a control character).
     */
    static native String[] openAnswer(String privHex, String pubHex, String reply, String hostPubHex, String id, String text);

    /** 1 an invite code, 2 an IPv4 address (with a port or without), 3 a code of 0.3.4 or older, 0 none of these */
    static native int codeKind(String text);

    /** the English title of a story mission by the GXT key a save is named by ("SWEET_1"), "" for another key */
    static native String missionTitle(String key);

    // the network check's questions (NetCheck), each waits for its answer: off the screen's thread
    /** {"1" the router opened a port when asked or "0", its outside address or ""}, up to 6 s */
    static native String[] checkUpnp();

    /** the outside address: 0 nobody answered, 1 the phone's own, 2 shared by the provider, 3 the router changes the port, 4 the router's */
    static native int checkOuter(String routerIp);

    /** a ZeroTier node of ours reached a root, up to 20 s */
    static native boolean checkZeroTier(String dir);

    private Native() {}
}
