package com.shield.app.ui.apps.mail;

import android.content.pm.ApplicationInfo;
import android.os.ParcelFileDescriptor;

import com.shield.app.ui.Net;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Where the emails are kept and how they arrive. Each account has a folder in ~/.mail/<account>/ with
 * the list of its folders and, for each one, an index with the headers of the last 200 messages and the
 * messages already opened (<uid>.eml), for reading without network. Everything here blocks: call it
 * outside the screen thread.
 */
final class Store {
    static final String PKG = "app-mail";
    static final int KEEP = 200;

    final Shell shell;
    final String dir, mail, user;
    final boolean debug;
    List<Account> accounts = new ArrayList<>();
    final Map<String, String> settings = new LinkedHashMap<>();

    Store(Shell s) {
        shell = s;
        user = s.user();
        dir = s.dataDir(PKG);
        mail = s.home() + "/.mail";
        debug = (s.getContext().getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
        Account.owner = user;
    }

    static final class Item {
        String acct = "", folder = "", from = "", to = "", subject = "", msgId = "";
        long uid, date;
        boolean seen, attach, answered;

        String key() { return acct + "\u0001" + folder + "\u0001" + uid; }
    }

    static final class Folder {
        String name, role, label;

        Folder(String n, String r) {
            name = n;
            role = r;
            label = label(n, r);
        }

        static String label(String n, String r) {
            switch (r) {
                case "inbox": return T.t("Entrada");
                case "sent": return T.t("Enviados");
                case "drafts": return T.t("Rascunhos");
                case "trash": return T.t("Lixeira");
                case "junk": return T.t("Spam");
                case "archive": return T.t("Arquivo");
                default: return n;
            }
        }
    }

    // ---------- settings and accounts ----------

    void load() {
        settings.clear();
        settings.put("interval", "15");
        settings.put("signature", "");
        for (String l : Session.now("read", dir + "/settings").text().split("\n")) {
            int eq = l.indexOf('=');
            if (eq > 0) settings.put(l.substring(0, eq), l.substring(eq + 1).replace("\\n", "\n"));
        }
        accounts = Account.load(dir);
        Account local = new Account();
        local.id = Account.LOCAL;
        local.name = user;
        local.email = user + "@shield";
        accounts.add(0, local);
    }

    void saveSettings() {
        StringBuilder b = new StringBuilder();
        for (Map.Entry<String, String> e : settings.entrySet()) b.append(e.getKey()).append('=').append(e.getValue().replace("\n", "\\n")).append('\n');
        Session.now("write", dir + "/settings", b.toString());
    }

    void saveAccounts() { Account.save(dir, accounts); }

    { OAuth.saver = a -> saveAccounts(); }  // a new refresh token of the provider is kept at once

    Account account(String id) {
        for (Account a : accounts) if (a.id.equals(id)) return a;
        return null;
    }

    String newId(String email) {
        String base = email.toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9._-]", "_");
        String id = base;
        for (int n = 2; account(id) != null || id.equals(Account.LOCAL); n++) id = base + "-" + n;
        return id;
    }

    void removeAccount(Account a) {
        accounts.remove(a);
        saveAccounts();
        Session.now("run", "", "rm", "-rf", "--", mail + "/" + a.id);
    }

    // ---------- files ----------

    static byte[] readBytes(String p) {
        try (InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(Session.open(p, false))) {
            ByteArrayOutputStream o = new ByteArrayOutputStream();
            byte[] b = new byte[65536];
            int n;
            while ((n = in.read(b)) > 0) o.write(b, 0, n);
            return o.toByteArray();
        } catch (IOException e) {
            return null;
        }
    }

    static boolean writeBytes(String p, byte[] data) {
        Session.now("run", "", "mkdir", "-p", "--", p.substring(0, p.lastIndexOf('/')));
        try (OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(Session.open(p, true))) {
            out.write(data);
            return true;
        } catch (IOException e) {
            return false;
        }
    }

    private String folderDir(String acct, String folder) {
        String safe = folder.replaceAll("[^A-Za-z0-9._-]", "_");
        return mail + "/" + acct + "/" + safe + "-" + Integer.toHexString(folder.hashCode());
    }

    private static String clean(String s) { return s == null ? "" : s.replace('\t', ' ').replace('\n', ' ').replace('\r', ' '); }

