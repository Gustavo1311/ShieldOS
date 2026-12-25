package com.shield.app.ui.apps;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.text.DateFormat;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Shield Backup: copies the files and settings of an account into one encrypted file in ~/Backup, and puts them
 * back. The work is done by the "backup" command; the long parts (looking, copying, putting back) run in the
 * background and write what they do into a log that this app reads.
 */
public final class BackupApp extends ShellApp {
    private static final String PKG = "app-backup";
    private static final String BROWSER = "app:shield-browser";
    private static final String BIN = "/bin/backup";  // by its full path: nothing depends on the PATH of the session

    /** What there is to copy, as "backup scan" says it. */
    private static final class Item {
        final String id, root;
        final long files, bytes;

        Item(String id, long files, long bytes, String root) {
            this.id = id;
            this.files = files;
            this.bytes = bytes;
            this.root = root;
        }
    }

    // the parts of the Véu: name in the checklist, and the files of its folder that make it
    private static final String[][] VEU = {{"Favoritos", "favoritos"}, {"Histórico", "historico"}, {"Atalhos da página inicial", "atalhos"},
            {"Ajustes", "ajustes"}, {"Bloqueador (sites e estatísticas)", "bloqueio-*"}, {"Torrents", "torrents", "torrent-*"}};
    private static final String[][] SYSTEM = {{"Idioma", "locale"}, {"Privacidade", "privacy.conf"}};

    private Page page;
    private String account;                 // the account whose data this is
    private List<Item> items;               // null: not looked for yet
    private long totalFiles, totalBytes;
    private final Set<String> off = new LinkedHashSet<>();                    // items left out
    private final Map<String, List<String>> parts = new LinkedHashMap<>();   // item: the paths chosen (none: all of it)
    private int job;                        // the background work now: a newer one makes the older stop reading
    private String cancelFile;

    public BackupApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    private String dir() { return shell.dataDir(PKG); }

    @Override
    public void start() {
        page = page(T.t("Shield Backup"));
        page.action(R.drawable.ic_users, T.t("Trocar de conta"), v -> chooseAccount());
        push(page);
        Session.call(r -> {
            String a = r.ok() ? r.text().trim() : "";
            if (a.isEmpty()) welcome();
            else {
                account = a;
                home();
            }
        }, "read", dir() + "/conta");
    }

    // ---------------- first time ----------------

    private void welcome() {
        page.title(T.t("Shield Backup"), null);
        LinearLayout l = Ui.column(c);
        l.setGravity(Gravity.CENTER);
        l.setPadding(Ui.dp(24), Ui.dp(48), Ui.dp(24), Ui.dp(24));
        android.widget.ImageView i = Ui.icon(c, R.drawable.ic_save, 0xFFFFFFFF, 56);
        i.setBackground(Ui.round(0xFF1C71D8, 30));
        i.setPadding(Ui.dp(22), Ui.dp(22), Ui.dp(22), Ui.dp(22));
        l.addView(i, new LinearLayout.LayoutParams(Ui.dp(100), Ui.dp(100)));
        TextView t = Ui.bold(Ui.text(c, T.t("Bem-vindo ao Shield Backup"), 24, Theme.fg()));
        t.setGravity(Gravity.CENTER);
        l.addView(t, Ui.wide(24));
        TextView b = Ui.text(c, T.t("Copie seus arquivos, os dados dos aplicativos e os ajustes do sistema para um arquivo cifrado na pasta Backup. Com a chave de segurança, tudo volta, neste ou em outro aparelho."), 16, Theme.dim());
        b.setGravity(Gravity.CENTER);
        l.addView(b, Ui.wide(12));
        l.addView(Ui.button(c, T.t("Começar"), Ui.SUGGESTED, v -> chooseAccount()), Ui.wide(32));
        page.body(Ui.page(c, l));
    }

