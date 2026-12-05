package com.shield.os.security;

import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.TextView;

import com.shield.app.hal.Biometric;

import java.text.DateFormat;
import java.util.Date;

/** Lock screen: clock; swiping or tapping reveals the password. */
final class LockScreen extends FrameLayout implements Modules.Lock {
    private final Shell shell;
    private final TextView time, date, message;
    private final View clock;
    private final Ui.Clamp auth;
    private final EditText pass;
    private final TextView enter;
    private final String user;
    private float downY;
    // after several wrong passwords, waits a little longer each time (the kernel checks the password)
    private static int wrong;
    private static long waitUntil;

    LockScreen(Shell s, String user) {
        super(s.getContext());
        shell = s;
        this.user = user;
        Context c = getContext();
        setClickable(true);
        setFocusableInTouchMode(true);
        setBackgroundColor(0x66000000);
        setContentDescription(T.t("Tela de bloqueio"));

        android.widget.LinearLayout col = Ui.column(c);
        col.setGravity(Gravity.CENTER);
        time = Ui.text(c, "", 76, Color.WHITE);
        time.setTypeface(Typeface.create("sans-serif-light", Typeface.NORMAL));
        time.setGravity(Gravity.CENTER);
        date = Ui.text(c, "", 18, Color.WHITE);
        date.setGravity(Gravity.CENTER);
        TextView hint = Ui.text(c, T.t("Deslize para cima para desbloquear"), 14, 0xCCFFFFFF);
        hint.setGravity(Gravity.CENTER);
        col.addView(time, Ui.wide(0));
        col.addView(date, Ui.wide(0));
        col.addView(hint, Ui.wide(48));
        clock = col;
        addView(col, new LayoutParams(-1, -1));

        auth = new Ui.Clamp(c, 340);
        auth.setGravity(Gravity.CENTER_HORIZONTAL);
        auth.setPadding(Ui.dp(24), 0, Ui.dp(24), 0);
        TextView avatar = Ui.bold(Ui.text(c, user.substring(0, 1).toUpperCase(), 40, Color.WHITE));
        avatar.setGravity(Gravity.CENTER);
        avatar.setBackground(Ui.round(Theme.accent, 48));
        auth.addView(avatar, new android.widget.LinearLayout.LayoutParams(Ui.dp(96), Ui.dp(96)));
        TextView name = Ui.bold(Ui.text(c, user, 22, Color.WHITE));
        name.setGravity(Gravity.CENTER);
        auth.addView(name, Ui.wide(12));
        pass = Ui.entry(c, T.t("Senha"), true);
        pass.setTextColor(Color.WHITE);
        pass.setHintTextColor(0xCCFFFFFF);
        pass.setBackground(Ui.round(0x40FFFFFF, 12));
        pass.setOnEditorActionListener((v, i, e) -> {
            submit();
            return true;
        });
        auth.addView(pass, Ui.wide(20));
        message = Ui.text(c, "", 14, Color.WHITE);
        message.setGravity(Gravity.CENTER);
        auth.addView(message, Ui.wide(8));
        enter = Ui.button(c, T.t("Entrar"), Ui.SUGGESTED, v -> submit());
        auth.addView(enter, Ui.wide(8));
        android.widget.LinearLayout more = new android.widget.LinearLayout(c);
        if (biometric() != null) more.addView(light(Ui.button(c, T.t("Digital ou rosto"), Ui.FLAT, v -> scan())), half());
        TextView other = light(Ui.button(c, T.t("Trocar de conta"), Ui.FLAT, v -> {
            shell.hideKeyboard();
            shell.switchAccount();
        }));
        other.setVisibility(GONE);
        more.addView(other, half());
        auth.addView(more, Ui.wide(8));
        Session.call(r -> {
            if (r.text().split("\0").length > 2) other.setVisibility(VISIBLE);
        }, "state");
        auth.setVisibility(GONE);
        addView(auth, new LayoutParams(-1, -2, Gravity.CENTER));
        tick();
    }

    private static android.widget.LinearLayout.LayoutParams half() {
        android.widget.LinearLayout.LayoutParams p = new android.widget.LinearLayout.LayoutParams(0, -2, 1);
        p.setMargins(Ui.dp(3), 0, Ui.dp(3), 0);
        return p;
    }

