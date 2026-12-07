package com.shield.app.ui.apps;

import android.graphics.Typeface;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;

import com.shield.app.R;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

public final class EditorApp extends ShellApp {
    private String path, content = "";
    private boolean dirty, loading;
    private Page page;
    private EditText edit;

    public EditorApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        page = page(T.t("Editor de Texto"));
        page.action(R.drawable.ic_plus, T.t("Novo documento"), v -> confirmClose(() -> load(null, "")));
        page.action(R.drawable.ic_save, T.t("Salvar"), v -> save(null));
        edit = new EditText(c);
        edit.setGravity(Gravity.TOP | Gravity.START);
        edit.setTypeface(Typeface.MONOSPACE);
        edit.setTextSize(Theme.sp(15));
        edit.setTextColor(Theme.fg());
        edit.setHintTextColor(Theme.dim());
        edit.setHint(T.t("Comece a escrever"));
        edit.setContentDescription(T.t("Documento"));
        edit.setBackgroundColor(Theme.view());
        edit.setPadding(Theme.dp(16), Theme.dp(14), Theme.dp(16), Theme.dp(14));
        edit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES);
        edit.setImeOptions(EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING);
        edit.setVerticalScrollBarEnabled(true);
        edit.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence t, int a, int b, int d) {}
            @Override public void onTextChanged(CharSequence t, int a, int b, int d) {}
            @Override
            public void afterTextChanged(Editable e) {
                if (loading) return;
                content = e.toString();
                if (!dirty) {
                    dirty = true;
                    titles();
                }
            }
        });
        boolean d = dirty;
        loading = true;
        edit.setText(content);
        loading = false;
        dirty = d;
        push(page.body(edit));
        titles();
    }

    private void titles() {
        String n = path == null ? T.t("Novo documento") : path.substring(path.lastIndexOf('/') + 1);
        page.title((dirty ? "• " : "") + n, path == null ? null : path.substring(0, path.lastIndexOf('/') + 1));
    }

    private void load(String p, String text) {
        path = p;
        content = text;
        loading = true;
        edit.setText(text);
        loading = false;
        dirty = false;
        titles();
    }

    @Override
    public void open(Object arg) {
        String p = (String) arg;
        confirmClose(() -> Session.call(r -> {
            if (!r.ok()) shell.toast(r.error());
            else if (r.text().indexOf('\0') >= 0 || r.text().indexOf('�') >= 0) shell.toast(T.t("Este arquivo não é texto"));
            else load(p, r.text());
        }, "read", p));
    }

    private void save(Runnable then) {
        if (path == null) {
            shell.ask(T.t("Salvar como"), T.t("O arquivo fica na sua pasta pessoal."), T.t("Nome do arquivo"), "documento.txt", false, T.t("Salvar"), n -> {
                String p = n.startsWith("/") ? n : shell.home() + "/" + n;
                Session.call(r -> {
                    if (r.ok()) shell.dialog(T.t("Substituir o arquivo?"), T.t("%s já existe.", p), null)
                            .button(T.t("Substituir"), Ui.DESTRUCTIVE, () -> write(p, then)).button(T.t("Cancelar"), Ui.FLAT, null);
                    else write(p, then);
                }, "exists", p);
            });
        } else {
            write(path, then);
        }
    }

    private void write(String p, Runnable then) {
        String text = content;
        Session.call(r -> {
            if (!r.ok()) {
                shell.toast(T.t("Não foi possível salvar: %s", r.error()));
                return;
            }
            path = p;
            dirty = !text.equals(content);
            titles();
            shell.toast(T.t("Salvo"));
            if (then != null) then.run();
        }, "write", p, text);
    }

    @Override
    public void confirmClose(Runnable ok) {
        if (!dirty) {
            ok.run();
            return;
        }
        shell.dialog(T.t("Salvar as alterações?"), T.t("O que não for salvo será perdido."), null)
                .button(T.t("Salvar"), Ui.SUGGESTED, () -> save(ok))
                .button(T.t("Descartar"), Ui.DESTRUCTIVE, () -> {
                    dirty = false;
                    ok.run();
                })
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }
}