    private void chooseAccount() {
        page.title(T.t("Escolha a conta"), null);
        Session.call(r -> {
            Ui.Group g = new Ui.Group(c, null, T.t("O backup leva os arquivos e ajustes da conta escolhida. Para outra conta que não a sua, é preciso a senha de um administrador."));
            for (String[] x : r.rows(2)) {
                boolean mine = x[0].equals(shell.user());
                String sub = (x[1].equals("1") ? T.t("Conta administradora") : T.t("Conta comum")) + (mine ? "  ·  " + T.t("você") : "");
                g.add(Ui.row(c, R.drawable.ic_user, x[0], sub, Ui.icon(c, mine ? R.drawable.ic_next : R.drawable.ic_lock, Theme.dim(), 18), v -> picked(x[0])));
            }
            page.body(Ui.page(c, g));
        }, "accounts");
    }

    private void picked(String a) {
        Runnable go = () -> {
            account = a;
            items = null;
            off.clear();
            parts.clear();
            Session.call(null, "write", dir() + "/conta", a);
            scan(this::home);
        };
        if (a.equals(shell.user())) go.run();
        else shell.admin(T.t("Fazer backup da conta %s", a), r -> {
            if (r.ok()) go.run();
        }, "true");
    }

    private boolean mine() { return shell.user().equals(account); }

    // ---------------- running "backup" in the background ----------------

    /** One line of the log at a time, then the last one (ok, erro, cancelado, total) to done. */
    private interface Lines {
        void line(String[] f);
    }

    private void background(boolean admin, String why, String input, Lines each, Lines done, String... args) {
        int me = ++job;
        String log = shell.home() + "/.cache/backup-" + me + ".log";
        String[] argv = new String[args.length + 3];
        argv[0] = BIN;
        argv[1] = "--fundo";
        argv[2] = log;
        System.arraycopy(args, 0, argv, 3, args.length);
        Session.Callback started = r -> {
            if (me == job && missing(r)) return;
            if (!r.ok()) {
                if (me == job) failed(r.text().isEmpty() ? r.error() : last(r.text())[2]);
                return;
            }
            poll(me, log, 0, each, done);
        };
        Session.call(r -> {
            if (admin) shell.admin(why, false, input, started, argv);
            else {
                Object[] call = new Object[argv.length + 2];  // one by one: an array inside the varargs would be one argument
                call[0] = "run";
                call[1] = input;
                System.arraycopy(argv, 0, call, 2, argv.length);
                Session.call(started, call);
            }
        }, "run", "", "mkdir", "-p", "--", shell.home() + "/.cache");
    }

    private static String[] last(String text) {
        String[] lines = text.trim().split("\n");
        String[] f = lines[lines.length - 1].split("\t", -1);
        return f.length >= 3 ? f : new String[] {"erro", "", lines[lines.length - 1]};
    }

    private void poll(int me, String log, int seen, Lines each, Lines done) {
        page.body.postDelayed(() -> {
            if (me != job) return;
            Session.call(r -> {
                if (me != job) return;
                String[] lines = r.ok() ? r.text().split("\n", -1) : new String[0];
                int n = seen;
                for (; n < lines.length - 1; n++) {  // the last one may be half written
                    String[] f = lines[n].split("\t", -1);
                    if (f[0].equals("ok") || f[0].equals("erro") || f[0].equals("cancelado") || f[0].equals("total")) {
                        job++;
                        Session.call(null, "run", "", "rm", "-f", "--", log);
                        done.line(f);
                        return;
                    }
                    each.line(f);
                }
                poll(me, log, n, each, done);
            }, "read", log);
        }, seen == 0 ? 150 : 400);
    }

    /** The command "backup" comes with the kernel package, which applies after a restart: right after an update the
     * running system may not have it yet. */
    private boolean missing(Session.Result r) {
        if (r.status != Session.ENOENT) return false;
        job++;
        shell.pin(this, PKG, null, -1);
        page.onBack = null;
        page.title(T.t("Shield Backup"), null);
        page.body(Ui.page(c, Ui.status(c, R.drawable.ic_update, T.t("Reinicie para terminar a atualização"),
                        T.t("O Shield Backup usa uma parte nova do sistema, que passa a valer depois de reiniciar o Shield OS.")),
                Ui.button(c, T.t("Reiniciar agora"), Ui.SUGGESTED, v -> shell.platform.power(2)),
                Ui.button(c, T.t("Voltar"), Ui.FLAT, v -> home())));
        return true;
    }

