package com.shield.os.update;

import android.app.Activity;

import com.shield.app.ApkUpdate;
import com.shield.app.ui.Media;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * Looks for new versions: the packages of the official repository (spi) and Shield App (Releases on GitHub).
 * Once a day when automatic; installs only when the person asks. The state stays in
 * /data/System/<account>/system-update.
 */
public final class Updater implements Modules.Update {
    private static final long DAY = 24 * 3600000L;
    private final Shell shell;
    private final List<String[]> available = new ArrayList<>();
    private int apk;
    private String error, told = "";
    private long checked;
    private boolean auto = true, loaded, checking;
    private final List<Runnable> waiting = new ArrayList<>();

    public Updater(Shell s) { shell = s; }

    private String file() { return shell.dataDir(Modules.UPDATE) + "/estado"; }

    @Override
    public void loggedIn() {
        loaded = false;
        Session.call(r -> {
            auto = true;
            checked = 0;
            told = "";
            if (r.ok()) for (String l : r.text().split("\n")) {
                int eq = l.indexOf('=');
                if (eq < 0) continue;
                String k = l.substring(0, eq), v = l.substring(eq + 1);
                if (k.equals("auto")) auto = !v.equals("0");
                else if (k.equals("checked")) checked = num(v);
                else if (k.equals("told")) told = v;
            }
            loaded = true;
            Session.call(q -> {
                list(q);
                tick();
            }, "run", "", "spi", "list", "updates");
        }, "read", file());
    }

    private static long num(String s) {
        try {
            return Long.parseLong(s.trim());
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    private void save() {
        Session.call(null, "write", file(), "auto=" + (auto ? "1" : "0") + "\nchecked=" + checked + "\ntold=" + told + "\n");
    }

    @Override
    public void tick() {
        if (loaded && auto && !checking && System.currentTimeMillis() - checked > DAY) check(null);
    }

    /** Lines of "spi list updates": name, installed, new, title, "ok" or the build it needs. */
    private void list(Session.Result r) {
        available.clear();
        if (r.ok()) for (String l : r.text().split("\n")) {
            String[] f = l.split("\t", -1);
            if (f.length >= 5) available.add(f);
        }
    }

    /** The network switch and the firewall decide for Shield App too. */
    private static boolean netAllowed() {
        if (!Session.now("read", "/sys/kernel/privacy").text().contains("net=on")) return false;
        for (String l : Session.now("read", "/etc/firewall.rules").text().split("\n")) {
            String[] w = l.trim().split("\\s+");
            if (w.length == 2 && w[0].equals("deny") && (w[1].equals("github.com") || w[1].equals("*.github.com") || w[1].equals("*"))) return false;
        }
        return true;
    }

    @Override
    public void check(Runnable done) {
        if (done != null) waiting.add(done);
        if (checking) return;
        checking = true;
        error = null;
        Session.call(u -> Session.call(q -> {
            list(q);
            if (!u.ok()) error = last(u.text(), T.t("Não foi possível baixar a lista. Confira a internet."));
            Media.async(() -> {
                int found = 0;
                String problem = null;
                try {
                    if (netAllowed()) {
                        int latest = ApkUpdate.latest(shell.getContext());
                        found = latest > ApkUpdate.installed(shell.getContext()) ? latest : 0;
                    }
                } catch (IOException e) {
                    problem = e.getMessage();
                }
                int f = found;
                String p = problem;
                Media.ui(() -> finish(f, p));
            });
        }, "run", "", "spi", "list", "updates"), "run", "", "spi", "update", "--quiet");
    }

    private static String last(String text, String fallback) {
        String[] l = text.trim().split("\n");
        String s = l[l.length - 1].replaceFirst("^spi: ", "").trim();
        return s.isEmpty() ? fallback : s;
    }

    private void finish(int found, String problem) {
        apk = found;
        if (error == null && problem != null) error = problem;
        checked = System.currentTimeMillis();
        checking = false;
        // tells once about each set of new versions
        StringBuilder sig = new StringBuilder(apk > 0 ? "apk" + apk : "");
        int ready = 0;
        for (String[] a : available) {
            sig.append(',').append(a[0]).append('=').append(a[2]);
            if (a[4].equals("ok")) ready++;
        }
        if ((apk > 0 || ready > 0) && !sig.toString().equals(told)) {
            told = sig.toString();
            int n = ready + (apk > 0 ? 1 : 0);
            shell.notify("update-center", T.t("Atualizações disponíveis"), n == 1 ? T.t("1 atualização pronta para instalar") : T.t("%s atualizações prontas para instalar", n), null);
        }
        save();
        List<Runnable> w = new ArrayList<>(waiting);
        waiting.clear();
        for (Runnable r : w) r.run();
    }

    @Override public List<String[]> available() { return new ArrayList<>(available); }

    @Override public int apk() { return apk; }

    @Override public String error() { return error; }

    @Override public long checked() { return checked; }

    @Override public boolean auto() { return auto; }

    @Override
    public void auto(boolean on) {
        auto = on;
        save();
    }

    @Override
    public void install(String pkg, Runnable done) {
        String[] args = pkg == null ? new String[] {"upgrade"} : new String[] {"upgrade", pkg};
        boolean system = false;
        for (String[] a : available) system |= (pkg == null || a[0].equals(pkg)) && shell.required(a[0]);
        boolean restart = system;
        shell.toast(T.t("Instalando as atualizações…"));
        shell.spi(T.t("Para instalar as atualizações."), r -> Session.call(q -> {
            list(q);
            if (r.ok()) {
                told = "";
                save();
                shell.toast(restart ? T.t("Atualizado. Reinicie o Shield OS para usar as partes novas do sistema.") : T.t("Atualizações instaladas"));
            } else if (r.status != Session.EACCES) shell.toast(last(r.text(), r.error()));
            shell.refreshApps();
            if (done != null) done.run();
        }, "run", "", "spi", "list", "updates"), args);
    }

    @Override
    public void installApk(Runnable done) {
        int build = apk;
        if (build == 0) return;
        shell.toast(T.t("Baixando o Shield App build-%s…", build));
        Media.async(() -> {
            String problem = null;
            File f = null;
            try {
                if (!netAllowed()) problem = T.t("A rede está desligada ou o firewall bloqueia o GitHub.");
                else f = ApkUpdate.download(shell.getContext(), build, null);
            } catch (IOException e) {
                problem = e.getMessage();
            }
            File got = f;
            String p = problem;
            Media.ui(() -> {
                if (got != null) {
                    try {
                        ApkUpdate.install((Activity) shell.getContext(), got);
                    } catch (IOException | RuntimeException e) {
                        shell.toast(T.t("O Android não instalou a atualização: %s", e.getMessage()));
                    }
                } else shell.toast(T.t("Não foi possível baixar: %s", p));
                if (done != null) done.run();
            });
        });
    }
}
