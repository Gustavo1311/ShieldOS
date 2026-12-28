package com.shield.app.ui.apps.mail;

import android.text.InputType;
import android.text.method.LinkMovementMethod;
import android.text.util.Linkify;
import android.view.Gravity;
import android.view.View;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ui.Media;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.text.DateFormat;
import java.util.ArrayList;
import java.util.Calendar;
import java.util.List;
import java.util.Locale;

/**
 * Email: real accounts (IMAP and SMTP) and the local mail between the accounts of Shield OS (name@shield).
 * The list stays on the left and the open email on the right when the screen is wide.
 */
public final class MailApp extends ShellApp {
    private Store store;
    private Page main;
    private LinearLayout list;
    private String acct = "", folder = "INBOX", folderLabel = "";  // acct "" = all inboxes
    private List<Store.Item> items = new ArrayList<>();
    private String query = "";
    private Object pending;  // email to open once loaded (from a notice)
    private boolean loading;

    public MailApp(Shell s) { super(s); }

    @Override
    public void start() {
        main = page(T.t("Email"));
        main.action(R.drawable.ic_settings, T.t("Ajustes"), v -> settings());
        main.action(R.drawable.ic_folder, T.t("Caixas"), v -> boxes());
        main.action(R.drawable.ic_search, T.t("Buscar"), v -> search());
        main.action(R.drawable.ic_update, T.t("Atualizar"), v -> refresh(true));
        main.action(R.drawable.ic_edit, T.t("Escrever"), v -> compose(null, null));
        list = Ui.column(c);
        ScrollView sv = new ScrollView(c);
        sv.addView(list);
        main.body(sv);
        push(main);
        status(R.drawable.ic_mail, T.t("Abrindo…"), null);
        Media.async(() -> {
            Store s = new Store(shell);
            s.load();
            Session.now("run", "", "mkdir", "-p", "--", s.mail);
            Session.now("run", "", "chmod", "700", s.mail);
            Media.ui(() -> {
                store = s;
                if (folderLabel.isEmpty()) folderLabel = T.t("Todas as caixas de entrada");
                refresh(true);
            });
        });
    }

    @Override
    public void open(Object arg) {
        if (!(arg instanceof String)) return;
        String a = (String) arg;
        if (a.equals("inbox")) {
            acct = "";
            folder = "INBOX";
            folderLabel = T.t("Todas as caixas de entrada");
            if (store != null) refresh(true);
            return;
        }
        String[] k = a.split("\u0001");
        if (k.length != 3) return;
        pending = a;
        acct = "";
        folder = "INBOX";
        folderLabel = T.t("Todas as caixas de entrada");
        if (store != null) refresh(true);
    }

    @Override
    public void resumed() {
        if (store != null && !loading) refresh(false);
    }

    private void status(int icon, String title, String body) {
        list.removeAllViews();
        View s = Ui.status(c, icon, title, body);
        list.addView(s, new LinearLayout.LayoutParams(-1, Ui.dp(360)));
    }

    // ---------- the list ----------

    private List<Account> shownAccounts() {
        List<Account> out = new ArrayList<>();
        for (Account a : store.accounts) if (acct.isEmpty() || a.id.equals(acct)) out.add(a);
        return out;
    }

    /** Shows what is kept at once and, with net, brings what is new. */
    private void refresh(boolean net) {
        if (store == null) return;
        main.title(T.t("Email"), folderLabel);
        loading = true;
        String a0 = acct, f0 = folder, q = query;
        Media.async(() -> {
            List<Store.Item> kept = new ArrayList<>();
            for (Account a : shownAccounts()) kept.addAll(store.index(a.id, a0.isEmpty() ? "INBOX" : f0, null));
            List<Store.Item> first = filter(Store.sorted(kept), q);
            Media.ui(() -> {
                if (!a0.equals(acct) || !f0.equals(folder)) return;
                items = first;
                show();
            });
            if (!net) {
                Media.ui(() -> loading = false);
                return;
            }
            List<Store.Item> all = new ArrayList<>();
            List<String> errors = new ArrayList<>();
            for (Account a : shownAccounts()) {
                try {
                    if (!q.isEmpty() && !a0.isEmpty()) all.addAll(store.search(a, f0, q));
                    else all.addAll(store.sync(a, a0.isEmpty() ? "INBOX" : f0));
                } catch (java.io.IOException | RuntimeException e) {
                    all.addAll(store.index(a.id, a0.isEmpty() ? "INBOX" : f0, null));
                    errors.add((a.local() ? a.label() : a.email) + ": " + Store.why(e));
                }
            }
            List<Store.Item> done = filter(Store.sorted(all), q);
            Media.ui(() -> {
                loading = false;
                if (!a0.equals(acct) || !f0.equals(folder)) return;
                items = done;
                show();
                if (!errors.isEmpty()) shell.toast(errors.get(0));
                if (pending != null) {
                    String k = (String) pending;
                    pending = null;
                    for (Store.Item it : items) if (it.key().equals(k)) read(it);
                }
            });
        });
    }

    private static List<Store.Item> filter(List<Store.Item> l, String q) {
        if (q.isEmpty()) return l;
        String s = q.toLowerCase(Locale.ROOT);
        List<Store.Item> out = new ArrayList<>();
        for (Store.Item it : l) if ((it.from + " " + it.to + " " + it.subject).toLowerCase(Locale.ROOT).contains(s)) out.add(it);
        return out;
    }

    private void show() {
        list.removeAllViews();
        if (!query.isEmpty()) {
            list.addView(Ui.row(c, R.drawable.ic_close, T.t("Busca: %s", query), T.t("Toque para limpar"), null, v -> {
                query = "";
                refresh(false);
            }));
        }
        if (items.isEmpty()) {
            View s = Ui.status(c, R.drawable.ic_mail, query.isEmpty() ? T.t("Nenhum email") : T.t("Nada encontrado"),
                    store.accounts.size() == 1 && query.isEmpty() ? T.t("Adicione uma conta de email em Ajustes, ou escreva para outra conta deste sistema (nome@shield).") : null);
            list.addView(s, new LinearLayout.LayoutParams(-1, Ui.dp(360)));
            return;
        }
        boolean sent = folder.equals("Enviados") || role().equals("sent");
        for (Store.Item it : items) list.addView(row(it, sent));
    }

