package com.shield.app.ui.apps;

import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Typeface;
import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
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
    // the parts of the system settings: Conta is the password of the account (anyone, of their own); Contas the other
    // people of the phone (only an administrator)
    private static final String[][] SYSTEM = {{"Aparência", "aparencia.conf"}, {"Conta", "conta"}, {"Contas", "contas"},
            {"Idioma e região", "locale", "regiao.conf"}, {"Privacidade", "privacy.conf"}};

    private Page page;
    private String account;                 // the account whose data this is
    private List<Item> items;               // null: not looked for yet
    private long totalFiles, totalBytes;
    private final Set<String> off = new LinkedHashSet<>();                    // items left out
    private final Map<String, List<String>> parts = new LinkedHashMap<>();   // item: the paths chosen (none: all of it)
    private final Set<String> expanded = new LinkedHashSet<>();              // items whose parts show below them
    // "Selecionar items de backup": the list, for the automatic backups (auto.selecao); the choice of "Fazer backup"
    // waits in these two until Escolher or Voltar
    private boolean forAuto;
    private Runnable afterChoose;
    private final Set<String> manualOff = new LinkedHashSet<>();
    private final Map<String, List<String>> manualParts = new LinkedHashMap<>();
    private final Map<String, String[][]> found = new LinkedHashMap<>();     // the files an app keeps, read once
    private final Map<String, String[]> foundDetails = new LinkedHashMap<>();
    private int job;                        // the background work now: a newer one makes the older stop reading
    private String cancelFile;

    public BackupApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    private String dir() { return shell.dataDir(PKG); }

    @Override
    public void start() {
        page = page(T.t("Shield Backup"));
        if (shell.isAdmin()) page.action(R.drawable.ic_users, T.t("Trocar de conta"), v -> chooseAccount());  // the other accounts: administrators only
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
        l.addView(Ui.button(c, T.t("Começar"), Ui.SUGGESTED, v -> {
            if (shell.isAdmin()) chooseAccount();
            else picked(shell.user());  // a common account backs up only itself
        }), Ui.wide(32));
        page.body(Ui.page(c, l));
    }

    private final Set<String> accountsMarked = new LinkedHashSet<>();  // Escolha as contas: the accounts checked

    /** Administrators: the accounts of the phone with a box each; one goes on as before, several are backed up together. */
    private void chooseAccount() {
        if (!shell.isAdmin()) {
            picked(shell.user());
            return;
        }
        page.title(T.t("Escolha as contas"), null);
        if (accountsMarked.isEmpty()) accountsMarked.add(account != null ? account : shell.user());
        Session.call(r -> {
            Ui.Group g = new Ui.Group(c, null, T.t("Marque uma ou mais contas. Com várias, cada uma vira um arquivo de backup, com a mesma chave de segurança."));
            for (String[] x : r.rows(2)) {
                boolean mine = x[0].equals(shell.user()), on = accountsMarked.contains(x[0]);
                String sub = (x[1].equals("1") ? T.t("Conta administradora") : T.t("Conta comum")) + (mine ? "  ·  " + T.t("você") : "");
                g.add(Ui.row(c, R.drawable.ic_user, x[0], sub, Ui.checkBox(c, on, false), v -> {
                    if (!accountsMarked.remove(x[0])) accountsMarked.add(x[0]);
                    chooseAccount();
                }));
            }
            int n = accountsMarked.size();
            TextView go = Ui.button(c, n <= 1 ? T.t("Continuar") : T.t("Fazer backup de %s contas", n), Ui.SUGGESTED, v -> {
                if (accountsMarked.isEmpty()) shell.toast(T.t("Marque pelo menos uma conta"));
                else if (accountsMarked.size() == 1) picked(accountsMarked.iterator().next());
                else manyFirst(new ArrayList<>(accountsMarked));
            });
            page.body(Ui.page(c, g, go));
        }, "accounts");
    }

    // ---------------- several accounts at once (administrators) ----------------

    /** One key for all of them, shown once; then each account, one after the other, with everything it has. */
    private void manyFirst(List<String> accounts) {
        Session.call(r -> {
            String key = r.text().trim();
            if (missing(r)) return;
            if (!r.ok() || key.length() != 20) {
                shell.toast(T.t("Não foi possível criar a chave"));
                return;
            }
            showKey(key, k -> Session.call(m -> createMany(k, accounts, 0, new ArrayList<>(), new ArrayList<>()), "run", "", "mkdir", "-p", "--", shell.home() + "/Backup"), null);
        }, "run", "", BIN, "key");
    }

    private void createMany(String key, List<String> accounts, int at, List<String> made, List<String> failedOnes) {
        if (at >= accounts.size()) {
            shell.pin(this, PKG, null, -1);
            page.onBack = null;
            manyDone(made, failedOnes);
            return;
        }
        String who = accounts.get(at), when = new SimpleDateFormat("yyyy-MM-dd-HHmm", Locale.ROOT).format(new Date());
        String file = shell.home() + "/Backup/backup-" + who + "-" + when + ".sbk";
        String step = T.t("Conta %s (%s de %s)", who, String.valueOf(at + 1), String.valueOf(accounts.size()));
        Progress p = new Progress(T.t("Fazendo backup"), step);
        cancelFile = file + ".cancelar";
        StringBuilder all = new StringBuilder();
        // what the account has (as "backup scan" says), then all of it
        background(!who.equals(shell.user()), T.t("Fazer backup da conta %s", who), "", f -> {
            if (f[0].equals("item") && f.length > 4 && num(f[2]) > 0) all.append(f[1]).append('\n');
        }, f -> {
            if (!f[0].equals("total") || all.length() == 0) {
                failedOnes.add(who);
                createMany(key, accounts, at + 1, made, failedOnes);
                return;
            }
            background(true, T.t("Fazer backup da conta %s", who), key + "\n" + all, g -> {
                if (g[0].equals("progresso") && g.length > 4)
                    p.set(step + "  ·  " + T.t("Copiando… %s de %s", grouped(g[1]), grouped(g[2])), (int) (num(g[3]) * 100 / Math.max(1, num(g[4]))), num(g[1]));
            }, g -> {
                if (g[0].equals("cancelado")) {
                    shell.pin(this, PKG, null, -1);
                    page.onBack = null;
                    shell.toast(T.t("Backup cancelado"));
                    manyDone(made, failedOnes);
                    return;
                }
                if (g[0].equals("ok")) made.add(g.length > 1 ? g[1] : file);
                else failedOnes.add(who);
                createMany(key, accounts, at + 1, made, failedOnes);
            }, "create", who, file);
        }, "scan", who);
    }

    private void manyDone(List<String> made, List<String> failedOnes) {
        page.title(T.t("Backup pronto"), null);
        Ui.Group g = new Ui.Group(c, T.t("Arquivos salvos em Backup"), failedOnes.isEmpty() ? null : T.t("Não deu certo: %s", String.join(", ", failedOnes)));
        for (String f : made) g.add(Ui.row(c, R.drawable.ic_save, f.substring(f.lastIndexOf('/') + 1), null, null, null));
        page.body(Ui.page(c, Ui.status(c, failedOnes.isEmpty() ? R.drawable.ic_check : R.drawable.ic_info,
                        made.isEmpty() ? T.t("Nenhum backup feito") : T.t("%s backups feitos", made.size()), null), g,
                Ui.button(c, T.t("Transferir para o Android ou pen drive"), Ui.SUGGESTED, v -> transfer(made.isEmpty() ? null : made.get(0))),
                Ui.button(c, T.t("Concluir"), Ui.FLAT, v -> home())));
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
        // a name never used before: a log of another time (even one in a backup) cannot take the place of this one
        String log = shell.home() + "/.cache/backup-" + System.currentTimeMillis() + "-" + me + ".log";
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
            if (items == null) for (Item x : found) if (!parts.containsKey(x.id)) off.add(x.id);  // nothing chosen at first: the person picks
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
        if (forAuto) leaveAuto();  // left "Selecionar items de backup" some other way: nothing changes
        page.title(T.t("Shield Backup"), T.t("Conta: %s", account));
        if (mine()) keepSettings();
        Session.call(r -> {
            auto = r.ok() ? conf(r.text()) : new LinkedHashMap<>();
            if (auto.containsKey("frequencia")) freq = (int) Math.max(1, Math.min(365, num(auto.get("frequencia"))));
            drawHome();
        }, "read", dir() + "/auto.conf");
    }

    private void drawHome() {
        page.title(T.t("Shield Backup"), T.t("Conta: %s", account));  // also after a search (turning the sync on)
        String found = items == null ? T.t("Seus arquivos, aplicativos e ajustes") : T.t("%s arquivos  ·  %s", grouped(String.valueOf(totalFiles)), Ui.size(totalBytes));
        LinearLayout sync = card(R.drawable.ic_restart, 0xFF9141AC, T.t("Sincronização automática"), autoSummary(), v -> {
            if (!mine()) {
                shell.toast(T.t("A sincronização automática é só da sua conta."));
                return;
            }
            syncOpen = !syncOpen;
            drawHome();
        });
        View arrow = sync.getChildAt(sync.getChildCount() - 1);
        arrow.setRotation(syncOpen ? 90 : 0);
        LinearLayout col = Ui.column(c);
        col.addView(card(R.drawable.ic_upload, 0xFF1C71D8, T.t("Fazer backup"), found, v -> {
            if (items == null) scan(this::list);
            else list();
        }), Ui.wide(0));
        if (shell.isAdmin())  // putting data back: administrators only
            col.addView(card(R.drawable.ic_download, 0xFF26A269, T.t("Restaurar dados"), T.t("Pôr de volta o que está num backup"), v -> backups()), Ui.wide(12));
        col.addView(sync, Ui.wide(12));
        if (syncOpen && mine()) col.addView(syncBelow(), Ui.wide(8));
        android.widget.ScrollView old = page.body.findViewWithTag("inicio");
        int at = old == null ? 0 : old.getScrollY();
        android.widget.ScrollView sc = Ui.page(c, col);
        sc.setTag("inicio");
        sc.post(() -> sc.scrollTo(0, at));
        page.body(sc);
    }

    // ---------------- automatic backups ----------------

    private static final int[] FREQS = {1, 7, 30};
    private static final String[] FREQ_NAMES = {"24 horas", "1 Semana", "1 Mês"};
    private Map<String, String> auto = new LinkedHashMap<>();  // auto.conf: empty while off
    private int freq = 1;                                      // in days
    private boolean syncOpen;

    private boolean autoOn() { return !auto.isEmpty(); }

    private static Map<String, String> conf(String text) {
        Map<String, String> m = new LinkedHashMap<>();
        for (String l : text.split("\n")) {
            int eq = l.indexOf('=');
            if (eq > 0) m.put(l.substring(0, eq).trim(), l.substring(eq + 1).trim());
        }
        return m;
    }

    private static String freqName(int days) {
        for (int i = 0; i < FREQS.length; i++) if (FREQS[i] == days) return T.t(FREQ_NAMES[i]);
        return T.t("A cada %s dias", days);
    }

    private String autoSummary() {
        if (!autoOn()) return T.t("Desligada");
        long last = num(auto.get("ultimo"));
        String when = last <= 0 ? T.t("ainda não feito")
                : T.t("último: %s", DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT, T.locale()).format(new Date(last * 1000)));
        return (freq == 1 ? T.t("A cada 24 horas") : freqName(freq)) + "  ·  " + when;
    }

    /** Right below the card: the switch, Frequência de sincronização with its square boxes, and what to do now. */
    private View syncBelow() {
        Ui.Group g = new Ui.Group(c, null, T.t("O backup automático usa uma chave guardada nesta conta e substitui o anterior (Backup/automatico.sbk)."));
        g.add(Ui.switchRow(c, R.drawable.ic_restart, T.t("Sincronização automática"), null, autoOn(), on -> {
            if (on) turnOn();
            else turnOff();
        }));
        LinearLayout box = Ui.column(c);
        box.setPadding(Ui.dp(14), Ui.dp(10), Ui.dp(8), Ui.dp(8));
        TextView title = Ui.bold(Ui.text(c, T.t("Frequência de sincronização"), 15, Theme.fg()));
        title.setPadding(Ui.dp(10), 0, 0, Ui.dp(4));
        box.addView(title);
        boolean custom = true;
        for (int f : FREQS) custom &= f != freq;
        for (int i = 0; i <= FREQS.length; i++) {
            boolean mine = i < FREQS.length ? FREQS[i] == freq : custom;
            String label = i < FREQS.length ? T.t(FREQ_NAMES[i]) : custom ? T.t("Personalizado: a cada %s dias", freq) : T.t("Personalizado");
            int n = i;
            LinearLayout row = new LinearLayout(c);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setMinimumHeight(Ui.dp(48));
            row.setPadding(Ui.dp(10), Ui.dp(4), Ui.dp(10), Ui.dp(4));
            row.setBackground(Ui.press(null, 10, Theme.fg()));
            row.addView(Ui.checkBox(c, mine, false));
            TextView t = Ui.text(c, label, 15, Theme.fg());
            t.setPadding(Ui.dp(16), 0, 0, 0);
            row.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
            row.setContentDescription(mine ? T.t("Marcado: %s", label) : T.t("Desmarcado: %s", label));
            row.setOnClickListener(v -> {
                if (n < FREQS.length) setFreq(FREQS[n]);
                else shell.ask(T.t("Personalizado"), T.t("A cada quantos dias? De 1 a 365."), T.t("Dias"), "", false, T.t("Salvar"), typed -> {
                    long d = num(typed);
                    if (d < 1 || d > 365) shell.toast(T.t("Digite um número de 1 a 365"));
                    else setFreq((int) d);
                });
            });
            box.addView(row, Ui.wide(0));
        }
        g.add(box);
        g.add(Ui.nextRow(c, R.drawable.ic_check, T.t("Selecionar items de backup"), null, v -> chooseForAuto(null)));
        if (autoOn()) g.add(Ui.nextRow(c, R.drawable.ic_upload, T.t("Fazer agora"), null, v -> autoNow()));
        return g;
    }

    private void setFreq(int days) {
        freq = days;
        if (autoOn()) writeAuto(num(auto.get("ultimo")));
        drawHome();
    }

    private void writeAuto(long last) {
        auto.put("frequencia", String.valueOf(freq));
        auto.put("ultimo", String.valueOf(last));
        Session.call(null, "write", dir() + "/auto.conf", "frequencia=" + freq + "\nultimo=" + last + "\n");
    }

    /** "Selecionar items de backup": the list of "Fazer backup" with what the automatic backups take (auto.selecao). */
    private void chooseForAuto(Runnable then) {
        if (items == null) {
            scan(() -> chooseForAuto(then));
            return;
        }
        Session.call(r -> {
            manualOff.clear();
            manualOff.addAll(off);
            manualParts.clear();
            for (Map.Entry<String, List<String>> e : parts.entrySet()) manualParts.put(e.getKey(), new ArrayList<>(e.getValue()));
            off.clear();
            parts.clear();
            off.addAll(ids());  // without auto.selecao: nothing marked
            if (r.ok()) for (String l : r.text().split("\n")) {
                String[] f = l.split("\t", 2);
                if (f[0].isEmpty() || !ids().contains(f[0])) continue;
                off.remove(f[0]);
                if (f.length > 1 && !f[1].isEmpty()) parts.computeIfAbsent(f[0], k -> new ArrayList<>()).add(f[1]);
            }
            forAuto = true;
            afterChoose = then;
            list();
        }, "read", dir() + "/auto.selecao");
    }

    /** Leaves "Selecionar items de backup": the choice of "Fazer backup" comes back as it was. */
    private void leaveAuto() {
        forAuto = false;
        afterChoose = null;
        off.clear();
        off.addAll(manualOff);
        parts.clear();
        parts.putAll(manualParts);
    }

    /** Escolher: what is marked goes to auto.selecao. */
    private void chooseAuto() {
        String sel = selection();
        if (sel.isEmpty()) {
            shell.toast(T.t("Escolha pelo menos um item"));
            return;
        }
        Runnable then = afterChoose;
        Session.call(w -> {
            leaveAuto();
            page.onBack = null;
            if (then != null) then.run();
            else {
                syncOpen = true;
                home();
            }
        }, "write", dir() + "/auto.selecao", sel);
    }

    /** First a key to write down (the one every automatic backup uses), then the files that make it on. */
    private void turnOn() {
        if (items == null) {
            scan(() -> {
                syncOpen = true;
                drawHome();
                turnOn();
            });
            return;
        }
        Session.call(s -> {
            if (!s.ok() || s.text().trim().isEmpty()) {  // nothing chosen for it yet: first what goes
                shell.toast(T.t("Escolha pelo menos um item"));
                chooseForAuto(this::turnOn);
                return;
            }
            askAutoKey();
        }, "read", dir() + "/auto.selecao");
    }

    private void askAutoKey() {
        Session.call(r -> {
            String key = r.text().trim();
            if (missing(r)) return;
            if (!r.ok() || key.length() != 20) {
                shell.toast(T.t("Não foi possível criar a chave"));
                drawHome();
                return;
            }
            showKey(key, k -> {
                String d = dir();
                Session.call(w -> Session.call(m -> {
                    writeAuto(0);  // the first one right away: the system runs it within a minute
                    shell.toast(T.t("Sincronização automática ligada"));
                    drawHome();
                }, "run", "", "chmod", "600", d + "/auto.chave"), "write", d + "/auto.chave", k + "\n");
            }, this::drawHome);
        }, "run", "", BIN, "key");
    }

    private void turnOff() {
        String d = dir();
        auto.clear();
        Session.call(r -> drawHome(), "run", "", "rm", "-f", "--", d + "/auto.conf", d + "/auto.chave");  // what was chosen stays for the next time
    }

    private void autoNow() {
        cancelFile = null;
        Progress p = new Progress(T.t("Backup automático"), T.t("Copiando…"));
        background(false, T.t("Fazer backup da conta %s", account), "", f -> {
            if (f[0].equals("progresso") && f.length > 4) {
                long done = num(f[1]), all = num(f[2]);
                p.set(T.t("Copiando… %s de %s", grouped(f[1]), grouped(f[2])), all == 0 ? 0 : (int) (num(f[3]) * 100 / Math.max(1, num(f[4]))), done);
            }
        }, f -> {
            shell.pin(this, PKG, null, -1);
            page.onBack = null;
            if (f[0].equals("ok")) shell.toast(T.t("Backup automático feito"));
            else shell.toast(f.length > 2 ? f[2] : T.t("O backup automático não deu certo"));
            home();
        }, "auto", account);
    }

    /** Appearance and region (kept in Android) into the files that go in the backup, as the shell also does. */
    private void keepSettings() {
        int a = 0;
        for (int i = 0; i < Theme.ACCENTS.length; i++) if (Theme.ACCENTS[i] == Theme.accent) a = i;
        Session.call(null, "write", dir() + "/aparencia.conf", "tema=" + (Theme.dark ? "escuro" : "claro") + "\ncor=" + a + "\npapel=" + Theme.wallpaper
                + "\ntexto=" + Theme.textScale + "\n");
        Session.call(null, "write", dir() + "/regiao.conf", "fuso=" + T.zone() + "\nhoras=" + T.hours() + "\nsemana=" + T.firstDay() + "\n");
    }

    /** After a restore with them: the appearance and region of the backup in use. */
    private void applySettings(Runnable then) {
        Session.call(a -> Session.call(r -> {
            if (a.ok()) {
                Map<String, String> m = conf(a.text());
                if (m.containsKey("tema")) Theme.dark = !"claro".equals(m.get("tema"));
                if (m.containsKey("cor")) Theme.accent = Theme.ACCENTS[(int) Math.floorMod(num(m.get("cor")), (long) Theme.ACCENTS.length)];
                if (m.containsKey("papel")) Theme.wallpaper = (int) Math.max(0, Math.min(Theme.WALLPAPER_NAMES.length - 1, num(m.get("papel"))));
                try {
                    if (m.containsKey("texto")) Theme.textScale = Math.max(0.85f, Math.min(1.5f, Float.parseFloat(m.get("texto"))));
                } catch (NumberFormatException ignored) {
                    // the size of now stays
                }
            }
            if (r.ok()) {
                Map<String, String> m = conf(r.text());
                if (m.containsKey("fuso")) T.zone(m.get("fuso"));
                if (m.containsKey("horas")) T.hours(m.get("horas"));
                if (m.containsKey("semana")) T.firstDay((int) num(m.get("semana")));
            }
            if (a.ok()) shell.restyle();
            then.run();
        }, "read", dir() + "/regiao.conf"), "read", dir() + "/aparencia.conf");
    }

    private LinearLayout card(int icon, int color, String title, String sub, View.OnClickListener l) {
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
        page.title(forAuto ? T.t("Selecionar items de backup") : T.t("Fazer backup"), T.t("Conta: %s", account));
        page.onBack = () -> {
            page.onBack = null;
            if (forAuto) {  // Voltar without Escolher: nothing changes
                leaveAuto();
                syncOpen = true;
            }
            home();
            return true;
        };
        Ui.Group g = new Ui.Group(c, T.t("O que vai no backup"), T.t("Toque num item para escolher o que vai no backup."));
        long files = 0, bytes = 0;
        for (Item x : items) {
            boolean on = !off.contains(x.id);
            List<String> p = parts.get(x.id);
            if (on) {
                files += x.files;
                bytes += x.bytes;
            }
            boolean picks = x.id.equals("galeria") || x.id.equals("arquivos");
            String sub = x.files == 0 && !x.id.equals("sistema") ? T.t("Vazio") : T.t("%s arquivos  ·  %s", grouped(String.valueOf(x.files)), Ui.size(x.bytes));
            if (on && p != null && !p.isEmpty()) sub = T.t("%s escolhidos", p.size()) + "  ·  " + sub;
            else if (on) sub = T.t("Tudo") + "  ·  " + sub;
            // no mark of its own: an item goes into the backup by what is chosen in it
            LinearLayout row = Ui.row(c, iconOf(x.id), name(x.id), sub, null, v -> open(x));
            android.widget.ImageView arrow = Ui.icon(c, R.drawable.ic_next, Theme.dim(), 18);  // down while its parts show below
            arrow.setRotation(!picks && expanded.contains(x.id) ? 90 : 0);
            row.addView(arrow);
            row.setContentDescription(name(x.id) + ": " + (on ? T.t("no backup") : T.t("fora do backup")));
            g.add(row);
            if (picks && on && p != null && !p.isEmpty()) g.add(chosenList(x, p));
            if (!picks && expanded.contains(x.id)) {
                View parts = partsBelow(x);
                if (parts != null) g.add(parts);
            }
        }
        long f = files, b = bytes;
        TextView go = Ui.button(c, forAuto ? T.t("Escolher") : T.t("Fazer backup"), Ui.SUGGESTED, v -> {
            if (forAuto) chooseAuto();
            else if (f == 0 && off.containsAll(ids())) shell.toast(T.t("Escolha pelo menos um item"));
            else keyFirst();
        });
        TextView sum = Ui.text(c, T.t("Cerca de %s arquivos  ·  %s", grouped(String.valueOf(f)), Ui.size(b)), 14, Theme.dim());
        sum.setGravity(Gravity.CENTER);
        android.widget.ScrollView old = page.body.findViewWithTag("lista");
        int at = old == null ? 0 : old.getScrollY();
        android.widget.ScrollView sc = Ui.page(c, g, sum, go);
        sc.setTag("lista");
        sc.post(() -> sc.scrollTo(0, at));
        page.body(sc);
    }

    private List<String> ids() {
        List<String> l = new ArrayList<>();
        for (Item x : items) l.add(x.id);
        return l;
    }

    /** A tap on an item: the Gallery and Files open to choose; the others show their parts right below. */
    private void open(Item x) {
        List<String> now = parts.containsKey(x.id) ? parts.get(x.id) : new ArrayList<>();
        if ((x.id.equals("galeria") || x.id.equals("arquivos")) && mine()) {
            List<String> full = new ArrayList<>();
            for (String p : now) full.add(x.root + "/" + p);
            Pick pick = new Pick(full, T.t("Escolha para o backup"), chosen -> {
                List<String> rel = new ArrayList<>();
                for (String p : chosen) if (p.startsWith(x.root + "/")) rel.add(p.substring(x.root.length() + 1));
                if (rel.isEmpty()) {  // nothing chosen: out of the backup, not all of it
                    parts.remove(x.id);
                    off.add(x.id);
                } else {
                    parts.put(x.id, rel);
                    off.remove(x.id);
                }
                list();
            });
            shell.launch(x.id.equals("galeria") ? "gallery" : "files", pick);
            return;
        }
        if (x.id.equals("galeria") || x.id.equals("arquivos")) {
            shell.toast(T.t("Para escolher arquivos de outra conta, entre nela. Por ora vai tudo."));
            return;
        }
        if (expanded.remove(x.id)) {
            list();
            return;
        }
        if (x.id.equals(BROWSER) || x.id.equals("sistema") || found.containsKey(x.id)) {
            expanded.add(x.id);
            list();
            return;
        }
        Session.call(r -> {  // the files the app keeps, by name
            List<String[]> l = new ArrayList<>();
            List<String> d = new ArrayList<>();
            for (String[] y : r.rows(5))
                if (!y[0].startsWith(".")) {
                    l.add(new String[] {y[0], y[0]});
                    d.add(y[1].equals("d") ? T.t("Pasta") : Ui.size(num(y[2])));
                }
            if (l.isEmpty()) {
                shell.toast(T.t("Este aplicativo não guardou nada ainda."));
                return;
            }
            found.put(x.id, l.toArray(new String[0][]));
            foundDetails.put(x.id, d.toArray(new String[0]));
            expanded.add(x.id);
            list();
        }, "ls", x.root);
    }

    private String[][] whatOf(Item x) { return x.id.equals(BROWSER) ? VEU : x.id.equals("sistema") ? SYSTEM : found.get(x.id); }

    /** Below an item that is open: its parts, a square box and the name beside it; a tap anywhere on the row. */
    private View partsBelow(Item x) {
        String[][] what = whatOf(x);
        if (what == null || what.length == 0) return null;
        String[] details = foundDetails.get(x.id);
        List<String> now = parts.containsKey(x.id) ? parts.get(x.id) : new ArrayList<>();
        boolean[] on = new boolean[what.length], locked = new boolean[what.length];
        boolean every = true;
        for (int k = 0; k < what.length; k++) {
            locked[k] = what == SYSTEM && what[k][1].equals("contas") && !shell.isAdmin();  // the other accounts: administrators
            boolean in = now.isEmpty();
            for (int i = 1; i < what[k].length; i++) in |= now.contains(what[k][i]);
            on[k] = in && !off.contains(x.id) && !locked[k];
            if (!locked[k]) every &= on[k];
        }
        LinearLayout box = Ui.column(c);
        box.setPadding(Ui.dp(14), Ui.dp(2), Ui.dp(8), Ui.dp(8));
        box.setBackgroundColor((Theme.accent & 0xFFFFFF) | 0x0D000000);
        if (what.length > 1) {
            boolean full = every;
            TextView all = Ui.bold(Ui.text(c, full ? T.t("Remover tudo") : T.t("Selecionar tudo"), 14, Theme.accentText()));
            all.setPadding(Ui.dp(12), Ui.dp(10), Ui.dp(12), Ui.dp(6));
            all.setBackground(Ui.press(null, 10, Theme.accentText()));
            all.setOnClickListener(v -> {
                for (int k = 0; k < on.length; k++) on[k] = !full && !locked[k];
                setParts(x, what, on);
            });
            LinearLayout top = new LinearLayout(c);
            top.setGravity(Gravity.END);
            top.addView(all);
            box.addView(top, Ui.wide(0));
        }
        for (int k = 0; k < what.length; k++) {
            int n = k;
            String label = what == VEU || what == SYSTEM ? T.t(what[k][0]) : what[k][0];
            LinearLayout row = new LinearLayout(c);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setMinimumHeight(Ui.dp(48));
            row.setPadding(Ui.dp(10), Ui.dp(4), Ui.dp(10), Ui.dp(4));
            row.setBackground(Ui.press(null, 10, Theme.fg()));
            View box1 = Ui.checkBox(c, on[k], false);
            if (locked[k]) box1.setAlpha(0.4f);
            row.addView(box1);
            LinearLayout col = Ui.column(c);
            col.setPadding(Ui.dp(16), 0, 0, 0);
            col.addView(Ui.text(c, label, 15, locked[k] ? Theme.dim() : Theme.fg()));
            String d = details != null && k < details.length ? details[k] : what == SYSTEM ? systemHint(what[k][1]) : null;
            if (d != null && !d.isEmpty()) col.addView(Ui.text(c, d, 13, Theme.dim()));
            row.addView(col, new LinearLayout.LayoutParams(0, -2, 1));
            row.setContentDescription(on[k] ? T.t("Marcado: %s", label) : T.t("Desmarcado: %s", label));
            if (locked[k]) row.setEnabled(false);
            else row.setOnClickListener(v -> {
                on[n] = !on[n];
                setParts(x, what, on);
            });
            box.addView(row, Ui.wide(0));
        }
        return box;
    }

    private String systemHint(String part) {
        if (part.equals("contas")) return shell.isAdmin() ? T.t("Pede a senha de um administrador") : T.t("Só administradores");
        return null;
    }

    /** The boxes into parts and off: nothing marked leaves the item out, everything marked takes it whole. */
    private void setParts(Item x, String[][] what, boolean[] on) {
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
    }

    /** Under Gallery and Files: what was chosen, each with an X that takes it off the list. */
    private View chosenList(Item x, List<String> chosen) {
        LinearLayout box = Ui.column(c);
        box.setPadding(Ui.dp(14), Ui.dp(2), Ui.dp(4), Ui.dp(6));
        box.setBackgroundColor((Theme.accent & 0xFFFFFF) | 0x0D000000);
        for (String rel : new ArrayList<>(chosen)) {
            int slash = rel.lastIndexOf('/');
            String name = rel.substring(slash + 1), from = slash < 0 ? null : rel.substring(0, slash);
            for (int i = 0; from != null && i < 3; i++) {
                String[] disk = {"Download", "Midia", "Documentos"}, shown = {T.t("Download"), T.t("Mídia"), T.t("Documentos")};
                if (from.equals(disk[i]) || from.startsWith(disk[i] + "/")) from = shown[i] + from.substring(disk[i].length());
            }
            boolean folder = !name.contains(".");
            android.widget.ImageView remove = Ui.iconButton(c, R.drawable.ic_close, T.t("Tirar da lista: %s", name), Theme.dim(), v -> {
                List<String> p = parts.get(x.id);
                if (p != null) p.remove(rel);
                if (p == null || p.isEmpty()) {  // the last one out: the item is out, not all of it in
                    parts.remove(x.id);
                    off.add(x.id);
                }
                list();
            });
            LinearLayout row = Ui.row(c, folder ? R.drawable.ic_folder : R.drawable.ic_file, name, from, remove, null);
            row.setMinimumHeight(Ui.dp(48));
            box.addView(row, Ui.wide(0));
        }
        return box;
    }

    /** Contas (the other people of the phone) comes from the account files, which only an administrator reads; one's
     * own password (Conta) the system gives without one. */
    private boolean needsAdmin() {
        if (!mine()) return true;
        if (!shell.isAdmin() || off.contains("sistema") || items == null) return false;
        boolean has = false;
        for (Item x : items) has |= x.id.equals("sistema");
        List<String> p = parts.get("sistema");
        return has && (p == null || p.isEmpty() || p.contains("contas"));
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
            showKey(key, this::create, null);
        }, "run", "", BIN, "key");
    }

    private void showKey(String key, java.util.function.Consumer<String> then, Runnable cancelled) {
        Shell.Dialog[] d = new Shell.Dialog[1];
        LinearLayout box = Ui.column(c);
        // Copiar, in blue above the key
        TextView copy = link(T.t("Copiar"), Theme.accentText(), v -> {
            ClipboardManager cm = (ClipboardManager) c.getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm != null) cm.setPrimaryClip(ClipData.newPlainText(T.t("Chave de segurança"), key));
            shell.toast(T.t("Chave copiada"));
        });
        LinearLayout top = new LinearLayout(c);
        top.setGravity(Gravity.END);
        top.addView(copy);
        box.addView(top, Ui.wide(0));
        // the key on one line, without spaces: dragging shows the rest, and "…" says there is more to the right
        FrameLayout frame = new FrameLayout(c);
        frame.setBackground(Ui.round(Theme.button(), 12));
        android.widget.HorizontalScrollView scroll = new android.widget.HorizontalScrollView(c);
        scroll.setHorizontalScrollBarEnabled(false);
        TextView k = Ui.bold(Ui.text(c, key, 24, Theme.fg()));
        k.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        k.setSingleLine(true);
        k.setLetterSpacing(0.08f);
        k.setTextIsSelectable(true);
        k.setPadding(Ui.dp(14), Ui.dp(14), Ui.dp(28), Ui.dp(14));
        k.setContentDescription(T.t("Chave de segurança"));
        scroll.addView(k);
        frame.addView(scroll, new FrameLayout.LayoutParams(-1, -2));
        TextView more = Ui.bold(Ui.text(c, "…", 24, Theme.fg()));
        more.setGravity(Gravity.CENTER_VERTICAL | Gravity.END);
        more.setPadding(Ui.dp(18), 0, Ui.dp(12), 0);
        more.setBackground(new android.graphics.drawable.GradientDrawable(android.graphics.drawable.GradientDrawable.Orientation.LEFT_RIGHT,
                new int[] {Theme.button() & 0x00FFFFFF, Theme.button(), Theme.button()}));
        more.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        frame.addView(more, new FrameLayout.LayoutParams(-2, -1, Gravity.END));
        Runnable ends = () -> more.setVisibility(scroll.canScrollHorizontally(1) ? View.VISIBLE : View.GONE);
        scroll.setOnScrollChangeListener((v, x, y, ox, oy) -> ends.run());
        scroll.post(ends);
        box.addView(frame, Ui.wide(4));
        // Cancelar on the left, Prosseguir on the right
        LinearLayout buttons = new LinearLayout(c);
        TextView no = Ui.button(c, T.t("Cancelar"), Ui.FLAT, v -> {
            d[0].close();
            if (cancelled != null) cancelled.run();
        });
        TextView go = Ui.button(c, T.t("Prosseguir"), Ui.SUGGESTED, v -> {
            d[0].close();
            remember(key, then, cancelled);
        });
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1), rp = new LinearLayout.LayoutParams(0, -2, 1);
        rp.setMarginStart(Ui.dp(8));
        buttons.addView(no, lp);
        buttons.addView(go, rp);
        box.addView(buttons, Ui.wide(18));
        d[0] = shell.dialog(T.t("Sua chave de segurança"), T.t("Essa é sua chave de segurança, salve em um lugar seguro e não compartilhe com ninguém."), box);
    }

    /** After Prosseguir: without the key nothing comes back. Anotei a chave goes on. */
    private void remember(String key, java.util.function.Consumer<String> then, Runnable cancelled) {
        Shell.Dialog[] d = new Shell.Dialog[1];
        LinearLayout row = new LinearLayout(c);
        row.setGravity(Gravity.CENTER_VERTICAL);
        TextView no = link(T.t("Cancelar"), Theme.dim(), v -> {
            d[0].close();
            if (cancelled != null) cancelled.run();
        });
        TextView yes = link(T.t("Anotei a chave"), Theme.accentText(), v -> {
            d[0].close();
            then.accept(key);
        });
        no.setGravity(Gravity.CENTER);
        yes.setGravity(Gravity.CENTER);
        row.addView(no, new LinearLayout.LayoutParams(0, -2, 1));
        row.addView(yes, new LinearLayout.LayoutParams(0, -2, 1));
        d[0] = shell.dialog(T.t("Lembre-se"), T.t("Você não poderá recuperar sem essa chave de segurança!"), row);
    }

    private TextView link(String text, int color, View.OnClickListener l) {
        TextView t = Ui.bold(Ui.text(c, text, 15, color));
        t.setMinHeight(Ui.dp(48));
        t.setGravity(Gravity.CENTER_VERTICAL);
        t.setPadding(Ui.dp(12), Ui.dp(10), Ui.dp(12), Ui.dp(10));
        t.setBackground(Ui.press(null, 10, color));
        t.setOnClickListener(l);
        return t;
    }

    private void create(String key) {
        String when = new SimpleDateFormat("yyyy-MM-dd-HHmm", Locale.ROOT).format(new Date());
        String folder = shell.home() + "/Backup", file = folder + "/backup-" + account + "-" + when + ".sbk";
        cancelFile = file + ".cancelar";
        Progress p = new Progress(T.t("Fazendo backup"), T.t("Copiando…"));
        Session.call(m -> {
            String input = key + "\n" + selection();
            background(needsAdmin(), T.t("Fazer backup da conta %s", account), input, f -> {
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
        final TextView what, detail;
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
            // what is being worked on, on one line ("…" when it does not fit): a file, a setting
            detail = Ui.text(c, "", 14, Theme.dim());
            detail.setGravity(Gravity.CENTER);
            detail.setSingleLine(true);
            detail.setEllipsize(android.text.TextUtils.TruncateAt.END);
            detail.setVisibility(View.GONE);
            l.addView(detail, Ui.wide(6));
            if (cancelFile != null) l.addView(Ui.button(c, T.t("Cancelar"), Ui.FLAT, v -> {
                Session.call(null, "write", cancelFile, "1");
                what.setText(T.t("Cancelando…"));
            }), Ui.wide(28));
            page.body(Ui.page(c, l));
            shell.pin(BackupApp.this, PKG, first, -1);
        }

        void detail(String text) {
            detail.setText(text);
            detail.setVisibility(text == null || text.isEmpty() ? View.GONE : View.VISIBLE);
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
                Ui.button(c, T.t("Transferir para o Android ou pen drive"), Ui.SUGGESTED, v -> transfer(file)),
                Ui.button(c, T.t("Abrir pasta"), Ui.FLAT, v -> shell.launch("files", shell.home() + "/Backup")),
                Ui.button(c, T.t("Concluir"), Ui.FLAT, v -> home())));
        if (forRestore) {  // Restaurar o sistema: the backup goes out of Shield OS before everything is erased
            forRestore = false;
            transfer(file);
        }
    }

    /** Restaurar o sistema opened Backup: when the backup is done, Shield Transfer sends it out. */
    private boolean forRestore;

    @Override
    public void open(Object arg) {
        if ("restaurar".equals(String.valueOf(arg))) forRestore = true;
    }

    /** Shield Transfer with the file chosen, to send it to Android or an external drive. */
    private void transfer(String file) {
        shell.launch("transfer", file == null ? shell.home() + "/Backup" : "enviar:" + file);
    }

    // ---------------- putting back ----------------

    private boolean choosing;                                   // Restaurar dados: choosing backups to delete
    private final Set<String> marked = new LinkedHashSet<>();

    private void backups() {
        if (!shell.isAdmin()) {
            home();
            return;
        }
        page.title(T.t("Restaurar dados"), T.t("Conta: %s", account));
        page.onBack = () -> {
            if (choosing) {  // first out of choosing
                choosing = false;
                marked.clear();
                backups();
                return true;
            }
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
                choosing = false;
                marked.clear();
                page.body(Ui.page(c, Ui.status(c, R.drawable.ic_archive, T.t("Nenhum backup"), T.t("Os backups ficam na pasta Backup. Copie um arquivo .sbk para lá para restaurá-lo."))));
                return;
            }
            List<String> all = new ArrayList<>();
            for (String[] x : found) all.add(folder + "/" + x[0]);
            marked.retainAll(all);
            Ui.Group g = new Ui.Group(c, T.t("Backups na pasta Backup"), choosing ? null : T.t("Segure um backup para selecionar e excluir."));
            DateFormat df = DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT, T.locale());
            for (String[] x : found) {
                String path = folder + "/" + x[0];
                boolean on = marked.contains(path);
                View suffix = choosing ? Ui.checkBox(c, on, false) : Ui.icon(c, R.drawable.ic_next, Theme.dim(), 18);
                LinearLayout row = Ui.row(c, R.drawable.ic_archive, x[0], df.format(new Date(num(x[3]) * 1000)) + "  ·  " + Ui.size(num(x[2])), suffix, v -> {
                    if (!choosing) {
                        openBackup(path);
                        return;
                    }
                    if (!marked.remove(path)) marked.add(path);
                    backups();
                });
                row.setOnLongClickListener(v -> {
                    if (!choosing) {
                        choosing = true;
                        marked.add(path);
                        backups();
                    }
                    return true;
                });
                if (choosing) row.setContentDescription((on ? T.t("Marcado: %s", x[0]) : T.t("Desmarcado: %s", x[0])));
                g.add(row);
            }
            if (!choosing) {
                page.body(Ui.page(c, g));
                return;
            }
            // choosing: Cancelar and Selecionar tudo at the top, Excluir at the bottom
            LinearLayout top = new LinearLayout(c);
            top.setGravity(Gravity.CENTER_VERTICAL);
            top.addView(link(T.t("Cancelar"), Theme.accentText(), v -> {
                choosing = false;
                marked.clear();
                backups();
            }));
            TextView n = Ui.text(c, T.t("%s selecionados", marked.size()), 14, Theme.fg());
            n.setGravity(Gravity.CENTER);
            top.addView(n, new LinearLayout.LayoutParams(0, -2, 1));
            boolean every = marked.containsAll(all);
            top.addView(link(every ? T.t("Remover tudo") : T.t("Selecionar tudo"), Theme.accentText(), v -> {
                if (every) marked.clear();
                else marked.addAll(all);
                backups();
            }));
            TextView del = Ui.button(c, T.t("Excluir (%s)", marked.size()), Ui.DESTRUCTIVE, v -> {
                if (marked.isEmpty()) {
                    shell.toast(T.t("Escolha pelo menos um backup"));
                    return;
                }
                List<String> gone = new ArrayList<>(marked);
                shell.dialog(gone.size() == 1 ? T.t("Excluir 1 backup?") : T.t("Excluir %s backups?", gone.size()), T.t("Os arquivos são apagados de vez e não dá para desfazer."), null)
                        .button(T.t("Excluir"), Ui.DESTRUCTIVE, () -> forget(gone)).button(T.t("Cancelar"), Ui.FLAT, null);
            });
            page.body(Ui.page(c, top, g, del));
        }, "ls", folder);
    }

    /** Deletes backups of the Backup folder, and the keys this phone kept for them. */
    private void forget(List<String> files) {
        Object[] call = new Object[files.size() + 4];
        call[0] = "run";
        call[1] = "";
        call[2] = BIN;
        call[3] = "esquecer";
        for (int i = 0; i < files.size(); i++) call[4 + i] = files.get(i);
        Session.call(r -> {
            if (missing(r)) return;
            if (!r.ok()) shell.toast(T.t("Não foi possível excluir"));
            else shell.toast(files.size() == 1 ? T.t("Backup excluído") : T.t("%s backups excluídos", files.size()));
            choosing = false;
            marked.clear();
            backups();
        }, call);
    }

    /** A backup made or opened here opens with the key the system kept; otherwise (a reinstall, a reset, another
     * phone) the key is asked for. */
    /** A backup opens only with its key: it is asked every time (nothing keeps it on this phone). */
    private void openBackup(String file) {
        if (shell.isAdmin()) askKey(file);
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
            else if (f[0].equals("item") && f.length > 4 && (num(f[2]) > 0 || f[1].equals("sistema"))) in.add(new Item(f[1], num(f[2]), num(f[3]), f[4]));  // nothing in it: not offered
        }
        Set<String> want = new LinkedHashSet<>();
        for (Item x : in) if (!x.id.equals("sistema")) want.add(x.id);
        long secs = num(date);  // "data": seconds since 1970
        String origin = from, made = secs > 0 ? DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT, T.locale()).format(new Date(secs * 1000)) : date;
        Runnable[] draw = new Runnable[1];
        draw[0] = () -> {
            page.title(T.t("O que restaurar"), T.t("Backup de %s  ·  %s", origin, made));
            Ui.Group g = new Ui.Group(c, null, origin.equals(account) ? null : T.t("Este backup é da conta %s. Os dados vão para a conta %s.", origin, account));
            for (Item x : in) {
                boolean on = want.contains(x.id);
                String sub = T.t("%s arquivos  ·  %s", grouped(String.valueOf(x.files)), Ui.size(x.bytes));
                if (x.id.equals("sistema"))  // without an administrator, only what is the person's comes back
                    sub += "  ·  " + (shell.isAdmin() ? T.t("pede a senha de um administrador") : T.t("Privacidade, Contas e idioma do aparelho precisam de um administrador"));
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
                // only the title, and the buttons side by side: Cancelar on the left, Restaurar on the right
                Shell.Dialog[] d = new Shell.Dialog[1];
                LinearLayout buttons = new LinearLayout(c);
                TextView no = Ui.button(c, T.t("Cancelar"), Ui.FLAT, b -> d[0].close());
                TextView yes = Ui.button(c, T.t("Restaurar"), Ui.SUGGESTED, b -> {
                    d[0].close();
                    restore(file, key, want);
                });
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1), rp = new LinearLayout.LayoutParams(0, -2, 1);
                rp.setMarginStart(Ui.dp(8));
                buttons.addView(no, lp);
                buttons.addView(yes, rp);
                d[0] = shell.dialog(T.t("Restaurar agora?"), null, buttons);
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
        // an administrator puts back the whole system settings; anyone else, what is theirs (the command leaves the rest)
        background(!mine() || want.contains("sistema") && shell.isAdmin(), T.t("Restaurar dados na conta %s", account), input.toString(), f -> {
            if (f[0].equals("conferindo") && f.length > 2) {
                long done = num(f[1]), all = num(f[2]);
                p.set(T.t("Conferindo o backup… %s de %s", grouped(f[1]), grouped(f[2])), all == 0 ? 0 : (int) (done * 100 / all), done);
            } else if (f[0].equals("progresso") && f.length > 2) {
                long done = num(f[1]), all = num(f[2]);
                p.set(T.t("Pondo de volta… %s de %s", grouped(f[1]), grouped(f[2])), all == 0 ? 0 : (int) (done * 100 / all), done);
                if (f.length > 4) p.detail(name(f[3]) + "  ›  " + partName(f[3], f[4]));
            }
        }, f -> {
            shell.pin(this, PKG, null, -1);
            page.onBack = null;
            if (f[0].equals("ok")) {
                items = null;  // what there is changed
                // a restart applies everything: init puts back what is of the whole phone before the start animation ends
                Runnable shown = () -> {
                    page.title(T.t("Dados restaurados"), null);
                    page.body(Ui.status(c, R.drawable.ic_check, T.t("Dados restaurados"), T.t("%s arquivos voltaram para a conta %s.", grouped(f.length > 1 ? f[1] : "0"), account)));
                    shell.restartNeeded(T.t("É necessário reiniciar"), T.t("O sistema irá reiniciar para aplicar todas as alterações."));
                };
                if (want.contains("sistema") && mine()) applySettings(shown);  // appearance and region of the backup
                else shown.run();
            } else if (f.length > 1 && f[1].equals("chave")) {
                shell.dialog(T.t("Chave incorreta ou arquivo danificado"), T.t("Nada foi alterado. Confira a chave e tente de novo."), null).button(T.t("Fechar"), Ui.FLAT, null);
                backups();
            } else failed(f.length > 2 ? f[2] : T.t("Não foi possível restaurar"));
        }, "restore", file, account);
    }

    /** A file of the backup as the person knows it: a setting by its name, a file by its path. */
    private String partName(String item, String rel) {
        String[][] what = item.equals("sistema") ? SYSTEM : item.equals(BROWSER) ? VEU : null;
        if (what != null)
            for (String[] w : what)
                for (int i = 1; i < w.length; i++)
                    if (w[i].equals(rel) || w[i].endsWith("*") && rel.startsWith(w[i].substring(0, w[i].length() - 1))) return T.t(w[0]);
        if (item.equals("galeria") || item.equals("arquivos")) {
            String[] disk = {"Download/", "Midia/", "Documentos/"}, shown = {T.t("Download") + "/", T.t("Mídia") + "/", T.t("Documentos") + "/"};
            for (int i = 0; i < disk.length; i++) if (rel.startsWith(disk[i])) return shown[i] + rel.substring(disk[i].length());
        }
        return rel;
    }

    @Override
    public void closed() {
        job++;
        shell.pin(this, PKG, null, -1);
    }
}
