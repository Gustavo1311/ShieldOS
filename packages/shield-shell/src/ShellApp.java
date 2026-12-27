package com.shield.app.ui;

import android.content.Context;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.shield.app.R;

import java.util.ArrayList;
import java.util.function.BooleanSupplier;

/**
 * Base of the apps: stack of pages with a title bar.
 * On a wide screen the first page stays on the left and the others on the right.
 */
public abstract class ShellApp {
    private static final int SPLIT_WIDTH = 720;

    protected final Shell shell;
    protected final Context c;
    final Host host;
    private final ArrayList<Page> stack = new ArrayList<>();
    private boolean wide;

    protected ShellApp(Shell s) {
        shell = s;
        c = s.getContext();
        host = new Host(c);
    }

    public abstract void start();

    /** What an app asks of another when it opens it to choose files (Shield Backup: what goes into a backup): the
     * full paths chosen before, and where the new choice goes. The app that chooses shows "Usar" with how many were
     * chosen, and goes back to the one that asked. */
    public static final class Pick {
        public final java.util.Set<String> chosen;
        public final String title;
        public final java.util.function.Consumer<java.util.List<String>> done;

        public Pick(java.util.Collection<String> chosen, String title, java.util.function.Consumer<java.util.List<String>> done) {
            this.chosen = new java.util.LinkedHashSet<>(chosen);
            this.title = title;
            this.done = done;
        }
    }

    /** Outside request, for example a file to open. */
    public void open(Object arg) {}
    public void resumed() {}
    public void paused() {}
    public void closed() {}
    /** Called before closing; only continue with ok.run(). */
    public void confirmClose(Runnable ok) { ok.run(); }
    /** Rebuilds the interface after the theme changes. */
    public void restyle() {
        stack.clear();
        host.removeAllViews();
        start();
    }

    /** For the Monitor, about how many bytes this window keeps (≈): the pictures of its views. A program that knows
     * more (Véu) adds its own part. */
    public long memory() { return bitmaps(host); }