    /** The index of a folder: "v <uidvalidity>" and one line per message. */
    List<Item> index(String acct, String folder, long[] validity) {
        List<Item> out = new ArrayList<>();
        for (String l : Session.now("read", folderDir(acct, folder) + "/index").text().split("\n")) {
            if (l.startsWith("v ")) {
                if (validity != null) validity[0] = Imap.num(l.substring(2));
                continue;
            }
            String[] f = l.split("\t", -1);
            if (f.length < 9) continue;
            Item it = new Item();
            it.acct = acct;
            it.folder = folder;
            it.uid = Imap.num(f[0]);
            it.seen = f[1].contains("s");
            it.answered = f[1].contains("a");
            it.attach = f[1].contains("f");
            it.date = Imap.num(f[2]);
            it.from = f[3];
            it.to = f[4];
            it.subject = f[5];
            it.msgId = f[6];
            out.add(it);
        }
        return out;
    }

    void saveIndex(String acct, String folder, long validity, List<Item> items) {
        StringBuilder b = new StringBuilder("v ").append(validity).append('\n');
        for (Item it : items) {
            b.append(it.uid).append('\t').append(it.seen ? "s" : "").append(it.answered ? "a" : "").append(it.attach ? "f" : "").append('\t')
                    .append(it.date).append('\t').append(clean(it.from)).append('\t').append(clean(it.to)).append('\t').append(clean(it.subject)).append('\t')
                    .append(clean(it.msgId)).append("\t\t\n");
        }
        String d = folderDir(acct, folder);
        Session.now("run", "", "mkdir", "-p", "--", d);
        Session.now("write", d + "/index", b.toString());
    }

    List<Folder> folders(Account a) {
        List<Folder> out = new ArrayList<>();
        if (a.local()) {
            out.add(new Folder("INBOX", "inbox"));
            out.add(new Folder("Enviados", "sent"));
            out.add(new Folder("Lixeira", "trash"));
            return out;
        }
        for (String l : Session.now("read", mail + "/" + a.id + "/folders").text().split("\n")) {
            String[] f = l.split("\t");
            if (f.length >= 2) out.add(new Folder(f[0], f[1]));
        }
        if (out.isEmpty()) out.add(new Folder("INBOX", "inbox"));
        return out;
    }

    Folder role(Account a, String role) {
        for (Folder f : folders(a)) if (f.role.equals(role)) return f;
        return null;
    }

    // ---------- network ----------

    Imap connect(Account a) throws IOException {
        check(a.imapHost, a.imapSecurity);
        Imap m = Imap.open(a.imapHost, a.imapPort, a.imapSecurity);
        try {
            if (a.oauth.isEmpty()) m.login(a.user(), a.password());
            else {
                try {
                    m.loginOAuth(a.user(), OAuth.access(a));
                } catch (Imap.Auth e) {  // the token may have just expired: a new one, once
                    m.close();
                    OAuth.drop(a);
                    m = Imap.open(a.imapHost, a.imapPort, a.imapSecurity);
                    m.loginOAuth(a.user(), OAuth.access(a));
                }
            }
        } catch (IOException e) {
            m.close();
            throw e;
        }
        return m;
    }

    private void check(String host, String security) throws IOException {
        String why = Net.refused(host, PKG);
        if (why != null) throw new Refused(why);
        if (security.equals("none") && !debug) throw new Refused(T.t("Conexão sem criptografia não é permitida."));
    }

    /** Network blocked by Shield OS: a message for people. */
    static final class Refused extends IOException {
        Refused(String m) { super(m); }
    }

    /** A clear message for an error of the network or of the server. */
    static String why(Exception e) {
        if (e instanceof Refused) return e.getMessage();
        if (e instanceof OAuth.Expired) return T.t("Entre de novo na conta.");
        if (e instanceof Imap.Auth) return T.t("Usuário ou senha recusados pelo servidor. Confira a senha de app.");
        if (e instanceof java.net.UnknownHostException) return T.t("Servidor não encontrado. Confira o endereço e a internet.");
        if (e instanceof java.net.SocketTimeoutException) return T.t("O servidor demorou demais para responder.");
        if (e instanceof java.net.ConnectException) return T.t("Não foi possível conectar ao servidor.");
        if (e instanceof javax.net.ssl.SSLException) return T.t("Conexão segura recusada: o certificado do servidor não é válido.");
        String m = e.getMessage();
        return m == null || m.isEmpty() ? e.getClass().getSimpleName() : m;
    }

    /** Tries an account before keeping it: logs in to IMAP and lists the folders. */
    void test(Account a) throws IOException {
        try (Imap m = connect(a)) {
            saveFolders(a, m.folders());
        }
    }

