package com.shield.app.ui.apps;

import android.view.View;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.text.DateFormat;
import java.util.Date;
import java.util.List;

public final class FilesApp extends ShellApp {
    private String dir, base, clip;
    private boolean cut;
    private Page list;

    public FilesApp(Shell s) { super(s); }

    @Override
    public void start() {
        Page p = page("Locais");
        String h = shell.home();
        push(p.body(Ui.page(c,
                new Ui.Group(c, null, null)
                        .add(Ui.nextRow(c, R.drawable.ic_home, "Pasta pessoal", h, v -> place(h)))
                        .add(Ui.nextRow(c, R.drawable.ic_lock, "Cofre", "Visível quando está aberto", v -> place(h + "/Vault")))
                        .add(Ui.nextRow(c, R.drawable.ic_restart, "Temporários", "Apagados ao desligar", v -> place("/tmp"))),
                new Ui.Group(c, null, null)
                        .add(Ui.nextRow(c, R.drawable.ic_shield, "Sistema", "/", v -> place("/"))))));
        if (dir == null) place(h);
        else {
            String d = dir;
            place(base);
            go(d);
        }
    }

    @Override
    public void open(Object arg) { place((String) arg); }

    private void place(String root) {
        base = root;
        list = page("");
        list.action(R.drawable.ic_plus, "Adicionar", v -> addMenu());
        list.onBack = () -> {
            if (dir.equals(base)) return false;
            go(parent(dir));
            return true;
        };
        detail(list);
        go(root);
    }

    private static String parent(String p) {
        int i = p.lastIndexOf('/');
        return i <= 0 ? "/" : p.substring(0, i);
    }

    private String child(String n) { return dir.equals("/") ? "/" + n : dir + "/" + n; }

    private void go(String d) {
        dir = d;
        String n = d.equals("/") ? "Sistema" : d.equals(shell.home()) ? "Pasta pessoal" : d.substring(d.lastIndexOf('/') + 1);
        list.title(n, d);
        Session.call(r -> {
            if (d.equals(dir)) fill(r);
        }, "ls", d);
    }

    private void fill(Session.Result r) {
        if (!r.ok()) {
            list.body(Ui.status(c, R.drawable.ic_lock, r.status == Session.ENOENT ? "Pasta indisponível" : "Sem acesso", r.error()));
            return;
        }
        List<String[]> rows = r.rows(5);
        rows.removeIf(x -> x[0].startsWith("."));
        rows.sort((a, b) -> a[1].equals("d") != b[1].equals("d") ? (a[1].equals("d") ? -1 : 1) : a[0].compareToIgnoreCase(b[0]));
        if (rows.isEmpty()) {
            list.body(Ui.status(c, R.drawable.ic_folder, "Pasta vazia", "Use + para criar ou importar arquivos."));
            return;
        }
        Ui.Group g = new Ui.Group(c, null, null);
        for (String[] x : rows) {
            boolean isDir = x[1].equals("d");
            String when = DateFormat.getDateInstance(DateFormat.MEDIUM).format(new Date(Long.parseLong(x[3]) * 1000));
            View more = Ui.iconButton(c, R.drawable.ic_more, "Opções de " + x[0], Theme.dim(), v -> itemMenu(x));
            g.add(Ui.row(c, isDir ? R.drawable.ic_folder : x[0].endsWith(".spi") ? R.drawable.ic_package : R.drawable.ic_file,
                    x[0], isDir ? when : Ui.size(Long.parseLong(x[2])) + "  ·  " + when, more, v -> openItem(x)));
        }
        list.body(Ui.page(c, g));
    }

    private void openItem(String[] x) {
        String p = child(x[0]);
        if (x[1].equals("d")) go(p);
        else if (dir.equals("/usr/share/applications") && x[0].endsWith(".app")) shell.launch(x[0].substring(0, x[0].length() - 4), null);
        else if (x[0].endsWith(".spi")) shell.launch("software", p);
        else shell.launch("editor", p);
    }

