package com.shield.os.touch;

import android.content.SharedPreferences;
import android.os.SystemClock;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.FrameLayout;

import com.shield.app.ui.Modules;
import com.shield.app.ui.Shell;
import com.shield.app.ui.Ui;

import java.util.List;

/**
 * shield-touchscreen: what the touches on the line at the bottom and on the top bar do.
 * Line: a tap or a swipe up shows the open windows; sideways it changes app.
 * Bar: a tap or a pull opens the panel; with the option on, a double tap locks.
 */
public final class Gestures implements Modules.Touch {
    static final String PREFS = "touch", SENSITIVITY = "sensitivity", SIDEWAYS = "sideways", DOUBLE_LOCK = "doubleLock";
    /** How far the line must be pulled to count as a swipe, for low, medium and high sensitivity. */
    static final int[] DISTANCE = {64, 40, 24};

    private final Shell shell;
    private final SharedPreferences prefs;
    private float x0, y0, barY;
    private boolean sideways;
    private long lastTap;
    private Runnable pending;

    public Gestures(Shell s) {
        shell = s;
        prefs = s.getContext().getSharedPreferences(PREFS, 0);
    }

    static SharedPreferences prefs(android.content.Context c) { return c.getSharedPreferences(PREFS, 0); }

    @Override
    public boolean handle(View v, MotionEvent e) {
        FrameLayout host = shell.windowHost;
        boolean app = shell.current() != null;
        float dy = Math.max(0, y0 - e.getRawY()), dx = e.getRawX() - x0;
        int slop = ViewConfiguration.get(v.getContext()).getScaledTouchSlop();
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                x0 = e.getRawX();
                y0 = e.getRawY();
                sideways = false;
                return true;
            case MotionEvent.ACTION_MOVE:
                if (!sideways && prefs.getBoolean(SIDEWAYS, true) && Math.abs(dx) > 2 * slop && Math.abs(dx) > 2 * dy) sideways = true;
                if (sideways) {
                    if (app) host.setTranslationX(dx * 0.3f);
                } else if (app) {
                    float s = 1 - Math.min(0.3f, dy / Math.max(1, shell.getHeight()));
                    host.setScaleX(s);
                    host.setScaleY(s);
                    host.setTranslationY(-dy * 0.35f);
                }
                return true;
            case MotionEvent.ACTION_UP:
                if (sideways) {
                    host.animate().translationX(0).setDuration(150).start();
                    if (Math.abs(dx) > Ui.dp(60)) switchApp(dx < 0 ? 1 : -1);
                    return true;
                }
                if (dy < Ui.dp(8) || dy > Ui.dp(DISTANCE[Math.max(0, Math.min(2, prefs.getInt(SENSITIVITY, 1)))])) {
                    v.performClick();
                    return true;
                }
                // fallthrough: too short to be a swipe, too long to be a tap
            case MotionEvent.ACTION_CANCEL:
                host.animate().scaleX(1).scaleY(1).translationY(0).translationX(0).setDuration(150).start();
                return true;
        }
        return false;
    }

    /** The next (1) or previous (-1) open window; from the home screen, the last one used. */
    private void switchApp(int d) {
        List<Shell.Window> ws = shell.windows;
        if (ws.isEmpty()) return;
        Shell.Window cur = shell.current();
        if (cur == null) {
            shell.focus(shell.last != null && ws.contains(shell.last) ? shell.last : ws.get(ws.size() - 1));
            return;
        }
        int i = ws.indexOf(cur) + d;
        if (i >= 0 && i < ws.size()) shell.focus(ws.get(i));
    }

    @Override
    public boolean bar(View v, MotionEvent e) {
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                barY = e.getRawY();
                return true;
            case MotionEvent.ACTION_UP:
                if (e.getRawY() - barY <= -Ui.dp(8)) return true;  // pushed up: nothing
                if (!prefs.getBoolean(DOUBLE_LOCK, false)) {
                    v.performClick();
                    return true;
                }
                long now = SystemClock.uptimeMillis();
                if (now - lastTap < ViewConfiguration.getDoubleTapTimeout() + 50) {
                    v.removeCallbacks(pending);
                    lastTap = 0;
                    shell.lock();
                    return true;
                }
                lastTap = now;
                pending = v::performClick;
                v.postDelayed(pending, ViewConfiguration.getDoubleTapTimeout() + 50);
                return true;
        }
        return true;
    }
}
