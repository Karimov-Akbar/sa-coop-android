package com.sacoop.launcher;

/** The launcher's two languages: [game] english of coop.ini, the same switch the mod's own windows read. */
final class Tr {
    static boolean en;

    static String t(String ru, String english) {
        return en ? english : ru;
    }

    private Tr() {}
}
