package com.shield.app.ui.apps;

import android.content.ClipData;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Point;
import android.text.TextUtils;
import android.view.DragEvent;
import android.view.Gravity;
import android.view.MotionEvent;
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
 * Shield Transfer (Transferência on the screen): copies files and folders between the internal storage of Android,
 * Shield OS (the home) and external drives (pen drives and hard drives, through Android or mounted by Shield OS).
 * Two columns side by side, with a handle between them that changes their widths: each one opens a storage and its
 * folders; a file or folder dragged from one column (with the others checked there) is copied to the folder open in
 * the other, or into the folder it is dropped on.
 */
public final class TransferApp extends ShellApp {
    private static final String PKG = "app-transfer";
    private static final int ANDROID = 0, SHIELD = 1, USB = 2;  // USB: a drive reached through Android (a tree of it)

    /** A storage: how it is reached, its name, and where it starts. */
    private static final class Place {
        final int kind;
        final String name, sub, start;  // start: a path (Android, Shield OS), or the id of the drive (USB)
        final int icon, color;
        long total, free;               // bytes, when known: the bar of the space used

        Place(int kind, String name, String sub, String start, int icon, int color) {
            this.kind = kind;
            this.name = name;
            this.sub = sub;
            this.start = start;
            this.icon = icon;
            this.color = color;
        }

        Place space(long total, long free) {
            this.total = total;
            this.free = free;
            return this;
        }
    }

