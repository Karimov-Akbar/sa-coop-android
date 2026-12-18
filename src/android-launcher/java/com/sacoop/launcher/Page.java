package com.sacoop.launcher;

/** A screen of the launcher: drawn and asked every frame (immediate mode, as the PC launcher's pages). */
abstract class Page {
    App app;
    int focus;  // the item with the cross: the one tapped last, the design's selected one at first

    abstract void draw(Ui ui);

    /** the phone's Back on this page: false to close it */
    boolean back() {
        return false;
    }

    void shown() {}
}
