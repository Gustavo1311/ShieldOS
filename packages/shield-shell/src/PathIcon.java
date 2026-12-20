package com.shield.app.ui;

import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;

/**
 * An icon a program sends as an SVG path (24x24, like the Material icons): new icons come with the
 * package of the program, not with the app. Commands M L H V C S Q T A Z, absolute and relative.
 * A path it does not understand draws nothing.
 */
final class PathIcon extends Drawable {
    private final Path path;
    private final Path scaled = new Path();
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Matrix m = new Matrix();

    PathIcon(String data, int color) {
        Path p;
        try {
            p = parse(data);
        } catch (RuntimeException e) {
            p = new Path();
        }
        path = p;
        path.setFillType(Path.FillType.WINDING);
        paint.setColor(color);
        paint.setStyle(Paint.Style.FILL);
    }

    @Override
    public void setTintList(android.content.res.ColorStateList tint) {  // ImageView tints with this one
        if (tint == null) return;
        paint.setColor(tint.getDefaultColor());
        invalidateSelf();
    }

    @Override
    public void draw(Canvas c) {
        Rect b = getBounds();
        m.setScale(b.width() / 24f, b.height() / 24f);
        m.postTranslate(b.left, b.top);
        path.transform(m, scaled);
        c.drawPath(scaled, paint);
    }

