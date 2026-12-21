package com.shield.os.notify;

import android.content.Context;
import android.graphics.Color;
import android.view.Gravity;
import android.view.View;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;
import com.shield.app.ui.Ui;

import java.util.ArrayList;
import java.util.Calendar;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeSet;

/**
 * Notifications of Shield OS: a banner on the screen, the list in the panel and the alarms at a time.
 * Everything stays inside Shield OS, in /data/System/<account>/shield-notify: nothing goes to Android.
 * The alarms ring while Shield App is open; what came due with it closed shows up when it opens (up to a day late).
 */
public final class Notifications implements Modules.Notify {
    private static final int KEEP = 50;
    private static final long LATE = 24 * 3600000L;

    private static final class Item {
        long when;
        String app, title, text, arg;
    }

    private static final class Alarm {
        long when;
        String title, text, app, arg, repeat;
    }

    private final Shell shell;
    private final List<Item> items = new ArrayList<>();  // newest first
    private final Map<String, Alarm> alarms = new LinkedHashMap<>();
    private final TreeSet<String> blocked = new TreeSet<>(), seen = new TreeSet<>();
    private final Map<String, String> pinned = new LinkedHashMap<>();  // app: text; only while the app says so, never kept
    private final Map<String, TextView> pinnedViews = new LinkedHashMap<>();  // of the panel that was opened last
    private boolean quiet, loaded;

    public Notifications(Shell s) { shell = s; }

    private String dir() { return shell.dataDir(Modules.NOTIFY); }

    // ---------- files ----------

    private static String clean(String s) { return s == null ? "" : s.replace('\t', ' ').replace('\n', ' '); }

    private static String or(String s) { return s.isEmpty() ? null : s; }

    @Override
    public void loggedIn() {
        loaded = false;
        String d = dir();
        Session.call(l -> Session.call(a -> Session.call(o -> {
            items.clear();
            if (l.ok()) for (String ln : l.text().split("\n")) {
                String[] f = ln.split("\t", -1);
                if (f.length < 5 || ln.startsWith("#")) continue;
                Item i = new Item();
                i.when = num(f[0]);
                i.app = or(f[1]);
                i.title = f[2];
                i.text = f[3];
                i.arg = or(f[4]);
                items.add(i);
            }
            if (a.ok()) for (String ln : a.text().split("\n")) {
                String[] f = ln.split("\t", -1);
                if (f.length < 7 || ln.startsWith("#")) continue;
                Alarm m = new Alarm();
                m.when = num(f[1]);
                m.title = f[2];
                m.text = f[3];
                m.app = or(f[4]);
                m.arg = or(f[5]);
                m.repeat = f[6];
                alarms.putIfAbsent(f[0], m);  // what was scheduled while reading stays
            }
            blocked.clear();
            seen.clear();
            quiet = false;
            if (o.ok()) for (String ln : o.text().split("\n")) {
                int eq = ln.indexOf('=');
                if (eq < 0) continue;
                String k = ln.substring(0, eq), v = ln.substring(eq + 1);
                if (k.equals("quiet")) quiet = v.equals("1");
                else for (String x : v.split(",")) if (!x.isEmpty()) (k.equals("blocked") ? blocked : seen).add(x);
            }
            loaded = true;
            tick();
            shell.refreshStatus();
        }, "read", d + "/ajustes"), "read", d + "/alarmes.tsv"), "read", d + "/lista.tsv");
    }

