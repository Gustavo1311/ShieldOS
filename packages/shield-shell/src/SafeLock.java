package com.shield.app.ui;

import android.content.Context;
import android.graphics.Color;
import android.view.Gravity;
import android.view.View;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.TextView;

/**
 * Simple lock screen kept in the APK, for when shield-security is missing or does not open.
 * Only the password, checked by the kernel like on the normal one.
 */
final class SafeLock extends FrameLayout implements Modules.Lock {
    private final Shell shell;
    private final String user;
    private final EditText pass;
    private final TextView message, enter;

    SafeLock(Shell s, String user) {
        super(s.getContext());
        shell = s;
        this.user = user;
        Context c = getContext();
        setClickable(true);
        setBackgroundColor(0x99000000);
        setContentDescription(T.t("Tela de bloqueio"));
        Ui.Clamp box = new Ui.Clamp(c, 340);
        box.setGravity(Gravity.CENTER_HORIZONTAL);
        box.setPadding(Ui.dp(24), 0, Ui.dp(24), 0);
        TextView safe = Ui.text(c, T.t("Modo de segurança"), 14, 0xFFFFA348);
        safe.setGravity(Gravity.CENTER);
        box.addView(safe, Ui.wide(0));
        TextView name = Ui.bold(Ui.text(c, user, 24, Color.WHITE));
        name.setGravity(Gravity.CENTER);
        box.addView(name, Ui.wide(8));
        pass = Ui.entry(c, T.t("Senha"), true);
        pass.setTextColor(Color.WHITE);
        pass.setHintTextColor(0xCCFFFFFF);
        pass.setBackground(Ui.round(0x40FFFFFF, 12));
        pass.setOnEditorActionListener((v, i, e) -> {
            submit();
            return true;
        });
        box.addView(pass, Ui.wide(20));
        message = Ui.text(c, "", 14, Color.WHITE);
        message.setGravity(Gravity.CENTER);
        box.addView(message, Ui.wide(8));
        enter = Ui.button(c, T.t("Entrar"), Ui.SUGGESTED, v -> submit());
        box.addView(enter, Ui.wide(8));
        addView(box, new LayoutParams(-1, -2, Gravity.CENTER));
    }

    private void submit() {
        String p = pass.getText().toString();
        if (p.isEmpty() || !enter.isEnabled()) return;
        enter.setEnabled(false);
        message.setText(T.t("Verificando…"));
        Session.Callback done = r -> {
            enter.setEnabled(true);
            pass.setText("");
            if (r.ok()) {
                shell.hideKeyboard();
                shell.unlocked(user);
            } else message.setText(r.status == Session.EACCES ? T.t("Senha incorreta") : r.error());
        };
        if (shell.loggedIn) Session.call(done, "unlock", p);
        else Session.call(done, "login", user, p);
    }

    @Override public View view() { return this; }
    @Override public void tick() {}
    @Override public void back() {}
}
