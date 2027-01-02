package com.shield.app.ui.apps;

import android.view.View;

import com.shield.app.R;
import com.shield.app.ShieldNative;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** .spi package installation assistant: what it is, where to install and completion. */
public final class InstallerApp extends ShellApp {
    private static final int NAME = 0, VERSION = 1, TITLE = 2, AUTHOR = 3, DESC = 4, PERMS = 5, RELOC = 6, TRUST = 7, INSTALLED = 8;

    private String file;
    private String[] p;
    private Page page;
    private int choice;      // 0 default, 1 own folder, 2 other
    private String custom;   // chosen folder

    public InstallerApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        page = page(T.t("Instalador"));
        push(page);
        if (file != null) load();
    }

    @Override
    public void open(Object arg) {
        file = (String) arg;
        choice = 0;
        custom = null;
        restyle();  // restarts the assistant with the new package
    }

    private void load() {
        page.body(Ui.status(c, R.drawable.ic_package, T.t("Lendo o pacote…"), ""));
        Session.call(r -> {
            List<String[]> rows = r.rows(9);
            if (!r.ok() || rows.isEmpty()) {
                page.body(Ui.status(c, R.drawable.ic_close, T.t("Não é possível instalar"), r.error()));
                return;
            }
            p = rows.get(0);
            info();
        }, "pkginfo", file);
    }

    private String label() { return p[TITLE].isEmpty() ? p[NAME] : p[TITLE]; }

    private void info() {
        String trust = p[TRUST].equals("1") ? T.t("Assinatura confiável") : p[TRUST].equals("0") ? T.t("Assinado por uma chave desconhecida") : T.t("Sem assinatura");
        Ui.Group g = new Ui.Group(c, null, null)
                .add(Ui.row(c, R.drawable.ic_info, T.t("Versão %s", p[VERSION]), p[INSTALLED].isEmpty() ? p[AUTHOR] : T.t("Versão instalada: %s", p[INSTALLED]), null, null))
                .add(Ui.row(c, R.drawable.ic_shield, trust, p[TRUST].equals("1") ? T.t("O conteúdo não foi alterado") : T.t("O sistema recusa pacotes assim por padrão"), null, null));
        if (!p[PERMS].isEmpty()) {
            String[][] names = {{"net", T.t("Rede")}, {"location", T.t("Localização")}, {"sensors", T.t("Sensores")}, {"vibrator", T.t("Vibração")},
                    {"files", T.t("Arquivos")}, {"commands", T.t("Comandos")}};
            List<String> ask = new ArrayList<>();
            for (String[] n : names) if (Arrays.asList(p[PERMS].split("[, ]+")).contains(n[0])) ask.add(n[1]);
            g.add(Ui.row(c, R.drawable.ic_lock, T.t("Pede acesso a: %s", String.join(", ", ask)), T.t("Nada é liberado sem você ligar em Configurações > Aplicativos"), null, null));
        }
        page.body(Ui.page(c, Ui.status(c, R.drawable.ic_package, label(), p[DESC]), g,
                Ui.pair(c, Ui.button(c, T.t("Cancelar"), Ui.FLAT, v -> shell.close(this)),
                        Ui.button(c, T.t("Continuar"), Ui.SUGGESTED, v -> where(null)))));
    }

    private String prefix() { return choice == 1 ? "/opt/" + p[NAME] : choice == 2 ? custom : "/usr"; }

    private View option(int n, String title, String sub, Page at, Runnable pick) {
        return Ui.row(c, 0, title, sub, choice == n ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 22) : null, v -> {
            if (pick != null) {
                pick.run();
                return;
            }
            choice = n;
            where(at);
        });
    }

    private void where(Page reuse) {
        Page at = reuse != null ? reuse : page(T.t("Onde instalar"));
        boolean free = p[RELOC].equals("yes");
        Ui.Group g = new Ui.Group(c, T.t("Escolha a pasta"), free ? null : T.t("Este programa só funciona na pasta padrão."));
        g.add(option(0, T.t("Padrão do sistema"), "/usr", at, null));
        if (free) {
            g.add(option(1, T.t("Pasta própria"), "/opt/" + p[NAME], at, null));
            g.add(option(2, T.t("Outra pasta…"), custom == null ? T.t("Escolher onde") : custom, at, () -> pick(shell.home(), at, null)));
        }
        at.body(Ui.page(c, g, Ui.button(c, T.t("Instalar"), Ui.SUGGESTED, v -> install())));
        if (reuse == null) push(at);
    }

    private void pick(String dir, Page at, Page reuse) {
        Page pk = reuse != null ? reuse : page("");
        pk.title(T.t("Escolha a pasta"), dir);
        if (reuse == null) {
            pk.action(R.drawable.ic_folder_new, T.t("Nova pasta"), v -> shell.ask(T.t("Nova pasta"), null, T.t("Nome da pasta"), null, false, T.t("Criar"), n ->
                    Session.call(r -> {
                        if (!r.ok()) shell.toast(r.error());
                        pick(String.valueOf(pk.subtitle()), at, pk);
                    }, "run", "", "mkdir", "--", pk.subtitle() + "/" + n.replace("/", ""))));
            push(pk);
        }
        Session.call(r -> {
            Ui.Group g = new Ui.Group(c, null, null);
            if (!dir.equals("/")) g.add(Ui.row(c, R.drawable.ic_back, T.t("Pasta acima"), null, null, v -> pick(dir.lastIndexOf('/') <= 0 ? "/" : dir.substring(0, dir.lastIndexOf('/')), at, pk)));
            List<String[]> rows = r.rows(5);
            rows.sort((a, b) -> a[0].compareToIgnoreCase(b[0]));
            for (String[] x : rows) if (x[1].equals("d") && !x[0].startsWith(".")) g.add(Ui.nextRow(c, R.drawable.ic_folder, x[0], null, v -> pick((dir.equals("/") ? "" : dir) + "/" + x[0], at, pk)));
            pk.body(Ui.page(c, Ui.button(c, T.t("Instalar nesta pasta"), Ui.SUGGESTED, v -> {
                custom = (dir.equals("/") ? "" : dir) + "/" + p[NAME];
                choice = 2;
                pop();
                where(at);
            }), g));
        }, "ls", dir);
    }

    private void install() {
        List<String> a = new ArrayList<>(Arrays.asList("install", "--prefix", prefix()));
        if (p[INSTALLED].equals(p[VERSION])) a.add("--reinstall");
        a.add(file);
        Page end = page(T.t("Instalador"));
        android.widget.TextView text = Ui.text(c, "0%", 15, Theme.dim());
        text.setGravity(android.view.Gravity.CENTER);
        Ui.Level bar = new Ui.Level(c, 0);
        bar.alert = false;
        end.body(Ui.page(c, Ui.status(c, R.drawable.ic_package, T.t("Instalando %s…", label()), ""), bar, text));
        boolean[] busy = {true};
        end.onBack = () -> busy[0];
        push(end);
        Runnable watch = new Runnable() {
            @Override
            public void run() {
                if (!busy[0]) return;
                int now = ShieldNative.installProgress(), left = now >> 8;
                if (now >= 0) {
                    bar.set((now & 255) / 100f);
                    text.setText((now & 255) + "%" + (left == 0 ? "" : "  ·  " + (left < 60 ? T.t("restante: %s s", left) : T.t("restante: %s min", (left + 59) / 60))));
                }
                bar.postDelayed(this, 50);
            }
        };
        bar.post(watch);
        shell.spi(T.t("Para instalar o programa."), r -> {
            busy[0] = false;
            if (r.status == Session.EACCES) {  // canceled or wrong password: back to the choice
                pop();
                return;
            }
            if (!r.ok()) {
                end.body(Ui.page(c, Ui.status(c, R.drawable.ic_close, T.t("Não é possível instalar"), r.error())));
                return;
            }
            end.onBack = () -> {
                shell.close(this);
                return true;
            };
            shell.refreshApps(() -> end.body(Ui.page(c, Ui.status(c, R.drawable.ic_check, T.t("%s foi instalado", label()), prefix()),
                    Ui.button(c, T.t("Abrir"), Ui.SUGGESTED, v -> {
                        shell.close(this);
                        if (!shell.openPackage(p[NAME])) shell.toast(T.t("Este programa não tem nada para abrir"));
                    }),
                    Ui.button(c, T.t("Fechar"), Ui.FLAT, v -> shell.close(this)))));
        }, a.toArray(new String[0]));
    }
}
