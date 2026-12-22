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
    private Ui.Group use, ram, procs;
    private long[] measured;     // Hal.memory(): the app, Tor, the Java programs (null: not yet, or an older app)
    private boolean measuring;
    private boolean active;
    private final Runnable tick = this::refresh;

    public MonitorApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        page = page(T.t("Monitor"));
        use = new Ui.Group(c, T.t("Recursos"), null);
        ram = new Ui.Group(c, T.t("Por aplicativo"), T.t("≈ estimado: estes apps dividem o processo do Shield App"));
        procs = new Ui.Group(c, T.t("Processos"), T.t("Toque para encerrar um processo seu."));
        push(page.body(Ui.page(c, use, ram, procs)));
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

    private View meter(int icon, String name, String value, float f) { return meter(icon, name, value, f, true); }

    private View meter(int icon, String name, String value, float f, boolean alert) {
        LinearLayout l = Ui.column(c);
        l.addView(Ui.row(c, icon, name, value, null, null));
        Ui.Level bar = new Ui.Level(c, f);
        bar.alert = alert;
        LinearLayout.LayoutParams p = Ui.wide(0);
        p.setMargins(Theme.dp(50), 0, Theme.dp(16), Theme.dp(14));
        l.addView(bar, p);
        return l;
    }

    private static long kb(String info, String key) {
        Matcher m = Pattern.compile(key + ":\\s+(\\d+)").matcher(info);
        return m.find() ? Long.parseLong(m.group(1)) : 0;
    }

    /** Measures the processes of Shield App away from the screen; the numbers show up at the next refresh. */
    private void measure() {
        if (measuring) return;
        measuring = true;
        com.shield.app.ui.Media.async(() -> {
            long[] m;
            try {
                m = Hal.memory();
            } catch (LinkageError | RuntimeException e) {
                m = null;  // an older Shield App: only the estimates
            }
            long[] got = m;
            com.shield.app.ui.Media.ui(() -> {
                measuring = false;
                measured = got;
            });
        });
    }

    /** The memory of Shield OS: measured by Android for each process, estimated (≈) for each window inside the app. */
    private void showRam(long device) {
        ram.clear();
        java.util.List<Object[]> rows = new java.util.ArrayList<>();  // name, entry (or null), bytes, estimated
        long windows = 0;
        for (Object[] w : shell.memoryByWindow()) {
            long n = (Long) w[2];
            windows += n;
            rows.add(new Object[] {w[0], w[1], n, true});
        }
        long total = 0;
        if (measured != null) {
            for (long n : measured) total += Math.max(0, n);
            rows.add(new Object[] {T.t("Sistema (interface, núcleo e serviços)"), null, Math.max(0, measured[0] - windows), true});
            if (measured.length > 1 && measured[1] >= 0) rows.add(new Object[] {T.t("Rede Tor"), null, measured[1], false});
            for (int i = 2; i < measured.length; i++) rows.add(new Object[] {T.t("Programa Java %s", i - 1), null, measured[i], false});
        }
        rows.sort((a, b) -> Long.compare((Long) b[2], (Long) a[2]));
        if (total > 0) ram.add(meter(R.drawable.ic_shield, T.t("Shield OS: %s", Ui.size(total)),
                device > 0 ? T.t("%s da memória do aparelho", Math.round(100f * total / device) + "%") : "", device > 0 ? total / (float) device : 0, false));
        long top = Math.max(1, total > 0 ? total : windows);
        for (Object[] r : rows) {
            long n = (Long) r[2];
            int icon = r[1] instanceof Shell.Entry ? ((Shell.Entry) r[1]).icon : R.drawable.ic_activity;
            ram.add(meter(icon, (String) r[0], ((Boolean) r[3] ? "≈ " : "") + Ui.size(n), n / (float) top, false));
        }
    }

    private void refresh() {
        measure();
        Session.call(mem -> Session.call(disk -> Session.call(ps -> {
            use.clear();
            long total = kb(mem.text(), "MemTotal") * 1024, free = kb(mem.text(), "MemAvailable") * 1024;
            if (total > 0) use.add(meter(R.drawable.ic_activity, T.t("Memória do aparelho"), T.t("%s de %s", Ui.size(total - free), Ui.size(total)), (total - free) / (float) total));
            showRam(total);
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
            if (active) page.body.postDelayed(tick, 2000);
        }, "ps"), "disk"), "read", "/proc/meminfo");
    }
}
