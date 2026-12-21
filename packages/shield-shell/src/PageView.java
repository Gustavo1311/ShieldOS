package com.shield.app.ui;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.view.GestureDetector;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewParent;
import android.widget.ScrollView;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * A web page of Véu (the browser of Shield OS). The browser lays the page out in C++ and sends only what to draw:
 * rectangles, text and pictures, in CSS pixels. This view paints them, measures its fonts once for the layout,
 * and sends back taps. It never runs anything from the page.
 */
final class PageView extends View {
    private int paper = 0xFFFFFFFF;

    void paper(int color) {
        if (paper == color) return;
        paper = color;
        invalidate();
    }

    interface Out { void send(String kind, String value); }

    private static final int FIRST = 0x20, LAST = 0x24F;

    private final Out out;
    private final Map<Integer, Bitmap> images;  // kept by the window: pictures come once
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
    private final Paint bmpPaint = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final RectF dst = new RectF();
    private final Rect clip = new Rect();
    private final GestureDetector taps;
    private final Set<Integer> asked = new HashSet<>();
    private final Typeface[][] faces = new Typeface[3][4];
    private float pageW = 400, pageH = 10;
    private int token = -1;
    private float scrollTo;
    private String last = "";
    private boolean measured;
    private int sentWidth;

    // the operations, parsed: kind, numbers and text
    private char[] kind = new char[0];
    private float[][] nums = new float[0][];
    private String[] texts = new String[0];
    private int[] colors = new int[0];

    PageView(Context c, Map<Integer, Bitmap> images, Out out) {
        super(c);
        this.out = out;
        this.images = images;
        setContentDescription(T.t("Página da web"));
        Typeface[] fam = {Typeface.SANS_SERIF, Typeface.SERIF, Typeface.MONOSPACE};
        for (int f = 0; f < 3; f++)
            for (int s = 0; s < 4; s++) faces[f][s] = Typeface.create(fam[f], s);  // NORMAL, BOLD, ITALIC, BOLD_ITALIC
        taps = new GestureDetector(c, new GestureDetector.SimpleOnGestureListener() {
            @Override public boolean onDown(MotionEvent e) { return true; }

            @Override
            public boolean onSingleTapUp(MotionEvent e) {
                float s = scale();
                if (s <= 0) return false;
                performClick();
                out.send("tap", Math.round(e.getX() / s) + " " + Math.round(e.getY() / s));
                return true;
            }
        });
    }

    private float scale() { return getWidth() > 0 ? getWidth() / pageW : 0; }

    /** header: width, height, navigation token and where to scroll, in CSS pixels. */
    void set(String header, String data) {
        String[] h = header.split(" ");
        try {
            float w = Float.parseFloat(h[0]), hh = Float.parseFloat(h[1]);
            int t = Integer.parseInt(h[2]);
            float st = Float.parseFloat(h[3]);
            if (w < 100 || w > 4000 || hh < 0 || hh > 2000000) return;
            boolean resized = w != pageW || hh != pageH;
            pageW = w;
            pageH = hh;
            if (t != token) {
                token = t;
                scrollTo = st;
                post(this::scroll);
            }
            if (resized) requestLayout();
        } catch (RuntimeException e) {
            return;
        }
        if (!data.equals(last)) {
            last = data;
            parse(data);
            invalidate();
        }
    }

    private void parse(String data) {
        List<String> lines = new ArrayList<>();
        for (int a = 0, e; a < data.length(); a = e + 1) {
            e = data.indexOf('\n', a);
            if (e < 0) e = data.length();
            if (e > a) lines.add(data.substring(a, e));
        }
        int n = lines.size();
        kind = new char[n];
        nums = new float[n][];
        texts = new String[n];
        colors = new int[n];
        Set<Integer> used = new HashSet<>();
        for (int i = 0; i < n; i++) {
            String[] f = lines.get(i).split("\u001f", -1);
            try {
                kind[i] = f[0].charAt(0);
                switch (kind[i]) {
                    case 'R':  // x y w h color [radius]
                        nums[i] = new float[] {fl(f[1]), fl(f[2]), fl(f[3]), fl(f[4]), f.length > 6 ? fl(f[6]) : 0};
                        colors[i] = argb(f[5]);
                        break;
                    case 'T':  // x baseline size flags family color width text
                        nums[i] = new float[] {fl(f[1]), fl(f[2]), fl(f[3]), fl(f[4]), fl(f[5]), fl(f[7])};
                        colors[i] = argb(f[6]);
                        texts[i] = f[8];
                        break;
                    case 'I':  // x y w h id
                        nums[i] = new float[] {fl(f[1]), fl(f[2]), fl(f[3]), fl(f[4]), fl(f[5])};
                        used.add((int) nums[i][4]);
                        break;
                    default: kind[i] = 0;
                }
            } catch (RuntimeException e) {
                kind[i] = 0;
            }
        }
        images.keySet().retainAll(used);  // pictures of older pages
        asked.retainAll(used);
    }

