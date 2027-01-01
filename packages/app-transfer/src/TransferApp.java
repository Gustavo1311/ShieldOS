package com.shield.app.ui.apps;

import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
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

import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/**
 * Shield Transfer: copies files and folders between the internal storage of Android, Shield OS (the home) and
 * external drives (pen drives and hard drives, through Android or mounted by Shield OS). Two columns side by side:
 * each one opens a storage and its folders; what is checked in one goes to the folder open in the other.
 */
public final class TransferApp extends ShellApp {
    private static final String PKG = "app-transfer";
    private static final int ANDROID = 0, SHIELD = 1, USB = 2;  // USB: a drive reached through Android (a tree of it)

    /** A storage: how it is reached, its name, and where it starts. */
    private static final class Place {
        final int kind;
        final String name, sub, start;  // start: a path (Android, Shield OS), or the id of the drive (USB)
        final int icon;

        Place(int kind, String name, String sub, String start, int icon) {
            this.kind = kind;
            this.name = name;
            this.sub = sub;
            this.start = start;
            this.icon = icon;
        }
    }

    /** One column: the storage open in it, the folder, what is in it and what is checked. */
    private final class Pane {
        Place place;                                      // null: the list of storages
        String tree;                                      // USB: the access Android gave to the drive
        final List<String[]> way = new ArrayList<>();     // the folders opened: {path or id of the folder, name}
        List<String[]> rows = new ArrayList<>();          // name (or id for USB), "d"/"f", size, shown name
        final Set<String> checked = new LinkedHashSet<>();
        final LinearLayout box = Ui.column(c);
        String wanted;                                    // to check when the folder shows (the file of Shield Backup)

        String folder() { return way.isEmpty() ? null : way.get(way.size() - 1)[0]; }

        String child(String name) {
            String f = folder();
            return f.equals("/") ? "/" + name : f + "/" + name;
        }
    }

    private Page page;
    private final Pane left = new Pane(), right = new Pane();
    private List<Place> places = new ArrayList<>();
    private String pending;        // "enviar:<file>" asked before the screen was ready
    private boolean copying, stop;
    private LinearLayout bottom;   // the progress while copying
    private TextView status;
    private ProgressBar bar;

