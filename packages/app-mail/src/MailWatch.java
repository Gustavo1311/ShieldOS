package com.shield.app.ui.apps.mail;

import com.shield.app.ui.Media;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * Looks for new emails while the account of Shield OS is open: the local mailbox every minute and the
 * real accounts at the interval chosen in the app. Notices "Email from <who>: <subject>"; touching one
 * opens it. The first look only takes note of what is there, without noticing old emails.
 */
public final class MailWatch implements Modules.Background {
    private final Shell shell;
    private Store store;
    private int minutes;
    private volatile boolean busy;
    private final Map<String, Long> last = new HashMap<>();  // account -> newest UID seen (IMAP)
    private final Set<Long> localSeen = new HashSet<>();
    private boolean localKnown;

    public MailWatch(Shell s) { shell = s; }

    @Override
    public void loggedIn() {
        store = null;
        minutes = 0;
        last.clear();
        localSeen.clear();
        localKnown = false;
        look(true);
    }

    @Override
    public void tick() {
        minutes++;
        look(false);
    }

    private void look(boolean all) {
        if (busy || !shell.isLoggedIn()) return;
        busy = true;
        int now = minutes;
        Media.async(() -> {
            try {
                if (store == null) {
                    store = new Store(shell);
                    readState();
                }
                store.load();
                int every = (int) com.shield.app.ui.apps.mail.Imap.num(store.settings.get("interval"));
                checkLocal();
                if (every > 0 && (all || now % every == 0)) {
                    for (Account a : new ArrayList<>(store.accounts)) if (!a.local()) checkImap(a);
                }
                saveState();
            } catch (RuntimeException e) {
                android.util.Log.w("Shield", "mail watch", e);
            } finally {
                busy = false;
            }
        });
    }

    private void checkLocal() {
        List<Store.Local> box = store.mailbox();
        List<Store.Local> fresh = new ArrayList<>();
        for (Store.Local l : box) if (!localSeen.contains(l.uid)) fresh.add(l);
        boolean first = !localKnown;
        localKnown = true;
        localSeen.clear();  // only what is still in the mailbox
        for (Store.Local l : box) localSeen.add(l.uid);
        if (first || fresh.isEmpty()) return;
        List<String[]> notes = new ArrayList<>();
        for (Store.Local l : fresh) {
            Mime.Message m = Mime.headers(l.raw);
            String who = Mime.address(m.from).equalsIgnoreCase(l.sender) ? Mime.person(m.from) : l.sender;
            notes.add(new String[] {who, m.subject, Account.LOCAL + "\u0001INBOX\u0001" + l.uid});
        }
        post(notes);
    }

    private void checkImap(Account a) {
        if (a.password().isEmpty()) return;
        try (Imap m = store.connect(a)) {
            m.select("INBOX", true);
            Long before = last.get(a.id);
            List<Long> unseen = m.search("UNSEEN");
            long newest = before == null ? 0 : before;
            List<Long> fresh = new ArrayList<>();
            for (long u : unseen) {
                if (before != null && u > before) fresh.add(u);
                newest = Math.max(newest, u);
            }
            if (before == null) {  // first look: the newest of the folder, without noticing
                List<Long> all = m.search("ALL");
                for (long u : all) newest = Math.max(newest, u);
            }
            last.put(a.id, newest);
            if (fresh.isEmpty()) return;
            List<String[]> notes = new ArrayList<>();
            for (Imap.Header h : m.headers(Store.set(fresh))) {
                Mime.Message msg = Mime.headers(h.head == null ? new byte[0] : h.head);
                notes.add(new String[] {Mime.person(msg.from), msg.subject, a.id + "\u0001INBOX\u0001" + h.uid});
            }
            post(notes);
        } catch (java.io.IOException e) {
            // offline or server away: tries again at the next time
        }
    }

    private void post(List<String[]> notes) {
        Media.ui(() -> {
            if (notes.size() > 3) {
                shell.notify("mail", T.t("%s emails novos", String.valueOf(notes.size())), T.t("De %s e outros", notes.get(notes.size() - 1)[0]), "inbox");
                return;
            }
            for (String[] n : notes)
                shell.notify("mail", T.t("Email de %s", n[0]), n[1].isEmpty() ? T.t("(sem assunto)") : n[1], n[2]);
        });
    }

    private void readState() {
        for (String l : Session.now("read", store.dir + "/watch").text().split("\n")) {
            String[] f = l.split("\t");
            if (f.length == 2 && f[0].equals("local")) {
                localKnown = true;
                for (String u : f[1].split(",")) if (!u.isEmpty()) localSeen.add(Imap.num(u));
            } else if (f.length == 2) last.put(f[0], Imap.num(f[1]));
        }
    }

    private void saveState() {
        StringBuilder b = new StringBuilder();
        for (Map.Entry<String, Long> e : last.entrySet()) b.append(e.getKey()).append('\t').append(e.getValue()).append('\n');
        if (localKnown) {
            b.append("local\t");
            for (long u : localSeen) b.append(u).append(',');
            b.append('\n');
        }
        Session.now("write", store.dir + "/watch", b.toString());
    }
}
