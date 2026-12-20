package com.shield.app.ui;

import android.content.Context;
import android.widget.ImageView;
import android.widget.LinearLayout;

import com.shield.app.R;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * Trash shared by Files, Gallery, Videos and Music. What is deleted goes to ~/.Lixeira/files, with a
 * note in ~/.Lixeira/info saying where it was and when. After 30 days it is deleted for good.
 * Files of the vault never come here: they would leave the encryption.
 */
public final class Trash {
    static final long KEEP = 30L * 24 * 60 * 60 * 1000;
    private static int next;

    private Trash() {}

    /** Something deleted: id inside the trash, where it was and when. */
    public static final class Item {
        public final String id, path;
        public final long when;

        Item(String id, String path, long when) {
            this.id = id;
            this.path = path;
            this.when = when;
        }

        public String name() { return path.substring(path.lastIndexOf('/') + 1); }

        /** Whole days until it is deleted for good. */
        public int daysLeft(long now) { return (int) Math.max(0, (when + KEEP - now + 86399999L) / 86400000L); }
    }

    static String dir(String home) { return home + "/.Lixeira"; }

    /** Inside the person's folder and outside the vault: only these can wait in the trash. */
    static boolean keeps(String home, String path) {
        return path.startsWith(home + "/") && !path.startsWith(dir(home) + "/") && !path.equals(home + "/Vault") && !path.startsWith(home + "/Vault/");
    }

    /** Note of an item: the original place on the first line and the time on the second. */
    static String note(String path, long when) { return path + "\n" + when + "\n"; }

    static Item parse(String id, String note) {
        String[] l = note.split("\n");
        if (l.length < 2 || !l[0].startsWith("/")) return null;
        try {
            return new Item(id, l[0], Long.parseLong(l[1].trim()));
        } catch (NumberFormatException e) {
            return null;
        }
    }

    // ---------- work, only on a helper thread ----------

    private static boolean ok(Session.Result r) { return r.ok(); }

    /** Moves to the trash, or deletes for good what cannot wait there. Answers the first error, or null. */
    static String move(String home, List<String> paths) {
        String t = dir(home), err = null;
        Session.now("run", "", "mkdir", "-p", "--", t + "/files", t + "/info");
        for (String p : paths) {
            Session.Result r;
            if (!keeps(home, p)) r = Session.now("run", "", "rm", "-r", "--", p);
            else {
                String id = System.currentTimeMillis() + "-" + (next++) + "-" + p.substring(p.lastIndexOf('/') + 1);
                r = Session.now("write", t + "/info/" + id, note(p, System.currentTimeMillis()).getBytes(StandardCharsets.UTF_8));
                if (ok(r)) {
                    r = Session.now("run", "", "mv", "--", p, t + "/files/" + id);
                    if (!ok(r)) Session.now("run", "", "rm", "-f", "--", t + "/info/" + id);
                }
            }
            if (!ok(r) && err == null) err = r.error();
        }
        return err;
    }

    /** What is in the trash, newest first: only the kinds of Media given, or everything. */
    static List<Item> list(String home, int... kinds) {
        List<Item> out = new ArrayList<>();
        String t = dir(home);
        Session.Result r = Session.now("ls", t + "/info"), f = Session.now("ls", t + "/files");
        if (!r.ok() || !f.ok()) return out;
        java.util.Map<String, String> type = new java.util.HashMap<>();
        for (String[] x : f.rows(5)) type.put(x[0], x[1]);
        for (String[] x : r.rows(5)) {
            if (!x[1].equals("f") || !type.containsKey(x[0])) continue;
            Item i = parse(x[0], Session.now("read", t + "/info/" + x[0]).text());
            if (i == null) continue;
            boolean folder = type.get(x[0]).equals("d");
            boolean want = kinds.length == 0;
            for (int k : kinds) want |= !folder && Media.kind(i.name()) == k;
            if (want) out.add(i);
        }
        out.sort((a, b) -> Long.compare(b.when, a.when));
        return out;
    }

    /** Back to where it was. If the name is taken there, it gets a free one. */
    static String restore(String home, Item i) {
        String t = dir(home), folder = i.path.substring(0, Math.max(1, i.path.lastIndexOf('/')));
        Session.now("run", "", "mkdir", "-p", "--", folder);
        String to = Session.now("exists", i.path).status == 0 ? Media.unused(folder, i.name()) : i.path;
        Session.Result r = Session.now("run", "", "mv", "--", t + "/files/" + i.id, to);
        if (!r.ok()) return r.error();
        Session.now("run", "", "rm", "-f", "--", t + "/info/" + i.id);
        return null;
    }

    static String purge(String home, Item i) {
        String t = dir(home);
        Session.Result r = Session.now("run", "", "rm", "-r", "-f", "--", t + "/files/" + i.id, t + "/info/" + i.id);
        return r.ok() ? null : r.error();
    }

    /** Deletes for good what has been in the trash for more than 30 days. */
    public static void clean(String home) {
        long now = System.currentTimeMillis();
        for (Item i : list(home)) if (now - i.when > KEEP) purge(home, i);
    }

    // ---------- screens ----------