    private String role() {
        if (acct.isEmpty()) return "inbox";
        Account a = store.account(acct);
        if (a == null) return "";
        for (Store.Folder f : foldersCached(a)) if (f.name.equals(folder)) return f.role;
        return "";
    }

    private final java.util.Map<String, List<Store.Folder>> folderCache = new java.util.HashMap<>();

    private List<Store.Folder> foldersCached(Account a) {
        List<Store.Folder> f = folderCache.get(a.id);
        return f == null ? new ArrayList<>() : f;
    }

    private View row(Store.Item it, boolean sent) {
        LinearLayout r = new LinearLayout(c);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setPadding(Ui.dp(12), Ui.dp(10), Ui.dp(14), Ui.dp(10));
        r.setBackground(Ui.press(null, 0, Theme.button()));
        View dot = new View(c);
        dot.setBackground(Ui.round(it.seen ? 0 : Theme.accent, 5));
        LinearLayout.LayoutParams dp = new LinearLayout.LayoutParams(Ui.dp(9), Ui.dp(9));
        dp.topMargin = Ui.dp(6);
        dp.rightMargin = Ui.dp(10);
        r.addView(dot, dp);
        LinearLayout col = Ui.column(c);
        LinearLayout top = new LinearLayout(c);
        String who = sent ? T.t("Para: %s", Mime.person(first(it.to))) : Mime.person(it.from);
        TextView name = Ui.text(c, who, 15, Theme.fg());
        if (!it.seen) Ui.bold(name);
        name.setSingleLine(true);
        name.setEllipsize(android.text.TextUtils.TruncateAt.END);
        top.addView(name, new LinearLayout.LayoutParams(0, -2, 1));
        if (it.attach) top.addView(Ui.icon(c, R.drawable.ic_attach, Theme.dim(), 16));
        TextView when = Ui.text(c, when(it.date), 12, Theme.dim());
        when.setPadding(Ui.dp(6), 0, 0, 0);
        top.addView(when);
        col.addView(top);
        TextView subj = Ui.text(c, it.subject.isEmpty() ? T.t("(sem assunto)") : it.subject, 14, it.seen ? Theme.dim() : Theme.fg());
        subj.setSingleLine(true);
        subj.setEllipsize(android.text.TextUtils.TruncateAt.END);
        col.addView(subj);
        if (acct.isEmpty() && store.accounts.size() > 1) {
            Account a = store.account(it.acct);
            col.addView(Ui.text(c, a == null ? it.acct : a.label(), 12, Theme.dim()));
        }
        r.addView(col, new LinearLayout.LayoutParams(0, -2, 1));
        r.setOnClickListener(v -> read(it));
        r.setOnLongClickListener(v -> {
            itemMenu(it);
            return true;
        });
        return r;
    }

    private static String first(String list) {
        List<String> a = Mime.addresses(list);
        return a.isEmpty() ? list : a.get(0);
    }

    private static String when(long t) {
        if (t <= 0) return "";
        Calendar now = Calendar.getInstance(), then = Calendar.getInstance();
        then.setTimeInMillis(t);
        if (now.get(Calendar.YEAR) == then.get(Calendar.YEAR) && now.get(Calendar.DAY_OF_YEAR) == then.get(Calendar.DAY_OF_YEAR))
            return DateFormat.getTimeInstance(DateFormat.SHORT).format(then.getTime());
        if (now.get(Calendar.YEAR) == then.get(Calendar.YEAR)) return android.text.format.DateFormat.format("d MMM", then).toString();
        return DateFormat.getDateInstance(DateFormat.SHORT).format(then.getTime());
    }

    private void itemMenu(Store.Item it) {
        shell.menu(it.subject.isEmpty() ? T.t("(sem assunto)") : it.subject,
                new String[] {T.t("Abrir"), it.seen ? T.t("Marcar como não lido") : T.t("Abrir e marcar como lido"), T.t("Apagar")},
                new int[] {R.drawable.ic_mail, R.drawable.ic_check, R.drawable.ic_trash},
                new Runnable[] {() -> read(it), () -> {
                    if (it.seen) unread(it, null);
                    else read(it);
                }, () -> delete(it, null)});
    }

    // ---------- boxes ----------

    private void boxes() {
        if (store == null) return;
        Page p = page(T.t("Caixas"));
        LinearLayout col = Ui.column(c);
        Ui.Group all = new Ui.Group(c, null, null);
        all.add(Ui.row(c, R.drawable.ic_mail, T.t("Todas as caixas de entrada"), null, null, v -> choose(p, "", "INBOX", T.t("Todas as caixas de entrada"))));
        col.addView(all, Ui.wide(10));
        for (Account a : store.accounts) {
            Ui.Group g = new Ui.Group(c, a.label(), null);
            List<Store.Folder> fs = new ArrayList<>();
            col.addView(g, Ui.wide(16));
            Media.async(() -> {
                List<Store.Folder> got = store.folders(a);
                Media.ui(() -> {
                    folderCache.put(a.id, got);
                    for (Store.Folder f : got) {
                        int icon = f.role.equals("inbox") ? R.drawable.ic_mail : f.role.equals("sent") ? R.drawable.ic_send
                                : f.role.equals("trash") ? R.drawable.ic_trash : f.role.equals("archive") ? R.drawable.ic_archive : R.drawable.ic_folder;
                        if (f.role.equals("drafts")) continue;  // the drafts are kept here (below)
                        fs.add(f);
                        g.add(Ui.row(c, icon, f.label, null, null, v -> choose(p, a.id, f.name, a.label() + " · " + f.label)));
                    }
                });
            });
        }
        Ui.Group d = new Ui.Group(c, null, null);
        d.add(Ui.nextRow(c, R.drawable.ic_edit, T.t("Rascunhos"), T.t("Emails que você começou a escrever"), v -> drafts()));
        col.addView(d, Ui.wide(16));
        p.body(Ui.page(c, col));
        push(p);
    }