    private void run(String... argv) {
        Object[] a = new Object[argv.length + 2];
        a[0] = "run";
        a[1] = "";
        System.arraycopy(argv, 0, a, 2, argv.length);
        Session.call(r -> {
            if (!r.ok()) shell.toast(r.error());
            go(dir);
        }, a);
    }

    private boolean badName(String n) {
        if (!n.contains("/") && !n.equals(".") && !n.equals("..")) return false;
        shell.toast("Nome inválido");
        return true;
    }

    private void addMenu() {
        boolean paste = clip != null;
        String[] l = paste ? new String[] {"Colar aqui", "Nova pasta", "Importar do Android"} : new String[] {"Nova pasta", "Importar do Android"};
        int[] i = paste ? new int[] {R.drawable.ic_paste, R.drawable.ic_folder, R.drawable.ic_download} : new int[] {R.drawable.ic_folder, R.drawable.ic_download};
        Runnable folder = () -> shell.ask("Nova pasta", null, "Nome da pasta", null, false, "Criar", n -> {
            if (!badName(n)) run("mkdir", "--", child(n));
        });
        Runnable imp = () -> shell.platform.pickFile((n, data) -> unused(n, 0, name -> Session.call(r -> {
            shell.toast(r.ok() ? name + " importado" : r.error());
            go(dir);
        }, "write", child(name), data)));
        Runnable pst = () -> {
            String src = clip;
            unused(src.substring(src.lastIndexOf('/') + 1), 0, name -> {
                if (cut) {
                    clip = null;
                    run("mv", "--", src, child(name));
                } else {
                    run("cp", "-r", "--", src, child(name));
                }
            });
        };
        shell.menu("Adicionar", l, i, paste ? new Runnable[] {pst, folder, imp} : new Runnable[] {folder, imp});
    }

    /** Nunca sobrescreve: acha um nome livre na pasta atual. */
    private void unused(String name, int n, java.util.function.Consumer<String> cb) {
        int dot = name.lastIndexOf('.');
        String stem = dot > 0 ? name.substring(0, dot) : name, ext = dot > 0 ? name.substring(dot) : "";
        String t = n == 0 ? name : stem + " (" + n + ")" + ext;
        Session.call(r -> {
            if (r.ok()) unused(name, n + 1, cb);
            else cb.accept(t);
        }, "exists", child(t));
    }

    private void itemMenu(String[] x) {
        String p = child(x[0]);
        shell.menu(x[0], new String[] {"Renomear", "Copiar", "Recortar", "Detalhes", "Apagar"},
                new int[] {R.drawable.ic_edit, R.drawable.ic_copy, R.drawable.ic_move, R.drawable.ic_info, R.drawable.ic_trash}, new Runnable[] {
                        () -> shell.ask("Renomear", null, "Novo nome", x[0], false, "Renomear", n -> {
                            if (badName(n) || n.equals(x[0])) return;
                            Session.call(r -> {
                                if (r.ok()) shell.toast("Já existe um item com esse nome");
                                else run("mv", "--", p, child(n));
                            }, "exists", child(n));
                        }),
                        () -> {
                            clip = p;
                            cut = false;
                            shell.toast("Copiado. Use + para colar.");
                        },
                        () -> {
                            clip = p;
                            cut = true;
                            shell.toast("Recortado. Use + para colar.");
                        },
                        () -> {
                            TextView t = Ui.text(c, p + "\n\n" + x[4] + "\n" + Ui.size(Long.parseLong(x[2])), 15, Theme.fg());
                            t.setTextIsSelectable(true);
                            shell.dialog(x[0], null, t).button("Fechar", Ui.FLAT, null);
                        },
                        () -> shell.dialog("Apagar “" + x[0] + "”?", "Não é possível desfazer.", null)
                                .button("Apagar", Ui.DESTRUCTIVE, () -> run("rm", "-r", "--", p)).button("Cancelar", Ui.FLAT, null)});
    }

    @Override
    public void resumed() {
        if (dir != null) go(dir);
    }
}