    /** One column: the storage open in it, the folder, what is in it and what is checked. */
    private final class Pane {
        Place place;                                      // null: the list of storages
        String tree;                                      // USB: the access Android gave to the drive
        final List<String[]> way = new ArrayList<>();     // the folders opened: {path or id of the folder, name}
        List<String[]> rows = new ArrayList<>();          // name (or id for USB), "d"/"f", size, shown name
        final Set<String> checked = new LinkedHashSet<>();
        boolean selecting;                                // a row was held: the check boxes show, a tap checks
        final LinearLayout box = Ui.column(c);
        String wanted;                                    // to check when the folder shows (the file of Shield Backup)
        View list;                                        // the rows, lit while something dragged is over the column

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
        page = page(T.t("Transferência"));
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
        left.selecting = false;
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
        all.add(new Place(ANDROID, T.t("Android"), space[0] > 0 ? T.t("%s livres de %s", Ui.size(space[1]), Ui.size(space[0])) : T.t("Armazenamento interno"),
                root == null ? "" : root, R.drawable.ic_portrait, 0xFF34A853).space(space[0], space[1]));
        all.add(new Place(SHIELD, "Shield OS", T.t("Pasta pessoal"), shell.home(), R.drawable.ic_shield, 0xFF3478F6));
        if (shell.isAdmin()) all.add(new Place(SHIELD, T.t("Sistema"), T.t("Todo o Shield OS (administrador)"), "/", R.drawable.ic_gears, 0xFF7A7F87));
        for (String[] u : shell.platform.usbVolumes()) {
            long total = Long.parseLong(u[2]), free = Long.parseLong(u[3]);
            all.add(new Place(USB, u[1], total > 0 ? T.t("%s livres de %s", Ui.size(free), Ui.size(total)) : T.t("Armazenamento externo"), u[0], R.drawable.ic_usb, 0xFFF29900)
                    .space(total, free));
        }
        // partitions Shield OS mounted by itself (Disks): pen drives and hard drives read with its own drivers
        Session.call(m -> {
            if (m.ok()) for (String l : m.text().split("\n")) {
                java.util.regex.Matcher dev = java.util.regex.Pattern.compile("NAME=\"([^\"]*)\".*MOUNTPOINT=\"(/[^\"]*)\"").matcher(l);
                if (!dev.find()) continue;
                String name = dev.group(1), mp = dev.group(2);
                if (!name.startsWith("sd")) continue;  // the virtual disks are not external
                all.add(new Place(SHIELD, mp.substring(mp.lastIndexOf('/') + 1), T.t("Externo  ·  %s", name), mp, R.drawable.ic_disk, 0xFFF29900));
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
        p.selecting = false;
        draw();
        list(p);
    }

    // ---------------- the screen ----------------

    private float split = 0.5f;  // the width of the left column, from 0.25 to 0.75 (the handle in the middle)
    private LinearLayout cols;
    private long handleTapped;

    private void draw() {
        for (Pane p : new Pane[] {left, right})  // the columns keep their views: out of the screen drawn before
            if (p.box.getParent() != null) ((android.view.ViewGroup) p.box.getParent()).removeView(p.box);
        LinearLayout all = Ui.column(c);
        cols = new LinearLayout(c);
        cols.setBackgroundColor(Theme.window());
        for (Pane p : new Pane[] {left, right}) {
            p.box.setBackgroundColor(Theme.window());
            p.box.setOnDragListener((v, e) -> dragged(p, null, v, e));
        }
        cols.addView(left.box, new LinearLayout.LayoutParams(0, -1, split));
        cols.addView(handle(), new LinearLayout.LayoutParams(Ui.dp(18), -1));
        cols.addView(right.box, new LinearLayout.LayoutParams(0, -1, 1 - split));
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
        page.title(T.t("Transferência"), null);
        page.body(all);
        fill(left);
        fill(right);
    }

    /** The bar between the columns: dragged sideways it changes their widths; two taps put them back even. */
    private View handle() {
        View h = new View(c) {
            final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

            @Override
            protected void onDraw(Canvas g) {
                paint.setColor(Theme.line());
                g.drawRect(getWidth() / 2f - Ui.dp(0.5f), 0, getWidth() / 2f + Ui.dp(0.5f), getHeight(), paint);
                paint.setColor(Theme.button());
                float w = Ui.dp(6), hh = Ui.dp(44), x = getWidth() / 2f, y = getHeight() / 2f;
                g.drawRoundRect(x - w / 2, y - hh / 2, x + w / 2, y + hh / 2, w / 2, w / 2, paint);
                paint.setColor(Theme.dim());
                for (int i = -1; i <= 1; i++) g.drawCircle(x, y + i * Ui.dp(9), Ui.dp(1.5f), paint);
            }
        };
        h.setContentDescription(T.t("Ajustar a largura das colunas"));
        h.setClickable(true);
        h.setOnTouchListener((v, e) -> {
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN) {
                long now = android.os.SystemClock.uptimeMillis();
                if (now - handleTapped < 300) setSplit(0.5f);  // two taps: even again
                handleTapped = now;
                v.getParent().requestDisallowInterceptTouchEvent(true);
                return true;
            }
            if (e.getActionMasked() == MotionEvent.ACTION_MOVE && cols != null && cols.getWidth() > 0) {
                int[] at = new int[2];
                cols.getLocationOnScreen(at);
                setSplit((e.getRawX() - at[0]) / cols.getWidth());
                return true;
            }
            return e.getActionMasked() == MotionEvent.ACTION_UP || e.getActionMasked() == MotionEvent.ACTION_CANCEL;
        });
        return h;
    }

    private void setSplit(float f) {
        split = Math.max(0.25f, Math.min(0.75f, f));
        if (cols == null) return;
        ((LinearLayout.LayoutParams) left.box.getLayoutParams()).weight = split;
        ((LinearLayout.LayoutParams) right.box.getLayoutParams()).weight = 1 - split;
        cols.requestLayout();
    }

    /** A column: the storages, or the folder open with its files. */
    private void fill(Pane p) {
        p.box.removeAllViews();
        if (p.place == null) {
            TextView head = Ui.bold(Ui.text(c, T.t("Armazenamentos"), 13, Theme.dim()));
            head.setPadding(Ui.dp(12), Ui.dp(12), Ui.dp(12), Ui.dp(6));
            p.box.addView(head);
            LinearLayout l = Ui.column(c);
            l.setPadding(Ui.dp(8), 0, Ui.dp(8), Ui.dp(8));
            for (Place x : places) l.addView(card(p, x), Ui.wide(8));
            ScrollView sc = new ScrollView(c);
            sc.addView(l);
            p.list = sc;
            p.box.addView(sc, new LinearLayout.LayoutParams(-1, 0, 1));
            return;
        }
        // the top: up (or back to the storages), the folder, and the way to it (or how many are checked)
        LinearLayout top = new LinearLayout(c);
        top.setGravity(Gravity.CENTER_VERTICAL);
        top.setBackgroundColor(Theme.sidebar());
        top.setPadding(0, Ui.dp(4), Ui.dp(8), Ui.dp(4));
        top.addView(Ui.iconButton(c, R.drawable.ic_back, p.way.size() > 1 ? T.t("Pasta acima") : T.t("Armazenamentos"), Theme.fg(), v -> {
            focused = p;
            up(p);
        }), new LinearLayout.LayoutParams(Ui.dp(40), Ui.dp(44)));
        LinearLayout names = Ui.column(c);
        TextView where = Ui.bold(Ui.text(c, p.way.get(p.way.size() - 1)[1], 14, Theme.fg()));
        where.setSingleLine(true);
        where.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        names.addView(where);
        StringBuilder trail = new StringBuilder();
        for (String[] w : p.way) trail.append(trail.length() > 0 ? " › " : "").append(w[1]);
        TextView sub = Ui.text(c, !p.selecting ? trail.toString() : T.t("%s marcados", p.checked.size()), 11, !p.selecting ? Theme.dim() : Theme.accentText());
        sub.setSingleLine(true);
        sub.setEllipsize(TextUtils.TruncateAt.START);
        names.addView(sub);
        top.addView(names, new LinearLayout.LayoutParams(0, -2, 1));
        if (p.selecting) top.addView(Ui.iconButton(c, R.drawable.ic_close, T.t("Cancelar"), Theme.fg(), v -> {  // out of choosing
            p.checked.clear();
            p.selecting = false;
            fill(p);
        }), new LinearLayout.LayoutParams(Ui.dp(40), Ui.dp(44)));
        p.box.addView(top, new LinearLayout.LayoutParams(-1, -2));
        LinearLayout l = Ui.column(c);
        for (String[] x : p.rows) {
            boolean d = x[1].equals("d"), on = p.checked.contains(x[0]);
            View box = null;  // the check boxes only while choosing (a row held)
            if (p.selecting) {
                box = Ui.checkBox(c, on, false);
                box.setOnClickListener(v -> toggle(p, x[0]));
                box.setContentDescription(on ? T.t("Desmarcar %s", x[3]) : T.t("Marcar %s", x[3]));
            }
            View row = entry(d ? R.drawable.ic_folder : kindIcon(x[3]), x[3], d ? null : Ui.size(Long.parseLong(x[2])), box, v -> {
                focused = p;
                if (p.selecting) toggle(p, x[0]);
                else if (d) down(p, x);
            });
            if (on) row.setBackground(Ui.press(new android.graphics.drawable.ColorDrawable((Theme.accent & 0xFFFFFF) | 0x1F000000), 0, Theme.fg()));
            row.setOnLongClickListener(v -> lift(p, x, v));
            if (d) row.setOnDragListener((v, e) -> dragged(p, x, v, e));  // dropped on a folder: into it
            l.addView(row);
        }
        if (p.rows.isEmpty()) {
            LinearLayout none = Ui.column(c);
            none.setGravity(Gravity.CENTER_HORIZONTAL);
            none.setPadding(0, Ui.dp(48), 0, Ui.dp(24));
            none.addView(Ui.icon(c, R.drawable.ic_folder, Theme.dim(), 48), new LinearLayout.LayoutParams(Ui.dp(48), Ui.dp(48)));
            TextView t = Ui.text(c, T.t("Pasta vazia"), 14, Theme.dim());
            t.setGravity(Gravity.CENTER);
            none.addView(t, Ui.wide(8));
            l.addView(none);
        }
        ScrollView sc = new ScrollView(c);
        sc.setFillViewport(true);
        sc.addView(l);
        p.list = sc;
        p.box.addView(sc, new LinearLayout.LayoutParams(-1, 0, 1));
    }

    /** A storage at the start of a column: its icon in a colored circle, name, and the space used. */
    private View card(Pane p, Place x) {
        LinearLayout r = new LinearLayout(c);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(Ui.dp(12), Ui.dp(12), Ui.dp(12), Ui.dp(12));
        r.setBackground(Ui.press(Ui.round(Theme.card(), 14), 14, Theme.fg()));
        r.setElevation(Ui.dp(1));
        android.widget.FrameLayout circle = new android.widget.FrameLayout(c);
        circle.setBackground(Ui.round(x.color, 20));
        circle.addView(Ui.icon(c, x.icon, 0xFFFFFFFF, 20), new android.widget.FrameLayout.LayoutParams(Ui.dp(20), Ui.dp(20), Gravity.CENTER));
        r.addView(circle, new LinearLayout.LayoutParams(Ui.dp(40), Ui.dp(40)));
        LinearLayout t = Ui.column(c);
        t.setPadding(Ui.dp(12), 0, 0, 0);
        TextView n = Ui.bold(Ui.text(c, x.name, 15, Theme.fg()));
        n.setSingleLine(true);
        n.setEllipsize(TextUtils.TruncateAt.END);
        t.addView(n);
        TextView s = Ui.text(c, x.sub, 12, Theme.dim());
        s.setSingleLine(true);
        s.setEllipsize(TextUtils.TruncateAt.END);
        t.addView(s);
        if (x.total > 0) {  // a thin bar of the space used
            ProgressBar used = new ProgressBar(c, null, android.R.attr.progressBarStyleHorizontal);
            used.setMax(1000);
            used.setProgress((int) ((x.total - x.free) * 1000 / x.total));
            used.setProgressTintList(android.content.res.ColorStateList.valueOf(x.color));
            t.addView(used, new LinearLayout.LayoutParams(-1, Ui.dp(4)) {{ topMargin = Ui.dp(6); }});
        }
        r.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
        r.setContentDescription(x.name);
        r.setOnClickListener(v -> choose(p, x));
        return r;
    }

    /** The icon of a file by its kind. */
    private static int kindIcon(String name) {
        String n = name.toLowerCase(java.util.Locale.ROOT), e = n.contains(".") ? n.substring(n.lastIndexOf('.') + 1) : "";
        switch (e) {
            case "jpg": case "jpeg": case "png": case "gif": case "webp": case "heic": case "bmp": case "svg": return R.drawable.ic_media;
            case "mp3": case "ogg": case "oga": case "wav": case "flac": case "m4a": case "aac": case "opus": return R.drawable.ic_music;
            case "mp4": case "mkv": case "webm": case "mov": case "avi": case "3gp": return R.drawable.ic_video;
            case "txt": case "md": case "log": case "csv": case "json": case "xml": case "html": case "pdf": return R.drawable.ic_text;
            case "zip": case "tar": case "gz": case "xz": case "7z": case "rar": case "sxb": return R.drawable.ic_archive;
            case "apk": case "spk": return R.drawable.ic_package;
            default: return R.drawable.ic_file;
        }
    }

    /** A row of a column: icon, name (cut with "…"), a line under it and the check box. */
    private View entry(int icon, String name, String sub, View box, View.OnClickListener tap) {
        LinearLayout r = new LinearLayout(c);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setPadding(Ui.dp(10), Ui.dp(8), Ui.dp(6), Ui.dp(8));
        r.setBackground(Ui.press(null, 0, Theme.fg()));
        r.setOnClickListener(tap);
        r.addView(Ui.icon(c, icon, icon == R.drawable.ic_folder ? Theme.accentText() : Theme.dim(), 22), new LinearLayout.LayoutParams(Ui.dp(22), Ui.dp(22)));
        LinearLayout t = Ui.column(c);
        t.setPadding(Ui.dp(10), 0, Ui.dp(4), 0);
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

    // ---------------- dragging to copy ----------------

    /** What is being dragged: from which column, and the ids of the rows. */
    private static final class Lift {
        final Pane from;
        final List<String> ids;
        View firstView;    // where the finger was when the drag started, and whether it went away from there
        float firstX, firstY;
        boolean moved;

        Lift(Pane from, List<String> ids) {
            this.from = from;
            this.ids = ids;
        }
    }

    /** A long press on a row checks it (the check boxes show) and lifts what is checked, to drag to the other column. */
    private boolean lift(Pane p, String[] x, View row) {
        if (copying) return true;
        focused = p;
        boolean fresh = !p.selecting || !p.checked.contains(x[0]);
        p.selecting = true;
        p.checked.add(x[0]);
        List<String> ids = new ArrayList<>(p.checked);
        String label = ids.size() == 1 ? x[3] : T.t("%s itens", String.valueOf(ids.size()));
        TextView shadowView = Ui.bold(Ui.text(c, label, 14, 0xFFFFFFFF));
        shadowView.setPadding(Ui.dp(14), Ui.dp(8), Ui.dp(14), Ui.dp(8));
        shadowView.setBackground(Ui.round(Theme.accent, 16));
        shadowView.measure(View.MeasureSpec.makeMeasureSpec(Ui.dp(260), View.MeasureSpec.AT_MOST), View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
        shadowView.layout(0, 0, shadowView.getMeasuredWidth(), shadowView.getMeasuredHeight());
        View.DragShadowBuilder shadow = new View.DragShadowBuilder(shadowView) {
            @Override
            public void onProvideShadowMetrics(Point size, Point touch) {
                size.set(Math.max(1, shadowView.getWidth()), Math.max(1, shadowView.getHeight()));
                touch.set(size.x / 2, size.y + Ui.dp(8));
            }

            @Override
            public void onDrawShadow(Canvas g) { shadowView.draw(g); }
        };
        row.startDragAndDrop(ClipData.newPlainText("transferencia", label), shadow, new Lift(p, ids), 0);
        if (fresh) row.post(() -> fill(p));  // the check boxes, once the drag has started from the row
        return true;
    }

    /** A drag over a column (folder null) or over a folder row of it. */
    private boolean dragged(Pane to, String[] folder, View v, DragEvent e) {
        if (!(e.getLocalState() instanceof Lift)) return false;
        Lift l = (Lift) e.getLocalState();
        boolean target = l.from != to && to.place != null;
        switch (e.getAction()) {
            case DragEvent.ACTION_DRAG_STARTED: return true;
            case DragEvent.ACTION_DRAG_LOCATION:
                if (l.firstView == null) {
                    l.firstView = v;
                    l.firstX = e.getX();
                    l.firstY = e.getY();
                } else if (l.firstView != v || Math.hypot(e.getX() - l.firstX, e.getY() - l.firstY) > Ui.dp(24)) l.moved = true;
                return true;
            case DragEvent.ACTION_DRAG_ENTERED:
                if (l.firstView != null && l.firstView != v) l.moved = true;
                if (target) light(folder == null ? to.list : v, true);
                return true;
            case DragEvent.ACTION_DRAG_EXITED:
                light(folder == null ? to.list : v, false);
                return true;
            case DragEvent.ACTION_DROP:
                light(folder == null ? to.list : v, false);
                if (!target) {  // let go where it was held: it only stays checked
                    if (l.moved && (l.from != to || folder == null)) shell.toast(T.t("Solte na outra coluna, numa pasta aberta"));
                    return true;
                }
                copy(l.from, to, l.ids, folder);
                return true;
            case DragEvent.ACTION_DRAG_ENDED:
                light(folder == null ? to.list : v, false);
                return true;
            default: return true;
        }
    }

    private void light(View v, boolean on) {
        if (v == null) return;
        v.setForeground(on ? Ui.round((Theme.accent & 0xFFFFFF) | 0x26000000, 0) : null);
    }

    private void toggle(Pane p, String id) {
        focused = p;
        if (!p.checked.remove(id)) p.checked.add(id);
        if (p.checked.isEmpty()) p.selecting = false;  // nothing checked: out of choosing
        fill(p);
    }

    private void down(Pane p, String[] x) {
        p.way.add(new String[] {p.place.kind == USB ? x[0] : p.child(x[0]), x[3]});
        p.checked.clear();
        p.selecting = false;
        list(p);
    }

    private void up(Pane p) {
        p.checked.clear();
        p.selecting = false;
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
                for (String[] r : got)
                    if (r[3].equals(p.wanted)) {
                        p.checked.add(r[0]);
                        p.selecting = true;
                    }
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

    /** Copies the rows ids of a column to the folder open in the other one (or into the folder row dropped on). */
    private void copy(Pane from, Pane to, List<String> ids, String[] into) {
        if (copying || from.place == null || ids.isEmpty()) return;
        if (to.place == null) {
            shell.toast(T.t("Abra na outra coluna a pasta para onde eles vão"));
            return;
        }
        int a = from.place.kind, b = to.place.kind;
        String dest = into == null ? to.folder() : b == USB ? into[0] : to.child(into[0]);
        java.util.function.Consumer<String> done = err -> finished(err, from, to);
        if (a == SHIELD && b == SHIELD) {
            if (from.folder().equals(dest)) {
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
            for (String[] r : from.rows) if (ids.contains(r[0])) chosen.add(r);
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
            String tree = to.tree, doc = dest;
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
        shell.pin(this, PKG, T.t("Transferência") + ": " + text, total > 0 ? done * 100 / Math.max(1, total) : -1);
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
            from.selecting = false;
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