    /** Button over the wallpaper: white in any theme. */
    private static TextView light(TextView b) {
        b.setTextColor(Color.WHITE);
        b.setPadding(Ui.dp(6), Ui.dp(8), Ui.dp(6), Ui.dp(8));
        b.setBackground(Ui.press(Ui.round(0x33FFFFFF, 12), 12, Color.WHITE));
        return b;
    }

    @Override public View view() { return this; }

    @Override
    public void tick() {
        Date now = new Date();
        time.setText(android.text.format.DateFormat.getTimeFormat(getContext()).format(now));
        date.setText(DateFormat.getDateInstance(DateFormat.FULL, T.locale()).format(now));
    }

    private void reveal() {
        if (auth.getVisibility() == VISIBLE) return;
        clock.animate().translationY(-getHeight() / 3f).alpha(0).setDuration(200).withEndAction(() -> clock.setVisibility(GONE)).start();
        auth.setVisibility(VISIBLE);
        auth.setAlpha(0);
        auth.animate().alpha(1).setDuration(200).start();
        if (biometric() != null) scan();
        else shell.showKeyboard(pass);
    }

    /** Kind of biometrics valid now, or null. The less secure face does not start a session. */
    private String biometric() {
        if (shell.isLoggedIn() && Biometric.on(getContext(), user, Biometric.WEAK)) return Biometric.WEAK;
        return Biometric.on(getContext(), user, Biometric.STRONG) ? Biometric.STRONG : null;
    }

    private void scan() {
        String kind = biometric();
        if (kind == null) return;
        shell.hideKeyboard();
        Biometric.unlock(getContext(), user, kind, T.t("Desbloquear o Shield OS"), T.t("Usar senha"), (s, token, m) -> {
            if (s == Biometric.Status.OK) {
                if (shell.isLoggedIn()) Session.call(this::scanned, "biounlock", kind, token);
                else Session.call(this::scanned, "biologin", user, token);
                return;
            }
            if (s == Biometric.Status.CHANGED) message.setText(T.t("As digitais do celular mudaram. Entre com a senha e ligue a opção de novo."));
            else if (m != null) message.setText(m);
            shell.showKeyboard(pass);
        });
    }

    private void scanned(Session.Result r) {
        if (r.ok()) {
            shell.unlocked(user);
            return;
        }
        // the system no longer knows this code
        for (String k : new String[] {Biometric.STRONG, Biometric.WEAK}) Biometric.forget(getContext(), user, k);
        message.setText(T.t("Não reconhecido. Entre com a senha."));
    }

    /** Back: hides the password and shows the clock. */
    @Override
    public void back() {
        if (auth.getVisibility() != VISIBLE) return;
        shell.hideKeyboard();
        pass.setText("");
        message.setText("");
        auth.setVisibility(GONE);
        clock.setVisibility(VISIBLE);
        clock.setTranslationY(0);
        clock.setAlpha(1);
    }

    private void submit() {
        String p = pass.getText().toString();
        if (p.isEmpty() || !enter.isEnabled()) return;
        long left = waitUntil - android.os.SystemClock.elapsedRealtime();
        if (left > 0) {
            message.setText(T.t("Muitas tentativas. Espere %s segundos.", (left + 999) / 1000));
            pass.setText("");
            return;
        }
        enter.setEnabled(false);
        message.setText(T.t("Verificando…"));
        Session.Callback done = r -> {
            enter.setEnabled(true);
            pass.setText("");
            if (r.ok()) {
                wrong = 0;
                shell.hideKeyboard();
                shell.unlocked(user);
                return;
            }
            message.setText(r.status == Session.EACCES ? T.t("Senha incorreta") : r.error());
            if (r.status == Session.EACCES && ++wrong >= 5) {  // 30 s, 60 s, 120 s...
                long wait = 30000L << Math.min(5, wrong - 5);
                waitUntil = android.os.SystemClock.elapsedRealtime() + wait;
                message.setText(T.t("Muitas tentativas. Espere %s segundos.", wait / 1000));
            }
            auth.setTranslationX(Ui.dp(14));
            auth.animate().translationX(0).setInterpolator(new android.view.animation.BounceInterpolator()).setDuration(400).start();
        };
        if (shell.isLoggedIn()) Session.call(done, "unlock", p);
        else Session.call(done, "login", user, p);
    }

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        if (e.getActionMasked() == MotionEvent.ACTION_DOWN) downY = e.getY();
        else if (e.getActionMasked() == MotionEvent.ACTION_UP && downY - e.getY() > -Ui.dp(10)) reveal();
        return true;
    }
}
