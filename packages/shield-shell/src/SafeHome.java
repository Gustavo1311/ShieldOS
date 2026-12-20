package com.shield.app.ui;

import android.content.Context;
import android.graphics.Color;
import android.view.Gravity;
import android.view.View;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import com.shield.app.R;

import java.util.List;

/**
 * Simple home screen kept in the APK, for when shield-ui is missing or does not open:
 * the open windows, the apps and a button that installs the broken parts again.
 */
final class SafeHome extends ScrollView implements Modules.Home {
    private final Shell shell;
    private final LinearLayout list;
    private List<String> broken;
    private int mode = Modules.HOME;

    SafeHome(Shell s) {
        super(s.getContext());
        shell = s;
        list = Ui.column(getContext());
        list.setPadding(Ui.dp(16), Ui.dp(12), Ui.dp(16), Ui.dp(16));
        addView(list);
    }

    void broken(List<String> what) {
        broken = what;
        rebuild();
    }

    @Override public View view() { return this; }
    @Override public int mode() { return mode; }

    @Override
    public void show(int m) {
        mode = m;
        rebuild();
    }

    @Override public void tick() {}
    @Override public void loggedIn() { rebuild(); }

    @Override
    public void rebuild() {
        Context c = getContext();
        list.removeAllViews();
        if (broken != null && !broken.isEmpty()) {
            LinearLayout card = Ui.column(c);
            card.setBackground(Ui.round(0xE6302020, 16));
            card.setPadding(Ui.dp(16), Ui.dp(14), Ui.dp(16), Ui.dp(14));
            card.addView(Ui.bold(Ui.text(c, T.t("Modo de segurança"), 18, 0xFFFFA348)), Ui.wide(0));
            StringBuilder b = new StringBuilder(T.t("A interface do sistema não abriu."));
            for (String x : broken) b.append("\n• ").append(x);
            card.addView(Ui.text(c, b.toString(), 14, Color.WHITE), Ui.wide(6));
            if (shell.isLoggedIn()) card.addView(Ui.button(c, T.t("Reinstalar"), Ui.SUGGESTED, v -> shell.repair()), Ui.wide(12));
            list.addView(card, Ui.wide(0));
        }
        if (!shell.windows.isEmpty()) {
            list.addView(title(c, T.t("Abertos")), Ui.wide(16));
            for (Shell.Window w : shell.windows) {
                LinearLayout r = item(c, w.entry, v -> shell.focus(w));
                r.setContentDescription(T.t("Janela: %s", w.entry.name));
                r.addView(Ui.iconButton(c, R.drawable.ic_close, T.t("Fechar %s", w.entry.name), Color.WHITE, v -> shell.close(w)));
                list.addView(r, Ui.wide(4));
            }
        }
        list.addView(title(c, T.t("Aplicativos")), Ui.wide(16));
        for (Shell.Entry e : shell.entries) {
            if (e.hidden) continue;
            list.addView(item(c, e, v -> shell.launch(e, null)), Ui.wide(4));
        }
    }

    private static TextView title(Context c, String s) { return Ui.bold(Ui.text(c, s, 14, 0xCCFFFFFF)); }

    private static LinearLayout item(Context c, Shell.Entry e, View.OnClickListener l) {
        LinearLayout r = new LinearLayout(c);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(Ui.dp(8), Ui.dp(6), Ui.dp(8), Ui.dp(6));
        r.setBackground(Ui.press(Ui.round(0x40000000, 14), 14, Color.WHITE));
        ImageView i = new ImageView(c);
        i.setImageDrawable(new AppIcon(c, e, e.color));
        r.addView(i, new LinearLayout.LayoutParams(Ui.dp(40), Ui.dp(40)));
        TextView t = Ui.text(c, e.name, 16, Color.WHITE);
        t.setPadding(Ui.dp(12), 0, 0, 0);
        r.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
        r.setContentDescription(e.name);
        r.setOnClickListener(l);
        return r;
    }
}