    private void saveFolders(Account a, List<Imap.Folder> fs) {
        StringBuilder b = new StringBuilder();
        List<Imap.Folder> order = new ArrayList<>(fs);
        String[] roles = {"inbox", "sent", "drafts", "archive", "junk", "trash"};
        Collections.sort(order, (x, y) -> {
            int ix = java.util.Arrays.asList(roles).indexOf(x.role), iy = java.util.Arrays.asList(roles).indexOf(y.role);
            if (ix < 0) ix = 99;
            if (iy < 0) iy = 99;
            return ix != iy ? ix - iy : x.name.compareToIgnoreCase(y.name);
        });
        for (Imap.Folder f : order) if (f.selectable) b.append(f.name).append('\t').append(f.role.isEmpty() ? "-" : f.role).append('\n');
        Session.now("run", "", "mkdir", "-p", "--", mail + "/" + a.id);
        Session.now("write", mail + "/" + a.id + "/folders", b.toString());
    }

    /** Brings the folder up to date; returns the messages, the newest first. */
    List<Item> sync(Account a, String folder) throws IOException {
        if (a.local()) return folder.equals("INBOX") ? syncLocal() : sorted(index(a.id, folder, null));
        try (Imap m = connect(a)) {
            if (folder.equals("INBOX")) saveFolders(a, m.folders());
            long[] st = m.select(folder, true);
            long[] validity = {0};
            List<Item> old = index(a.id, folder, validity);
            if (validity[0] != st[1]) old.clear();
            Map<Long, Item> have = new HashMap<>();
            for (Item it : old) have.put(it.uid, it);
            List<Long> all = st[0] == 0 ? new ArrayList<>() : m.search("ALL");
            if (all.size() > KEEP) all = all.subList(all.size() - KEEP, all.size());
            List<Long> missing = new ArrayList<>();
            for (long u : all) if (!have.containsKey(u)) missing.add(u);
            List<Item> out = new ArrayList<>();
            if (!missing.isEmpty()) {
                for (Imap.Header h : m.headers(set(missing))) {
                    Item it = item(a.id, folder, h);
                    have.put(it.uid, it);
                }
            }
            if (!all.isEmpty() && missing.size() < all.size()) {
                for (Imap.Header h : m.flags(all.get(0) + ":" + all.get(all.size() - 1))) {
                    Item it = have.get(h.uid);
                    if (it != null) {
                        it.seen = h.seen;
                        it.answered = h.answered;
                    }
                }
            }
            Set<Long> keep = new HashSet<>(all);
            for (Item it : have.values()) if (keep.contains(it.uid)) out.add(it);
            out = sorted(out);
            saveIndex(a.id, folder, st[1], out);
            return out;
        }
    }

    private static Item item(String acct, String folder, Imap.Header h) {
        Item it = new Item();
        it.acct = acct;
        it.folder = folder;
        it.uid = h.uid;
        it.seen = h.seen;
        it.answered = h.answered;
        Mime.Message m = Mime.headers(h.head == null ? new byte[0] : h.head);
        it.from = m.from;
        it.to = m.to;
        it.subject = m.subject;
        it.msgId = m.id;
        long d = Mime.time(m.date);
        it.date = d != 0 ? d : h.date;
        String ct = m.header("content-type").toLowerCase(Locale.ROOT);
        it.attach = ct.startsWith("multipart/mixed") || ct.startsWith("application/");
        return it;
    }

