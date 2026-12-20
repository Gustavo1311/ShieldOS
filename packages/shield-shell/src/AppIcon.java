package com.shield.app.ui;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Shader;
import android.graphics.drawable.Drawable;

/** App icon: rounded plate with a darker base and a white symbol. */
public final class AppIcon extends Drawable {
    private final Drawable glyph;
    private final int color;
    private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

    public AppIcon(Context c, int res, int color) {
        glyph = Icons.of(c, res, 0xFFFFFFFF);
        this.color = color;
    }

    /** The icon of an app: the one of the system by the name its shortcut gives, or the one of the APK. */
    public AppIcon(Context c, Shell.Entry e, int color) {
        Drawable d = e.iconName != null && Icons.has(e.iconName) ? Icons.named(c, e.iconName, 0xFFFFFFFF) : null;
        glyph = d != null ? d : Icons.of(c, e.icon, 0xFFFFFFFF);
        this.color = color;
    }

    @Override
    public void draw(Canvas c) {
        float l = getBounds().left, t = getBounds().top, s = getBounds().width(), r = s * 0.24f, lip = s * 0.06f;
        p.setShader(null);
        p.setColor(Theme.mix(color, 0xFF000000, 0.35f));
        c.drawRoundRect(l, t + lip, l + s, t + s, r, r, p);
        p.setShader(new LinearGradient(0, t, 0, t + s, Theme.mix(color, 0xFFFFFFFF, 0.18f), color, Shader.TileMode.CLAMP));
        c.drawRoundRect(l, t, l + s, t + s - lip, r, r, p);
        int m = Math.round(s * 0.25f), up = Math.round(lip / 2);
        glyph.setBounds(getBounds().left + m, getBounds().top + m - up, getBounds().right - m, getBounds().bottom - m - up);
        glyph.draw(c);
    }

    @Override
    public void setAlpha(int a) {}

    @Override
    public void setColorFilter(ColorFilter f) {}

    @Override
    public int getOpacity() { return PixelFormat.TRANSLUCENT; }
}