    /** The pictures of a tree of views: images, backgrounds. */
    protected static long bitmaps(android.view.View v) {
        long n = 0;
        if (v instanceof android.widget.ImageView) n += bytes(((android.widget.ImageView) v).getDrawable());
        n += bytes(v.getBackground());
        if (v instanceof android.view.ViewGroup) {
            android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0; i < g.getChildCount(); i++) n += bitmaps(g.getChildAt(i));
        }
        return n;
    }

    private static long bytes(android.graphics.drawable.Drawable d) {
        if (!(d instanceof android.graphics.drawable.BitmapDrawable)) return 0;
        android.graphics.Bitmap b = ((android.graphics.drawable.BitmapDrawable) d).getBitmap();
        return b == null || b.isRecycled() ? 0 : b.getAllocationByteCount();
    }

    /** With portrait mode off, the screen follows the phone while this app is open. */
    public boolean rotates() { return false; }

    protected boolean isWide() { return wide; }

    public final class Page {
        final LinearLayout root;
        final TextView title, subtitle;
        final ImageView back;
        final LinearLayout actions;
        private final View bar;
        private final LinearLayout names;
        public final FrameLayout body;
        /** Returns true if the page handled Back by itself. */
        public BooleanSupplier onBack;

        Page(String t) {
            root = Ui.column(c);
            root.setBackgroundColor(Theme.window());
            FrameLayout bar = new FrameLayout(c);
            this.bar = bar;
            bar.setBackgroundColor(Theme.sidebar());
            LinearLayout names = this.names = Ui.column(c);
            names.setGravity(Gravity.CENTER);
            names.setPadding(Ui.dp(60), 0, Ui.dp(60), 0);
            title = Ui.bold(Ui.text(c, t, 16, Theme.fg()));
            title.setSingleLine(true);
            title.setEllipsize(android.text.TextUtils.TruncateAt.MIDDLE);
            subtitle = Ui.text(c, "", 12, Theme.dim());
            subtitle.setSingleLine(true);
            subtitle.setEllipsize(android.text.TextUtils.TruncateAt.MIDDLE);
            subtitle.setVisibility(View.GONE);
            title.setGravity(Gravity.CENTER);
            subtitle.setGravity(Gravity.CENTER);
            names.addView(title);
            names.addView(subtitle);
            bar.addView(names, new FrameLayout.LayoutParams(-1, -1));
            back = Ui.iconButton(c, R.drawable.ic_back, T.t("Voltar"), Theme.fg(), v -> ShellApp.this.back());
            bar.addView(back, new FrameLayout.LayoutParams(Ui.dp(48), Ui.dp(48), Gravity.START | Gravity.CENTER_VERTICAL));
            actions = new LinearLayout(c);
            bar.addView(actions, new FrameLayout.LayoutParams(-2, Ui.dp(48), Gravity.END | Gravity.CENTER_VERTICAL));
            // many buttons on the right: the title stays clear of them, centered when it fits
            bar.addOnLayoutChangeListener((v, l, tp, r, b, ol, ot, or, ob) -> fitTitle());
            root.addView(bar, new LinearLayout.LayoutParams(-1, Ui.dp(50)));
            body = new FrameLayout(c);
            root.addView(body, new LinearLayout.LayoutParams(-1, 0, 1));
        }

        public Page body(View v) {
            body.removeAllViews();
            body.addView(v, new FrameLayout.LayoutParams(-1, -1));
            return this;
        }

        /** Without a title bar, for full screen images. */
        public Page plain(boolean on) {
            bar.setVisibility(on ? View.GONE : View.VISIBLE);
            return this;
        }

        public String subtitle() { return subtitle.getText().toString(); }

        public Page title(String t, String sub) {
            title.setText(t);
            subtitle.setText(sub == null ? "" : sub);
            subtitle.setVisibility(sub == null || sub.isEmpty() ? View.GONE : View.VISIBLE);
            fitTitle();
            return this;
        }

        private void fitTitle() {
            if (bar.getWidth() == 0) return;
            int side = Math.max(Ui.dp(60), actions.getWidth() + Ui.dp(6));
            float need = Math.max(title.getPaint().measureText(title.getText().toString()), subtitle.getPaint().measureText(subtitle.getText().toString()));
            int left = bar.getWidth() - 2 * side >= need ? side : Ui.dp(60);
            if (names.getPaddingLeft() != left || names.getPaddingRight() != side) names.post(() -> names.setPadding(left, 0, side, 0));
        }

        public View action(int icon, String desc, View.OnClickListener l) {
            View v = Ui.iconButton(c, icon, desc, Theme.fg(), l);
            actions.addView(v);
            return v;
        }
    }

    protected Page page(String title) { return new Page(title); }

    protected void push(Page p) {
        stack.add(p);
        layout();
        if (stack.size() > 1) {
            p.root.setTranslationX(Ui.dp(40));
            p.root.setAlpha(0);
            p.root.animate().translationX(0).alpha(1).setDuration(160).start();
        }
    }

    /** Opens from the first page, replacing what was on the right. */
    protected void detail(Page p) {
        while (stack.size() > 1) stack.remove(stack.size() - 1);
        push(p);
    }

    /** Back to the first page, without the ones opened over it. */
    protected void popAll() {
        while (stack.size() > 1) stack.remove(stack.size() - 1);
        shell.hideKeyboard();
        layout();
    }

    /** The page on top of the stack (the one on the screen), or null. */
    protected Page top() { return stack.isEmpty() ? null : stack.get(stack.size() - 1); }

    protected void pop() {
        if (stack.size() > 1) stack.remove(stack.size() - 1);
        shell.hideKeyboard();
        layout();
    }

    /** A key of a physical keyboard (pressed); true if the app used it. */
    public boolean key(android.view.KeyEvent e) { return false; }

    /** true if there was somewhere to go back to. */
    public boolean back() {
        if (stack.isEmpty()) return false;
        Page p = stack.get(stack.size() - 1);
        if (p.onBack != null && p.onBack.getAsBoolean()) return true;
        if (stack.size() <= (wide ? 2 : 1)) return false;
        pop();
        return true;
    }

    private void attach(ViewGroup parent, Page p, ViewGroup.LayoutParams lp) {
        if (p.root.getParent() != null) ((ViewGroup) p.root.getParent()).removeView(p.root);
        parent.addView(p.root, lp);
    }

    private void layout() {
        if (stack.isEmpty()) return;
        host.removeAllViews();
        int n = stack.size();
        for (int i = 0; i < n; i++) {
            Page p = stack.get(i);
            p.back.setVisibility(i > (wide ? 1 : 0) || p.onBack != null && i > 0 ? View.VISIBLE : View.GONE);
        }
        if (!wide) {
            attach(host, stack.get(n - 1), new FrameLayout.LayoutParams(-1, -1));
            return;
        }
        LinearLayout split = new LinearLayout(c);
        attach(split, stack.get(0), new LinearLayout.LayoutParams(Ui.dp(320), -1));
        View line = new View(c);
        line.setBackgroundColor(Theme.line());
        split.addView(line, new LinearLayout.LayoutParams(Math.max(1, Ui.dp(1)), -1));
        LinearLayout.LayoutParams rest = new LinearLayout.LayoutParams(0, -1, 1);
        if (n > 1) attach(split, stack.get(n - 1), rest);
        else {
            View empty = Ui.status(c, R.drawable.ic_next, T.t("Nada selecionado"), T.t("Escolha um item na lista ao lado."));
            empty.setBackgroundColor(Theme.window());
            split.addView(empty, rest);
        }
        host.addView(split, new FrameLayout.LayoutParams(-1, -1));
    }

    /** Single-page apps return false. */
    protected boolean splits() { return true; }

    final class Host extends FrameLayout {
        Host(Context c) { super(c); }

        @Override
        protected void onSizeChanged(int w, int h, int ow, int oh) {
            super.onSizeChanged(w, h, ow, oh);
            boolean now = splits() && w >= Ui.dp(SPLIT_WIDTH);
            if (now != wide) {
                wide = now;
                post(ShellApp.this::layout);
            }
        }
    }
}
