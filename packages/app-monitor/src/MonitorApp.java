package com.shield.app.ui.apps;

import android.view.View;
import android.widget.LinearLayout;

import com.shield.app.R;
import com.shield.app.hal.Hal;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class MonitorApp extends ShellApp {
    private Page page;
    private Ui.Group use, procs;
    private boolean active;
    private final Runnable tick = this::refresh;

    public MonitorApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        page = page(T.t("Monitor"));
        use = new Ui.Group(c, T.t("Recursos"), null);
        procs = new Ui.Group(c, T.t("Processos"), T.t("Toque para encerrar um processo seu."));
        push(page.body(Ui.page(c, use, procs)));
        refresh();
    }

    @Override
    public void resumed() {
        active = true;
        refresh();
    }

    @Override
    public void paused() { active = false; }

    @Override
    public void closed() { active = false; }

    private View meter(int icon, String name, String value, float f) {
        LinearLayout l = Ui.column(c);
        l.addView(Ui.row(c, icon, name, value, null, null));
        Ui.Level bar = new Ui.Level(c, f);
        LinearLayout.LayoutParams p = Ui.wide(0);
        p.setMargins(Theme.dp(50), 0, Theme.dp(16), Theme.dp(14));
        l.addView(bar, p);
        return l;
    }

    private static long kb(String info, String key) {
        Matcher m = Pattern.compile(key + ":\\s+(\\d+)").matcher(info);
        return m.find() ? Long.parseLong(m.group(1)) : 0;
    }

    private void refresh() {
        Session.call(mem -> Session.call(disk -> Session.call(ps -> {
            use.clear();
            long total = kb(mem.text(), "MemTotal") * 1024, free = kb(mem.text(), "MemAvailable") * 1024;
            if (total > 0) use.add(meter(R.drawable.ic_activity, T.t("Memória do aparelho"), T.t("%s de %s", Ui.size(total - free), Ui.size(total)), (total - free) / (float) total));
            for (String[] d : disk.rows(3)) {
                long u = Long.parseLong(d[1]), t = Long.parseLong(d[2]);
                if (d[0].equals("/")) use.add(meter(R.drawable.ic_save, T.t("Armazenamento"), T.t("%s de %s", Ui.size(u), Ui.size(t)), u / (float) t));
            }
            int[] b = Hal.battery();
            if (b != null) use.add(Ui.row(c, R.drawable.ic_battery, T.t("Bateria"), b[0] + "%" + (b[1] == 1 ? T.t(", carregando") : "") + "  ·  " + b[2] / 10 + " °C", null, null));
            procs.clear();
            for (String[] p : ps.rows(4)) {
                boolean mine = p[2].equals(shell.user()) && !p[1].equals("sessao-grafica");
                procs.add(Ui.row(c, 0, p[1], "PID " + p[0] + "  ·  " + p[2], null, !mine ? null : v ->
                        shell.dialog(T.t("Encerrar %s?", p[1]), T.t("O que não foi salvo nele será perdido."), null)
                                .button(T.t("Encerrar"), Ui.DESTRUCTIVE, () -> Session.call(r -> {
                                    if (!r.ok()) shell.toast(r.error());
                                    refresh();
                                }, "run", "", "kill", "-9", p[0]))
                                .button(T.t("Cancelar"), Ui.FLAT, null)));
            }
            page.body.removeCallbacks(tick);
            if (active) page.body.postDelayed(tick, 4000);
        }, "ps"), "disk"), "read", "/proc/meminfo");
    }
}
