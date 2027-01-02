package com.shield.app.ui;

import android.animation.ValueAnimator;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Outline;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.text.InputType;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewOutlineProvider;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** Shared components: card lists, buttons, switches and fields. */
public final class Ui {
    private Ui() {}

    public static int dp(float v) { return Theme.dp(v); }

    public static GradientDrawable round(int color, float radiusDp) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(color);
        g.setCornerRadius(dp(radiusDp));
        return g;
    }

    public static void clip(View v, float radiusDp) {
        v.setOutlineProvider(new ViewOutlineProvider() {
            @Override
            public void getOutline(View view, Outline o) {
                o.setRoundRect(0, 0, view.getWidth(), view.getHeight(), dp(radiusDp));
            }
        });
        v.setClipToOutline(true);
    }

    public static Drawable press(Drawable base, float radiusDp, int on) {
        return new RippleDrawable(ColorStateList.valueOf(Color.argb(50, Color.red(on), Color.green(on), Color.blue(on))), base, round(Color.WHITE, radiusDp));
    }

    /** A square check box: empty with a gray border, or blue with a white check; "part": light blue, it comes
     * with something chosen around it. */
    public static FrameLayout checkBox(Context c, boolean on, boolean part) {
        FrameLayout f = new FrameLayout(c);
        GradientDrawable g = new GradientDrawable();
        g.setCornerRadius(dp(5));
        if (on) g.setColor(Theme.accent);
        else if (part) g.setColor((Theme.accent & 0xFFFFFF) | 0x66000000);
        else g.setStroke(dp(2), Theme.dim());
        f.setBackground(g);
        if (on || part) f.addView(icon(c, com.shield.app.R.drawable.ic_check, 0xFFFFFFFF, 16), new FrameLayout.LayoutParams(dp(16), dp(16), Gravity.CENTER));
        f.setLayoutParams(new LinearLayout.LayoutParams(dp(22), dp(22)));
        return f;
    }

    /** The frame of something chosen: a blue border with round corners (on), or a thin gray one. */
    public static GradientDrawable chosenFrame(boolean on, float radiusDp, int strokeDp) {
        GradientDrawable g = new GradientDrawable();
        g.setCornerRadius(dp(radiusDp));
        g.setColor(on ? (Theme.accent & 0xFFFFFF) | 0x14000000 : 0);
        g.setStroke(dp(on ? strokeDp : 1), on ? Theme.accent : Theme.line());
        return g;
    }

    public static TextView text(Context c, String s, float sp, int color) {
        TextView t = new TextView(c);
        t.setText(s);
        t.setTextSize(Theme.sp(sp));
        t.setTextColor(color);
        return t;
    }

    public static TextView bold(TextView t) {
        t.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        return t;
    }

    public static ImageView icon(Context c, int res, int color, int sizeDp) {
        ImageView i = new ImageView(c);
        i.setImageDrawable(Icons.of(c, res, color));  // the one of the system when it has one with this name
        i.setImageTintList(ColorStateList.valueOf(color));
        i.setLayoutParams(new LinearLayout.LayoutParams(dp(sizeDp), dp(sizeDp)));
        return i;
    }

    /** Icon-only button; 48dp touch target. */
    public static ImageView iconButton(Context c, int res, String desc, int color, View.OnClickListener l) {
        ImageView i = icon(c, res, color, 48);
        i.setPadding(dp(14), dp(14), dp(14), dp(14));
        i.setBackground(press(null, 24, color));
        i.setContentDescription(desc);
        if (desc != null && !desc.isEmpty()) i.setTooltipText(desc);  // held: its name in a balloon
        i.setOnClickListener(l);
        return i;
    }

    public static final int FLAT = 0, SUGGESTED = 1, DESTRUCTIVE = 2;

    public static TextView button(Context c, String label, int kind, View.OnClickListener l) {
        int fg = kind == SUGGESTED ? Color.WHITE : kind == DESTRUCTIVE ? Theme.danger() : Theme.fg();
        int bg = kind == SUGGESTED ? Theme.accent : kind == DESTRUCTIVE ? (Theme.danger() & 0xFFFFFF) | 0x26000000 : Theme.button();
        TextView b = bold(text(c, label, 15, fg));
        b.setGravity(Gravity.CENTER);
        b.setMinHeight(dp(48));
        b.setPadding(dp(20), dp(8), dp(20), dp(8));
        b.setBackground(press(round(bg, 12), 12, fg));
        b.setOnClickListener(l);
        return b;
    }

    /** Cancelar on the left and the action on the right, the same width, as in the dialogs of the system. */
    public static LinearLayout pair(Context c, View cancel, View action) {
        LinearLayout row = new LinearLayout(c);
        row.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
        lp.setMarginEnd(dp(6));
        row.addView(cancel, lp);
        LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(0, -2, 1);
        rp.setMarginStart(dp(6));
        row.addView(action, rp);
        return row;
    }

    public static EditText entry(Context c, String hint, boolean password) {
        EditText e = new EditText(c);
        e.setHint(hint);
        e.setContentDescription(hint);
        e.setTextSize(Theme.sp(16));
        e.setTextColor(Theme.fg());
        e.setHintTextColor(Theme.dim());
        e.setSingleLine(true);
        e.setInputType(InputType.TYPE_CLASS_TEXT | (password ? InputType.TYPE_TEXT_VARIATION_PASSWORD : InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS));
        e.setTypeface(Typeface.DEFAULT);  // Android changes the font in password fields
        e.setImeOptions(EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING);
        e.setPadding(dp(14), dp(12), dp(14), dp(12));
        e.setMinHeight(dp(48));
        e.setBackground(round(Theme.button(), 12));
        return e;
    }

    public static LinearLayout column(Context c) {
        LinearLayout l = new LinearLayout(c);
        l.setOrientation(LinearLayout.VERTICAL);
        return l;
    }

    public static LinearLayout.LayoutParams wide(int top) {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        p.topMargin = dp(top);
        return p;
    }

    /** Column that never goes beyond a comfortable width. */
    public static class Clamp extends LinearLayout {
        private final int max;

        public Clamp(Context c, int maxDp) {
            super(c);
            setOrientation(VERTICAL);
            max = dp(maxDp);
        }

        @Override
        protected void onMeasure(int w, int h) {
            int size = Math.min(MeasureSpec.getSize(w), max);
            super.onMeasure(MeasureSpec.makeMeasureSpec(size, MeasureSpec.EXACTLY), h);
        }
    }

    /** Scrollable page with the groups stacked. */
    public static ScrollView page(Context c, View... items) {
        ScrollView s = new ScrollView(c);
        s.setFillViewport(true);
        Clamp col = new Clamp(c, 640);
        col.setPadding(dp(14), dp(6), dp(14), dp(28));
        for (View v : items) if (v != null) col.addView(v, wide(16));
        ScrollView.LayoutParams p = new ScrollView.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER_HORIZONTAL);
        s.addView(col, p);
        return s;
    }

    /** Empty or loading state. */
    public static View status(Context c, int icon, String title, String body) {
        LinearLayout l = column(c);
        l.setGravity(Gravity.CENTER);
        l.setPadding(dp(28), dp(40), dp(28), dp(40));
        l.addView(icon(c, icon, Theme.dim(), 72));
        TextView t = bold(text(c, title, 21, Theme.fg()));
        t.setGravity(Gravity.CENTER);
        l.addView(t, wide(16));
        TextView b = text(c, body, 15, Theme.dim());
        b.setGravity(Gravity.CENTER);
        l.addView(b, wide(8));
        return l;
    }

    /** Card list, with an optional title. */
    public static class Group extends LinearLayout {
        private final LinearLayout box;

        public Group(Context c, String title, String desc) {
            super(c);
            setOrientation(VERTICAL);
            if (title != null) {
                TextView t = bold(text(c, title, 15, Theme.fg()));
                t.setPadding(dp(4), 0, dp(4), desc == null ? dp(8) : dp(2));
                addView(t);
            }
            if (desc != null) {
                TextView d = text(c, desc, 14, Theme.dim());
                d.setPadding(dp(4), 0, dp(4), dp(8));
                addView(d);
            }
            box = column(c);
            box.setBackground(round(Theme.card(), 14));
            clip(box, 14);
            if (!Theme.dark) box.setElevation(dp(1));
            addView(box, wide(0));
        }

        public Group add(View row) {
            if (box.getChildCount() > 0) {
                View d = new View(getContext());
                d.setBackgroundColor(Theme.line());
                box.addView(d, new LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, dp(1))));
            }
            box.addView(row, wide(0));
            return this;
        }

        public void clear() { box.removeAllViews(); }
    }

    /** List row: icon, title, subtitle and an element on the right. */
    public static LinearLayout row(Context c, int icon, String title, String sub, View suffix, View.OnClickListener l) {
        LinearLayout r = new LinearLayout(c);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setMinimumHeight(dp(58));
        r.setPadding(dp(14), dp(8), dp(suffix == null ? 14 : 10), dp(8));
        if (icon != 0) r.addView(icon(c, icon, Theme.fg(), 22));
        LinearLayout col = column(c);
        col.setPadding(icon != 0 ? dp(14) : 0, 0, dp(10), 0);
        TextView t = text(c, title, 16, Theme.fg());
        t.setMaxLines(2);
        t.setEllipsize(TextUtils.TruncateAt.END);
        col.addView(t);
        if (sub != null && !sub.isEmpty()) {
            TextView s = text(c, sub, 13, Theme.dim());
            s.setMaxLines(4);
            s.setEllipsize(TextUtils.TruncateAt.END);
            col.addView(s);
        }
        r.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        if (suffix != null) r.addView(suffix);
        if (l != null) {
            r.setBackground(press(null, 0, Theme.fg()));
            r.setOnClickListener(l);
        }
        return r;
    }

    public static View nextRow(Context c, int icon, String title, String sub, View.OnClickListener l) {
        return row(c, icon, title, sub, icon(c, com.shield.app.R.drawable.ic_next, Theme.dim(), 18), l);
    }

    public interface Toggled { void set(boolean on); }

    public static View switchRow(Context c, int icon, String title, String sub, boolean on, Toggled cb) {
        Toggle t = new Toggle(c, on);
        t.setContentDescription(title);
        View.OnClickListener l = v -> {
            t.setOn(!t.on);
            cb.set(t.on);
        };
        t.setOnClickListener(l);
        return row(c, icon, title, sub, t, l);
    }

    public static final class Toggle extends View {
        boolean on;
        private float pos;
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final int off = Theme.dark ? 0xFF56565C : 0xFFC8C8CE;  // of the window it was made for, not of when it is drawn

        Toggle(Context c, boolean on) {
            super(c);
            this.on = on;
            pos = on ? 1 : 0;
            setLayoutParams(new LinearLayout.LayoutParams(dp(48), dp(28)));
        }

        void setOn(boolean v) {
            on = v;
            ValueAnimator a = ValueAnimator.ofFloat(pos, v ? 1 : 0);
            a.setDuration(150);
            a.addUpdateListener(x -> {
                pos = (float) x.getAnimatedValue();
                invalidate();
            });
            a.start();
        }

        @Override
        protected void onDraw(Canvas c) {
            float h = getHeight(), w = getWidth(), m = dp(3);
            p.setColor(Theme.mix(off, Theme.accent, pos));
            c.drawRoundRect(0, 0, w, h, h / 2, h / 2, p);
            p.setColor(Color.WHITE);
            c.drawCircle(h / 2 + pos * (w - h), h / 2, h / 2 - m, p);
        }

        @Override
        public void onInitializeAccessibilityNodeInfo(AccessibilityNodeInfo i) {
            super.onInitializeAccessibilityNodeInfo(i);
            i.setClassName("android.widget.Switch");
            i.setCheckable(true);
            i.setChecked(on);
        }
    }

    /** Choice of the accent color. */
    public static View accents(Context c, Runnable changed) {
        LinearLayout grid = column(c);
        grid.setPadding(dp(8), dp(8), dp(8), dp(8));
        LinearLayout line = null;
        int n = Theme.ACCENTS.length;
        for (int i = 0; i < n; i++) {
            if (i % 5 == 0) {
                line = new LinearLayout(c);
                grid.addView(line, wide(0));
            }
            int col = Theme.ACCENTS[i];
            LinearLayout cell = new LinearLayout(c), dot = new LinearLayout(c);
            cell.setGravity(Gravity.CENTER);
            dot.setGravity(Gravity.CENTER);
            dot.setBackground(round(col, 20));
            if (col == Theme.accent) dot.addView(icon(c, com.shield.app.R.drawable.ic_check, Color.WHITE, 20));
            cell.addView(dot, new LinearLayout.LayoutParams(dp(36), dp(36)));
            cell.setContentDescription(T.t("Cor %s", T.t(Theme.ACCENT_NAMES[i])));
            cell.setOnClickListener(v -> {
                Theme.accent = col;
                changed.run();
            });
            line.addView(cell, new LinearLayout.LayoutParams(0, dp(52), 1));
        }
        if (n % 5 != 0) line.addView(new View(c), new LinearLayout.LayoutParams(0, 1, 5 - n % 5));
        return grid;
    }

    /** Level bar (memory, disk, progress). */
    public static final class Level extends View {
        private final int empty = Theme.button();
        private float value;
        public boolean alert = true;  // red when almost full
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

        public Level(Context c, float v) {
            super(c);
            value = v;
            setMinimumHeight(dp(8));
        }

        public void set(float v) {
            value = v;
            invalidate();
        }

        @Override
        protected void onMeasure(int w, int h) { setMeasuredDimension(MeasureSpec.getSize(w), dp(8)); }

        @Override
        protected void onDraw(Canvas c) {
            float h = getHeight(), w = getWidth();
            p.setColor(empty);
            c.drawRoundRect(0, 0, w, h, h / 2, h / 2, p);
            p.setColor(alert && value > 0.9f ? 0xFFE62D42 : Theme.accent);
            if (value > 0) c.drawRoundRect(0, 0, Math.max(h, w * Math.min(1, value)), h, h / 2, h / 2, p);
        }
    }

    public static String size(long b) {
        if (b < 1024) return b + " B";
        double v = b;
        String[] u = {"B", "KB", "MB", "GB", "TB"};
        int i = 0;
        while (v >= 1024 && i < 4) {
            v /= 1024;
            i++;
        }
        return String.format(java.util.Locale.getDefault(), "%.1f %s", v, u[i]);
    }
}
