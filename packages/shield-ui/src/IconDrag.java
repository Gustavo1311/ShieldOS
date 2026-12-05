package com.shield.os.ui;

import com.shield.app.R;
import com.shield.app.ui.AppIcon;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import android.content.Context;
import android.graphics.Color;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.ImageView;
import android.widget.TextView;

import java.util.List;

/**
 * Icon lifted by a long press. The whole screen (Overview) starts receiving the touch,
 * so the icons below can be rebuilt during the drag.
 */
final class IconDrag {
    private static final int SIZE = 66, EDGE_MS = 600;

    private final Overview o;
    private final Shell shell;
    private Shell.Entry entry;
    private Shelf from;  // null: came from the app menu
    private float x0, y0;
    private boolean moved;
    private List<String> dockWas, homeWas;
    private ImageView ghost;
    private TextView trash, cancel;
    private long edgeSince;

    IconDrag(Overview o, Shell s) {
        this.o = o;
        shell = s;
    }

    boolean active() { return entry != null; }

    void lift(Shell.Entry e, Shelf shelf, float x, float y) {
        Context c = o.getContext();
        entry = e;
        from = shelf;
        x0 = x;
        y0 = y;
        moved = false;
        ghost = new ImageView(c);
        ghost.setImageDrawable(new AppIcon(c, e.icon, e.color));
        overlay(ghost, Ui.dp(SIZE), Ui.dp(SIZE));
        follow(x, y);
    }

    private void overlay(View v, int w, int h) {
        v.measure(View.MeasureSpec.makeMeasureSpec(w, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(h, View.MeasureSpec.EXACTLY));
        v.layout(0, 0, w, h);
        o.getOverlay().add(v);
    }

    private void follow(float x, float y) {
        ghost.setTranslationX(x - Ui.dp(SIZE) / 2f);
        ghost.setTranslationY(y - Ui.dp(SIZE) / 2f);
    }

    void event(MotionEvent e) {
        float x = e.getX(), y = e.getY();
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_MOVE:
                if (!moved && Math.hypot(x - x0, y - y0) > 1.5 * ViewConfiguration.get(o.getContext()).getScaledTouchSlop()) begin();
                follow(x, y);
                if (moved) hover(x, y);
                break;
            case MotionEvent.ACTION_UP:
                finish(x, y, false);
                break;
            case MotionEvent.ACTION_CANCEL:
                finish(x, y, true);
                break;
        }
    }

    private void begin() {
        moved = true;
        edgeSince = 0;
        dockWas = o.dock.shelf.copy();
        homeWas = o.home.copy();
        if (from == null) {  // from the app menu: it can still give up
            shell.hideKeyboard();
            o.show(Overview.HOME);
            cancel = target(T.t("Cancelar"), 0);
            paintTargets(false, false);
            return;
        }
        from.take(entry.id);
        o.rebuild();
        // side by side: Remove on the left, Cancel on the right
        trash = target(T.t("Remover"), -1);
        cancel = target(T.t("Cancelar"), 1);
        paintTargets(false, false);
    }

    private static final int TW = 150, TH = 44;

    /** A place at the top where the icon can be dropped. side: -1 left, 0 middle, 1 right. */
    private TextView target(String name, int side) {
        TextView t = Ui.bold(Ui.text(o.getContext(), name, 15, Color.WHITE));
        t.setGravity(Gravity.CENTER);
        int w = Ui.dp(TW);
        overlay(t, w, Ui.dp(TH));
        t.setTranslationX(o.clockX() - w / 2f + side * Ui.dp(TW / 2 + 6));
        t.setTranslationY(Ui.dp(8));
        return t;
    }

    private static boolean over(TextView t, float x, float y) {
        return t != null && y < Ui.dp(64) && x > t.getTranslationX() - Ui.dp(8) && x < t.getTranslationX() + t.getWidth() + Ui.dp(8);
    }

    private boolean onTrash(float x, float y) { return over(trash, x, y); }

    private boolean onCancel(float x, float y) { return over(cancel, x, y); }

    private void paintTargets(boolean bin, boolean stop) {
        if (trash != null) trash.setBackground(Ui.round(bin ? 0xFFC01C28 : 0x99000000, 22));
        if (cancel != null) cancel.setBackground(Ui.round(stop ? Theme.accent : 0x99000000, 22));
    }

    /** Opens space where the icon will land. */
    private void hover(float x, float y) {
        boolean stop = onCancel(x, y), bin = !stop && onTrash(x, y), top = bin || stop, dock = !top && y > o.dock.getTop() - Ui.dp(12);
        paintTargets(bin, stop);
        boolean a = o.dock.shelf.gap(dock && !dockFull() ? o.dock.indexAt(x) : -1);
        boolean b = o.home.gap(top || dock ? -1 : o.homeIndexAt(x, y));
        if (a || b) o.rebuild();
        // resting at the edge: moves to the next page
        int edge = top || dock ? 0 : x < Ui.dp(28) ? -1 : x > o.getWidth() - Ui.dp(28) ? 1 : 0;
        long now = android.os.SystemClock.uptimeMillis();
        if (edge == 0) edgeSince = 0;
        else if (edgeSince == 0) edgeSince = now;
        else if (now - edgeSince > EDGE_MS) {
            edgeSince = now;
            o.turnPage(edge);
        }
    }

    private boolean dockFull() { return o.dock.shelf.full() && !o.dock.shelf.has(entry.id); }

    private void finish(float x, float y, boolean cancelled) {
        Shell.Entry e = entry;
        entry = null;
        o.getOverlay().remove(ghost);
        if (trash != null) o.getOverlay().remove(trash);
        if (cancel != null) o.getOverlay().remove(cancel);
        boolean stop = onCancel(x, y), bin = !stop && onTrash(x, y);
        trash = cancel = null;
        cancelled |= stop;  // everything goes back to how it was
        if (!moved) {
            if (!cancelled) o.entryMenu(e);
            return;
        }
        boolean placed = false;
        if (!cancelled) {
            placed = o.dock.shelf.fill(e.id) | o.home.fill(e.id);
            if (!placed && !bin) shell.toast(T.t("A barra já tem %s aplicativos. Remova um antes.", o.dock.shelf.max));
        }
        if (!placed && !bin || cancelled) {
            o.dock.shelf.restore(dockWas);
            o.home.restore(homeWas);
            o.rebuild();
            return;
        }
        o.dock.shelf.save();
        o.home.save();
    }
}