    @Override public int getIntrinsicWidth() { return Ui.dp(24); }
    @Override public int getIntrinsicHeight() { return Ui.dp(24); }
    @Override public void setAlpha(int a) { paint.setAlpha(a); invalidateSelf(); }
    @Override public void setColorFilter(ColorFilter f) { paint.setColorFilter(f); invalidateSelf(); }
    @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }

    // ---------------- the path ----------------

    private static final int MAX = 8192;  // a program cannot make the app work forever on one icon

    private static final class Reader {
        final String s;
        int i;

        Reader(String s) { this.s = s; }

        void skip() {
            while (i < s.length() && (s.charAt(i) == ' ' || s.charAt(i) == ',' || s.charAt(i) == '\n' || s.charAt(i) == '\t')) i++;
        }

        boolean number() {
            skip();
            if (i >= s.length()) return false;
            char ch = s.charAt(i);
            return ch == '-' || ch == '+' || ch == '.' || (ch >= '0' && ch <= '9');
        }

        float next() {
            skip();
            int start = i;
            if (i < s.length() && (s.charAt(i) == '-' || s.charAt(i) == '+')) i++;
            boolean dot = false, exp = false;
            while (i < s.length()) {
                char ch = s.charAt(i);
                if (ch >= '0' && ch <= '9') i++;
                else if (ch == '.' && !dot && !exp) { dot = true; i++; }
                else if ((ch == 'e' || ch == 'E') && !exp) {
                    exp = true;
                    i++;
                    if (i < s.length() && (s.charAt(i) == '-' || s.charAt(i) == '+')) i++;
                } else break;
            }
            if (start == i) throw new IllegalArgumentException("number");
            return Float.parseFloat(s.substring(start, i));
        }

        boolean flag() {  // arc flags may be written together: "a1,1 0 01 2,2"
            skip();
            char ch = s.charAt(i++);
            if (ch != '0' && ch != '1') throw new IllegalArgumentException("flag");
            return ch == '1';
        }
    }

    static Path parse(String d) {
        Path p = new Path();
        Reader r = new Reader(d);
        float x = 0, y = 0, sx = 0, sy = 0, cx = 0, cy = 0;  // pen, start of the shape, last control point
        char cmd = 0, prev = 0;
        int steps = 0;
        while (true) {
            r.skip();
            if (r.i >= d.length()) break;
            if (++steps > MAX) break;
            char ch = d.charAt(r.i);
            if (Character.isLetter(ch) && ch != 'e' && ch != 'E') {
                cmd = ch;
                r.i++;
            } else if (cmd == 0) {
                throw new IllegalArgumentException("start");
            } else if (cmd == 'M') {
                cmd = 'L';  // more pairs after a move are lines
            } else if (cmd == 'm') {
                cmd = 'l';
            }
            boolean rel = Character.isLowerCase(cmd);
            float ox = rel ? x : 0, oy = rel ? y : 0;
            switch (Character.toUpperCase(cmd)) {
                case 'M':
                    x = ox + r.next();
                    y = oy + r.next();
                    p.moveTo(x, y);
                    sx = x;
                    sy = y;
                    break;
                case 'L':
                    x = ox + r.next();
                    y = oy + r.next();
                    p.lineTo(x, y);
                    break;
                case 'H':
                    x = ox + r.next();
                    p.lineTo(x, y);
                    break;
                case 'V':
                    y = oy + r.next();
                    p.lineTo(x, y);
                    break;
                case 'C': {
                    float x1 = ox + r.next(), y1 = oy + r.next();
                    cx = ox + r.next();
                    cy = oy + r.next();
                    x = ox + r.next();
                    y = oy + r.next();
                    p.cubicTo(x1, y1, cx, cy, x, y);
                    break;
                }
                case 'S': {
                    boolean after = "CcSs".indexOf(prev) >= 0;
                    float x1 = after ? 2 * x - cx : x, y1 = after ? 2 * y - cy : y;
                    cx = ox + r.next();
                    cy = oy + r.next();
                    x = ox + r.next();
                    y = oy + r.next();
                    p.cubicTo(x1, y1, cx, cy, x, y);
                    break;
                }
                case 'Q':
                    cx = ox + r.next();
                    cy = oy + r.next();
                    x = ox + r.next();
                    y = oy + r.next();
                    p.quadTo(cx, cy, x, y);
                    break;
                case 'T': {
                    boolean after = "QqTt".indexOf(prev) >= 0;
                    cx = after ? 2 * x - cx : x;
                    cy = after ? 2 * y - cy : y;
                    x = ox + r.next();
                    y = oy + r.next();
                    p.quadTo(cx, cy, x, y);
                    break;
                }
                case 'A': {
                    float rx = Math.abs(r.next()), ry = Math.abs(r.next()), rot = r.next();
                    boolean large = r.flag(), sweep = r.flag();
                    float ex = ox + r.next(), ey = oy + r.next();
                    arc(p, x, y, ex, ey, rx, ry, rot, large, sweep);
                    x = ex;
                    y = ey;
                    break;
                }
                case 'Z':
                    p.close();
                    x = sx;
                    y = sy;
                    break;
                default:
                    throw new IllegalArgumentException("command");
            }
            prev = cmd;
            if (Character.toUpperCase(cmd) == 'Z') continue;
            if (!r.number()) continue;  // the next letter comes; otherwise the same command repeats
        }
        return p;
    }

    /** An elliptical arc of SVG, as cubic curves (the endpoint parametrization of the SVG spec). */
    private static void arc(Path p, float x0, float y0, float x1, float y1, float rx, float ry, float angle, boolean large, boolean sweep) {
        if (rx == 0 || ry == 0 || (x0 == x1 && y0 == y1)) {
            p.lineTo(x1, y1);
            return;
        }
        double phi = Math.toRadians(angle), cos = Math.cos(phi), sin = Math.sin(phi);
        double dx = (x0 - x1) / 2.0, dy = (y0 - y1) / 2.0;
        double x1p = cos * dx + sin * dy, y1p = -sin * dx + cos * dy;
        double l = x1p * x1p / (rx * rx) + y1p * y1p / (ry * ry);
        if (l > 1) {
            rx *= Math.sqrt(l);
            ry *= Math.sqrt(l);
        }
        double num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
        double den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
        double k = Math.sqrt(Math.max(0, num / den)) * (large == sweep ? -1 : 1);
        double cxp = k * rx * y1p / ry, cyp = -k * ry * x1p / rx;
        double cx = cos * cxp - sin * cyp + (x0 + x1) / 2.0, cy = sin * cxp + cos * cyp + (y0 + y1) / 2.0;
        double t1 = Math.atan2((y1p - cyp) / ry, (x1p - cxp) / rx);
        double dt = Math.atan2((-y1p - cyp) / ry, (-x1p - cxp) / rx) - t1;
        if (sweep && dt < 0) dt += 2 * Math.PI;
        else if (!sweep && dt > 0) dt -= 2 * Math.PI;
        int n = (int) Math.ceil(Math.abs(dt) / (Math.PI / 2));
        double step = dt / n, e = 4.0 / 3.0 * Math.tan(step / 4);
        double t = t1;
        for (int i = 0; i < n; i++) {
            double c1 = Math.cos(t), s1 = Math.sin(t), c2 = Math.cos(t + step), s2 = Math.sin(t + step);
            double ax = c1 - e * s1, ay = s1 + e * c1, bx = c2 + e * s2, by = s2 - e * c2;
            p.cubicTo((float) (cx + rx * (cos * ax) - ry * (sin * ay)), (float) (cy + rx * (sin * ax) + ry * (cos * ay)),
                    (float) (cx + rx * (cos * bx) - ry * (sin * by)), (float) (cy + rx * (sin * bx) + ry * (cos * by)),
                    (float) (cx + rx * (cos * c2) - ry * (sin * s2)), (float) (cy + rx * (sin * c2) + ry * (cos * s2)));
            t += step;
        }
    }
}
