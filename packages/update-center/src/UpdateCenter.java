package com.shield.os.updates;

import android.text.format.DateUtils;

import com.shield.app.ApkUpdate;
import com.shield.app.R;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Ui;

import java.text.DateFormat;
import java.util.Date;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** Update center: what can be updated now and the latest updates made. The work is done by system-update. */
public final class UpdateCenter extends ShellApp {
    private static final int SHOW = 30;
    private Page main;
    private boolean looking;

    public UpdateCenter(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        main = page(T.t("Centro de atualização"));
        push(main);
        fill();
    }

    @Override
    public void resumed() { if (main != null && !looking) fill(); }

    private void look(Modules.Update u) {
        looking = true;
        fill();
        u.check(() -> {
            looking = false;
            fill();
        });
    }

    private void fill() {
        Modules.Update u = shell.updater();
        if (u == null) {
            main.body(Ui.page(c, Ui.status(c, R.drawable.ic_update, T.t("As atualizações não abriram"), T.t("Reinstale esta parte do sistema.")),
                    Ui.button(c, T.t("Reinstalar"), Ui.SUGGESTED, v -> shell.repair())));
            return;
        }
        Session.call(pk -> Session.call(h -> {
            Map<String, String> titles = new HashMap<>();
            for (String[] x : pk.rows(9)) titles.put(x[0], x[5].isEmpty() ? x[0] : x[5]);
            long when = u.checked();
            String sub = looking ? T.t("Procurando…") : when == 0 ? T.t("Ainda não procurou") : T.t("Última procura: %s", (DateUtils.isToday(when) ? "" : DateFormat.getDateInstance(DateFormat.MEDIUM, T.locale()).format(new Date(when)) + " ") + T.time(c).format(new Date(when)));
            Ui.Group top = new Ui.Group(c, null, null).add(Ui.row(c, R.drawable.ic_shield, T.t("Shield App build-%s", ApkUpdate.installed(c)), sub, null, null));
            if (!looking && u.error() != null) top.add(Ui.row(c, R.drawable.ic_info, T.t("Não foi possível procurar"), u.error(), null, null));
            android.view.View search = Ui.button(c, looking ? T.t("Procurando…") : T.t("Procurar atualizações"), Ui.FLAT, v -> {
                if (!looking) look(u);
            });

            List<String[]> list = u.available();
            Ui.Group avail = new Ui.Group(c, T.t("Disponíveis"), null);
            int ready = 0;
            if (u.apk() > 0)
                avail.add(Ui.row(c, R.drawable.ic_download, T.t("Shield App build-%s", u.apk()), T.t("Aplicativo novo: o Android pede para você confirmar"),
                        Ui.button(c, T.t("Instalar"), Ui.SUGGESTED, v -> u.installApk(this::fill)), null));
            if (u.apk() > 0 && !u.notes().isEmpty())
                avail.add(Ui.nextRow(c, R.drawable.ic_info, T.t("Novidades da build-%s", u.apk()), u.notes().split("\n")[0], v -> u.showNews()));
            for (String[] a : list) {
                boolean ok = a[4].equals("ok");
                if (ok) ready++;
                String name = a[3].isEmpty() ? a[0] : a[3];
                avail.add(Ui.row(c, R.drawable.ic_package, name, a[1] + " → " + a[2] + (ok ? "" : "  ·  " + T.t("precisa do Shield App %s", a[4])),
                        ok ? Ui.button(c, T.t("Atualizar"), Ui.FLAT, v -> u.install(a[0], this::fill)) : null, null));
            }
            boolean any = u.apk() > 0 || !list.isEmpty();
            android.view.View all = ready > 1 ? Ui.button(c, T.t("Atualizar tudo"), Ui.SUGGESTED, v -> u.install(null, this::fill)) : null;
            android.view.View none = !any && when > 0 && u.error() == null && !looking ? Ui.status(c, R.drawable.ic_check, T.t("Tudo atualizado"), T.t("O sistema e os aplicativos estão nas versões mais novas.")) : null;

            Ui.Group history = new Ui.Group(c, T.t("Últimas atualizações"), null);
            String[] lines = h.ok() ? h.text().split("\n") : new String[0];
            int n = 0;
            for (int i = lines.length - 1; i >= 0 && n < SHOW; i--) {
                String[] f = lines[i].split("\t", -1);
                if (f.length < 5) continue;
                n++;
                String what = f[1].equals("install") ? T.t("Instalado: versão %s", f[4]) : f[1].equals("update") ? T.t("Atualizado: %s → %s", f[3], f[4])
                        : f[1].equals("reinstall") ? T.t("Reinstalado: versão %s", f[4]) : f[1].equals("remove") ? T.t("Removido: versão %s", f[3])
                        : T.t("Sistema atualizado: %s → %s", f[3], f[4]);
                long t = 0;
                try {
                    t = Long.parseLong(f[0]) * 1000;
                } catch (NumberFormatException ignored) {
                    // the date stays out
                }
                String date = t > 0 ? "  ·  " + DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT, T.locale()).format(new Date(t)) : "";
                String title = f[1].equals("system") ? "Shield OS" : titles.containsKey(f[2]) ? titles.get(f[2]) : f[2];
                history.add(Ui.row(c, f[1].equals("remove") ? R.drawable.ic_trash : f[1].equals("system") ? R.drawable.ic_shield : R.drawable.ic_update, title, what + date, null, null));
            }
            if (n == 0) history.add(Ui.row(c, 0, T.t("Nenhuma atualização ainda"), null, null, null));
            Ui.Group options = new Ui.Group(c, null, null)
                    .add(Ui.switchRow(c, R.drawable.ic_timer, T.t("Procurar ao iniciar e todo dia"), T.t("Mostra as novidades quando há versão nova. Só instala quando você pedir."), u.auto(), u::auto));
            main.body(Ui.page(c, top, search, any ? avail : null, all, none, history, options));
        }, "read", "/var/log/spi.history"), "packages");
    }
}