    private void failed(String why) {
        shell.pin(this, PKG, null, -1);
        page.body(Ui.page(c, Ui.status(c, R.drawable.ic_info, T.t("Não deu certo"), why),
                Ui.button(c, T.t("Voltar"), Ui.FLAT, v -> home())));
    }

    // ---------------- looking for what there is ----------------

    private void scan(Runnable then) {
        page.title(T.t("Procurando…"), account);
        TextView count = Ui.text(c, T.t("Procurando arquivos e configurações…"), 15, Theme.dim());
        count.setGravity(Gravity.CENTER);
        ProgressBar spin = new ProgressBar(c);
        LinearLayout l = Ui.column(c);
        l.setGravity(Gravity.CENTER_HORIZONTAL);
        l.setPadding(Ui.dp(24), Ui.dp(56), Ui.dp(24), Ui.dp(24));
        l.addView(spin, new LinearLayout.LayoutParams(Ui.dp(56), Ui.dp(56)));
        TextView t = Ui.bold(Ui.text(c, T.t("Procurando no sistema"), 21, Theme.fg()));
        t.setGravity(Gravity.CENTER);
        l.addView(t, Ui.wide(24));
        l.addView(count, Ui.wide(8));
        page.body(Ui.page(c, l));
        List<Item> found = new ArrayList<>();
        background(!mine(), T.t("Ler os arquivos da conta %s", account), "", f -> {
            if (f[0].equals("procurando") && f.length > 1) count.setText(T.t("%s arquivos encontrados…", grouped(f[1])));
            else if (f[0].equals("item") && f.length > 4) {
                found.add(new Item(f[1], num(f[2]), num(f[3]), f[4]));
                count.setText(T.t("%s arquivos encontrados…", grouped(String.valueOf(total(found)))));
            }
        }, f -> {
            if (!f[0].equals("total")) {
                failed(f.length > 2 ? f[2] : T.t("Não foi possível procurar"));
                return;
            }
            // what has nothing to copy is left out of the list; the order: Gallery, Files, Véu, the other apps by name, the system
            found.removeIf(x -> x.files == 0 && !x.id.equals("sistema"));
            found.sort((a, b) -> rank(a.id) != rank(b.id) ? Integer.compare(rank(a.id), rank(b.id)) : name(a.id).compareToIgnoreCase(name(b.id)));
            for (Item x : found) if (x.files == 0) off.add(x.id);
            items = found;
            totalFiles = num(f[1]);
            totalBytes = f.length > 2 ? num(f[2]) : 0;
            then.run();
        }, "scan", account);
    }

    private static int rank(String id) {
        return id.equals("galeria") ? 0 : id.equals("arquivos") ? 1 : id.equals(BROWSER) ? 2 : id.equals("sistema") ? 4 : 3;
    }

    private static long total(List<Item> l) {
        long n = 0;
        for (Item x : l) n += x.files;
        return n;
    }

