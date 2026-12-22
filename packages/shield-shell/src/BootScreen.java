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
    private final FrameLayout center;  // fills the screen: it gets the touch and hold (a ScrollView never sees one)

    BootScreen(Shell s) {
        super(s.getContext());
        shell = s;
        setFillViewport(true);
        setClickable(true);
        setBackgroundColor(Theme.window());
        center = new FrameLayout(getContext());
        col = new Ui.Clamp(getContext(), 400);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        col.setPadding(Ui.dp(28), Ui.dp(28), Ui.dp(28), Ui.dp(28));
        center.addView(col, new FrameLayout.LayoutParams(-1, -2, Gravity.CENTER));
        addView(center, new LayoutParams(-1, -1));
    }

    private void head(String title, String body) {
        Context c = getContext();
        stopAnimation();
        held(null);
        setBackgroundColor(Theme.window());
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

    // ---------- the start, as on a real system: the logo and the name on black ----------
    private View logo;
    private TextView line;
    private Ui.Level level;
    private boolean animating;
    private long shownAt;
    private static final long AT_LEAST = 1500;  // so the start does not just flash by

    /** How long the animation still has to show. */
    long left() { return animating ? Math.max(0, AT_LEAST - (android.os.SystemClock.uptimeMillis() - shownAt)) : 0; }

    /** The animation of the start: no text unless there is something to tell (a download, "Desligando…"). The
     * same views stay while it runs, so the animation is not restarted by each call. */
    void progress(String text, int pct) {
        if (!animating) animation(true);
        boolean say = text != null && !text.isEmpty() && !quiet(text);
        line.setText(say ? text : "");
        line.setVisibility(say ? VISIBLE : INVISIBLE);
        level.setVisibility(pct >= 0 ? VISIBLE : GONE);
        if (pct >= 0) level.set(pct / 100f);
    }

    /** What a real system does not show while it starts (an older app still says it). */
    private static boolean quiet(String text) {
        return text.equals(T.t("Iniciando…")) || text.equals(T.t("Iniciando serviços…")) || text.equals(T.t("Reiniciando…"));
    }

    /** The logo grows in, the name comes under it, then the logo breathes until the system is up. fresh false:
     * already where it was (the interface of the package taking the place of the one of the APK). */
    void animation(boolean fresh) {
        Context c = getContext();
        col.removeAllViews();
        held(null);  // the menu of the boot loader is only asked on its own screen
        setBackgroundColor(Color.BLACK);
        animating = true;
        shownAt = android.os.SystemClock.uptimeMillis();
        logo = new View(c);
        logo.setBackground(new AppIcon(c, R.drawable.ic_shield, Theme.accent));
        logo.setContentDescription("Shield OS");
        col.addView(logo, new LinearLayout.LayoutParams(Ui.dp(112), Ui.dp(112)));
        TextView name = Ui.bold(Ui.text(c, "Shield OS", 28, Color.WHITE));
        name.setGravity(Gravity.CENTER);
        col.addView(name, Ui.wide(22));
        line = Ui.text(c, "", 14, 0xB3FFFFFF);
        line.setGravity(Gravity.CENTER);
        line.setVisibility(INVISIBLE);
        col.addView(line, Ui.wide(28));
        level = new Ui.Level(c, 0);
        level.alert = false;
        level.setVisibility(GONE);
        col.addView(level, Ui.wide(12));
        if (fresh) {
            logo.setAlpha(0);
            logo.setScaleX(0.85f);
            logo.setScaleY(0.85f);
            name.setAlpha(0);
            logo.animate().alpha(1).scaleX(1).scaleY(1).setDuration(500).withEndAction(this::breathe).start();
            name.animate().alpha(1).setStartDelay(300).setDuration(400).start();
        } else breathe();
    }

    private void breathe() {
        if (!animating || logo == null) return;
        View l = logo;
        l.animate().alpha(l.getAlpha() < 0.9f ? 1f : 0.75f).setStartDelay(0).setDuration(600).withEndAction(() -> {
            if (l == logo) breathe();
        }).start();
    }

    private void stopAnimation() {
        animating = false;
        if (logo != null) logo.animate().cancel();
        logo = null;
    }

    boolean animating() { return animating; }

    /** Touch and hold anywhere on the screen runs r, once (null: nothing). */
    private void held(Runnable r) {
        if (r == null) {
            center.setOnLongClickListener(null);
            center.setLongClickable(false);
            return;
        }
        center.setOnLongClickListener(v -> {
            held(null);
            r.run();
            return true;
        });
    }

    // ---------- Shield Boot: the boot loader ----------

    /** The screen of the boot loader: which kernel, the mode, and how to open the menu (touch and hold). */
    void loader(String[] lines, Runnable held) {
        Context c = getContext();
        stopAnimation();
        col.removeAllViews();
        setBackgroundColor(Color.BLACK);
        LinearLayout text = Ui.column(c);
        for (int i = 0; i < lines.length; i++) {
            TextView t = Ui.text(c, lines[i], i == 0 ? 17 : 14, i == lines.length - 1 ? 0x99FFFFFF : Color.WHITE);
            t.setTypeface(android.graphics.Typeface.MONOSPACE, i == 0 ? android.graphics.Typeface.BOLD : android.graphics.Typeface.NORMAL);
            text.addView(t, Ui.wide(i == 0 ? 0 : i == lines.length - 1 ? 24 : 8));
        }
        col.addView(text, new LinearLayout.LayoutParams(-1, -2));
        held(held);
    }

    /** The boot menu: chosen gets "normal", "seguranca", "reserva", "reparar" or "apagar". */
    void bootMenu(java.util.function.Consumer<String> chosen) {
        Context c = getContext();
        stopAnimation();
        held(null);
        col.removeAllViews();
        setBackgroundColor(Color.BLACK);
        TextView t = Ui.text(c, T.t("Shield Boot · menu de inicialização"), 17, Color.WHITE);
        t.setTypeface(android.graphics.Typeface.MONOSPACE, android.graphics.Typeface.BOLD);
        col.addView(t, new LinearLayout.LayoutParams(-1, -2));
        option(T.t("Iniciar normalmente"), T.t("Com tudo o que está instalado."), () -> chosen.accept("normal"));
        option(T.t("Modo de segurança"), T.t("Só o que veio com o sistema. Vale até reiniciar."), () -> chosen.accept("seguranca"));
        option(T.t("Núcleo de reserva (do APK)"), T.t("Usa o núcleo que vem dentro do app, em vez do pacote."), () -> chosen.accept("reserva"));
        option(T.t("Recuperação"), T.t("Reparar o sistema ou apagar tudo."), () -> recovery(chosen));
    }

    private void recovery(java.util.function.Consumer<String> chosen) {
        Context c = getContext();
        col.removeAllViews();
        TextView t = Ui.text(c, T.t("Shield Boot · recuperação"), 17, Color.WHITE);
        t.setTypeface(android.graphics.Typeface.MONOSPACE, android.graphics.Typeface.BOLD);
        col.addView(t, new LinearLayout.LayoutParams(-1, -2));
        option(T.t("Reparar o sistema"), T.t("Baixa o sistema de novo e regrava os arquivos dele. Contas, arquivos e cofre ficam."), () -> chosen.accept("reparar"));
        option(T.t("Apagar tudo e reinstalar"), T.t("Contas, arquivos, cofre e programas do Shield OS serão perdidos para sempre."), () -> chosen.accept("apagar"));
        option(T.t("Voltar"), null, () -> bootMenu(chosen));
    }

    private void option(String name, String about, Runnable tap) {
        Context c = getContext();
        LinearLayout r = Ui.column(c);
        r.setPadding(Ui.dp(16), Ui.dp(12), Ui.dp(16), Ui.dp(12));
        r.setBackground(Ui.press(Ui.round(0xFF1C1C1F, 12), 12, Color.WHITE));
        TextView n = Ui.bold(Ui.text(c, name, 16, Color.WHITE));
        r.addView(n);
        if (about != null) r.addView(Ui.text(c, about, 13, 0xB3FFFFFF), Ui.wide(2));
        r.setContentDescription(name);
        r.setOnClickListener(v -> tap.run());
        col.addView(r, new LinearLayout.LayoutParams(-1, -2) {{ topMargin = Ui.dp(10); }});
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
