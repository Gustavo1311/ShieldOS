package com.shield.app.ui;

import android.content.Context;
import android.content.res.ColorStateList;
import android.content.res.Resources;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The icons of the interface, from the system (/usr/share/shield/icons/<name>.icon, package shield-base and any
 * package that brings its own) instead of the ones inside the APK, which stay as the copy for before the system
 * starts or when a name is missing. A file is a list of lines:
 *   viewport <size>
 *   stroke <width> <butt|round|square> <miter|round|bevel> <SVG path>
 *   fill <SVG path>
 * painted in the color of where it is shown (the tint).
 */
public final class Icons {
    private static final Map<String, Shape> SYSTEM = new HashMap<>();

    private Icons() {}

    /** Answer of the session "base icons": name, content, name, content... A broken file is left out. */
    static void load(Session.Result r) {
        if (r == null || !r.ok()) return;
        String[] f = r.text().split("\0", -1);
        Map<String, Shape> got = new HashMap<>();
        for (int i = 0; i + 1 < f.length; i += 2) {
            Shape s = Shape.parse(f[i + 1]);
            if (s != null) got.put(f[i], s);
        }
        synchronized (SYSTEM) {
            SYSTEM.clear();
            SYSTEM.putAll(got);
        }
    }

    static boolean has(String name) {
        synchronized (SYSTEM) {
            return SYSTEM.containsKey(name);
        }
    }

    /** The icon by name ("folder"): the one of the system, or the one of the APK, or null. */
    public static Drawable named(Context c, String name, int color) {
        Shape s;
        synchronized (SYSTEM) {
            s = SYSTEM.get(name);
        }
        if (s != null) return new Icon(s, color);
        int res = c.getResources().getIdentifier("ic_" + name, "drawable", c.getPackageName());
        if (res == 0) return null;
        Drawable d = c.getDrawable(res).mutate();
        d.setTint(color);
        return d;
    }

    /** The icon of a resource of the APK (R.drawable.ic_folder): the one of the system with the same name, if there is one. */
    public static Drawable of(Context c, int res, int color) {
        String name = null;
        try {
            name = c.getResources().getResourceEntryName(res);
        } catch (Resources.NotFoundException ignored) {
            // not an icon of the app
        }
        if (name != null && name.startsWith("ic_")) {
            Shape s;
            synchronized (SYSTEM) {
                s = SYSTEM.get(name.substring(3));
            }
            if (s != null) return new Icon(s, color);
        }
        Drawable d = c.getDrawable(res).mutate();
        d.setTint(color);
        return d;
    }

    /** A drawing read from a .icon file. */
    static final class Shape {
        final float size;
        final List<Path> paths = new ArrayList<>();
        final List<float[]> strokes = new ArrayList<>();  // width, cap, join; null for fill

        private Shape(float size) { this.size = size; }

        static Shape parse(String text) {
            Shape s = null;
            float size = 24;
            List<String> lines = new ArrayList<>();
            for (String l : text.split("\n")) {
                l = l.trim();
                if (l.isEmpty() || l.startsWith("#")) continue;
                if (l.startsWith("viewport ")) {
                    try {
                        size = Float.parseFloat(l.substring(9).trim());
                    } catch (NumberFormatException e) {
                        return null;
                    }
                    if (!(size > 0 && size <= 4096)) return null;
                } else {
                    lines.add(l);
                }
            }
            if (lines.isEmpty() || lines.size() > 64) return null;
            s = new Shape(size);
            for (String l : lines) {
                String[] w = l.split("\\s+", 5);
                Path p;
                float[] stroke = null;
                try {
                    if (w[0].equals("fill") && w.length >= 2) {
                        p = PathIcon.parse(l.substring(4).trim());
                    } else if (w[0].equals("stroke") && w.length == 5) {
                        float width = Float.parseFloat(w[1]);
                        if (!(width > 0 && width <= size)) return null;
                        stroke = new float[]{width, cap(w[2]), join(w[3])};
                        p = PathIcon.parse(w[4]);
                    } else {
                        return null;
                    }
                } catch (RuntimeException e) {
                    return null;
                }
                p.setFillType(Path.FillType.WINDING);
                s.paths.add(p);
                s.strokes.add(stroke);
            }
            return s;
        }

        private static float cap(String c) {
            switch (c) {
                case "round": return 1;
                case "square": return 2;
                case "butt": return 0;
                default: throw new IllegalArgumentException(c);
            }
        }

        private static float join(String j) {
            switch (j) {
                case "round": return 1;
                case "bevel": return 2;
                case "miter": return 0;
                default: throw new IllegalArgumentException(j);
            }
        }
    }

    private static final Paint.Cap[] CAPS = {Paint.Cap.BUTT, Paint.Cap.ROUND, Paint.Cap.SQUARE};
    private static final Paint.Join[] JOINS = {Paint.Join.MITER, Paint.Join.ROUND, Paint.Join.BEVEL};

    /** One icon on the screen. */
    static final class Icon extends Drawable {
        private final Shape shape;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path scaled = new Path();
        private final Matrix m = new Matrix();

        Icon(Shape shape, int color) {
            this.shape = shape;
            paint.setColor(color);
        }

        @Override
        public void setTintList(ColorStateList tint) {  // ImageView and setTint come here
            if (tint == null) return;
            paint.setColor(tint.getDefaultColor());
            invalidateSelf();
        }

        @Override
        public void draw(Canvas c) {
            Rect b = getBounds();
            float k = b.width() / shape.size;
            m.setScale(k, b.height() / shape.size);
            m.postTranslate(b.left, b.top);
            for (int i = 0; i < shape.paths.size(); i++) {
                float[] st = shape.strokes.get(i);
                shape.paths.get(i).transform(m, scaled);
                if (st == null) {
                    paint.setStyle(Paint.Style.FILL);
                } else {
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setStrokeWidth(st[0] * k);
                    paint.setStrokeCap(CAPS[(int) st[1]]);
                    paint.setStrokeJoin(JOINS[(int) st[2]]);
                }
                c.drawPath(scaled, paint);
            }
        }

        @Override public int getIntrinsicWidth() { return Ui.dp(24); }
        @Override public int getIntrinsicHeight() { return Ui.dp(24); }
        @Override public void setAlpha(int a) { paint.setAlpha(a); invalidateSelf(); }
        @Override public void setColorFilter(ColorFilter f) { paint.setColorFilter(f); invalidateSelf(); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }
}
