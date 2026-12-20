package com.shield.app.ui;

import android.content.Context;
import android.graphics.Color;
import android.view.Gravity;
import android.view.View;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import com.shield.app.R;

/** System startup: download, boot, errors and creation of the first account. */
final class BootScreen extends ScrollView {
    private final Shell shell;
    private final Ui.Clamp col;

    BootScreen(Shell s) {
        super(s.getContext());
        shell = s;
        setFillViewport(true);
        setClickable(true);
        setBackgroundColor(Theme.window());
        FrameLayout center = new FrameLayout(getContext());
        col = new Ui.Clamp(getContext(), 400);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        col.setPadding(Ui.dp(28), Ui.dp(28), Ui.dp(28), Ui.dp(28));
        center.addView(col, new FrameLayout.LayoutParams(-1, -2, Gravity.CENTER));
        addView(center, new LayoutParams(-1, -1));
    }

    private void head(String title, String body) {
        Context c = getContext();
        col.removeAllViews();
        View logo = new View(c);
        logo.setBackground(new AppIcon(c, R.drawable.ic_shield, Theme.accent));
        col.addView(logo, new LinearLayout.LayoutParams(Ui.dp(96), Ui.dp(96)));
        TextView t = Ui.bold(Ui.text(c, title, 26, Theme.fg()));
        t.setGravity(Gravity.CENTER);
        col.addView(t, Ui.wide(20));
        TextView b = Ui.text(c, body, 16, Theme.dim());
        b.setGravity(Gravity.CENTER);
        col.addView(b, Ui.wide(8));
    }

    void progress(String text, int pct) {
        head("Shield OS", text);
        Ui.Level l = new Ui.Level(getContext(), pct / 100f);
        l.alert = false;
        if (pct >= 0) col.addView(l, Ui.wide(28));
    }

    void error(String text, Runnable retry) {
        head(T.t("Não foi possível iniciar"), text);
        col.addView(Ui.button(getContext(), T.t("Tentar de novo"), Ui.SUGGESTED, v -> retry.run()), Ui.wide(28));
        col.addView(Ui.button(getContext(), T.t("Apagar tudo e reinstalar"), Ui.DESTRUCTIVE, v -> shell.confirmReset()), Ui.wide(10));
    }

    private static final int STEPS = 4;

    private void step(int n, String title, String body) {
        head(title, body);
        TextView t = Ui.text(getContext(), T.t("Passo %s de %s", n, STEPS), 13, Theme.dim());
        t.setGravity(Gravity.CENTER);
        col.addView(t, 0, Ui.wide(0));
        ((LinearLayout.LayoutParams) t.getLayoutParams()).bottomMargin = Ui.dp(20);
        scrollTo(0, 0);
    }

    /** First screen, even before the download. */
    void language(Runnable next) {
        Context c = getContext();
        step(1, "Idioma / Language", "Escolha o idioma do sistema.\nChoose the system language.");
        Ui.Group g = new Ui.Group(c, null, null);
        for (String[] l : new String[][] {{"pt", "Português"}, {"en", "English"}})
            g.add(Ui.row(c, 0, l[1], null, T.lang().equals(l[0]) ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 22) : null, v -> {
                T.set(l[0]);
                language(next);
            }));
        col.addView(g, Ui.wide(24));
        col.addView(Ui.button(c, T.t("Continuar"), Ui.SUGGESTED, v -> {
            T.set(T.lang());
            next.run();
        }), Ui.wide(16));
    }

    void setup() {
        Context c = getContext();
        step(2, T.t("Crie sua conta"), T.t("Ela administra o sistema. A senha protege a tela de bloqueio e as ações importantes."));
        EditText name = Ui.entry(c, T.t("Nome de usuário"), false), p1 = Ui.entry(c, T.t("Senha (mínimo 6 caracteres)"), true), p2 = Ui.entry(c, T.t("Repita a senha"), true);
        TextView msg = Ui.text(c, "", 14, Theme.danger());
        col.addView(name, Ui.wide(24));
        col.addView(p1, Ui.wide(10));
        col.addView(p2, Ui.wide(10));
        col.addView(msg, Ui.wide(8));
        TextView[] b = new TextView[1];
        b[0] = Ui.button(c, T.t("Criar conta"), Ui.SUGGESTED, v -> {
            String n = name.getText().toString().trim(), p = p1.getText().toString();
            if (!n.matches("[a-z_][a-z0-9_-]{0,30}")) {
                msg.setText(T.t("Use letras minúsculas sem acento, números, _ ou -, começando por letra."));
                return;
            }
            if (p.length() < 6 || !p.equals(p2.getText().toString())) {
                msg.setText(p.length() < 6 ? T.t("A senha precisa de pelo menos 6 caracteres.") : T.t("As senhas não conferem."));
                return;
            }
            b[0].setEnabled(false);
            msg.setText("");
            Session.call(r -> {
                if (!r.ok()) {
                    b[0].setEnabled(true);
                    msg.setText(r.error());
                    return;
                }
                Session.call(q -> {
                    shell.hideKeyboard();
                    if (q.ok()) look(n, p);
                    else shell.showLock(n);
                }, "login", n, p);
            }, "setup", n, p, T.lang());
        });
        col.addView(b[0], Ui.wide(8));
    }

    private void look(String user, String pass) {
        Context c = getContext();
        setBackgroundColor(Theme.window());
        step(3, T.t("Aparência"), T.t("Você pode mudar isso depois em Configurações."));
        Runnable again = () -> {
            shell.restyle();
            look(user, pass);
        };
        col.addView(new Ui.Group(c, null, null).add(Ui.switchRow(c, R.drawable.ic_moon, T.t("Tema escuro"), null, Theme.dark, on -> {
            Theme.dark = on;
            again.run();
        })).add(Ui.accents(c, again)), Ui.wide(24));
        col.addView(Ui.button(c, T.t("Continuar"), Ui.SUGGESTED, v -> privacy(user, pass)), Ui.wide(16));
    }

    private void privacy(String user, String pass) {
        Context c = getContext();
        step(4, T.t("Privacidade"), T.t("Escolha o que os programas podem usar. Desligado aqui, nenhum consegue."));
        String[][] keys = Shell.PRIVACY;
        boolean[] on = new boolean[keys.length];
        for (int i = 0; i < on.length; i++) on[i] = !keys[i][0].equals("location");
        boolean[] start = on.clone();
        Ui.Group g = new Ui.Group(c, null, null);
        for (int i = 0; i < keys.length; i++) {
            int n = i;
            g.add(Ui.switchRow(c, Shell.PRIVACY_ICONS[i], T.t(keys[i][1]), null, on[i], v -> on[n] = v));
        }
        col.addView(g, Ui.wide(24));
        col.addView(Ui.button(c, T.t("Começar a usar"), Ui.SUGGESTED, v -> {
            for (int i = 0; i < keys.length; i++) if (on[i] != start[i]) Session.call(null, "admin", pass, "", "privacy", keys[i][0], on[i] ? "on" : "off");
            shell.unlocked(user);
        }), Ui.wide(16));
    }
}