    private static long num(String s) {
        try {
            return Long.parseLong(s);
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    private void saveList() {
        StringBuilder b = new StringBuilder("# Notificações: quando, aplicativo, título, texto, o que abre\n");
        for (Item i : items) b.append(i.when).append('\t').append(clean(i.app)).append('\t').append(clean(i.title)).append('\t').append(clean(i.text)).append('\t').append(clean(i.arg)).append('\n');
        Session.call(null, "write", dir() + "/lista.tsv", b.toString());
    }

    private void saveAlarms() {
        StringBuilder b = new StringBuilder("# Avisos marcados: id, quando, título, texto, aplicativo, o que abre, repetição\n");
        for (Map.Entry<String, Alarm> e : alarms.entrySet()) {
            Alarm m = e.getValue();
            b.append(clean(e.getKey())).append('\t').append(m.when).append('\t').append(clean(m.title)).append('\t').append(clean(m.text)).append('\t')
                    .append(clean(m.app)).append('\t').append(clean(m.arg)).append('\t').append(clean(m.repeat)).append('\n');
        }
        Session.call(null, "write", dir() + "/alarmes.tsv", b.toString());
    }

    private void saveSettings() {
        Session.call(null, "write", dir() + "/ajustes", "quiet=" + (quiet ? "1" : "0") + "\nblocked=" + String.join(",", blocked) + "\nseen=" + String.join(",", seen) + "\n");
    }

    // ---------- notifications ----------

    @Override
    public void post(String app, String title, String text, String arg) {
        if (app != null && seen.add(app)) saveSettings();
        if (app != null && blocked.contains(app)) return;
        Item i = new Item();
        i.when = System.currentTimeMillis();
        i.app = app;
        i.title = title == null ? "" : title;
        i.text = text == null ? "" : text;
        i.arg = arg;
        items.add(0, i);
        while (items.size() > KEEP) items.remove(items.size() - 1);
        saveList();
        if (!quiet && (app == null || !shell.showing(app))) shell.banner(i.title, i.text, () -> open(i));
        shell.refreshStatus();
    }

    private void open(Item i) {
        items.remove(i);
        saveList();
        shell.refreshStatus();
        if (i.app != null) shell.launch(i.app, i.arg);
    }

    private void dismiss(Item i) {
        items.remove(i);
        saveList();
        shell.refreshStatus();
    }

    @Override
    public void schedule(String id, long when, String title, String text, String app, String arg, String repeat) {
        Alarm m = new Alarm();
        m.when = when;
        m.title = title;
        m.text = text;
        m.app = app;
        m.arg = arg;
        m.repeat = repeat == null ? "" : repeat;
        alarms.put(id, m);
        if (loaded) {
            saveAlarms();
            tick();
        }
    }

    @Override
    public void cancel(String id) {
        if (alarms.remove(id) != null && loaded) saveAlarms();
    }

    @Override
    public void tick() {
        if (!loaded) return;
        long now = System.currentTimeMillis();
        boolean changed = false;
        List<Alarm> ring = new ArrayList<>();
        for (Iterator<Map.Entry<String, Alarm>> it = alarms.entrySet().iterator(); it.hasNext(); ) {
            Alarm m = it.next().getValue();
            if (m.when > now) continue;
            changed = true;
            if (m.when > now - LATE) ring.add(m);
            long next = next(m.when, m.repeat);
            while (next > 0 && next <= now) next = next(next, m.repeat);
            if (next > 0) m.when = next;
            else it.remove();
        }
        if (changed) saveAlarms();
        for (Alarm m : ring) post(m.app, m.title, m.text, m.arg);
    }

    static long next(long when, String repeat) {
        int field = repeat.equals("day") ? Calendar.DAY_OF_MONTH : repeat.equals("week") ? Calendar.WEEK_OF_YEAR
                : repeat.equals("month") ? Calendar.MONTH : repeat.equals("year") ? Calendar.YEAR : -1;
        if (field < 0) return 0;
        Calendar k = Calendar.getInstance();
        k.setTimeInMillis(when);
        k.add(field, 1);
        return k.getTimeInMillis();
    }

    @Override
    public void pin(String app, String title) {
        if (title != null && seen.add(app) && loaded) saveSettings();
        if (title == null) pinned.remove(app);
        else pinned.put(app, title);
        TextView t = pinnedViews.get(app);
        if (t != null && t.isAttachedToWindow()) {  // the panel is open
            if (title == null) ((View) t.getParent()).setVisibility(View.GONE);
            else {
                t.setText(title);
                ((View) t.getParent()).setContentDescription(T.t("Notificação: %s", title));
                ((View) t.getParent()).setVisibility(View.VISIBLE);
            }
        }
        shell.refreshStatus();
    }

    private List<String> pins() {
        List<String> l = new ArrayList<>();
        for (String app : pinned.keySet()) if (!blocked.contains(app)) l.add(app);
        return l;
    }

    @Override public int count() { return items.size() + pins().size(); }

    @Override
    public void clear() {
        items.clear();
        saveList();
        shell.refreshStatus();
    }

    // ---------- list in the panel ----------

    @Override
    public View center(Runnable close) {
        pinnedViews.clear();
        List<String> stay = pins();
        if (items.isEmpty() && stay.isEmpty()) return null;
        Context c = shell.getContext();
        LinearLayout box = Ui.column(c);
        LinearLayout head = new LinearLayout(c);
        head.setGravity(Gravity.CENTER_VERTICAL);
        head.addView(Ui.bold(Ui.text(c, T.t("Notificações"), 15, Color.WHITE)), new LinearLayout.LayoutParams(0, -2, 1));
        TextView all = Ui.bold(Ui.text(c, T.t("Limpar tudo"), 14, Color.WHITE));
        all.setPadding(Ui.dp(12), Ui.dp(8), Ui.dp(4), Ui.dp(8));
        all.setBackground(Ui.press(null, 12, Color.WHITE));
        all.setOnClickListener(v -> {
            clear();
            close.run();
        });
        if (!items.isEmpty()) head.addView(all);
        box.addView(head, Ui.wide(0));
        for (String app : stay) {  // no button to dismiss it: it goes away with what it tells
            LinearLayout r = new LinearLayout(c);
            r.setGravity(Gravity.CENTER_VERTICAL);
            r.setPadding(Ui.dp(12), Ui.dp(12), Ui.dp(12), Ui.dp(12));
            r.setBackground(Ui.press(Ui.round(0x1FFFFFFF, 16), 16, Color.WHITE));
            r.addView(picture(c, app), new LinearLayout.LayoutParams(Ui.dp(32), Ui.dp(32)));
            TextView t = Ui.bold(Ui.text(c, pinned.get(app), 15, Color.WHITE));
            t.setPadding(Ui.dp(12), 0, 0, 0);
            r.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
            r.setContentDescription(T.t("Notificação: %s", pinned.get(app)));
            r.setOnClickListener(v -> {
                close.run();
                shell.launch(app, null);
            });
            pinnedViews.put(app, t);
            box.addView(r, Ui.wide(8));
        }
        for (Item i : new ArrayList<>(items)) {
            LinearLayout r = new LinearLayout(c);
            r.setGravity(Gravity.CENTER_VERTICAL);
            r.setPadding(Ui.dp(12), Ui.dp(8), Ui.dp(4), Ui.dp(8));
            r.setBackground(Ui.press(Ui.round(0x1FFFFFFF, 16), 16, Color.WHITE));
            r.addView(picture(c, i.app), new LinearLayout.LayoutParams(Ui.dp(32), Ui.dp(32)));
            LinearLayout col = Ui.column(c);
            col.setPadding(Ui.dp(12), 0, Ui.dp(4), 0);
            TextView t = Ui.bold(Ui.text(c, i.title, 15, Color.WHITE));
            t.setMaxLines(2);
            col.addView(t);
            String sub = (i.text.isEmpty() ? "" : i.text + "  ·  ") + when(c, i.when);
            TextView s = Ui.text(c, sub, 13, 0xCCFFFFFF);
            s.setMaxLines(3);
            col.addView(s);
            r.addView(col, new LinearLayout.LayoutParams(0, -2, 1));
            r.addView(Ui.iconButton(c, R.drawable.ic_close, T.t("Dispensar %s", i.title), Color.WHITE, v -> {
                dismiss(i);
                ((LinearLayout) r.getParent()).removeView(r);
                if (items.isEmpty() && pins().isEmpty()) box.setVisibility(View.GONE);
            }));
            r.setContentDescription(T.t("Notificação: %s", i.title + (i.text.isEmpty() ? "" : ". " + i.text)));
            r.setOnClickListener(v -> {
                close.run();
                open(i);
            });
            box.addView(r, Ui.wide(8));
        }
        return box;
    }

    private ImageView picture(Context c, String app) {
        ImageView icon = new ImageView(c);
        android.graphics.drawable.Drawable d = app == null ? null : shell.appIcon(app);
        if (d != null) icon.setImageDrawable(d);
        else icon.setImageResource(R.drawable.ic_bell);
        return icon;
    }

    /** "now", the hour today, or the date. */
    static String when(Context c, long t) {
        long now = System.currentTimeMillis();
        if (now - t < 60000) return T.t("agora");
        if (android.text.format.DateUtils.isToday(t)) return T.time(c).format(new java.util.Date(t));
        return java.text.DateFormat.getDateInstance(java.text.DateFormat.MEDIUM, T.locale()).format(new java.util.Date(t)) + " " + T.time(c).format(new java.util.Date(t));
    }

    // ---------- settings ----------

    @Override public boolean quiet() { return quiet; }

    @Override
    public void quiet(boolean on) {
        quiet = on;
        saveSettings();
    }

    @Override public boolean allowed(String app) { return !blocked.contains(app); }

    @Override
    public void allow(String app, boolean on) {
        if (on) blocked.remove(app);
        else blocked.add(app);
        seen.add(app);
        saveSettings();
    }

    @Override public List<String> apps() { return new ArrayList<>(seen); }
}
