package com.shield.app.ui.apps;

import android.animation.ValueAnimator;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.GestureDetector;
import android.view.MotionEvent;
import android.view.ScaleGestureDetector;
import android.view.View;

import com.shield.app.ui.Theme;

import java.util.function.IntConsumer;

/** Image with two-finger zoom; without zoom, dragging sideways changes the photo. */
final class PhotoView extends View {
    private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final GestureDetector taps;
    private final ScaleGestureDetector pinch;
    private final IntConsumer turn;
    private Bitmap bmp;
    private float zoom = 1, x, y, slide;

    PhotoView(Context c, IntConsumer turn, Runnable tap) {
        super(c);
        this.turn = turn;
        pinch = new ScaleGestureDetector(c, new ScaleGestureDetector.SimpleOnScaleGestureListener() {
            @Override
            public boolean onScale(ScaleGestureDetector d) {
                zoom(zoom * d.getScaleFactor(), d.getFocusX(), d.getFocusY());
                return true;
            }
        });
        taps = new GestureDetector(c, new GestureDetector.SimpleOnGestureListener() {
            @Override
            public boolean onDown(MotionEvent e) { return true; }

            @Override
            public boolean onSingleTapConfirmed(MotionEvent e) {
                tap.run();
                return true;
            }

            @Override
            public boolean onDoubleTap(MotionEvent e) {
                zoom(zoom > 1.1f ? 1 : 3, e.getX(), e.getY());
                return true;
            }

            @Override
            public boolean onScroll(MotionEvent a, MotionEvent b, float dx, float dy) {
                if (pinch.isInProgress()) return true;
                if (zoom > 1.01f) {
                    x -= dx;
                    y -= dy;
                    clamp();
                } else slide -= dx;
                invalidate();
                return true;
            }

            @Override
            public boolean onFling(MotionEvent a, MotionEvent b, float vx, float vy) {
                if (zoom > 1.01f || Math.abs(vx) < Theme.dp(400) || Math.abs(vx) < Math.abs(vy)) return false;
                if (vx * slide > 0) slide = Math.signum(slide) * getWidth();
                return true;
            }
        });
    }

    void set(Bitmap b) {
        bmp = b;
        zoom = 1;
        x = y = slide = 0;
        invalidate();
    }

    private float fit() { return Math.min((float) getWidth() / bmp.getWidth(), (float) getHeight() / bmp.getHeight()); }

    private void zoom(float z, float fx, float fy) {
        if (bmp == null) return;
        z = Math.max(1, Math.min(8, z));
        float k = z / zoom, cx = getWidth() / 2f, cy = getHeight() / 2f;
        x = (x + cx - fx) * k + fx - cx;
        y = (y + cy - fy) * k + fy - cy;
        zoom = z;
        slide = 0;
        clamp();
        invalidate();
    }

    private void clamp() {
        if (bmp == null) return;
        float s = fit() * zoom, mx = Math.max(0, (bmp.getWidth() * s - getWidth()) / 2), my = Math.max(0, (bmp.getHeight() * s - getHeight()) / 2);
        x = Math.max(-mx, Math.min(mx, x));
        y = Math.max(-my, Math.min(my, y));
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        pinch.onTouchEvent(e);
        taps.onTouchEvent(e);
        int a = e.getActionMasked();
        if ((a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) && slide != 0) {
            float from = slide;
            slide = 0;
            if (a == MotionEvent.ACTION_UP && Math.abs(from) > getWidth() / 4f) turn.accept(from < 0 ? 1 : -1);
            else {
                ValueAnimator v = ValueAnimator.ofFloat(from, 0);
                v.setDuration(150);
                v.addUpdateListener(t -> {
                    slide = (float) t.getAnimatedValue();
                    invalidate();
                });
                v.start();
            }
            invalidate();
        }
        return true;
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) { clamp(); }

    @Override
    protected void onDraw(Canvas c) {
        if (bmp == null) return;
        float s = fit() * zoom, w = bmp.getWidth() * s / 2, h = bmp.getHeight() * s / 2, cx = getWidth() / 2f + x + slide, cy = getHeight() / 2f + y;
        c.drawBitmap(bmp, null, new RectF(cx - w, cy - h, cx + w, cy + h), paint);
    }
}
