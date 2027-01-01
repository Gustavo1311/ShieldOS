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
    private String error, told = "", ignored = "", notes = "";
    private int notesFor;
    /** The search done when the system starts: it may show the message with the news. */
    private boolean atStart;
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
            ignored = "";
            if (r.ok()) for (String l : r.text().split("\n")) {
                int eq = l.indexOf('=');
                if (eq < 0) continue;
                String k = l.substring(0, eq), v = l.substring(eq + 1);
                if (k.equals("auto")) auto = !v.equals("0");
                else if (k.equals("checked")) checked = num(v);
                else if (k.equals("told")) told = v;
                else if (k.equals("ignorar")) ignored = v;
            }
            loaded = true;
            Session.call(q -> {
                list(q);
                if (auto && !checking) {  // every start: a new version is told with its news right away
                    atStart = true;
                    check(null);
                } else tick();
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
        Session.call(null, "write", file(), "auto=" + (auto ? "1" : "0") + "\nchecked=" + checked + "\ntold=" + told + "\nignorar=" + ignored + "\n");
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
    private static boolean netAllowed() { return com.shield.app.ui.Net.allowed("github.com", null) && com.shield.app.ui.Net.allowed("api.github.com", null); }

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
                        if (found > 0 && found != notesFor) loadNotes(found);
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
        boolean start = atStart;
        atStart = false;
        if (start && (apk > 0 || ready > 0) && !sig.toString().equals(ignored)) {
            told = sig.toString();
            showNews();
        } else if ((apk > 0 || ready > 0) && !sig.toString().equals(told)) {
            told = sig.toString();
            int n = ready + (apk > 0 ? 1 : 0);
            shell.notify("update-center", T.t("Atualizações disponíveis"), n == 1 ? T.t("1 atualização pronta para instalar") : T.t("%s atualizações prontas para instalar", n), "instalar");
        }
        save();
        List<Runnable> w = new ArrayList<>(waiting);
        waiting.clear();
        for (Runnable r : w) r.run();
    }

    /** The news of a build: saved once downloaded, so they are not asked again. Runs outside the screen thread. */
    private void loadNotes(int build) {
        String cache = shell.dataDir(Modules.UPDATE) + "/novidades";
        Session.Result r = Session.now("read", cache);
        String text = null;
        if (r.ok() && r.text().startsWith(build + "\n")) text = r.text().substring(r.text().indexOf('\n') + 1);
        else {
            try {
                text = ApkUpdate.notes(shell.getContext(), build);
                Session.now("write", cache, build + "\n" + text);
            } catch (IOException e) {
                text = null;  // the message goes without the news
            }
        }
        String got = text == null ? "" : String.join("\n", ApkUpdate.news(text, T.lang().equals("en") ? "en" : "pt"));
        Media.ui(() -> {
            notesFor = build;
            notes = got;
        });
    }

    @Override public String notes() { return apk > 0 && notesFor == apk ? notes : ""; }

    @Override
    public void pretend(int build, String text) {
        apk = build;
        notesFor = build;
        notes = String.join("\n", ApkUpdate.news(text, T.lang().equals("en") ? "en" : "pt"));
        showNews();
    }

    /** Message "Update available": what is new in Shield App and which packages have a new version. */
    @Override
    public void showNews() {
        android.content.Context c = shell.getContext();
        List<String[]> ready = new ArrayList<>();
        for (String[] a : available) if (a[4].equals("ok")) ready.add(a);
        if (apk == 0 && ready.isEmpty()) return;
        android.widget.LinearLayout list = com.shield.app.ui.Ui.column(c);
        String news = notes();
        if (!news.isEmpty()) {
            list.addView(com.shield.app.ui.Ui.bold(com.shield.app.ui.Ui.text(c, T.t("Novidades"), 15, com.shield.app.ui.Theme.fg())));
            for (String item : news.split("\n")) list.addView(bullet(c, item), com.shield.app.ui.Ui.wide(6));
        }
        if (!ready.isEmpty()) {
            android.widget.TextView h = com.shield.app.ui.Ui.bold(com.shield.app.ui.Ui.text(c, T.t("Aplicativos e partes do sistema"), 15, com.shield.app.ui.Theme.fg()));
            list.addView(h, com.shield.app.ui.Ui.wide(news.isEmpty() ? 0 : 14));
            for (String[] a : ready) list.addView(bullet(c, (a[3].isEmpty() ? a[0] : a[3]) + "  " + a[1] + " → " + a[2]), com.shield.app.ui.Ui.wide(6));
        }
        Capped scroll = new Capped(c, Math.round(c.getResources().getDisplayMetrics().heightPixels * 0.42f));
        scroll.addView(list);
        String body = apk > 0 ? T.t("O Shield App build-%s está pronto para instalar.", apk)
                : ready.size() == 1 ? T.t("1 atualização pronta para instalar") : T.t("%s atualizações prontas para instalar", ready.size());
        String sig = told;
        boolean hasApk = apk > 0, hasPkgs = !ready.isEmpty();
        shell.dialog(T.t("Atualização disponível"), body, scroll)
                .button(T.t("Atualizar agora"), com.shield.app.ui.Ui.SUGGESTED, () -> {
                    // straight here, without opening Atualizações: the password of the administrator, then the install
                    if (hasPkgs) install(null, hasApk ? () -> installApk(null) : null);
                    else installApk(null);
                })
                .button(T.t("Mais tarde"), com.shield.app.ui.Ui.FLAT, null)
                .button(T.t("Ignorar esta versão"), com.shield.app.ui.Ui.FLAT, () -> {
                    ignored = sig;
                    save();
                });
    }

    private static android.view.View bullet(android.content.Context c, String s) {
        android.widget.TextView t = com.shield.app.ui.Ui.text(c, "•  " + s, 14, com.shield.app.ui.Theme.dim());
        t.setGravity(android.view.Gravity.START);
        return t;
    }

    /** A list that scrolls inside the message, never taller than max, so the buttons stay in sight. */
    private static final class Capped extends android.widget.ScrollView {
        private final int max;

        Capped(android.content.Context c, int max) {
            super(c);
            this.max = max;
        }

        @Override
        protected void onMeasure(int w, int h) {
            super.onMeasure(w, MeasureSpec.makeMeasureSpec(max, MeasureSpec.AT_MOST));
        }
    }

    @Override public List<String[]> available() { return new ArrayList<>(available); }

    @Override public int apk() { return apk; }

    @Override public String error() { return error; }

    @Override public long checked() { return checked; }

    /** What only counts after restarting: the kernel, the interface, the base tree and the modules loaded at the start
     * (Shell: security, touch, ui, notify, update, usb). Apps and Véu load their code each time they open. */
    private static final java.util.Set<String> RESTART = new java.util.HashSet<>(java.util.Arrays.asList(
            "shield-kernel", "shield-shell", "shield-base", "shield-security", "shield-touchscreen", "shield-ui", "shield-notify", "system-update", "shield-usb"));

    @Override public boolean auto() { return auto; }

    @Override
    public void auto(boolean on) {
        auto = on;
        save();
    }

    @Override
    public void install(String pkg, Runnable done) {
        String[] args = pkg == null ? new String[] {"upgrade"} : new String[] {"upgrade", pkg};
        boolean system = false;  // only parts that start with the system; apps load their code each time they open
        for (String[] a : available) system |= (pkg == null || a[0].equals(pkg)) && RESTART.contains(a[0]);
        boolean restart = system;
        pin(T.t("Instalando atualizações…"));
        shell.spi(T.t("Para instalar as atualizações."), r -> Session.call(q -> {
            list(q);
            pin(null);
            if (r.ok()) {
                told = "";
                save();
                if (restart)
                    shell.dialog(T.t("Atualizado. Reiniciar agora para usar as partes novas?"), T.t("As partes novas do sistema começam a valer ao reiniciar o Shield OS."), null)
                            .button(T.t("Reiniciar"), com.shield.app.ui.Ui.SUGGESTED, () -> shell.platform.power(2))
                            .button(T.t("Depois"), com.shield.app.ui.Ui.FLAT, null);
                else shell.notify("update-center", T.t("Atualizações instaladas"), "", null);
            } else if (r.status != Session.EACCES) shell.toast(last(r.text(), r.error()));
            shell.refreshApps();
            if (done != null) done.run();
        }, "run", "", "spi", "list", "updates"), args);
    }

    /** "Instalando atualizações…" while it installs (null: no longer); an older system shows a message instead. */
    private void pin(String text) {
        try {
            shell.pinUpdate(text, -1);
        } catch (LinkageError e) {
            if (text != null) shell.toast(text);
        }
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