    public TransferApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        page = page(T.t("Shield Transfer"));
        push(page);
        page.onBack = () -> {
            if (copying) return true;  // Cancelar stops it; Back does not leave it half done
            Pane p = top() == page && (right.place != null || left.place != null) ? focusPane() : null;
            if (p == null) return false;
            up(p);
            return true;
        };
        loadPlaces(() -> {
            if (pending != null) {
                String a = pending;
                pending = null;
                open(a);
            } else draw();
        });
    }

    private Pane focused;

    private Pane focusPane() {
        if (focused != null && focused.place != null) return focused;
        return right.place != null ? right : left.place != null ? left : null;
    }

    @Override
    public void open(Object arg) {
        if (page == null || places.isEmpty()) {
            pending = arg == null ? null : String.valueOf(arg);
            return;
        }
        String a = String.valueOf(arg);
        if (arg == null || a.isEmpty()) return;
        // "enviar:<file>": the file of Shield OS checked on the left; on the right, where it can go
        String file = a.startsWith("enviar:") ? a.substring(7) : null, folder = file != null ? file.substring(0, Math.max(1, file.lastIndexOf('/'))) : a;
        Place shield = placeOf(SHIELD);
        if (shield == null) return;
        left.place = shield;
        left.way.clear();
        left.way.add(new String[] {shield.start, shield.name});
        if (folder.startsWith(shield.start + "/")) {
            String rest = folder.substring(shield.start.length() + 1), at = shield.start;
            for (String part : rest.split("/")) {
                at += "/" + part;
                left.way.add(new String[] {at, part});
            }
        } else if (!folder.equals(shield.start)) {
            left.way.clear();
            left.way.add(new String[] {folder, folder.substring(folder.lastIndexOf('/') + 1)});
        }
        left.checked.clear();
        left.wanted = file == null ? null : file.substring(file.lastIndexOf('/') + 1);
        right.place = null;  // the list of storages: Android or a drive
        right.way.clear();
        draw();
        list(left);
        if (file != null) shell.toast(T.t("Escolha à direita para onde vai o backup"));
    }

    private Place placeOf(int kind) {
        for (Place p : places) if (p.kind == kind) return p;
        return null;
    }

    // ---------------- the storages ----------------

    private void loadPlaces(Runnable then) {
        List<Place> all = new ArrayList<>();
        String root = null;
        try {
            root = shell.platform.androidRoot();
        } catch (AbstractMethodError | NoSuchMethodError e) {  // an older Shield App: it cannot reach the storage
            root = null;
        }
        long[] space = androidSpace();
        all.add(new Place(ANDROID, T.t("Android"), space[0] > 0 ? T.t("Armazenamento interno  ·  %s livres", Ui.size(space[1])) : T.t("Armazenamento interno"),
                root == null ? "" : root, R.drawable.ic_portrait));
        all.add(new Place(SHIELD, "Shield OS", T.t("Pasta pessoal"), shell.home(), R.drawable.ic_shield));
        if (shell.isAdmin()) all.add(new Place(SHIELD, T.t("Sistema"), T.t("Todo o Shield OS (administrador)"), "/", R.drawable.ic_gears));
        for (String[] u : shell.platform.usbVolumes())
            all.add(new Place(USB, u[1], Long.parseLong(u[2]) > 0 ? T.t("Externo  ·  %s livres", Ui.size(Long.parseLong(u[3]))) : T.t("Armazenamento externo"), u[0], R.drawable.ic_usb));
        // partitions Shield OS mounted by itself (Disks): pen drives and hard drives read with its own drivers
        Session.call(m -> {
            if (m.ok()) for (String l : m.text().split("\n")) {
                java.util.regex.Matcher dev = java.util.regex.Pattern.compile("NAME=\"([^\"]*)\".*MOUNTPOINT=\"(/[^\"]*)\"").matcher(l);
                if (!dev.find()) continue;
                String name = dev.group(1), mp = dev.group(2);
                if (!name.startsWith("sd")) continue;  // the virtual disks are not external
                all.add(new Place(SHIELD, mp.substring(mp.lastIndexOf('/') + 1), T.t("Externo  ·  %s", name), mp, R.drawable.ic_disk));
            }
            places = all;
            then.run();
        }, "run", "", "lsblk", "-P");
    }

    private long[] androidSpace() {
        try {
            return shell.platform.androidSpace();
        } catch (AbstractMethodError | NoSuchMethodError e) {
            return new long[] {0, 0};
        }
    }

    private boolean androidAllowed() {
        try {
            return shell.platform.androidAllowed();
        } catch (AbstractMethodError | NoSuchMethodError e) {
            return false;
        }
    }

    /** Opens a storage in a column (Android asks for its permission the first time). */
    private void choose(Pane p, Place x) {
        focused = p;
        if (x.kind == ANDROID && !androidAllowed()) {
            shell.dialog(T.t("Permitir acesso aos arquivos do Android"),
                    T.t("O Android vai abrir a tela “Acesso a todos os arquivos”. Ative para o Shield App e volte: as pastas do armazenamento interno aparecem aqui."), null)
                    .button(T.t("Abrir"), Ui.SUGGESTED, () -> {
                        try {
                            shell.platform.androidAsk(ok -> {
                                if (ok) loadPlaces(() -> {
                                    Place a = placeOf(ANDROID);
                                    if (a != null && !a.start.isEmpty()) choose(p, a);
                                });
                                else shell.toast(T.t("Sem acesso aos arquivos do Android"));
                            });
                        } catch (AbstractMethodError | NoSuchMethodError e) {
                            shell.toast(T.t("Atualize o Shield App para abrir o armazenamento do Android"));
                        }
                    }).button(T.t("Cancelar"), Ui.FLAT, null);
            return;
        }
        if (x.kind == USB) {
            shell.platform.usbAccess(x.start, tree -> {
                if (tree == null) {
                    shell.toast(T.t("Sem acesso ao armazenamento externo. Permita quando o Android perguntar."));
                    return;
                }
                p.tree = tree;
                openPlace(p, x, null);
            });
            return;
        }
        openPlace(p, x, x.start);
    }

    private void openPlace(Pane p, Place x, String start) {
        p.place = x;
        p.way.clear();
        p.way.add(new String[] {start, x.name});
        p.checked.clear();
        draw();
        list(p);
    }

    // ---------------- the screen ----------------

    private void draw() {
        for (Pane p : new Pane[] {left, right})  // the columns keep their views: out of the screen drawn before
            if (p.box.getParent() != null) ((android.view.ViewGroup) p.box.getParent()).removeView(p.box);
        LinearLayout all = Ui.column(c);
        LinearLayout cols = new LinearLayout(c);
        cols.addView(left.box, new LinearLayout.LayoutParams(0, -1, 1));
        LinearLayout mid = Ui.column(c);
        mid.setGravity(Gravity.CENTER);
        mid.setPadding(Ui.dp(2), 0, Ui.dp(2), 0);
        View toRight = Ui.iconButton(c, R.drawable.ic_next, T.t("Copiar para a direita"), Theme.accentText(), v -> copy(left, right));
        View toLeft = Ui.iconButton(c, R.drawable.ic_back, T.t("Copiar para a esquerda"), Theme.accentText(), v -> copy(right, left));
        mid.addView(toRight, new LinearLayout.LayoutParams(Ui.dp(40), Ui.dp(48)));
        mid.addView(toLeft, new LinearLayout.LayoutParams(Ui.dp(40), Ui.dp(48)));
        mid.setBackgroundColor(Theme.sidebar());
        cols.addView(mid, new LinearLayout.LayoutParams(-2, -1));
        cols.addView(right.box, new LinearLayout.LayoutParams(0, -1, 1));
        all.addView(cols, new LinearLayout.LayoutParams(-1, 0, 1));
        bottom = Ui.column(c);
        bottom.setPadding(Ui.dp(16), Ui.dp(10), Ui.dp(16), Ui.dp(10));
        bottom.setBackgroundColor(Theme.sidebar());
        status = Ui.text(c, "", 14, Theme.fg());
        bar = new ProgressBar(c, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(100);
        LinearLayout line = new LinearLayout(c);
        line.setGravity(Gravity.CENTER_VERTICAL);
        line.addView(status, new LinearLayout.LayoutParams(0, -2, 1));
        line.addView(Ui.button(c, T.t("Cancelar"), Ui.FLAT, v -> stop = true));
        bottom.addView(line);
        bottom.addView(bar, Ui.wide(6));
        bottom.setVisibility(copying ? View.VISIBLE : View.GONE);
        all.addView(bottom, new LinearLayout.LayoutParams(-1, -2));
        page.title(T.t("Shield Transfer"), null);
        page.body(all);
        fill(left);
        fill(right);
    }

    /** A column: the storages, or the folder open with its files. */
    private void fill(Pane p) {
        p.box.removeAllViews();
        if (p.place == null) {
            TextView head = Ui.bold(Ui.text(c, T.t("Armazenamentos"), 13, Theme.dim()));
            head.setPadding(Ui.dp(10), Ui.dp(10), Ui.dp(10), Ui.dp(4));
            p.box.addView(head);
            LinearLayout l = Ui.column(c);
            for (Place x : places) l.addView(entry(x.icon, x.name, x.sub, null, v -> choose(p, x)));
            ScrollView sc = new ScrollView(c);
            sc.addView(l);
            p.box.addView(sc, new LinearLayout.LayoutParams(-1, 0, 1));
            return;
        }
        // the top: up (or back to the storages), where it is, and how many are checked
        LinearLayout top = new LinearLayout(c);
        top.setGravity(Gravity.CENTER_VERTICAL);
        top.setBackgroundColor(Theme.sidebar());
        top.addView(Ui.iconButton(c, R.drawable.ic_back, p.way.size() > 1 ? T.t("Pasta acima") : T.t("Armazenamentos"), Theme.fg(), v -> {
            focused = p;
            up(p);
        }), new LinearLayout.LayoutParams(Ui.dp(40), Ui.dp(44)));
        LinearLayout names = Ui.column(c);
        TextView where = Ui.bold(Ui.text(c, p.way.get(p.way.size() - 1)[1], 14, Theme.fg()));
        where.setSingleLine(true);
        where.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        names.addView(where);
        TextView sub = Ui.text(c, p.checked.isEmpty() ? p.place.name : T.t("%s marcados", p.checked.size()), 11, p.checked.isEmpty() ? Theme.dim() : Theme.accentText());
        sub.setSingleLine(true);
        sub.setEllipsize(TextUtils.TruncateAt.END);
        names.addView(sub);
        top.addView(names, new LinearLayout.LayoutParams(0, -2, 1));
        p.box.addView(top, new LinearLayout.LayoutParams(-1, -2));
        LinearLayout l = Ui.column(c);
        for (String[] x : p.rows) {
            boolean d = x[1].equals("d"), on = p.checked.contains(x[0]);
            View box = Ui.checkBox(c, on, false);
            box.setOnClickListener(v -> toggle(p, x[0]));
            box.setContentDescription(on ? T.t("Desmarcar %s", x[3]) : T.t("Marcar %s", x[3]));
            l.addView(entry(d ? R.drawable.ic_folder : R.drawable.ic_file, x[3], d ? null : Ui.size(Long.parseLong(x[2])), box, v -> {
                focused = p;
                if (d) down(p, x);
                else toggle(p, x[0]);
            }));
        }
        if (p.rows.isEmpty()) {
            TextView none = Ui.text(c, T.t("Pasta vazia"), 13, Theme.dim());
            none.setGravity(Gravity.CENTER);
            none.setPadding(0, Ui.dp(40), 0, 0);
            l.addView(none);
        }
        ScrollView sc = new ScrollView(c);
        sc.addView(l);
        p.box.addView(sc, new LinearLayout.LayoutParams(-1, 0, 1));
    }

    /** A row of a column: icon, name (cut with "…"), a line under it and the check box. */
    private View entry(int icon, String name, String sub, View box, View.OnClickListener tap) {
        LinearLayout r = new LinearLayout(c);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(Ui.dp(8), Ui.dp(8), Ui.dp(6), Ui.dp(8));
        r.setBackground(Ui.press(null, 0, Theme.fg()));
        r.setOnClickListener(tap);
        r.addView(Ui.icon(c, icon, Theme.dim(), 20), new LinearLayout.LayoutParams(Ui.dp(20), Ui.dp(20)));
        LinearLayout t = Ui.column(c);
        t.setPadding(Ui.dp(8), 0, Ui.dp(4), 0);
        TextView n = Ui.text(c, name, 14, Theme.fg());
        n.setSingleLine(true);
        n.setEllipsize(TextUtils.TruncateAt.END);
        t.addView(n);
        if (sub != null && !sub.isEmpty()) {
            TextView s = Ui.text(c, sub, 11, Theme.dim());
            s.setSingleLine(true);
            s.setEllipsize(TextUtils.TruncateAt.END);
            t.addView(s);
        }
        r.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
        if (box != null) r.addView(box);
        r.setContentDescription(name);
        return r;
    }

    private void toggle(Pane p, String id) {
        focused = p;
        if (!p.checked.remove(id)) p.checked.add(id);
        fill(p);
    }

    private void down(Pane p, String[] x) {
        p.way.add(new String[] {p.place.kind == USB ? x[0] : p.child(x[0]), x[3]});
        p.checked.clear();
        list(p);
    }

    private void up(Pane p) {
        p.checked.clear();
        if (p.way.size() > 1) {
            p.way.remove(p.way.size() - 1);
            list(p);
        } else {
            p.place = null;
            p.way.clear();
            p.rows = new ArrayList<>();
            fill(p);
        }
    }

    /** What is in the folder open in a column: folders first, then files, by name; hidden ones left out. */
    private void list(Pane p) {
        Place x = p.place;
        if (x == null) return;
        java.util.function.Consumer<List<String[]>> show = got -> {
            if (got == null) {
                shell.toast(T.t("Não foi possível abrir %s", p.way.get(p.way.size() - 1)[1]));
                got = new ArrayList<>();
            }
            got.removeIf(r -> r[3].startsWith("."));
            got.sort((a, b) -> a[1].equals(b[1]) ? a[3].compareToIgnoreCase(b[3]) : a[1].equals("d") ? -1 : 1);
            p.rows = got;
            if (p.wanted != null) {
                for (String[] r : got) if (r[3].equals(p.wanted)) p.checked.add(r[0]);
                p.wanted = null;
            }
            fill(p);
        };
        if (x.kind == ANDROID) {
            Media.async(() -> {
                List<String[]> l = shell.platform.androidList(p.folder());
                List<String[]> out = l == null ? null : new ArrayList<>();
                if (l != null) for (String[] r : l) out.add(new String[] {r[0], r[1], r[2], r[0]});
                Media.ui(() -> show.accept(out));
            });
        } else if (x.kind == USB) {
            shell.platform.usbList(p.tree, p.folder(), l -> {
                List<String[]> out = l == null ? null : new ArrayList<>();
                if (l != null) for (String[] r : l) out.add(new String[] {r[0], r[2], r[3], r[1]});
                show.accept(out);
            });
        } else {
            Session.call(r -> {
                List<String[]> out = r.ok() ? new ArrayList<>() : null;
                if (r.ok()) for (String[] f : r.rows(5)) if (!f[1].equals("c")) out.add(new String[] {f[0], f[1], f[2], f[0]});
                show.accept(out);
            }, "ls", p.folder());
        }
    }

    // ---------------- copying ----------------

    private void copy(Pane from, Pane to) {
        if (copying) return;
        if (from.place == null || from.checked.isEmpty()) {
            shell.toast(T.t("Marque arquivos ou pastas na coluna de onde eles saem"));
            return;
        }
        if (to.place == null) {
            shell.toast(T.t("Abra na outra coluna a pasta para onde eles vão"));
            return;
        }
        List<String> ids = new ArrayList<>(from.checked);
        int a = from.place.kind, b = to.place.kind;
        String dest = to.folder();
        java.util.function.Consumer<String> done = err -> finished(err, from, to);
        if (a == SHIELD && b == SHIELD) {
            if (same(from, to)) {
                shell.toast(T.t("A origem e o destino são a mesma pasta"));
                return;
            }
            begin(ids.size());
            List<Object> cmd = new ArrayList<>(Arrays.asList("run", "", "cp", "-r", "--"));
            for (String id : ids) cmd.add(from.child(id));
            cmd.add(dest);
            Session.call(r -> done.accept(r.ok() ? null : r.text().trim().isEmpty() ? r.error() : r.text().trim()), cmd.toArray());
        } else if (a == ANDROID && b == SHIELD) {
            begin(0);
            List<String> paths = new ArrayList<>();
            for (String id : ids) paths.add(from.child(id));
            shell.platform.androidImport(paths, dest, this::progress, () -> stop, done);
        } else if (a == SHIELD && b == ANDROID) {
            begin(0);
            List<String> paths = new ArrayList<>();
            for (String id : ids) paths.add(from.child(id));
            shell.platform.androidExport(paths, dest, this::progress, () -> stop, done);
        } else if (a == USB && b == SHIELD) {
            begin(0);
            List<String[]> chosen = new ArrayList<>();
            for (String[] r : from.rows) if (from.checked.contains(r[0])) chosen.add(r);
            Media.async(() -> {
                String err = null;
                int[] count = {0};
                try {
                    for (String[] r : chosen) {
                        if (stop) break;
                        fromUsb(from.tree, r, dest, count);
                    }
                } catch (Exception e) {
                    err = e.getMessage();
                }
                String e2 = err;
                Media.ui(() -> done.accept(e2));
            });
        } else if (a == SHIELD && b == USB) {
            begin(0);
            String tree = to.tree, doc = to.folder();
            Media.async(() -> {
                String err = null;
                int[] count = {0};
                try {
                    for (String id : ids) {
                        if (stop) break;
                        toUsb(from.child(id), tree, doc, count);
                    }
                } catch (Exception e) {
                    err = e.getMessage();
                }
                String e2 = err;
                Media.ui(() -> done.accept(e2));
            });
        } else shell.toast(T.t("Passe pelo Shield OS: copie primeiro para ele e depois para o outro lado"));
    }

    private static boolean same(Pane a, Pane b) { return a.folder().equals(b.folder()); }

    /** Waits for an answer of Android in a thread that is not the one of the screen. */
    private static <R> R await(java.util.function.Consumer<java.util.function.Consumer<R>> ask) throws InterruptedException {
        java.util.concurrent.CountDownLatch l = new java.util.concurrent.CountDownLatch(1);
        Object[] got = new Object[1];
        Media.ui(() -> ask.accept(v -> {
            got[0] = v;
            l.countDown();
        }));
        l.await();
        @SuppressWarnings("unchecked") R r = (R) got[0];
        return r;
    }

    /** A file or a folder (whole) of a drive into a folder of Shield OS. */
    private void fromUsb(String tree, String[] r, String dest, int[] count) throws Exception {
        if (stop) return;
        if (r[1].equals("d")) {
            String to = Media.unused(dest, r[3]);
            Session.Result m = Session.now("run", "", "mkdir", "-p", "--", to);
            if (!m.ok()) throw new java.io.IOException(m.error());
            List<String[]> kids = await(cb -> shell.platform.usbList(tree, r[0], cb::accept));
            if (kids == null) throw new java.io.IOException(T.t("Não foi possível abrir %s", r[3]));
            for (String[] k : kids) fromUsb(tree, new String[] {k[0], k[2], k[3], k[1]}, to, count);
            return;
        }
        List<String> saved = await(cb -> shell.platform.usbImport(tree, Arrays.asList(r[0]), dest, cb::accept));
        if (saved == null || saved.isEmpty()) throw new java.io.IOException(T.t("Não foi possível copiar %s", r[3]));
        count[0]++;
        int n = count[0];
        Media.ui(() -> progress(n, 0));
    }

    /** A file or a folder (whole) of Shield OS into a folder of a drive. */
    private void toUsb(String path, String tree, String doc, int[] count) throws Exception {
        if (stop) return;
        String name = path.substring(path.lastIndexOf('/') + 1);
        Session.Result r = Session.now("ls", path);
        if (r.ok()) {  // a folder
            String made = shell.platform.usbMkdir(tree, doc, name);
            if (made == null) throw new java.io.IOException(T.t("Não foi possível criar a pasta %s", name));
            for (String[] k : r.rows(5)) if (!k[1].equals("c")) toUsb(path + "/" + k[0], tree, made, count);
            return;
        }
        await(cb -> shell.platform.usbExport(tree, doc, Arrays.asList(path), () -> cb.accept(Boolean.TRUE)));
        count[0]++;
        int n = count[0];
        Media.ui(() -> progress(n, 0));
    }

    private void begin(int total) {
        copying = true;
        stop = false;
        bottom.setVisibility(View.VISIBLE);
        bar.setIndeterminate(true);
        status.setText(T.t("Copiando…"));
        shell.pin(this, PKG, T.t("Copiando…"), -1);
    }

    private void progress(int done, int total) {
        if (!copying) return;
        String text = total > 0 ? T.t("Copiando %s de %s", String.valueOf(done), String.valueOf(total)) : T.t("%s arquivos copiados", String.valueOf(done));
        status.setText(text);
        if (total > 0) {
            bar.setIndeterminate(false);
            bar.setProgress(done * 100 / Math.max(1, total));
        }
        shell.pin(this, PKG, T.t("Shield Transfer") + ": " + text, total > 0 ? done * 100 / Math.max(1, total) : -1);
    }

    private void finished(String err, Pane from, Pane to) {
        copying = false;
        boolean cancelled = stop;
        stop = false;
        shell.pin(this, PKG, null, -1);
        bottom.setVisibility(View.GONE);
        if (err != null && !err.isEmpty()) shell.toast(T.t("Não foi possível copiar: %s", err));
        else if (cancelled) shell.toast(T.t("Cópia cancelada"));
        else {
            shell.toast(T.t("Copiado para %s", to.way.get(to.way.size() - 1)[1]));
            from.checked.clear();
            fill(from);
        }
        list(to);
        if (to.place != null && to.place.kind == ANDROID || from.place != null && from.place.kind == ANDROID)
            for (Place p : places) if (p.kind == ANDROID) {  // the free space changed
                loadPlaces(() -> {});
                break;
            }
    }

    @Override
    public void closed() {
        stop = true;
        shell.pin(this, PKG, null, -1);
    }
}
