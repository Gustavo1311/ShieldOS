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

/** Terminal already connected to the session. Always dark, as terminals usually are. */
public final class TerminalApp extends ShellApp implements TerminalView.Callbacks, ShieldNative.Listener {
    private TerminalView term;
    private TextView ctrl;
    private boolean running, open = true;
    private String pending;
    private final Runnable watch = this::watch;

    public TerminalApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        Page p = page("Terminal");
        p.action(R.drawable.ic_more, T.t("Opções do terminal"), v -> onLongPressMenu());
        LinearLayout col = Ui.column(c);
        term = new TerminalView(c);
        term.setCallbacks(this);
        term.setContentDescription("Terminal");
        col.addView(term, new LinearLayout.LayoutParams(-1, 0, 1));
        col.addView(keys());
        push(p.body(col));
        ShieldNative.setListener(this);
        if (running) return;
        running = true;
        ShieldNative.emulator().append("\033[0m\033[3J\033[H".getBytes(StandardCharsets.UTF_8));
        Session.call(r -> {
            if (!r.ok()) {
                shell.toast(T.t("O terminal não abriu: %s", r.error()));
                return;
            }
            if (pending != null) type(pending);
            pending = null;
            running = true;
            term.postDelayed(watch, 1000);
        }, "term_start");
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
                b.setOnClickListener(v -> ShieldNative.input(x[1].getBytes(StandardCharsets.UTF_8)));
            }
            row.addView(b, new LinearLayout.LayoutParams(-2, Theme.dp(46)));
        }
        sv.addView(row);
        return sv;
    }

    private void type(String cmd) { ShieldNative.input((cmd + "\r").getBytes(StandardCharsets.UTF_8)); }

    /** Closes the window when the shell ends (exit). */
    private void watch() {
        if (!open) return;
        Session.call(r -> {
            if (!open) return;
            if (r.ok()) term.postDelayed(watch, 1000);
            else if (r.status == -3) shell.close(this);
        }, "term_alive");
    }

    @Override
    public void open(Object arg) {
        pending = String.valueOf(arg);
        Session.call(r -> {
            if (r.ok() && pending != null) {
                type(pending);
                pending = null;
            }
        }, "term_alive");
    }

    @Override
    public void resumed() { shell.showKeyboard(term); }

    @Override
    public void closed() {
        open = false;
        ShieldNative.setListener(null);
        Session.call(null, "term_stop");
    }

    /** The terminal does not change with the theme; only the title bar does. */
    @Override
    public void restyle() { super.restyle(); }

    @Override
    public void onScreenChanged() { term.onScreenChanged(); }

    @Override
    public void onTerminalResized(int cols, int rows) { ShieldNative.resize(cols, rows); }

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
                            android.content.ClipData d = android.content.ClipData.newPlainText("Terminal", ShieldNative.emulator().text());
                            android.os.PersistableBundle x = new android.os.PersistableBundle();
                            x.putBoolean("android.content.extra.IS_SENSITIVE", true);
                            d.getDescription().setExtras(x);
                            cm.setPrimaryClip(d);
                        },
                        () -> term.setTextSize(term.getTextSizePx() * 1.15f),
                        () -> term.setTextSize(term.getTextSizePx() / 1.15f)});
    }
}
