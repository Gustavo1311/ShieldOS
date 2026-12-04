package com.shield.app.ui.apps;

import android.graphics.Color;
import android.view.Gravity;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ShieldNative;
import com.shield.app.TerminalView;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/** Terminal already connected to the session, with tabs. Always dark, as terminals usually are. */
public final class TerminalApp extends ShellApp implements TerminalView.Callbacks, ShieldNative.Listener {
    private static final class Tab {
        final int tty;
        boolean ready;

        Tab(int tty) { this.tty = tty; }
    }

    private final List<Tab> tabs = new ArrayList<>();
    private Tab cur;
    private TerminalView term;
    private TextView ctrl;
    private LinearLayout strip;
    private HorizontalScrollView stripScroll;
    private boolean open = true;
    private String pending;
    private final Runnable watch = this::watch;

    public TerminalApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        Page p = page("Terminal");
        p.action(R.drawable.ic_plus, T.t("Nova aba"), v -> add());
        p.action(R.drawable.ic_more, T.t("Opções do terminal"), v -> onLongPressMenu());
        LinearLayout col = Ui.column(c);
        stripScroll = new HorizontalScrollView(c);
        stripScroll.setHorizontalScrollBarEnabled(false);
        stripScroll.setBackgroundColor(0xFF1B2128);
        strip = new LinearLayout(c);
        stripScroll.addView(strip);
        col.addView(stripScroll);
        term = new TerminalView(c);
        term.setCallbacks(this);
        term.setContentDescription("Terminal");
        col.addView(term, new LinearLayout.LayoutParams(-1, 0, 1));
        col.addView(keys());
        push(p.body(col));
        ShieldNative.setListener(this);
        if (tabs.isEmpty()) {
            add();
            term.postDelayed(watch, 1000);
        } else {
            select(cur);
        }
    }

    // ---------- tabs ----------

    private void add() {
        boolean[] used = new boolean[ShieldNative.TABS];
        for (Tab t : tabs) used[t.tty] = true;
        int n = 0;
        while (n < used.length && used[n]) n++;
        if (n == used.length) {
            shell.toast(T.t("O limite é de %s abas", n));
            return;
        }
        Tab t = new Tab(n);
        tabs.add(t);
        ShieldNative.emulator(n).clear();
        select(t);
        Session.call(r -> {
            if (!r.ok()) {
                shell.toast(T.t("O terminal não abriu: %s", r.error()));
                return;
            }
            t.ready = true;
            if (pending != null && t == cur) {
                type(pending);
                pending = null;
            }
        }, "term_start", n);
    }

    private void select(Tab t) {
        cur = t;
        term.setTab(t.tty);
        term.requestFocus();
        strip.removeAllViews();
        stripScroll.setVisibility(tabs.size() > 1 ? android.view.View.VISIBLE : android.view.View.GONE);
        for (int i = 0; i < tabs.size(); i++) {
            Tab x = tabs.get(i);
            String name = T.t("Aba %s", i + 1);
            LinearLayout box = new LinearLayout(c);
            box.setGravity(Gravity.CENTER_VERTICAL);
            box.setBackgroundColor(x == t ? 0xFF0F1418 : 0);
            TextView b = Ui.text(c, name, 14, x == t ? Color.WHITE : 0xFF9AA4AE);
            b.setGravity(Gravity.CENTER);
            b.setPadding(Theme.dp(16), 0, Theme.dp(4), 0);
            b.setOnClickListener(v -> select(x));
            box.addView(b, new LinearLayout.LayoutParams(-2, Theme.dp(44)));
            TextView close = Ui.text(c, "×", 20, 0xFF9AA4AE);
            close.setGravity(Gravity.CENTER);
            close.setContentDescription(T.t("Fechar aba %s", i + 1));
            close.setOnClickListener(v -> {
                Session.call(null, "term_stop", x.tty);
                gone(x);
            });
            box.addView(close, new LinearLayout.LayoutParams(Theme.dp(40), Theme.dp(44)));
            strip.addView(box);
            if (x == t) stripScroll.post(() -> stripScroll.smoothScrollTo(box.getLeft(), 0));
        }
    }

    /** The tab ended: shows its neighbor, or closes the window when it was the last one. */
    private void gone(Tab t) {
        int i = tabs.indexOf(t);
        if (i < 0) return;
        tabs.remove(i);
        ShieldNative.emulator(t.tty).clear();
        if (tabs.isEmpty()) shell.close(this);
        else select(t == cur ? tabs.get(Math.max(0, i - 1)) : cur);
    }

    private HorizontalScrollView keys() {
        HorizontalScrollView sv = new HorizontalScrollView(c);
        sv.setHorizontalScrollBarEnabled(false);
        sv.setBackgroundColor(0xFF1B2128);
        LinearLayout row = new LinearLayout(c);
        String[][] k = {{"Esc", "\033"}, {"Ctrl", null}, {"Tab", "\t"}, {"←", "\033[D"}, {"↑", "\033[A"}, {"↓", "\033[B"}, {"→", "\033[C"},
                {"|", "|"}, {"/", "/"}, {"-", "-"}, {"~", "~"}, {"$", "$"}, {"&", "&"}, {">", ">"}, {"^C", "\003"}, {"^D", "\004"}};
        for (String[] x : k) {
            TextView b = Ui.text(c, x[0], 15, Color.WHITE);
            b.setGravity(Gravity.CENTER);
            b.setMinWidth(Theme.dp(48));
            b.setBackground(Ui.press(null, 8, Color.WHITE));
            if (x[1] == null) {
                ctrl = b;
                b.setOnClickListener(v -> {
                    term.setCtrlArmed(!term.isCtrlArmed());
                    b.setTextColor(term.isCtrlArmed() ? 0xFFFFA348 : Color.WHITE);
                    term.invalidate();
                });
            } else {
                b.setOnClickListener(v -> ShieldNative.input(cur.tty, x[1].getBytes(StandardCharsets.UTF_8)));
            }
            row.addView(b, new LinearLayout.LayoutParams(-2, Theme.dp(46)));
        }
        sv.addView(row);
        return sv;
    }

    private void type(String cmd) { ShieldNative.input(cur.tty, (cmd + "\r").getBytes(StandardCharsets.UTF_8)); }

    /** Closes the tabs whose shell ended (exit). */
    private void watch() {
        if (!open) return;
        for (Tab t : new ArrayList<>(tabs)) {
            if (!t.ready) continue;
            Session.call(r -> {
                if (open && r.status == -3) gone(t);
            }, "term_alive", t.tty);
        }
        term.postDelayed(watch, 1000);
    }

    @Override
    public void open(Object arg) {
        if (cur != null && cur.ready) type(String.valueOf(arg));
        else pending = String.valueOf(arg);
    }

    @Override
    public void resumed() { shell.showKeyboard(term); }

    @Override
    public void closed() {
        open = false;
        ShieldNative.setListener(null);
        for (Tab t : tabs) Session.call(null, "term_stop", t.tty);
    }

    /** The terminal does not change with the theme; only the title bar does. */
    @Override
    public void restyle() { super.restyle(); }

    @Override
    public void onScreenChanged(int tab) { if (cur != null && tab == cur.tty) term.onScreenChanged(); }

    @Override
    public void onTerminalResized(int cols, int rows) { ShieldNative.resize(cur == null ? 0 : cur.tty, cols, rows); }

    @Override
    public void onCtrlConsumed() { ctrl.setTextColor(Color.WHITE); }

    @Override
    public void onLongPressMenu() {
        android.content.ClipboardManager cm = (android.content.ClipboardManager) c.getSystemService(android.content.Context.CLIPBOARD_SERVICE);
        shell.menu("Terminal", new String[] {T.t("Colar"), T.t("Copiar todo o texto"), T.t("Fonte maior"), T.t("Fonte menor")},
                new int[] {R.drawable.ic_paste, R.drawable.ic_copy, R.drawable.ic_plus, R.drawable.ic_text}, new Runnable[] {
                        () -> {
                            if (cm.getPrimaryClip() == null) return;
                            CharSequence t = cm.getPrimaryClip().getItemAt(0).coerceToText(c);
                            if (t != null) term.send(t.toString());
                        },
                        () -> {
                            android.content.ClipData d = android.content.ClipData.newPlainText("Terminal", ShieldNative.emulator(cur.tty).text());
                            android.os.PersistableBundle x = new android.os.PersistableBundle();
                            x.putBoolean("android.content.extra.IS_SENSITIVE", true);
                            d.getDescription().setExtras(x);
                            cm.setPrimaryClip(d);
                        },
                        () -> term.setTextSize(term.getTextSizePx() * 1.15f),
                        () -> term.setTextSize(term.getTextSizePx() / 1.15f)});
    }
}