    private void choose(Page boxes, String a, String f, String label) {
        acct = a;
        folder = f;
        folderLabel = label;
        query = "";
        pop();
        items = new ArrayList<>();
        status(R.drawable.ic_mail, T.t("Abrindo…"), null);
        refresh(true);
    }

    private void search() {
        if (store == null) return;
        shell.ask(T.t("Buscar emails"), acct.isEmpty() ? T.t("Procura nos emails guardados de todas as caixas de entrada.") : T.t("Procura nesta caixa, também no servidor."),
                T.t("Nome, endereço ou assunto"), query, false, T.t("Buscar"), q -> {
                    query = q.trim();
                    refresh(!query.isEmpty() && !acct.isEmpty());
                });
    }

    // ---------- reading ----------

    private void read(Store.Item it) {
        Page p = page(it.subject.isEmpty() ? T.t("(sem assunto)") : it.subject);
        p.body(Ui.status(c, R.drawable.ic_mail, T.t("Abrindo…"), null));
        detail(p);
        Media.async(() -> {
            try {
                Mime.Message m = store.open(it);
                Media.ui(() -> {
                    show(p, it, m);
                    if (!items.isEmpty()) show();
                });
            } catch (java.io.IOException | RuntimeException e) {
                Media.ui(() -> p.body(Ui.status(c, R.drawable.ic_mail, T.t("Não foi possível abrir"), Store.why(e))));
            }
        });
    }

    private void show(Page p, Store.Item it, Mime.Message m) {
        p.action(R.drawable.ic_trash, T.t("Apagar"), v -> delete(it, p));
        p.action(R.drawable.ic_forward, T.t("Encaminhar"), v -> compose(m, "fwd:" + it.acct));
        p.action(R.drawable.ic_reply, T.t("Responder"), v -> replyMenu(it, m));
        p.action(R.drawable.ic_more, T.t("Mais"), v -> shell.menu(null, new String[] {T.t("Marcar como não lido"), T.t("Responder a todos")},
                new int[] {R.drawable.ic_mail, R.drawable.ic_reply}, new Runnable[] {() -> unread(it, p), () -> compose(m, "all:" + it.acct)}));
        LinearLayout col = Ui.column(c);
        TextView subj = Ui.bold(Ui.text(c, m.subject.isEmpty() ? T.t("(sem assunto)") : m.subject, 19, Theme.fg()));
        subj.setTextIsSelectable(true);
        col.addView(subj);
        TextView from = Ui.text(c, T.t("De: %s", m.from), 14, Theme.fg());
        from.setTextIsSelectable(true);
        col.addView(from, Ui.wide(8));
        if (!m.to.isEmpty()) col.addView(Ui.text(c, T.t("Para: %s", m.to), 13, Theme.dim()), Ui.wide(2));
        if (!m.cc.isEmpty()) col.addView(Ui.text(c, T.t("Cópia: %s", m.cc), 13, Theme.dim()), Ui.wide(2));
        long t = Mime.time(m.date);
        if (t > 0) col.addView(Ui.text(c, DateFormat.getDateTimeInstance(DateFormat.LONG, DateFormat.SHORT).format(new java.util.Date(t)), 13, Theme.dim()), Ui.wide(2));
        if (!m.files.isEmpty()) {
            Ui.Group g = new Ui.Group(c, m.files.size() == 1 ? T.t("1 anexo") : T.t("%s anexos", String.valueOf(m.files.size())), null);
            for (Mime.Attachment a : m.files) {
                g.add(Ui.row(c, R.drawable.ic_attach, a.name, Ui.size(a.data.length), null, v -> shell.menu(a.name,
                        new String[] {T.t("Abrir"), T.t("Salvar em Download")}, new int[] {R.drawable.ic_file, R.drawable.ic_download},
                        new Runnable[] {() -> openAttachment(a), () -> saveAttachment(a)})));
            }
            col.addView(g, Ui.wide(14));
        }
        View line = new View(c);
        line.setBackgroundColor(Theme.line());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(-1, Math.max(1, Ui.dp(1)));
        lp.topMargin = Ui.dp(14);
        col.addView(line, lp);
        if (m.html) col.addView(Ui.text(c, T.t("Mostrado como texto: imagens e conteúdo de fora não são carregados."), 12, Theme.dim()), Ui.wide(10));
        TextView body = Ui.text(c, m.text, 15, Theme.fg());
        body.setTextIsSelectable(true);
        body.setLineSpacing(0, 1.15f);
        Linkify.addLinks(body, Linkify.WEB_URLS | Linkify.EMAIL_ADDRESSES);
        body.setMovementMethod(LinkMovementMethod.getInstance());
        body.setLinksClickable(false);  // links are shown, not opened: Shield OS has no browser here
        col.addView(body, Ui.wide(12));
        ScrollView sv = new ScrollView(c);
        col.setPadding(Ui.dp(18), Ui.dp(14), Ui.dp(18), Ui.dp(30));
        sv.addView(col);
        p.body(sv);
    }

    private void replyMenu(Store.Item it, Mime.Message m) {
        List<String> all = new ArrayList<>(Mime.addresses(m.to));
        all.addAll(Mime.addresses(m.cc));
        if (all.size() <= 1) compose(m, "re:" + it.acct);
        else shell.menu(null, new String[] {T.t("Responder"), T.t("Responder a todos")}, new int[] {R.drawable.ic_reply, R.drawable.ic_reply},
                new Runnable[] {() -> compose(m, "re:" + it.acct), () -> compose(m, "all:" + it.acct)});
    }

    private void unread(Store.Item it, Page p) {
        Media.async(() -> {
            try {
                store.markUnread(it);
                Media.ui(() -> {
                    if (p != null) pop();
                    show();
                });
            } catch (java.io.IOException e) {
                Media.ui(() -> shell.toast(Store.why(e)));
            }
        });
    }