    private static long num(String s) {
        try {
            return Long.parseLong(s.trim());
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    private static String grouped(String n) { return String.format(T.locale(), "%,d", num(n)); }

    // ---------------- the start ----------------

    private void home() {
        page.title(T.t("Shield Backup"), T.t("Conta: %s", account));
        String found = items == null ? T.t("Seus arquivos, aplicativos e ajustes") : T.t("%s arquivos  ·  %s", grouped(String.valueOf(totalFiles)), Ui.size(totalBytes));
        page.body(Ui.page(c, card(R.drawable.ic_upload, 0xFF1C71D8, T.t("Fazer backup"), found, v -> {
            if (items == null) scan(this::list);
            else list();
        }), card(R.drawable.ic_download, 0xFF26A269, T.t("Restaurar dados"), T.t("Pôr de volta o que está num backup"), v -> backups())));
    }

    private View card(int icon, int color, String title, String sub, View.OnClickListener l) {
        LinearLayout r = new LinearLayout(c);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(Ui.dp(20), Ui.dp(24), Ui.dp(20), Ui.dp(24));
        r.setBackground(Ui.press(Ui.round(Theme.card(), 18), 18, Theme.fg()));
        r.setElevation(Ui.dp(1));
        android.widget.ImageView i = Ui.icon(c, icon, 0xFFFFFFFF, 30);
        i.setBackground(Ui.round(color, 18));
        i.setPadding(Ui.dp(14), Ui.dp(14), Ui.dp(14), Ui.dp(14));
        r.addView(i, new LinearLayout.LayoutParams(Ui.dp(58), Ui.dp(58)));
        LinearLayout txt = Ui.column(c);
        txt.setPadding(Ui.dp(18), 0, 0, 0);
        txt.addView(Ui.bold(Ui.text(c, title, 19, Theme.fg())));
        txt.addView(Ui.text(c, sub, 14, Theme.dim()), Ui.wide(4));
        r.addView(txt, new LinearLayout.LayoutParams(0, -2, 1));
        r.addView(Ui.icon(c, R.drawable.ic_next, Theme.dim(), 20));
        r.setOnClickListener(l);
        r.setContentDescription(title);
        return r;
    }

    // ---------------- choosing what goes in ----------------

    private String name(String id) {
        if (id.equals("galeria")) return T.t("Galeria");
        if (id.equals("arquivos")) return T.t("Arquivos");
        if (id.equals("sistema")) return T.t("Ajustes do sistema");
        Shell.Entry e = entryOf(id);
        return e != null ? e.name : id.substring(id.indexOf(':') + 1);
    }

    private Shell.Entry entryOf(String id) {
        String pkg = id.substring(id.indexOf(':') + 1);
        for (Shell.Entry e : shell.entries) if (pkg.equals(e.pkg) && !e.hidden) return e;
        for (Shell.Entry e : shell.entries) if (pkg.equals(e.pkg)) return e;
        return null;
    }

    private int iconOf(String id) {
        if (id.equals("galeria")) return R.drawable.ic_media;
        if (id.equals("arquivos")) return R.drawable.ic_folder;
        if (id.equals("sistema")) return R.drawable.ic_settings;
        if (id.equals(BROWSER)) return R.drawable.ic_veil;
        Shell.Entry e = entryOf(id);
        if (e != null && e.iconName != null) {
            int r = c.getResources().getIdentifier("ic_" + e.iconName, "drawable", c.getPackageName());
            if (r != 0) return r;
        }
        return e != null && e.icon != 0 ? e.icon : R.drawable.ic_package;
    }

    private void list() {
        page.title(T.t("Fazer backup"), T.t("Conta: %s", account));
        page.onBack = () -> {
            page.onBack = null;
            home();
            return true;
        };
        Ui.Group g = new Ui.Group(c, T.t("O que vai no backup"), T.t("Toque num item para escolher partes dele. A marca à direita tira ou põe o item inteiro."));
        long files = 0, bytes = 0;
        for (Item x : items) {
            boolean on = !off.contains(x.id);
            List<String> p = parts.get(x.id);
            if (on) {
                files += x.files;
                bytes += x.bytes;
            }
            String sub = x.files == 0 && !x.id.equals("sistema") ? T.t("Vazio") : T.t("%s arquivos  ·  %s", grouped(String.valueOf(x.files)), Ui.size(x.bytes));
            if (on && p != null && !p.isEmpty()) sub = T.t("%s escolhidos", p.size()) + "  ·  " + sub;
            if (!on) sub = T.t("Fora do backup");
            android.widget.ImageView mark = Ui.icon(c, on ? R.drawable.ic_check : R.drawable.ic_plus, on ? Theme.accentText() : Theme.dim(), 22);
            mark.setPadding(Ui.dp(10), Ui.dp(10), Ui.dp(10), Ui.dp(10));
            mark.setContentDescription(on ? T.t("Tirar do backup: %s", name(x.id)) : T.t("Pôr no backup: %s", name(x.id)));
            mark.setOnClickListener(v -> {
                if (!off.remove(x.id)) off.add(x.id);
                list();
            });
            g.add(Ui.row(c, iconOf(x.id), name(x.id), sub, mark, v -> open(x)));
        }
        long f = files, b = bytes;
        TextView go = Ui.button(c, T.t("Fazer backup"), Ui.SUGGESTED, v -> {
            if (f == 0 && off.containsAll(ids())) shell.toast(T.t("Escolha pelo menos um item"));
            else keyFirst();
        });
        TextView sum = Ui.text(c, T.t("Cerca de %s arquivos  ·  %s", grouped(String.valueOf(f)), Ui.size(b)), 14, Theme.dim());
        sum.setGravity(Gravity.CENTER);
        page.body(Ui.page(c, g, sum, go));
    }

    private List<String> ids() {
        List<String> l = new ArrayList<>();
        for (Item x : items) l.add(x.id);
        return l;
    }

    /** A tap on an item: the Gallery and Files open to choose, the others show their parts below. */
    private void open(Item x) {
        List<String> now = parts.containsKey(x.id) ? parts.get(x.id) : new ArrayList<>();
        if ((x.id.equals("galeria") || x.id.equals("arquivos")) && mine()) {
            List<String> full = new ArrayList<>();
            for (String p : now) full.add(x.root + "/" + p);
            Pick pick = new Pick(full, T.t("Escolha para o backup"), chosen -> {
                List<String> rel = new ArrayList<>();
                for (String p : chosen) if (p.startsWith(x.root + "/")) rel.add(p.substring(x.root.length() + 1));
                parts.put(x.id, rel);
                off.remove(x.id);
                list();
            });
            shell.launch(x.id.equals("galeria") ? "gallery" : "files", pick);
            return;
        }
        if (x.id.equals("galeria") || x.id.equals("arquivos")) {
            shell.toast(T.t("Para escolher arquivos de outra conta, entre nela. Por ora vai tudo."));
            return;
        }
        if (x.id.equals(BROWSER)) checklist(x, VEU, now);
        else if (x.id.equals("sistema")) checklist(x, SYSTEM, now);
        else Session.call(r -> {  // the files the app keeps, by name
            List<String[]> l = new ArrayList<>();
            List<String> d = new ArrayList<>();
            for (String[] y : r.rows(5))
                if (!y[0].startsWith(".")) {
                    l.add(new String[] {y[0], y[0]});
                    d.add(y[1].equals("d") ? T.t("Pasta") : Ui.size(num(y[2])));
                }
            checklist(x, l.toArray(new String[0][]), now, d.toArray(new String[0]));
        }, "ls", x.root);
    }

    private void checklist(Item x, String[][] what, List<String> now) { checklist(x, what, now, null); }

    /** The parts of an item, in the list that opens at the bottom: square boxes with the names beside them. */
    private void checklist(Item x, String[][] what, List<String> now, String[] details) {
        if (what.length == 0) {
            shell.toast(T.t("Este aplicativo não guardou nada ainda."));
            return;
        }
        String[] labels = new String[what.length];
        boolean[] on = new boolean[what.length];
        for (int k = 0; k < what.length; k++) {
            String[] w = what[k];
            boolean in = now.isEmpty();
            for (int i = 1; i < w.length; i++) in |= now.contains(w[i]);
            on[k] = in && !off.contains(x.id);
            labels[k] = what == VEU || what == SYSTEM ? T.t(w[0]) : w[0];
        }
        shell.bottomList(name(x.id), labels, details, on, () -> {
            int count = 0;
            for (boolean b : on) if (b) count++;
            if (count == 0) {
                off.add(x.id);
                parts.remove(x.id);
            } else {
                off.remove(x.id);
                List<String> p = new ArrayList<>();
                if (count < what.length)
                    for (int k = 0; k < what.length; k++) if (on[k]) for (int i = 1; i < what[k].length; i++) p.add(what[k][i]);
                parts.put(x.id, p);
            }
            list();
        });
    }

    /** What "backup create" reads after the key: an item a line, or "item<TAB>path" for parts of it. */
    private String selection() {
        StringBuilder s = new StringBuilder();
        for (Item x : items) {
            if (off.contains(x.id)) continue;
            List<String> p = parts.get(x.id);
            if (p == null || p.isEmpty()) s.append(x.id).append('\n');
            else for (String y : p) s.append(x.id).append('\t').append(y).append('\n');
        }
        return s.toString();
    }

    // ---------------- the key and the copy ----------------

    private void keyFirst() {
        Session.call(r -> {
            String key = r.text().trim();
            if (missing(r)) return;
            if (!r.ok() || key.length() != 20) {
                shell.toast(T.t("Não foi possível criar a chave"));
                return;
            }
            showKey(key);
        }, "run", "", BIN, "key");
    }

    private void showKey(String key) {
        LinearLayout box = Ui.column(c);
        TextView k = Ui.bold(Ui.text(c, key.substring(0, 5) + " " + key.substring(5, 10) + "\n" + key.substring(10, 15) + " " + key.substring(15), 24, Theme.fg()));
        k.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        k.setGravity(Gravity.CENTER);
        k.setLetterSpacing(0.08f);
        k.setTextIsSelectable(true);
        k.setPadding(Ui.dp(12), Ui.dp(14), Ui.dp(12), Ui.dp(14));
        k.setBackground(Ui.round(Theme.button(), 12));
        k.setContentDescription(T.t("Chave de segurança"));
        box.addView(k, Ui.wide(0));
        box.addView(Ui.button(c, T.t("Copiar"), Ui.FLAT, v -> {
            ClipboardManager cm = (ClipboardManager) c.getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm != null) cm.setPrimaryClip(ClipData.newPlainText(T.t("Chave de segurança"), key));
            shell.toast(T.t("Chave copiada"));
        }), Ui.wide(10));
        shell.dialog(T.t("Sua chave de segurança"),
                T.t("Guarde esta chave. Ela é a única forma de restaurar este backup: sem ela ninguém abre o arquivo, nem o Shield OS."), box)
                .button(T.t("Anotei a chave"), Ui.SUGGESTED, () -> confirmKey(key))
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    private void confirmKey(String key) {
        shell.ask(T.t("Confirme a chave"), T.t("Digite os 4 últimos caracteres da chave."), T.t("4 últimos caracteres"), "", false, T.t("Confirmar"), typed -> {
            if (typed.trim().equals(key.substring(16))) create(key);
            else shell.dialog(T.t("Não confere"), T.t("Os 4 últimos caracteres não são esses. Veja a chave de novo."), null)
                    .button(T.t("Ver a chave"), Ui.SUGGESTED, () -> showKey(key)).button(T.t("Cancelar"), Ui.FLAT, null);
        });
    }

    private void create(String key) {
        String when = new SimpleDateFormat("yyyy-MM-dd-HHmm", Locale.ROOT).format(new Date());
        String folder = shell.home() + "/Backup", file = folder + "/backup-" + account + "-" + when + ".sbk";
        cancelFile = file + ".cancelar";
        Progress p = new Progress(T.t("Fazendo backup"), T.t("Copiando…"));
        Session.call(m -> {
            String input = key + "\n" + selection();
            background(!mine(), T.t("Fazer backup da conta %s", account), input, f -> {
                if (f[0].equals("progresso") && f.length > 4) {
                    long done = num(f[1]), all = num(f[2]);
                    p.set(T.t("Copiando… %s de %s", grouped(f[1]), grouped(f[2])), all == 0 ? 0 : (int) (num(f[3]) * 100 / Math.max(1, num(f[4]))), done);
                }
            }, f -> {
                shell.pin(this, PKG, null, -1);
                page.onBack = null;
                if (f[0].equals("ok")) saved(f[1]);
                else if (f[0].equals("cancelado")) {
                    shell.toast(T.t("Backup cancelado"));
                    list();
                } else failed(f.length > 2 ? f[2] : T.t("Não foi possível fazer o backup"));
            }, "create", account, file);
        }, "run", "", "mkdir", "-p", "--", folder);
    }

    /** The screen while the background work goes: a bar, how far, Cancelar; and the notification that stays. */
    private final class Progress {
        final TextView what;
        final ProgressBar bar;
        final String title;

        Progress(String title, String first) {
            this.title = title;
            page.title(title, T.t("Conta: %s", account));
            page.onBack = () -> true;  // it goes on: Cancelar stops it
            LinearLayout l = Ui.column(c);
            l.setPadding(Ui.dp(24), Ui.dp(48), Ui.dp(24), Ui.dp(24));
            TextView t = Ui.bold(Ui.text(c, title, 21, Theme.fg()));
            t.setGravity(Gravity.CENTER);
            l.addView(t, Ui.wide(0));
            bar = new ProgressBar(c, null, android.R.attr.progressBarStyleHorizontal);
            bar.setMax(100);
            bar.setIndeterminate(true);
            l.addView(bar, Ui.wide(24));
            what = Ui.text(c, first, 15, Theme.dim());
            what.setGravity(Gravity.CENTER);
            l.addView(what, Ui.wide(10));
            if (cancelFile != null) l.addView(Ui.button(c, T.t("Cancelar"), Ui.FLAT, v -> {
                Session.call(null, "write", cancelFile, "1");
                what.setText(T.t("Cancelando…"));
            }), Ui.wide(28));
            page.body(Ui.page(c, l));
            shell.pin(BackupApp.this, PKG, first, -1);
        }

        void set(String text, int percent, long done) {
            what.setText(text);
            bar.setIndeterminate(false);
            bar.setProgress(Math.max(0, Math.min(100, percent)));
            shell.pin(BackupApp.this, PKG, title + ": " + text, percent);
        }
    }

    private void saved(String file) {
        String shown = file.startsWith(shell.home() + "/") ? file.substring(shell.home().length() + 1) : file;
        page.title(T.t("Backup pronto"), null);
        page.body(Ui.page(c, Ui.status(c, R.drawable.ic_check, T.t("Backup salvo"), T.t("Salvo em %s", shown)),
                Ui.button(c, T.t("Abrir pasta"), Ui.SUGGESTED, v -> shell.launch("files", shell.home() + "/Backup")),
                Ui.button(c, T.t("Concluir"), Ui.FLAT, v -> home())));
    }

    // ---------------- putting back ----------------

    private void backups() {
        page.title(T.t("Restaurar dados"), T.t("Conta: %s", account));
        page.onBack = () -> {
            page.onBack = null;
            home();
            return true;
        };
        String folder = shell.home() + "/Backup";
        Session.call(r -> {
            List<String[]> found = new ArrayList<>();
            if (r.ok()) for (String[] x : r.rows(5)) if (x[0].endsWith(".sbk") && !x[1].equals("d")) found.add(x);
            found.sort((a, b) -> Long.compare(num(b[3]), num(a[3])));
            if (found.isEmpty()) {
                page.body(Ui.page(c, Ui.status(c, R.drawable.ic_archive, T.t("Nenhum backup"), T.t("Os backups ficam na pasta Backup. Copie um arquivo .sbk para lá para restaurá-lo."))));
                return;
            }
            Ui.Group g = new Ui.Group(c, T.t("Backups na pasta Backup"), null);
            DateFormat df = DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT, T.locale());
            for (String[] x : found)
                g.add(Ui.row(c, R.drawable.ic_archive, x[0], df.format(new Date(num(x[3]) * 1000)) + "  ·  " + Ui.size(num(x[2])),
                        Ui.icon(c, R.drawable.ic_next, Theme.dim(), 18), v -> askKey(folder + "/" + x[0])));
            page.body(Ui.page(c, g));
        }, "ls", folder);
    }

    private void askKey(String file) {
        shell.ask(T.t("Chave de segurança"), T.t("Digite a chave de 20 caracteres que apareceu quando o backup foi feito."), T.t("Chave"), "", false, T.t("Abrir"), key -> {
            String k = key.replaceAll("\\s+", "");
            page.title(T.t("Abrindo o backup…"), null);
            page.body(Ui.status(c, R.drawable.ic_lock, T.t("Conferindo a chave…"), T.t("Isso leva alguns segundos.")));
            Session.call(r -> {
                if (missing(r)) return;
                if (r.status == 2 || r.status == 3) {
                    shell.dialog(T.t("Chave incorreta ou arquivo danificado"), T.t("Nada foi alterado. Confira a chave e tente de novo."), null)
                            .button(T.t("Tentar de novo"), Ui.SUGGESTED, () -> askKey(file)).button(T.t("Fechar"), Ui.FLAT, null);
                    backups();
                    return;
                }
                if (!r.ok()) {
                    failed(r.text().isEmpty() ? r.error() : last(r.text())[2]);
                    return;
                }
                contents(file, k, r.text());
            }, "run", k + "\n", BIN, "info", file);
        });
    }

    private void contents(String file, String key, String manifest) {
        String from = "", date = "";
        List<Item> in = new ArrayList<>();
        for (String l : manifest.split("\n")) {
            String[] f = l.split("\t", -1);
            if (f[0].equals("conta") && f.length > 1) from = f[1];
            else if (f[0].equals("data") && f.length > 1) date = f[1];
            else if (f[0].equals("item") && f.length > 4) in.add(new Item(f[1], num(f[2]), num(f[3]), f[4]));
        }
        Set<String> want = new LinkedHashSet<>();
        for (Item x : in) if (!x.id.equals("sistema")) want.add(x.id);
        String origin = from, made = date;
        Runnable[] draw = new Runnable[1];
        draw[0] = () -> {
            page.title(T.t("O que restaurar"), T.t("Backup de %s  ·  %s", origin, made));
            Ui.Group g = new Ui.Group(c, null, origin.equals(account) ? null : T.t("Este backup é da conta %s. Os dados vão para a conta %s.", origin, account));
            for (Item x : in) {
                boolean on = want.contains(x.id);
                String sub = T.t("%s arquivos  ·  %s", grouped(String.valueOf(x.files)), Ui.size(x.bytes));
                if (x.id.equals("sistema")) sub += "  ·  " + T.t("pede a senha de um administrador");
                g.add(Ui.switchRow(c, iconOf(x.id), name(x.id), sub, on, b -> {
                    if (b) want.add(x.id);
                    else want.remove(x.id);
                }));
            }
            TextView go = Ui.button(c, T.t("Restaurar"), Ui.SUGGESTED, v -> {
                if (want.isEmpty()) {
                    shell.toast(T.t("Escolha pelo menos um item"));
                    return;
                }
                shell.dialog(T.t("Restaurar agora?"), T.t("Favoritos, histórico e atalhos do Véu são somados aos de agora. Os outros arquivos com o mesmo nome são substituídos pelos do backup."), null)
                        .button(T.t("Restaurar"), Ui.SUGGESTED, () -> restore(file, key, want)).button(T.t("Cancelar"), Ui.FLAT, null);
            });
            page.body(Ui.page(c, g, go));
        };
        draw[0].run();
    }

    private void restore(String file, String key, Set<String> want) {
        StringBuilder input = new StringBuilder(key).append('\n');
        for (String w : want) input.append(w).append('\n');
        cancelFile = null;
        Progress p = new Progress(T.t("Restaurando"), T.t("Conferindo o backup…"));
        background(!mine() || want.contains("sistema"), T.t("Restaurar dados na conta %s", account), input.toString(), f -> {
            if (f[0].equals("progresso") && f.length > 2) {
                long done = num(f[1]), all = num(f[2]);
                p.set(T.t("Pondo de volta… %s de %s", grouped(f[1]), grouped(f[2])), all == 0 ? 0 : (int) (done * 100 / all), done);
            }
        }, f -> {
            shell.pin(this, PKG, null, -1);
            page.onBack = null;
            if (f[0].equals("ok")) {
                items = null;  // what there is changed
                page.title(T.t("Dados restaurados"), null);
                page.body(Ui.page(c, Ui.status(c, R.drawable.ic_check, T.t("Dados restaurados"), T.t("%s arquivos voltaram para a conta %s.", grouped(f.length > 1 ? f[1] : "0"), account)),
                        Ui.button(c, T.t("Concluir"), Ui.SUGGESTED, v -> home())));
            } else if (f.length > 1 && f[1].equals("chave")) {
                shell.dialog(T.t("Chave incorreta ou arquivo danificado"), T.t("Nada foi alterado. Confira a chave e tente de novo."), null).button(T.t("Fechar"), Ui.FLAT, null);
                backups();
            } else failed(f.length > 2 ? f[2] : T.t("Não foi possível restaurar"));
        }, "restore", file, account);
    }

    @Override
    public void closed() {
        job++;
        shell.pin(this, PKG, null, -1);
    }
}
