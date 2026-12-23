package com.sacoop.launcher;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Canvas;
import android.view.DisplayCutout;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;

import java.util.ArrayDeque;

/** The launcher's one view: the open page drawn on a canvas every frame it needs, the touches handed to its Ui. */
@SuppressLint("ViewConstructor")
final class Screen extends View {
    final Ui ui;
    private final App app;
    private final ArrayDeque<Page> pages = new ArrayDeque<>();
    private final Runnable wakeUp = this::invalidate;

    Screen(Context context, App app) {
        super(context);
        this.app = app;
        ui = new Ui(context.getAssets());
        setFocusable(true);
    }

    void open(Page p) {
        p.app = app;
        pages.push(p);
        p.shown();
        invalidate();
    }

    /** the page in place of every open one (a game's start from the list goes back to the main page) */
    void reset(Page p) {
        pages.clear();
        open(p);
    }

    Page top() {
        return pages.peek();
    }

    /** the phone's Back: the page's own answer, else the page before; false on the last one */
    boolean back() {
        Page p = pages.peek();
        if (p == null) return false;
        if (p.back()) {
            invalidate();
            return true;
        }
        if (pages.size() <= 1) return false;
        pages.pop();
        app.sound("back");
        pages.peek().shown();
        invalidate();
        return true;
    }

    @Override
    public WindowInsets onApplyWindowInsets(WindowInsets insets) {
        DisplayCutout cut = insets.getDisplayCutout();
        ui.insetL = cut != null ? cut.getSafeInsetLeft() : 0;
        ui.insetR = cut != null ? cut.getSafeInsetRight() : 0;
        invalidate();
        return insets;
    }

    @Override
    protected void onDraw(Canvas canvas) {
        app.activity.keepOn(app.data.state == GameData.State.DOWNLOADING || app.graphics.copying != null || app.open.starting);
        int edits = app.activity.edits;
        boolean tapped = ui.tapX >= 0;
        frame(canvas);
        // The tap's answer comes in the middle of a pass, after what it changes is drawn: once more, as it is now. Drawn
        // once, a row kept its old value till the next touch, which then seemed to change two rows (12.12.2026)
        if (tapped) frame(canvas);
        // a tap anywhere but on a field ends the typing, what was typed stays; after the frame: it moves the focus
        if (tapped && app.activity.editing() && app.activity.edits == edits) post(app.activity::stopEdit);
        removeCallbacks(wakeUp);
        if (ui.wantFrame) postInvalidateOnAnimation();
        else if (ui.wake != Long.MAX_VALUE) postDelayed(wakeUp, Math.max(16, ui.wake - System.currentTimeMillis()));
    }

    private void frame(Canvas canvas) {
        ui.begin(canvas, getWidth(), getHeight());
        boolean waits = app.open.starting;  // a game is about to open: the page under its copying takes no taps
        float x = ui.tapX, y = ui.tapY;
        if (waits) ui.tapX = ui.tapY = -1;
        if (pages.size() > 1 && ui.backTapped()) {
            app.stopEdit();  // a field typed into takes the phone's Back first; this one closes the page
            back();
        }
        Page p = pages.peek();
        if (p != null) p.draw(ui);
        if (pages.size() > 1) ui.back();
        if (waits) {
            ui.tapX = x;
            ui.tapY = y;
            app.open.draw(ui);
        }
        ui.end();
    }

    @SuppressLint("ClickableViewAccessibility")
    @Override
    public boolean onTouchEvent(MotionEvent e) {
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                ui.touchDown(e.getX(), e.getY());
                break;
            case MotionEvent.ACTION_MOVE:
                ui.touchMove(e.getX(), e.getY());
                break;
            case MotionEvent.ACTION_UP:
                ui.touchUp(e.getX(), e.getY());
                break;
            case MotionEvent.ACTION_CANCEL:
                ui.down = false;
                break;
            default:
                return true;
        }
        invalidate();
        return true;
    }
}