    private void delete(Store.Item it, Page p) {
        Media.async(() -> {
            try {
                store.delete(it);
                Media.ui(() -> {
                    items.remove(it);
                    if (p != null) pop();
                    show();
                    shell.toast(it.folder.equals("Lixeira") || role().equals("trash") ? T.t("Email apagado") : T.t("Email movido para a Lixeira"));
                });
            } catch (java.io.IOException | RuntimeException e) {
                Media.ui(() -> shell.toast(Store.why(e)));
            }
        });
    }

    private void openAttachment(Mime.Attachment a) {
        Media.async(() -> {
            String d = store.dir + "/abertos";
            Session.now("run", "", "mkdir", "-p", "--", d);
            String p = d + "/" + a.name;
            boolean ok = Store.writeBytes(p, a.data);
            Media.ui(() -> {
                if (!ok) {
                    shell.toast(T.t("Não foi possível abrir o anexo"));
                    return;
                }
                String n = a.name.toLowerCase(Locale.ROOT);
                int kind = Media.kind(n);
                if (n.endsWith(".spi")) shell.launch("installer", p);
                else if (kind == Media.PHOTO) shell.launch("gallery", p);
                else if (kind == Media.VIDEO) shell.launch("video", p);
                else if (kind == Media.AUDIO) shell.launch("music", p);
                else if (a.type.startsWith("text/") || n.matches(".*\\.(txt|md|csv|log|json|xml|html?|sh|py|c|cpp|java)$")) shell.launch("editor", p);
                else shell.dialog(T.t("Nenhum aplicativo abre este arquivo"), T.t("Salve em Download para usar em outro lugar."), null)
                        .button(T.t("Salvar em Download"), Ui.SUGGESTED, () -> saveAttachment(a)).button(T.t("Fechar"), Ui.FLAT, null);
            });
        });
    }

    private void saveAttachment(Mime.Attachment a) {
        Media.async(() -> {
            String d = shell.home() + "/Download";
            Session.now("run", "", "mkdir", "-p", "--", d);
            String p = Media.unused(d, a.name);
            boolean ok = Store.writeBytes(p, a.data);
            Media.ui(() -> shell.toast(ok ? T.t("Salvo em %s", p.replace(shell.home() + "/", "")) : T.t("Não foi possível salvar o anexo")));
        });
    }

    // ---------- writing ----------

    /** how: null (new), "re:<acct>", "all:<acct>", "fwd:<acct>" or "draft". */
    private void compose(Mime.Message orig, String how) { compose(orig, how, null); }

