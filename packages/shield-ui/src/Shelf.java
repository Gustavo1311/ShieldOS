package com.shield.os.ui;

import com.shield.app.R;
import com.shield.app.ui.AppIcon;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** List of apps arranged by the person: the bar or the home screen. Saved in their folder. */
final class Shelf {
    /** Space opened while an icon is dragged; never saved. */
    private static final String GAP = "";

    private final Shell shell;
    private final String file;
    private final Runnable changed;
    final int max;
    private List<String> ids;

    Shelf(Shell s, String file, int max, Runnable changed, String... initial) {
        shell = s;
        this.file = file;
        this.max = max;
        this.changed = changed;
        ids = new ArrayList<>(Arrays.asList(initial));
    }

    private String dir() { return shell.dataDir("shield-ui"); }

    void load() {
        Session.call(r -> {
            if (r.ok()) {
                ids.clear();
                for (String l : r.text().split("\n")) if (!l.trim().isEmpty()) ids.add(l.trim());
            }
            if (r.ok() && file.equals("dock")) {
                // Programas left the bar once; put back by the person, it stays
                Session.call(m -> {
                    if (m.ok()) return;
                    Session.call(null, "write", dir() + "/dock.v2", "");
                    if (ids.remove("software")) save();
                }, "exists", dir() + "/dock.v2");
            } else if (file.equals("dock")) {
                Session.call(null, "run", "", "mkdir", "-p", dir());
                Session.call(null, "write", dir() + "/dock.v2", "");
            }
            changed.run();
        }, "read", dir() + "/" + file);
    }

    void save() {
        ids.remove(GAP);
        Session.call(null, "run", "", "mkdir", "-p", dir());
        Session.call(null, "write", dir() + "/" + file, String.join("\n", ids) + "\n");
        changed.run();
    }

    /** What is shown, in order; null is the open space. Uninstalled apps stay in the list and return to their place. */
    List<Shell.Entry> shown() {
        List<Shell.Entry> out = new ArrayList<>();
        for (String id : ids) {
            Shell.Entry e = visible(id);
            if (e != null || id.equals(GAP)) out.add(e);
        }
        return out;
    }

    private Shell.Entry visible(String id) {
        Shell.Entry e = shell.entry(id);
        return e == null || e.hidden ? null : e;
    }

    boolean has(String id) { return ids.contains(id); }

    boolean full() { return shown().size() - (has(GAP) ? 1 : 0) >= max; }

    void add(String id) {
        if (full()) {
            shell.toast(T.t("A barra já tem %s aplicativos. Remova um antes.", max));
            return;
        }
        ids.add(id);
        save();
    }

    void remove(String id) {
        ids.remove(id);
        save();
    }

    // ---------- during the drag ----------

    List<String> copy() { return new ArrayList<>(ids); }

    void restore(List<String> l) { ids = l; }

    void take(String id) { ids.remove(id); }

    /** Opens the space at visible position n (negative closes it). Returns whether something changed. */
    boolean gap(int n) {
        List<String> before = copy();
        ids.remove(GAP);
        if (n >= 0) {
            int at = 0;
            for (int seen = 0; at < ids.size() && seen < n; at++) if (visible(ids.get(at)) != null) seen++;
            ids.add(at, GAP);
        }
        return !before.equals(ids);
    }

    /** Puts the app in the open space. */
    boolean fill(String id) {
        int at = ids.indexOf(GAP);
        if (at < 0) return false;
        ids.set(at, id);
        for (int i = ids.size() - 1; i >= 0; i--) if (i != at && ids.get(i).equals(id)) ids.remove(i);
        return true;
    }
}
