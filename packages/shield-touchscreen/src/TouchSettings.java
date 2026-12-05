package com.shield.os.touch;

import android.content.SharedPreferences;

import com.shield.app.R;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Ui;

/** Settings of the touches and gestures. */
public final class TouchSettings extends ShellApp {
    public TouchSettings(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        Page p = page(T.t("Toque e gestos"));
        push(p);
        fill(p);
    }

    private void fill(Page p) {
        SharedPreferences prefs = Gestures.prefs(c);
        String[] levels = {T.t("Baixa"), T.t("Média"), T.t("Alta")};
        int level = Math.max(0, Math.min(2, prefs.getInt(Gestures.SENSITIVITY, 1)));
        Ui.Group line = new Ui.Group(c, T.t("Linha de baixo"), T.t("Toque ou deslize para cima para ver os aplicativos abertos."))
                .add(Ui.nextRow(c, R.drawable.ic_touch, T.t("Sensibilidade"), levels[level], v -> shell.menu(T.t("Sensibilidade"), levels,
                        new int[] {R.drawable.ic_touch, R.drawable.ic_touch, R.drawable.ic_touch}, new Runnable[] {
                            () -> set(p, Gestures.SENSITIVITY, 0), () -> set(p, Gestures.SENSITIVITY, 1), () -> set(p, Gestures.SENSITIVITY, 2)})))
                .add(Ui.switchRow(c, R.drawable.ic_forward, T.t("Deslizar para os lados troca de aplicativo"), null,
                        prefs.getBoolean(Gestures.SIDEWAYS, true), on -> prefs.edit().putBoolean(Gestures.SIDEWAYS, on).apply()));
        Ui.Group bar = new Ui.Group(c, T.t("Barra de cima"), T.t("Toque ou puxe para baixo para abrir o painel."))
                .add(Ui.switchRow(c, R.drawable.ic_lock, T.t("Toque duplo para bloquear"), T.t("O painel abre com um toque só, um pouco depois"),
                        prefs.getBoolean(Gestures.DOUBLE_LOCK, false), on -> prefs.edit().putBoolean(Gestures.DOUBLE_LOCK, on).apply()));
        p.body(Ui.page(c, line, bar));
    }

    private void set(Page p, String key, int v) {
        Gestures.prefs(c).edit().putInt(key, v).apply();
        fill(p);
    }
}
