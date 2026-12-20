package com.shield.app.ui;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Shader;

/** Wallpapers drawn in code: layered hills over a gradient sky. */
final class Wallpaper {
    private static final int[][] SETS = {
            {0xFF241F3D, 0xFF613583, 0xFFC061CB, 0xFF1A5FB4},
            {0xFF0B2239, 0xFF1A5FB4, 0xFF62A0EA, 0xFF0F3B57},
            {0xFF3D2418, 0xFFC64600, 0xFFF8B25C, 0xFF7A3B1E},
            {0xFF10261C, 0xFF26A269, 0xFF8FF0A4, 0xFF14532D},
    };

    private Wallpaper() {}

    static Bitmap render(int which, int w, int h) {
        int[] s = SETS[Math.floorMod(which, SETS.length)];
        // half the resolution: the shapes are soft and it saves memory
        int bw = Math.max(1, w / 2), bh = Math.max(1, h / 2);
        Bitmap b = Bitmap.createBitmap(bw, bh, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(b);
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.DITHER_FLAG);
        p.setShader(new LinearGradient(0, 0, bw * 0.3f, bh, s[0], s[1], Shader.TileMode.CLAMP));
        c.drawRect(0, 0, bw, bh, p);
        int layers = 5;
        for (int i = 0; i < layers; i++) {
            float t = i / (float) (layers - 1), y = bh * (0.42f + 0.13f * i), a = bh * 0.07f;
            Path path = new Path();
            path.moveTo(0, y);
            float dir = i % 2 == 0 ? 1 : -1;
            path.cubicTo(bw * 0.3f, y - a * 2 * dir, bw * 0.6f, y + a * 2 * dir, bw, y - a * dir);
            path.lineTo(bw, bh);
            path.lineTo(0, bh);
            path.close();
            int col = Theme.mix(Theme.mix(s[2], s[1], Math.min(1, t * 1.6f)), s[3], t);
            p.setShader(new LinearGradient(0, y - a, 0, bh, col, Theme.mix(col, s[0], 0.7f), Shader.TileMode.CLAMP));
            c.drawPath(path, p);
        }
        return b;
    }
}