    private static float fl(String s) { return Float.parseFloat(s); }

    private static int argb(String hex) { return (int) Long.parseLong(hex, 16); }

    /** Widths of the characters at 100 px, for each family, normal and bold: the layout breaks lines with them. */
    private String metrics() {
        StringBuilder b = new StringBuilder();
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
        p.setTextSize(100);
        for (int f = 0; f < 3; f++)
            for (int bold = 0; bold < 2; bold++) {
                p.setTypeface(faces[f][bold]);
                b.append(f).append(' ').append(bold);
                for (int c = FIRST; c <= LAST; c++) b.append(' ').append(Math.round(p.measureText(String.valueOf((char) c)) * 100) / 100f);
                b.append('\n');
            }
        return b.toString();
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        super.onSizeChanged(w, h, ow, oh);
        if (!measured) {
            measured = true;
            out.send("metrics", metrics());
        }
        int dp = Math.round(w / getResources().getDisplayMetrics().density);
        if (dp > 0 && dp != sentWidth) {
            sentWidth = dp;
            out.send("size", String.valueOf(dp));
        }
    }

    @Override
    protected void onMeasure(int ws, int hs) {
        int w = MeasureSpec.getSize(ws);
        setMeasuredDimension(w, Math.max(1, Math.round(pageH * w / pageW)));
    }

    private void scroll() {
        // where the page starts inside the scrolled content: the tops of every view up to the ScrollView
        int top = getTop();
        for (ViewParent p = getParent(); p != null; p = p.getParent()) {
            if (p instanceof ScrollView) {
                // a new page shows the bar above it; a #fragment goes to its place in the page
                ((ScrollView) p).scrollTo(0, scrollTo <= 0 ? 0 : Math.max(0, top + Math.round(scrollTo * scale())));
                return;
            }
            if (p instanceof View) top += ((View) p).getTop();
        }
    }

    @Override
    protected void onDraw(Canvas cv) {
        float s = scale();
        if (s <= 0) return;
        cv.drawColor(paper);  // pages assume white paper; the ones of the program may say another
        cv.getClipBounds(clip);
        float top = clip.top / s - 4, bottom = clip.bottom / s + 4;
        cv.save();
        cv.scale(s, s);
        List<Integer> missing = null;
        for (int i = 0; i < kind.length; i++) {
            float[] v = nums[i];
            switch (kind[i]) {
                case 'R':
                    if (v[1] > bottom || v[1] + v[3] < top) break;
                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(colors[i]);
                    if (v[4] > 0) cv.drawRoundRect(v[0], v[1], v[0] + v[2], v[1] + v[3], v[4], v[4], paint);
                    else cv.drawRect(v[0], v[1], v[0] + v[2], v[1] + v[3], paint);
                    break;
                case 'T': {
                    float size = v[2];
                    if (v[1] - size > bottom || v[1] + size * 0.3f < top) break;
                    int flags = (int) v[3], fam = Math.max(0, Math.min(2, (int) v[4]));
                    paint.setTypeface(faces[fam][(flags & 1) | (flags & 2)]);
                    paint.setTextSize(size);
                    paint.setColor(colors[i]);
                    paint.setUnderlineText((flags & 4) != 0);
                    paint.setStrikeThruText((flags & 8) != 0);
                    paint.setTextScaleX(1);
                    // the layout measured this run with the widths sent: keep it exactly that wide
                    float real = paint.measureText(texts[i]);
                    if (v[5] > 0 && real > 0 && Math.abs(real - v[5]) > 0.5f) paint.setTextScaleX(Math.max(0.6f, Math.min(1.4f, v[5] / real)));
                    cv.drawText(texts[i], v[0], v[1], paint);
                    break;
                }
                case 'I': {
                    if (v[1] > bottom || v[1] + v[3] < top) break;
                    Bitmap b = images.get((int) v[4]);
                    if (b == null) {
                        if (asked.add((int) v[4])) {
                            if (missing == null) missing = new ArrayList<>();
                            missing.add((int) v[4]);
                        }
                        break;
                    }
                    dst.set(v[0], v[1], v[0] + v[2], v[1] + v[3]);
                    cv.drawBitmap(b, null, dst, bmpPaint);
                    break;
                }
                default: break;
            }
        }
        cv.restore();
        paint.setTextScaleX(1);
        paint.setUnderlineText(false);
        paint.setStrikeThruText(false);
        if (missing != null) {
            StringBuilder ids = new StringBuilder();
            for (int id : missing) ids.append(ids.length() > 0 ? "," : "").append(id);
            out.send("need", ids.toString());
        }
    }

    /** A picture arrived (RGBA in rows): drawn again; asked again only if it goes missing. */
    void arrived(int id) {
        asked.remove(id);
        invalidate();
    }

    @SuppressLint("ClickableViewAccessibility")
    @Override
    public boolean onTouchEvent(MotionEvent e) { return taps.onTouchEvent(e) || super.onTouchEvent(e); }

    @Override
    public boolean performClick() { return super.performClick(); }
}