    private void compose(Mime.Message orig, String how, Store.Draft draft) {
        if (store == null) return;
        Page p = page(T.t("Escrever"));
        Store.Draft d = draft != null ? draft : new Store.Draft();
        List<Mime.Attachment> files = new ArrayList<>();
        String fromId = draft != null ? draft.acct : how != null ? how.substring(how.indexOf(':') + 1) : acct.isEmpty() ? "" : acct;
        Account[] from = {store.account(fromId)};
        if (from[0] == null) from[0] = store.accounts.size() > 1 ? store.accounts.get(1) : store.accounts.get(0);
        EditText to = field(T.t("Para"), d.to), cc = field(T.t("Cópia (opcional)"), d.cc), subj = field(T.t("Assunto"), d.subject);
        to.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS);
        cc.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS);
        EditText body = Ui.entry(c, T.t("Escreva o email"), false);
        body.setSingleLine(false);
        body.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES);
        body.setGravity(Gravity.TOP | Gravity.START);
        body.setMinLines(8);
        String sig = store.settings.get("signature");
        if (orig != null && how != null && draft == null) {
            String kind = how.substring(0, how.indexOf(':'));
            long sentAt = Mime.time(orig.date);
            String when = sentAt > 0 ? DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT).format(new java.util.Date(sentAt)) : orig.date;
            String quoteHead = T.t("Em %s, %s escreveu:", when, orig.from);
            if (kind.equals("fwd")) {
                d.subject = orig.subject.matches("(?i)^(fwd?|enc):.*") ? orig.subject : "Fwd: " + orig.subject;
                d.text = "\n\n---------- " + T.t("Mensagem encaminhada") + " ----------\n" + T.t("De: %s", orig.from) + "\n" + T.t("Data: %s", orig.date) + "\n"
                        + T.t("Assunto: %s", orig.subject) + "\n" + T.t("Para: %s", orig.to) + "\n\n" + orig.text;
                files.addAll(orig.files);
            } else {
                d.subject = orig.subject.matches("(?i)^re:.*") ? orig.subject : "Re: " + orig.subject;
                String rt = orig.header("reply-to");
                d.to = rt.isEmpty() ? Mime.address(orig.from) : Mime.words(rt);
                if (kind.equals("all")) {
                    List<String> others = new ArrayList<>(Mime.addresses(orig.to));
                    others.addAll(Mime.addresses(orig.cc));
                    StringBuilder b = new StringBuilder();
                    for (String x : others) {
                        if (x.equalsIgnoreCase(from[0].email) || x.equalsIgnoreCase(Mime.address(d.to))) continue;
                        if (b.length() > 0) b.append(", ");
                        b.append(x);
                    }
                    d.cc = b.toString();
                }
                d.inReplyTo = orig.id;
                d.references = (orig.references + " " + orig.id).trim();
                StringBuilder q = new StringBuilder("\n\n").append(quoteHead).append('\n');
                for (String l : orig.text.split("\n")) q.append("> ").append(l).append('\n');
                d.text = q.toString();
            }
            to.setText(d.to);
            cc.setText(d.cc);
            subj.setText(d.subject);
        }
        String start = d.text;
        if (draft == null && sig != null && !sig.trim().isEmpty()) start = "\n\n-- \n" + sig.trim() + start;
        body.setText(start);
        body.setSelection(0);
        TextView fromView = Ui.text(c, "", 14, Theme.fg());
        Runnable showFrom = () -> fromView.setText(T.t("De: %s", from[0].local() ? from[0].email + "  ·  " + T.t("local") : from[0].email));
        showFrom.run();
        fromView.setPadding(Ui.dp(4), Ui.dp(10), Ui.dp(4), Ui.dp(10));
        fromView.setOnClickListener(v -> {
            String[] names = new String[store.accounts.size()];
            Runnable[] acts = new Runnable[names.length];
            for (int i = 0; i < names.length; i++) {
                Account a = store.accounts.get(i);
                names[i] = a.local() ? a.email + " (" + T.t("local") + ")" : a.email;
                acts[i] = () -> {
                    from[0] = a;
                    showFrom.run();
                };
            }
            shell.menu(T.t("Enviar de"), names, null, acts);
        });
        LinearLayout attached = Ui.column(c);
        Runnable[] showFiles = new Runnable[1];
        showFiles[0] = () -> {
            attached.removeAllViews();
            for (Mime.Attachment a : new ArrayList<>(files))
                attached.addView(Ui.row(c, R.drawable.ic_attach, a.name, Ui.size(a.data.length) + "  ·  " + T.t("toque para tirar"), null, v -> {
                    files.remove(a);
                    showFiles[0].run();
                }));
        };
        showFiles[0].run();
        LinearLayout col = Ui.column(c);
        col.setPadding(Ui.dp(14), Ui.dp(6), Ui.dp(14), Ui.dp(24));
        col.addView(fromView);
        col.addView(to, Ui.wide(4));
        col.addView(cc, Ui.wide(8));
        col.addView(subj, Ui.wide(8));
        col.addView(attached, Ui.wide(8));
        col.addView(body, Ui.wide(8));
        ScrollView sv = new ScrollView(c);
        sv.addView(col);
        p.body(sv);
        boolean[] sending = {false};
        Runnable fill = () -> {
            d.acct = from[0].id;
            d.to = to.getText().toString().trim();
            d.cc = cc.getText().toString().trim();
            d.subject = subj.getText().toString().trim();
            d.text = body.getText().toString();
        };
        p.action(R.drawable.ic_attach, T.t("Anexar"), v -> pickFile(shell.home(), (path, data) -> {
            Mime.Attachment a = new Mime.Attachment();
            a.name = path.substring(path.lastIndexOf('/') + 1);
            a.type = Mime.typeOf(a.name);
            a.data = data;
            files.add(a);
            showFiles[0].run();
        }));
        p.action(R.drawable.ic_send, T.t("Enviar"), v -> {
            if (sending[0]) return;
            fill.run();
            if (d.to.isEmpty()) {
                shell.toast(T.t("Escreva para quem vai o email."));
                return;
            }
            long total = 0;
            for (Mime.Attachment a : files) total += a.data.length;
            if (total > 20L * 1024 * 1024) {
                shell.toast(T.t("Os anexos passam de 20 MB: muitos servidores recusam."));
                return;
            }
            sending[0] = true;
            shell.hideKeyboard();
            shell.toast(T.t("Enviando…"));
            Account a = from[0];
            Media.async(() -> {
                try {
                    store.send(a, d.to, d.cc, d.subject, d.text, files, d.inReplyTo, d.references);
                    store.dropDraft(d);
                    Media.ui(() -> {
                        shell.toast(T.t("Email enviado"));
                        p.onBack = null;
                        pop();
                        refresh(false);
                    });
                } catch (java.io.IOException | RuntimeException e) {
                    Media.ui(() -> {
                        sending[0] = false;
                        shell.dialog(T.t("Email não enviado"), Store.why(e), null).button(T.t("Fechar"), Ui.FLAT, null);
                    });
                }
            });
        });
        String initial = start, initialTo = to.getText().toString(), initialSubj = subj.getText().toString();
        p.onBack = () -> {
            fill.run();
            boolean changed = !d.text.equals(initial) || !d.to.equals(initialTo) || !d.subject.equals(initialSubj) || draft != null;
            if (!changed || sending[0]) return false;
            shell.dialog(T.t("Guardar o rascunho?"), T.t("Você pode continuar depois em Caixas > Rascunhos."), null)
                    .button(T.t("Guardar"), Ui.SUGGESTED, () -> Media.async(() -> {
                        store.saveDraft(d);
                        Media.ui(() -> {
                            p.onBack = null;
                            pop();
                            shell.toast(T.t("Rascunho guardado"));
                        });
                    }))
                    .button(T.t("Descartar"), Ui.DESTRUCTIVE, () -> {
                        if (draft != null) Media.async(() -> store.dropDraft(d));
                        p.onBack = null;
                        pop();
                    })
                    .button(T.t("Continuar escrevendo"), Ui.FLAT, null);
            return true;
        };
        push(p);
        if (d.to.isEmpty()) to.requestFocus();
        else body.requestFocus();
    }

    private EditText field(String hint, String value) {
        EditText e = Ui.entry(c, hint, false);
        e.setText(value);
        return e;
    }

    private void drafts() {
        Page p = page(T.t("Rascunhos"));
        p.body(Ui.status(c, R.drawable.ic_edit, T.t("Abrindo…"), null));
        push(p);
        Media.async(() -> {
            List<Store.Draft> all = store.drafts();
            Media.ui(() -> {
                if (all.isEmpty()) {
                    p.body(Ui.status(c, R.drawable.ic_edit, T.t("Nenhum rascunho"), T.t("Ao sair de um email sem enviar, você pode guardá-lo aqui.")));
                    return;
                }
                Ui.Group g = new Ui.Group(c, null, null);
                for (Store.Draft d : all)
                    g.add(Ui.row(c, R.drawable.ic_edit, d.subject.isEmpty() ? T.t("(sem assunto)") : d.subject,
                            (d.to.isEmpty() ? T.t("sem destinatário") : d.to) + "  ·  " + when(d.date), null, v -> {
                                pop();
                                compose(null, null, d);
                            }));
                p.body(Ui.page(c, g));
            });
        });
    }

    /** Chooses a file of the personal folder to attach. */
    private void pickFile(String dir, java.util.function.BiConsumer<String, byte[]> chosen) {
        Page p = page(T.t("Anexar arquivo"));
        p.title(T.t("Anexar arquivo"), dir.equals(shell.home()) ? T.t("Pasta pessoal") : dir.replace(shell.home() + "/", ""));
        push(p);
        Media.async(() -> {
            Session.Result r = Session.now("ls", dir);
            Media.ui(() -> {
                Ui.Group g = new Ui.Group(c, null, null);
                int n = 0;
                if (r.ok()) {
                    List<String[]> rows = r.rows(5);
                    rows.sort((x, y) -> x[1].equals(y[1]) ? x[0].compareToIgnoreCase(y[0]) : x[1].equals("d") ? -1 : 1);
                    for (String[] f : rows) {
                        if (f[0].startsWith(".")) continue;
                        String path = dir + "/" + f[0];
                        n++;
                        if (f[1].equals("d")) g.add(Ui.nextRow(c, R.drawable.ic_folder, f[0], null, v -> {
                            pop();
                            pickFile(path, chosen);
                        }));
                        else if (f[1].equals("f")) g.add(Ui.row(c, R.drawable.ic_file, f[0], Ui.size(Imap.num(f[2])), null, v -> {
                            if (Imap.num(f[2]) > 20L * 1024 * 1024) {
                                shell.toast(T.t("Arquivo grande demais para email (mais de 20 MB)."));
                                return;
                            }
                            Media.async(() -> {
                                byte[] data = Store.readBytes(path);
                                Media.ui(() -> {
                                    if (data == null) {
                                        shell.toast(T.t("Não foi possível ler o arquivo"));
                                        return;
                                    }
                                    pop();
                                    chosen.accept(path, data);
                                });
                            });
                        }));
                    }
                }
                LinearLayout col = Ui.column(c);
                if (!dir.equals(shell.home())) {
                    Ui.Group up = new Ui.Group(c, null, null);
                    up.add(Ui.row(c, R.drawable.ic_back, T.t("Pasta acima"), null, null, v -> {
                        pop();
                        pickFile(dir.substring(0, dir.lastIndexOf('/')), chosen);
                    }));
                    col.addView(up);
                }
                if (n == 0) col.addView(Ui.text(c, T.t("Pasta vazia"), 14, Theme.dim()), Ui.wide(16));
                else col.addView(g, Ui.wide(10));
                p.body(Ui.page(c, col));
            });
        });
    }

    // ---------- settings ----------

    private void settings() {
        if (store == null) return;
        Page p = page(T.t("Ajustes do Email"));
        Ui.Group accts = new Ui.Group(c, T.t("Contas"), null);
        for (Account a : store.accounts) {
            if (a.local()) accts.add(Ui.row(c, R.drawable.ic_shield, a.email, T.t("Email entre as contas deste sistema"), null, null));
            else accts.add(Ui.nextRow(c, R.drawable.ic_mail, a.email, a.imapHost, v -> editAccount(a)));
        }
        accts.add(Ui.nextRow(c, R.drawable.ic_plus, T.t("Adicionar conta"), T.t("Gmail, Outlook, Yahoo, iCloud ou outro provedor"), v -> addAccount()));
        Ui.Group opts = new Ui.Group(c, T.t("Opções"), null);
        String sig = store.settings.get("signature");
        opts.add(Ui.nextRow(c, R.drawable.ic_edit, T.t("Assinatura"), sig == null || sig.trim().isEmpty() ? T.t("Nenhuma") : sig.trim().split("\n")[0], v ->
                shell.ask(T.t("Assinatura"), T.t("Vai no fim de cada email novo."), T.t("Seu nome"), sig == null ? "" : sig, false, T.t("Salvar"), s -> {
                    store.settings.put("signature", s);
                    Media.async(() -> store.saveSettings());
                    pop();
                    settings();
                })));
        String[] mins = {"5", "15", "30", "60", "0"};
        String[] names = {T.t("A cada 5 minutos"), T.t("A cada 15 minutos"), T.t("A cada 30 minutos"), T.t("A cada hora"), T.t("Nunca")};
        String cur = store.settings.get("interval");
        String curName = names[1];
        for (int i = 0; i < mins.length; i++) if (mins[i].equals(cur)) curName = names[i];
        opts.add(Ui.nextRow(c, R.drawable.ic_timer, T.t("Procurar emails novos"), curName, v -> {
            Runnable[] acts = new Runnable[mins.length];
            for (int i = 0; i < mins.length; i++) {
                String m = mins[i];
                acts[i] = () -> {
                    store.settings.put("interval", m);
                    Media.async(() -> store.saveSettings());
                    pop();
                    settings();
                };
            }
            shell.menu(T.t("Procurar emails novos"), names, null, acts);
        }));
        TextView note = Ui.text(c, T.t("As contas locais procuram a cada minuto. Os avisos podem ser desligados em Configurações > Notificações."), 13, Theme.dim());
        note.setPadding(Ui.dp(4), 0, Ui.dp(4), 0);
        p.body(Ui.page(c, accts, opts, note));
        push(p);
    }

    private void addAccount() {
        Account.Provider[] ps = Account.providers();
        String[] names = new String[ps.length + 2];
        Runnable[] acts = new Runnable[names.length];
        for (int i = 0; i < ps.length; i++) {
            Account.Provider pr = ps[i];
            names[i] = pr.name;
            if (pr.name.equals("Gmail"))  // in the page of Google (in Véu), or with an app password
                acts[i] = () -> shell.menu("Gmail", new String[] {T.t("Entrar com o Google"), T.t("Usar senha de app")}, null,
                        new Runnable[] {() -> googleLogin(null), () -> accountForm(null, pr)});
            else acts[i] = () -> accountForm(null, pr);
        }
        names[ps.length] = "Outlook / Hotmail";
        acts[ps.length] = () -> microsoftLogin(null);
        names[ps.length + 1] = T.t("Outro provedor");
        acts[ps.length + 1] = () -> accountForm(null, null);
        shell.menu(T.t("Adicionar conta"), names, null, acts);
    }

    private void editAccount(Account a) {
        boolean page = !a.oauth.isEmpty();  // entered in the page of the provider: no password to edit
        shell.menu(a.email, new String[] {page ? T.t("Entrar de novo") : T.t("Editar"), T.t("Remover conta")}, new int[] {R.drawable.ic_edit, R.drawable.ic_trash}, new Runnable[] {
            () -> {
                if (!page) accountForm(a, null);
                else if (a.oauth.equals(OAuth.MICROSOFT)) microsoftLogin(a);
                else googleLogin(a);
            },
            () -> shell.dialog(T.t("Remover %s?", a.email), T.t("Os emails guardados neste aparelho são apagados. No servidor, nada muda."), null)
                    .button(T.t("Remover"), Ui.DESTRUCTIVE, () -> Media.async(() -> {
                        store.removeAccount(a);
                        Media.ui(() -> {
                            if (acct.equals(a.id)) {
                                acct = "";
                                folder = "INBOX";
                                folderLabel = T.t("Todas as caixas de entrada");
                            }
                            pop();
                            settings();
                            refresh(false);
                        });
                    }))
                    .button(T.t("Cancelar"), Ui.FLAT, null)});
    }

    private void accountForm(Account edit, Account.Provider pr) {
        Page p = page(edit != null ? edit.email : pr != null ? pr.name : T.t("Outro provedor"));
        boolean custom = pr == null;
        EditText name = field(T.t("Seu nome"), edit != null ? edit.name : "");
        EditText email = field(T.t("Endereço de email"), edit != null ? edit.email : "");
        email.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_EMAIL_ADDRESS);
        EditText pass = Ui.entry(c, edit != null ? T.t("Senha (deixe em branco para manter)") : pr != null ? T.t("Senha de app") : T.t("Senha"), true);
        EditText login = field(T.t("Usuário (se for diferente do email)"), edit != null ? edit.login : "");
        EditText imap = field(T.t("Servidor IMAP"), edit != null ? edit.imapHost : "");
        EditText imapPort = field(T.t("Porta IMAP"), edit != null ? String.valueOf(edit.imapPort) : "993");
        EditText smtp = field(T.t("Servidor SMTP"), edit != null ? edit.smtpHost : "");
        EditText smtpPort = field(T.t("Porta SMTP"), edit != null ? String.valueOf(edit.smtpPort) : "465");
        imapPort.setInputType(InputType.TYPE_CLASS_NUMBER);
        smtpPort.setInputType(InputType.TYPE_CLASS_NUMBER);
        LinearLayout col = Ui.column(c);
        if (pr != null) {
            TextView help = Ui.text(c, pr.help, 14, Theme.dim());
            col.addView(help);
        }
        col.addView(name, Ui.wide(12));
        col.addView(email, Ui.wide(8));
        col.addView(pass, Ui.wide(8));
        if (custom) {
            TextView t = Ui.bold(Ui.text(c, T.t("Servidores"), 15, Theme.fg()));
            col.addView(t, Ui.wide(18));
            col.addView(Ui.text(c, T.t("Portas 993 e 465 usam TLS; 143 e 587 usam STARTTLS. Conexões sem criptografia não são aceitas."), 13, Theme.dim()), Ui.wide(4));
            col.addView(login, Ui.wide(8));
            col.addView(imap, Ui.wide(8));
            col.addView(imapPort, Ui.wide(8));
            col.addView(smtp, Ui.wide(8));
            col.addView(smtpPort, Ui.wide(8));
        }
        TextView save = Ui.button(c, edit != null ? T.t("Salvar") : T.t("Entrar"), Ui.SUGGESTED, null);
        col.addView(save, Ui.wide(18));
        TextView privacy = Ui.text(c, T.t("A senha fica cifrada neste aparelho com uma chave do Android, e só vai para o servidor da conta."), 12, Theme.dim());
        col.addView(privacy, Ui.wide(10));
        save.setOnClickListener(v -> {
            String em = email.getText().toString().trim();
            String pw = pass.getText().toString();
            if (!em.matches("[^@\\s]+@[^@\\s]+\\.[^@\\s]+")) {
                shell.toast(T.t("Escreva um endereço de email válido."));
                return;
            }
            if (edit == null && pw.isEmpty()) {
                shell.toast(T.t("Escreva a senha."));
                return;
            }
            Account a = new Account();
            a.id = edit != null ? edit.id : store.newId(em);
            a.name = name.getText().toString().trim();
            a.email = em;
            a.secret = edit != null ? edit.secret : "";
            if (pr != null) {
                a.imapHost = pr.imap;
                a.imapPort = pr.imapPort;
                a.imapSecurity = pr.imapSec;
                a.smtpHost = pr.smtp;
                a.smtpPort = pr.smtpPort;
                a.smtpSecurity = pr.smtpSec;
            } else {
                a.login = login.getText().toString().trim();
                a.imapHost = imap.getText().toString().trim();
                a.smtpHost = smtp.getText().toString().trim();
                a.imapPort = (int) Imap.num(imapPort.getText().toString());
                a.smtpPort = (int) Imap.num(smtpPort.getText().toString());
                if (a.imapHost.isEmpty() || a.smtpHost.isEmpty() || a.imapPort <= 0 || a.smtpPort <= 0) {
                    shell.toast(T.t("Preencha os servidores e as portas."));
                    return;
                }
                a.imapSecurity = security(a.imapHost, a.imapPort, 993, 143);
                a.smtpSecurity = security(a.smtpHost, a.smtpPort, 465, 587);
            }
            save.setEnabled(false);
            save.setText(T.t("Conferindo…"));
            shell.hideKeyboard();
            Media.async(() -> {
                try {
                    if (!pw.isEmpty()) a.password(pw);
                    store.test(a);
                    if (edit != null) store.accounts.remove(edit);
                    store.accounts.add(a);
                    store.saveAccounts();
                    Media.ui(() -> {
                        shell.toast(T.t("Conta %s pronta", a.email));
                        pop();
                        pop();
                        settings();
                        refresh(true);
                    });
                } catch (java.io.IOException | RuntimeException e) {
                    Media.ui(() -> {
                        save.setEnabled(true);
                        save.setText(edit != null ? T.t("Salvar") : T.t("Entrar"));
                        shell.dialog(T.t("Não foi possível entrar"), Store.why(e), null).button(T.t("Fechar"), Ui.FLAT, null);
                    });
                }
            });
        });
        ScrollView sv = Ui.page(c, col);
        p.body(sv);
        push(p);
    }

    // ---------- login in the page of the provider (Outlook, Gmail) ----------

    private static Account.Provider gmail() {
        for (Account.Provider pr : Account.providers()) if (pr.name.equals("Gmail")) return pr;
        return null;
    }

    /** Outlook: the page of Microsoft inside Email (an Android WebView), with JavaScript only in it. */
    private void microsoftLogin(Account old) {
        OAuth o = OAuth.of(OAuth.MICROSOFT);
        if (o == null) {
            shell.dialog(T.t("Login com a Microsoft não configurado"), T.t("Um administrador precisa pôr o ID do app em %s.", OAuth.CONF), null)
                    .button(T.t("Fechar"), Ui.FLAT, null);
            return;
        }
        Page p = page(T.t("Entrar com a Microsoft"));
        android.webkit.WebView w = new android.webkit.WebView(c);
        android.webkit.WebSettings ws = w.getSettings();
        ws.setJavaScriptEnabled(true);
        ws.setDomStorageEnabled(true);
        ws.setAllowFileAccess(false);
        ws.setAllowContentAccess(false);
        w.setContentDescription(T.t("Entrar com a Microsoft"));
        boolean[] gone = {false};
        Runnable clean = () -> {  // nothing of the page stays: cookies and storage go with it
            if (gone[0]) return;
            gone[0] = true;
            w.stopLoading();
            android.webkit.CookieManager.getInstance().removeAllCookies(null);
            android.webkit.WebStorage.getInstance().deleteAllData();
            w.destroy();
        };
        w.setWebViewClient(new android.webkit.WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(android.webkit.WebView v, android.webkit.WebResourceRequest r) { return caught(r.getUrl().toString()); }

            @Override
            public void onPageStarted(android.webkit.WebView v, String url, android.graphics.Bitmap icon) { caught(url); }

            private boolean caught(String url) {
                if (gone[0] || url == null || !url.startsWith(OAuth.MS_BACK)) return false;
                pop();
                clean.run();
                finishLogin(o, url, old);
                return true;
            }
        });
        p.onBack = () -> {
            if (!gone[0] && w.canGoBack()) {
                w.goBack();
                return true;
            }
            clean.run();
            return false;
        };
        p.body(w);
        push(p);
        w.loadUrl(o.url(OAuth.MS_BACK));
    }

    /** Gmail: the page of Google in Véu, with full JavaScript only in that window; it comes back here at the end. */
    private void googleLogin(Account old) {
        OAuth o = OAuth.of(OAuth.GOOGLE);
        Account.Provider pr = gmail();
        if (o == null) {
            shell.dialog(T.t("Login com o Google não configurado"), T.t("Um administrador precisa pôr o ID do app em %s.", OAuth.CONF), null)
                    .button(T.t("Usar senha de app"), Ui.SUGGESTED, () -> accountForm(null, pr)).button(T.t("Fechar"), Ui.FLAT, null);
            return;
        }
        String back = "http://127.0.0.1:" + (20000 + new java.security.SecureRandom().nextInt(40000)) + "/";
        shell.openLogin(o.url(back), back, to -> {
            shell.toast(T.t("JavaScript do Véu desligado de novo"));
            if (to == null) {
                shell.dialog(T.t("Login cancelado"), T.t("JavaScript do Véu desligado de novo") + ". " + T.t("Se o Google não deixou entrar pelo Véu, use uma senha de app."), null)
                        .button(T.t("Usar senha de app"), Ui.SUGGESTED, () -> accountForm(null, pr)).button(T.t("Fechar"), Ui.FLAT, null);
                return;
            }
            finishLogin(o, to, old);
        });
    }

    /** The code the page gave back: the tokens, the account tested and kept. */
    private void finishLogin(OAuth o, String url, Account old) {
        shell.toast(T.t("Conferindo…"));
        Media.async(() -> {
            try {
                OAuth.Tokens t = o.finish(url);
                String em = !t.email.isEmpty() ? t.email : old != null ? old.email : "";
                if (em.isEmpty()) throw new java.io.IOException(T.t("O provedor não informou o endereço de email."));
                Account same = old;
                for (Account x : store.accounts) if (same == null && !x.local() && x.email.equalsIgnoreCase(em)) same = x;
                Account a = new Account();
                a.id = same != null ? same.id : store.newId(em);
                a.name = same != null ? same.name : "";
                a.email = em;
                a.oauth = o.kind;
                OAuth.servers(a);
                a.password(t.refresh);
                OAuth.keep(a, t);
                store.test(a);
                if (same != null) store.accounts.remove(same);
                store.accounts.add(a);
                store.saveAccounts();
                Media.ui(() -> {
                    shell.toast(T.t("Conta %s pronta", a.email));
                    pop();
                    settings();
                    refresh(true);
                });
            } catch (java.io.IOException | RuntimeException e) {
                Media.ui(() -> shell.dialog(T.t("Não foi possível entrar"), Store.why(e), null).button(T.t("Fechar"), Ui.FLAT, null));
            }
        });
    }

    /** TLS from the start on the usual secure ports; STARTTLS on the others. Without TLS only for the test server of the debug build. */
    private String security(String host, int port, int tls, int starttls) {
        if (store.debug && host.startsWith("10.0.2.2")) return "none";
        return port == tls ? "ssl" : port == starttls ? "starttls" : port == 993 || port == 465 ? "ssl" : "starttls";
    }

    @Override
    public void closed() {
        if (store == null) return;
        // what was opened from attachments stays out of the way
        Media.async(() -> Session.now("run", "", "rm", "-rf", "--", store.dir + "/abertos"));
    }
}
