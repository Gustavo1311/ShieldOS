package com.shield.app.ui;

import android.annotation.SuppressLint;
import android.content.Context;
import android.view.MotionEvent;
import android.view.VelocityTracker;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.FrameLayout;

/**
 * A row that can be swiped to either side: past a third of its width (or flung) it slides out and says so.
 * Without "removed" it only follows the finger and comes back to its place (something that cannot be dismissed).
 */
public final class SwipeRow extends FrameLayout {
    private final View row;
    private final Runnable removed;
    private final int slop;
    private float downX, downY;
    private boolean dragging, gone;
    private VelocityTracker speed;

    public SwipeRow(Context c, View row, Runnable removed) {
        super(c);
        this.row = row;
        this.removed = removed;
        slop = ViewConfiguration.get(c).getScaledTouchSlop();
    }

    public void reset() {
        if (dragging) return;
        gone = false;
        row.animate().cancel();
        row.setTranslationX(0);
    }

    @Override
    public boolean onInterceptTouchEvent(MotionEvent e) {
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                downX = e.getX();
                downY = e.getY();
                dragging = false;
                if (speed != null) speed.recycle();
                speed = VelocityTracker.obtain();
                speed.addMovement(e);
                return false;
            case MotionEvent.ACTION_MOVE: {
                if (speed != null) speed.addMovement(e);
                float dx = e.getX() - downX, dy = e.getY() - downY;
                if (gone || Math.abs(dx) <= slop || Math.abs(dx) <= Math.abs(dy) * 1.5f) return false;
                dragging = true;  // sideways: the row follows the finger and the list does not scroll
                downX += Math.signum(dx) * slop;
                getParent().requestDisallowInterceptTouchEvent(true);
                return true;
            }
            default:
                return false;
        }
    }

    @SuppressLint("ClickableViewAccessibility")
    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (!dragging) return super.onTouchEvent(e);
        if (speed != null) speed.addMovement(e);
        switch (e.getActionMasked()) {
            case MotionEvent.ACTION_MOVE:
                row.setTranslationX(e.getX() - downX);
                return true;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL: {
                dragging = false;
                float tx = row.getTranslationX(), v = 0;
                if (speed != null) {
                    speed.computeCurrentVelocity(1000);
                    v = speed.getXVelocity();
                    speed.recycle();
                    speed = null;
                }
                boolean flung = Math.abs(v) > Ui.dp(900) && Math.signum(v) == Math.signum(tx);
                if (removed != null && e.getActionMasked() == MotionEvent.ACTION_UP && tx != 0 && (Math.abs(tx) > getWidth() * 0.35f || flung)) {
                    gone = true;
                    row.animate().translationX(Math.signum(tx) * getWidth()).setDuration(160).withEndAction(removed).start();
                } else row.animate().translationX(0).setDuration(removed == null ? 220 : 160).start();
                return true;
            }
            default:
                return true;
        }
    }
}