    /** Asks and deletes: to the trash, or for good when it is from the vault. done runs after it, on the screen. */
    public static void delete(Shell shell, List<String> paths, Runnable done) {
        if (paths.isEmpty()) return;
        String home = shell.home(), one = paths.get(0).substring(paths.get(0).lastIndexOf('/') + 1);
        boolean every = true;
        for (String p : paths) every &= keeps(home, p);
        boolean all = every;
        String title = all ? (paths.size() == 1 ? T.t("Mover “%s” para a lixeira?", one) : T.t("Mover %s itens para a lixeira?", paths.size()))
                : (paths.size() == 1 ? T.t("Apagar “%s”?", one) : T.t("Apagar %s itens?", paths.size()));
        String body = all ? T.t("Você pode restaurar pela Lixeira. Depois de 30 dias é apagado.")
                : T.t("Arquivos do cofre são apagados direto, para não saírem da criptografia. Não é possível desfazer.");
        shell.dialog(title, body, null)
                .button(all ? T.t("Mover para a lixeira") : T.t("Apagar"), Ui.DESTRUCTIVE, () -> Media.async(() -> {
                    String err = move(home, paths);
                    Media.ui(() -> {
                        shell.toast(err != null ? err : all ? T.t("Movido para a lixeira") : T.t("Apagado"));
                        if (done != null) done.run();
                    });
                }))
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    /** Page of the trash, with only the kind of file of the app. changed runs when something comes back. */
    public static void open(ShellApp app, Runnable changed, int... kind) {
        ShellApp.Page p = app.page(T.t("Lixeira"));
        app.push(p);
        fill(app, p, kind, changed);
    }

    private static void fill(ShellApp app, ShellApp.Page p, int[] kind, Runnable changed) {
        Shell shell = app.shell;
        Context c = app.c;
        String home = shell.home();
        Media.async(() -> {
            clean(home);
            List<Item> items = list(home, kind);
            Media.ui(() -> {
                p.actions.removeAllViews();
                if (items.isEmpty()) {
                    p.body(Ui.status(c, R.drawable.ic_trash, T.t("A lixeira está vazia"), T.t("O que você apagar fica aqui por 30 dias.")));
                    return;
                }
                p.action(R.drawable.ic_trash, T.t("Esvaziar lixeira"), v -> shell.dialog(T.t("Esvaziar a lixeira?"),
                                T.t("%s serão apagados para sempre. Não é possível desfazer.", items.size() == 1 ? T.t("1 item") : T.t("%s itens", items.size())), null)
                        .button(T.t("Esvaziar"), Ui.DESTRUCTIVE, () -> work(app, p, kind, changed, () -> {
                            String err = null;
                            for (Item i : items) {
                                String e = purge(home, i);
                                if (err == null) err = e;
                            }
                            return err;
                        }, T.t("Lixeira esvaziada")))
                        .button(T.t("Cancelar"), Ui.FLAT, null));
                Ui.Group g = new Ui.Group(c, null, T.t("Toque em um item para restaurar ou apagar para sempre."));
                long now = System.currentTimeMillis();
                for (Item i : items) {
                    String from = i.path.substring(0, i.path.lastIndexOf('/'));
                    if (from.startsWith(home)) from = "~" + from.substring(home.length());
                    int d = i.daysLeft(now);
                    String sub = T.t("De %s", from.isEmpty() ? "~" : from) + "  ·  " + (d == 1 ? T.t("apagado em 1 dia") : T.t("apagado em %s dias", d));
                    int k = Media.kind(i.name());
                    LinearLayout row = Ui.row(c, k == Media.OTHER || k == Media.AUDIO ? (k == Media.AUDIO ? R.drawable.ic_music : R.drawable.ic_file) : 0, i.name(), sub, null,
                            v -> shell.menu(i.name(), new String[] {T.t("Restaurar"), T.t("Apagar para sempre")}, new int[] {R.drawable.ic_restart, R.drawable.ic_trash}, new Runnable[] {
                                () -> work(app, p, kind, changed, () -> restore(home, i), T.t("Restaurado")),
                                () -> shell.dialog(T.t("Apagar “%s” para sempre?", i.name()), T.t("Não é possível desfazer."), null)
                                        .button(T.t("Apagar"), Ui.DESTRUCTIVE, () -> work(app, p, kind, changed, () -> purge(home, i), T.t("Apagado")))
                                        .button(T.t("Cancelar"), Ui.FLAT, null)}));
                    row.setContentDescription(i.name());
                    if (k == Media.PHOTO || k == Media.VIDEO) {  // a picture of what it is
                        ImageView th = new ImageView(c);
                        th.setScaleType(ImageView.ScaleType.CENTER_CROP);
                        th.setBackgroundColor(Theme.button());
                        Ui.clip(th, 8);
                        Media.thumb(th, Trash.dir(home) + "/files/" + i.id, i.id, Ui.dp(44));
                        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(Ui.dp(44), Ui.dp(44));
                        lp.setMarginEnd(Ui.dp(12));  // the same space as the icons of the other rows
                        row.addView(th, 0, lp);
                    }
                    g.add(row);
                }
                p.body(Ui.page(c, g));
            });
        });
    }

    private interface Job { String run(); }

    private static void work(ShellApp app, ShellApp.Page p, int[] kind, Runnable changed, Job job, String done) {
        Media.async(() -> {
            String err = job.run();
            Media.ui(() -> {
                app.shell.toast(err != null ? err : done);
                if (changed != null) changed.run();
                fill(app, p, kind, changed);
            });
        });
    }
}