    /** "4,7,9" grouped in ranges ("4:9,12"). */
    static String set(List<Long> uids) {
        List<Long> s = new ArrayList<>(uids);
        Collections.sort(s);
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < s.size(); i++) {
            int j = i;
            while (j + 1 < s.size() && s.get(j + 1) == s.get(j) + 1) j++;
            if (b.length() > 0) b.append(',');
            b.append(s.get(i));
            if (j > i) b.append(':').append(s.get(j));
            i = j;
        }
        return b.toString();
    }

    static List<Item> sorted(List<Item> l) {
        List<Item> s = new ArrayList<>(l);
        Collections.sort(s, (x, y) -> Long.compare(y.date, x.date));
        return s;
    }

    // ---------- local mail (/var/mail/<user>) ----------

    static final class Local {
        long uid;
        String sender;
        byte[] raw;
    }

    /** The messages of the local mailbox, in order; uid comes from the content (stays the same). */
    List<Local> mailbox() {
        List<Local> out = new ArrayList<>();
        byte[] all = readBytes("/var/mail/" + user);
        if (all == null) return out;
        String s = new String(all, StandardCharsets.ISO_8859_1);
        int at = s.startsWith("From ") ? 0 : s.indexOf("\n\nFrom ");
        if (at > 0) at += 2;
        while (at >= 0 && at < s.length()) {
            int nl = s.indexOf('\n', at);
            if (nl < 0) break;
            int stop = s.indexOf("\n\nFrom ", nl);
            int end = stop < 0 ? s.length() : stop + 2;
            Local l = new Local();
            String env = s.substring(at + 5, nl);
            l.sender = env.split(" ")[0];
            // undoes the escape of ">From " at the start of lines
            String body = s.substring(nl + 1, end).replaceAll("(?m)^>(>*From )", "$1");
            l.raw = body.getBytes(StandardCharsets.ISO_8859_1);
            l.uid = uid(s.substring(at, end));
            out.add(l);
            at = stop < 0 ? -1 : end;
        }
        return out;
    }

    private static long uid(String s) {
        try {
            byte[] d = MessageDigest.getInstance("SHA-256").digest(s.getBytes(StandardCharsets.ISO_8859_1));
            long v = 0;
            for (int i = 0; i < 6; i++) v = (v << 8) | (d[i] & 0xFF);
            return v;
        } catch (java.security.NoSuchAlgorithmException e) {
            return s.hashCode() & 0xFFFFFFFFL;
        }
    }

    private List<Item> syncLocal() {
        Map<Long, Item> old = new HashMap<>();
        for (Item it : index(Account.LOCAL, "INBOX", null)) old.put(it.uid, it);
        List<Item> out = new ArrayList<>();
        for (Local l : mailbox()) {
            Item it = old.get(l.uid);
            if (it == null) {
                Mime.Message m = Mime.headers(l.raw);
                it = new Item();
                it.acct = Account.LOCAL;
                it.folder = "INBOX";
                it.uid = l.uid;
                // the kernel says who sent; the header can say anything
                String claimed = Mime.address(m.from);
                it.from = claimed.equalsIgnoreCase(l.sender) ? m.from : l.sender;
                it.to = m.to;
                it.subject = m.subject;
                it.msgId = m.id;
                it.date = Mime.time(m.date);
                String ct = m.header("content-type").toLowerCase(Locale.ROOT);
                it.attach = ct.startsWith("multipart/mixed");
            }
            out.add(it);
        }
        out = sorted(out);
        saveIndex(Account.LOCAL, "INBOX", 1, out);
        return out;
    }

    // ---------- one message ----------

    /** The whole message: from the cache or from the server (keeps it). Marks it read. */
    Mime.Message open(Item it) throws IOException {
        String p = folderDir(it.acct, it.folder) + "/" + it.uid + ".eml";
        byte[] raw = readBytes(p);
        Account a = account(it.acct);
        if (raw == null && a != null && a.local() && it.folder.equals("INBOX")) {
            for (Local l : mailbox()) if (l.uid == it.uid) raw = l.raw;
        }
        if (raw == null && a != null && !a.local()) {
            try (Imap m = connect(a)) {
                m.select(it.folder, false);
                raw = m.message(it.uid);
                if (!it.seen) m.flag(it.uid, "\\Seen", true);
            }
            writeBytes(p, raw);
        } else if (raw != null && !it.seen && a != null && !a.local()) {
            try (Imap m = connect(a)) {
                m.select(it.folder, false);
                m.flag(it.uid, "\\Seen", true);
            } catch (IOException ignored) {
                // offline: marked here only
            }
        }
        if (raw == null) throw new IOException(T.t("O email não está mais aqui."));
        Mime.Message msg = Mime.parse(raw);
        if (a != null && a.local() && it.folder.equals("INBOX")) msg.from = it.from;
        if (!it.seen) {
            it.seen = true;
            setSeen(it, true);
        }
        return msg;
    }

    private void setSeen(Item it, boolean seen) {
        List<Item> all = index(it.acct, it.folder, null);
        long[] v = {0};
        index(it.acct, it.folder, v);
        for (Item x : all) if (x.uid == it.uid) x.seen = seen;
        saveIndex(it.acct, it.folder, v[0], all);
    }

    void markUnread(Item it) throws IOException {
        Account a = account(it.acct);
        if (a != null && !a.local()) {
            try (Imap m = connect(a)) {
                m.select(it.folder, false);
                m.flag(it.uid, "\\Seen", false);
            }
        }
        it.seen = false;
        setSeen(it, false);
    }

    /** To the trash; erases for good when it already is there. */
    void delete(Item it) throws IOException {
        Account a = account(it.acct);
        if (a == null) return;
        String p = folderDir(it.acct, it.folder) + "/" + it.uid + ".eml";
        if (a.local()) {
            if (!it.folder.equals("Lixeira")) {
                byte[] raw = readBytes(p);
                if (raw == null && it.folder.equals("INBOX")) for (Local l : mailbox()) if (l.uid == it.uid) raw = l.raw;
                if (raw != null) addLocal("Lixeira", it, raw);
            }
            if (it.folder.equals("INBOX")) {
                List<Local> box = mailbox();
                for (int i = 0; i < box.size(); i++) {
                    if (box.get(i).uid != it.uid) continue;
                    Session.Result r = Session.now("run", "", "mail", "-d", String.valueOf(i + 1));
                    if (!r.ok()) throw new IOException(r.error());
                    break;
                }
            }
        } else {
            Folder trash = role(a, "trash");
            try (Imap m = connect(a)) {
                m.select(it.folder, false);
                if (trash == null || trash.name.equals(it.folder)) m.delete(it.uid);
                else m.move(it.uid, trash.name);
            }
        }
        Session.now("run", "", "rm", "-f", "--", p);
        long[] v = {0};
        List<Item> all = index(it.acct, it.folder, v);
        List<Item> keep = new ArrayList<>();
        for (Item x : all) if (x.uid != it.uid) keep.add(x);
        saveIndex(it.acct, it.folder, v[0], keep);
    }

    /** Keeps a message in a folder of the local account (Enviados, Lixeira). */
    private void addLocal(String folder, Item src, byte[] raw) {
        long[] v = {1};
        List<Item> all = index(Account.LOCAL, folder, v);
        Item it = new Item();
        it.acct = Account.LOCAL;
        it.folder = folder;
        it.uid = uid(new String(raw, StandardCharsets.ISO_8859_1) + System.nanoTime());
        it.seen = true;
        it.from = src.from;
        it.to = src.to;
        it.subject = src.subject;
        it.msgId = src.msgId;
        it.date = src.date == 0 ? System.currentTimeMillis() : src.date;
        it.attach = src.attach;
        writeBytes(folderDir(Account.LOCAL, folder) + "/" + it.uid + ".eml", raw);
        all.add(0, it);
        if (all.size() > KEEP) all = all.subList(0, KEEP);
        saveIndex(Account.LOCAL, folder, 1, sorted(all));
    }

    /** Messages of the cache that have the text; for a real account the server searches too. */
    List<Item> search(Account a, String folder, String text) {
        String q = text.toLowerCase(Locale.ROOT);
        Map<Long, Item> found = new LinkedHashMap<>();
        List<Item> all = index(a.id, folder, null);
        for (Item it : all)
            if ((it.from + " " + it.to + " " + it.subject).toLowerCase(Locale.ROOT).contains(q)) found.put(it.uid, it);
        if (!a.local()) {
            try (Imap m = connect(a)) {
                m.select(folder, true);
                Set<Long> hits = new HashSet<>(m.searchText(text));
                for (Item it : all) if (hits.contains(it.uid)) found.put(it.uid, it);
            } catch (IOException ignored) {
                // offline: only what is here
            }
        }
        return sorted(new ArrayList<>(found.values()));
    }

    // ---------- sending ----------

    static boolean isLocal(String address) {
        String a = address.toLowerCase(Locale.ROOT);
        return !a.contains("@") || a.endsWith("@shield") || a.endsWith("@localhost");
    }

    /** Sends and keeps a copy in Sent. */
    void send(Account from, String to, String cc, String subject, String text, List<Mime.Attachment> files, String inReplyTo, String references) throws IOException {
        List<String> rcpt = new ArrayList<>(Mime.addresses(to));
        rcpt.addAll(Mime.addresses(cc));
        if (rcpt.isEmpty()) throw new IOException(T.t("Escreva para quem vai o email."));
        List<String> local = new ArrayList<>(), remote = new ArrayList<>();
        for (String r : rcpt) {
            if (isLocal(r)) local.add(r.contains("@") ? r.substring(0, r.indexOf('@')) : r);
            else if (r.matches("[^@\\s]+@[^@\\s]+\\.[^@\\s]+")) remote.add(r);
            else throw new IOException(T.t("Endereço inválido: %s", r));
        }
        if (from.local() && !remote.isEmpty()) throw new IOException(T.t("A conta local só envia para contas deste sistema (nome@shield)."));
        String id = Mime.newId(from.email);
        String fullTo = expand(to), fullCc = expand(cc);
        byte[] msg = Mime.build(from.from(), fullTo, fullCc, subject, text, files, inReplyTo, references, id);
        if (!local.isEmpty()) {
            List<String> argv = new ArrayList<>();
            argv.add("run");
            argv.add("");  // replaced by the message
            argv.add("mail");
            argv.add("-R");
            argv.addAll(local);
            Object[] args = argv.toArray();
            args[1] = msg;
            Session.Result r = Session.now(args);
            if (!r.ok()) throw new IOException(r.text().trim().isEmpty() ? r.error() : r.text().trim());
        }
        if (!remote.isEmpty()) {
            check(from.smtpHost, from.smtpSecurity);
            Smtp.send(from, from.email, remote, msg);
        }
        Item copy = new Item();
        copy.from = from.from();
        copy.to = fullTo;
        copy.subject = subject;
        copy.msgId = id;
        copy.date = System.currentTimeMillis();
        copy.attach = files != null && !files.isEmpty();
        if (from.local()) addLocal("Enviados", copy, msg);
        else if (!from.imapHost.contains("gmail")) {  // Gmail keeps a copy by itself
            Folder sent = role(from, "sent");
            if (sent != null) {
                try (Imap m = connect(from)) {
                    m.append(sent.name, "\\Seen", msg);
                } catch (IOException ignored) {
                    // sent anyway
                }
            }
        }
    }

    /** "ana" -> "ana@shield" in the headers. */
    private static String expand(String list) {
        StringBuilder b = new StringBuilder();
        for (String a : Mime.addresses(list)) {
            if (b.length() > 0) b.append(", ");
            b.append(a.contains("@") ? a : a + "@shield");
        }
        return b.toString();
    }

    // ---------- drafts (kept here) ----------

    static final class Draft {
        String id = "", acct = "", to = "", cc = "", subject = "", text = "", inReplyTo = "", references = "";
        long date;
    }

    List<Draft> drafts() {
        List<Draft> out = new ArrayList<>();
        Session.Result r = Session.now("ls", mail + "/drafts");
        if (!r.ok()) return out;
        for (String[] f : r.rows(5)) {
            if (!f[0].endsWith(".draft")) continue;
            Draft d = new Draft();
            d.id = f[0].substring(0, f[0].length() - 6);
            d.date = Imap.num(f[3]) * 1000;
            String all = Session.now("read", mail + "/drafts/" + f[0]).text();
            int sep = all.indexOf("\n\n");
            for (String l : (sep < 0 ? all : all.substring(0, sep)).split("\n")) {
                int c = l.indexOf(':');
                if (c < 0) continue;
                String k = l.substring(0, c), v = l.substring(c + 1).trim();
                if (k.equals("account")) d.acct = v;
                else if (k.equals("to")) d.to = v;
                else if (k.equals("cc")) d.cc = v;
                else if (k.equals("subject")) d.subject = v;
                else if (k.equals("in-reply-to")) d.inReplyTo = v;
                else if (k.equals("references")) d.references = v;
            }
            d.text = sep < 0 ? "" : all.substring(sep + 2);
            out.add(d);
        }
        Collections.sort(out, (x, y) -> Long.compare(y.date, x.date));
        return out;
    }

    void saveDraft(Draft d) {
        if (d.id.isEmpty()) d.id = Long.toString(System.currentTimeMillis(), 36);
        String body = "account: " + d.acct + "\nto: " + clean(d.to) + "\ncc: " + clean(d.cc) + "\nsubject: " + clean(d.subject) + "\nin-reply-to: " + clean(d.inReplyTo)
                + "\nreferences: " + clean(d.references) + "\n\n" + d.text;
        Session.now("run", "", "mkdir", "-p", "--", mail + "/drafts");
        Session.now("write", mail + "/drafts/" + d.id + ".draft", body);
        Session.now("run", "", "chmod", "600", mail + "/drafts/" + d.id + ".draft");
    }

    void dropDraft(Draft d) {
        if (!d.id.isEmpty()) Session.now("run", "", "rm", "-f", "--", mail + "/drafts/" + d.id + ".draft");
    }
}
