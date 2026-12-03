package com.shield.app.ui.apps;

import android.view.View;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

public final class VaultApp extends ShellApp {
    private Page page;

    public VaultApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        page = page("Cofre");
        push(page);
        refresh();
    }

    @Override
    public void resumed() { refresh(); }

    private void refresh() {
        Session.call(r -> {
            java.util.List<String[]> rows = r.rows(2);
            boolean exists = !rows.isEmpty() && rows.get(0)[0].equals("1"), open = !rows.isEmpty() && rows.get(0)[1].equals("1");
            if (open) opened();
            else locked(exists);
        }, "vault");
        shell.refreshStatus();
    }

    private void opened() {
        page.body(Ui.page(c,
                Ui.status(c, R.drawable.ic_folder, "Cofre aberto", "Os arquivos estão só na memória. Tranque quando terminar."),
                Ui.button(c, "Ver arquivos", Ui.SUGGESTED, v -> shell.launch("files", shell.home() + "/Vault")),
                Ui.button(c, "Trancar", Ui.FLAT, v -> run("Trancando…", "", "lock"))));
    }

    private void locked(boolean exists) {
        EditText p1 = Ui.entry(c, "Senha do cofre", true), p2 = Ui.entry(c, "Repita a senha", true);
        LinearLayout form = Ui.column(c);
        form.addView(p1, Ui.wide(0));
        if (!exists) form.addView(p2, Ui.wide(10));
        TextView go = Ui.button(c, exists ? "Abrir" : "Criar cofre", Ui.SUGGESTED, v -> {
            String a = p1.getText().toString();
            if (exists) {
                if (!a.isEmpty()) run("Abrindo…", a + "\n", "unlock");
            } else if (a.length() < 8) {
                shell.toast("Use pelo menos 8 caracteres");
            } else if (!a.equals(p2.getText().toString())) {
                shell.toast("As senhas não conferem");
            } else {
                run("Criando…", a + "\n" + a + "\n", "init");
            }
        });
        form.addView(go, Ui.wide(12));
        View head = Ui.status(c, R.drawable.ic_lock, exists ? "Cofre trancado" : "Guarde arquivos com segurança",
                exists ? "Só abre neste aparelho e com a sua senha." : "O cofre é cifrado e não abre em outro aparelho. Se esquecer a senha, não há como recuperar.");
        page.body(Ui.page(c, head, form));
    }

    private void run(String wait, String input, String op) {
        shell.hideKeyboard();
        page.body(Ui.status(c, R.drawable.ic_lock, wait, "Isso leva alguns segundos."));
        Session.call(r -> {
            if (!r.ok()) shell.toast(r.error());
            refresh();
        }, "run", input, "vault", op);
    }
}
