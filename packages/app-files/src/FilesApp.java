package com.shield.app.ui.apps;

import android.view.Gravity;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ui.Media;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Trash;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.text.DateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Date;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

public final class FilesApp extends ShellApp {
    // names on disk; the screen shows them in the chosen language
    private static final String[] MAIN = {"Download", "Midia", "Documentos"};
    private static final List<String> MEDIA = Arrays.asList("jpg", "jpeg", "png", "gif", "webp", "heic", "bmp", "mp4", "mkv", "webm", "mov", "m4v", "3gp", "heif", "mp3", "ogg", "wav", "m4a", "flac", "opus", "aac", "oga");
    private static final List<String> DOCS = Arrays.asList("txt", "md", "pdf", "doc", "docx", "odt", "xls", "xlsx", "ods", "csv", "ppt", "pptx", "odp", "rtf", "epub");
    private static final List<String> NO_APP = Arrays.asList("pdf", "doc", "docx", "odt", "xls", "xlsx", "ods", "ppt", "pptx", "odp", "epub", "apk");

    private String dir, base;
    private Page list, root;
    private final List<String> clip = new ArrayList<>();
    private boolean cut;
    private final Set<String> picked = new LinkedHashSet<>();
    private List<String[]> rows = new ArrayList<>();

    // the page another app opened (Disks, Vault, a notice): Back from it returns to that app
    private Page outside;
    private boolean opening;

    // what a program asked when it opened this app: "only:<folder>" shows that folder alone (its files and Nova
    // pasta), "pick:<folder>" lets the person choose a folder, answered in ~/.cache/pasta-escolhida
    private static final int ONLY = 1, PICK = 2, CHOOSE = 3;
    private int mode;
    // CHOOSE: another app asked for files and folders (Shield Backup); the full paths chosen, in any folder
    private ShellApp.Pick asked;
    private final Set<String> chosen = new LinkedHashSet<>();
    // the folders of the home that are not "files" for a backup (the Gallery, the backups, the open Vault)
    private static final List<String> NOT_FILES = Arrays.asList("Midia", "Backup", "Vault");

    public FilesApp(Shell s) { super(s); }

    /** A text newer than the translations of the base. */
    private static String tr(String pt, String en) { return T.lang().equals("en") ? en : pt; }

    private static String mainLabel(int i) { return new String[] {T.t("Download"), T.t("Mídia"), T.t("Documentos")}[i]; }

    @Override
    public void start() {
        root = page(T.t("Arquivos"));
        root.action(R.drawable.ic_download, T.t("Importar do Android"), v -> importFile(null));
        push(root);
        Object[] mk = new Object[5 + MAIN.length];
        System.arraycopy(new Object[] {"run", "", "mkdir", "-p", "--"}, 0, mk, 0, 5);
        for (int i = 0; i < MAIN.length; i++) mk[5 + i] = shell.home() + "/" + MAIN[i];
        Session.call(r -> home(), mk);
        if (dir != null) {
            String d = dir;
            opening = outside != null;  // still the page of who opened it
            place(base);
            go(d);
        }
    }

    /** First page: main folders highlighted, then the others. */
    private void home() {
        String h = shell.home();
        Session.call(r -> {
            LinearLayout tiles = new LinearLayout(c);
            int[] icons = {R.drawable.ic_download, R.drawable.ic_media, R.drawable.ic_text};
            int[] colors = {0xFF3584E4, 0xFF9141AC, 0xFFC88800};
            for (int i = 0; i < MAIN.length; i++) {
                String path = h + "/" + MAIN[i];
                LinearLayout t = Ui.column(c);
                t.setGravity(Gravity.CENTER);
                t.setPadding(0, Theme.dp(16), 0, Theme.dp(14));
                t.setBackground(Ui.press(Ui.round(Theme.card(), 14), 14, Theme.fg()));
                FrameLayout disc = new FrameLayout(c);
                disc.setBackground(Ui.round(colors[i], 26));
                disc.addView(Ui.icon(c, icons[i], 0xFFFFFFFF, 24), new FrameLayout.LayoutParams(Theme.dp(24), Theme.dp(24), Gravity.CENTER));
                t.addView(disc, new LinearLayout.LayoutParams(Theme.dp(52), Theme.dp(52)));
                TextView n = Ui.text(c, mainLabel(i), 14, Theme.fg());
                n.setGravity(Gravity.CENTER);
                n.setSingleLine(true);
                t.addView(n, Ui.wide(8));
                t.setContentDescription(mainLabel(i));
                t.setOnClickListener(v -> place(path));
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
                lp.setMargins(i == 0 ? 0 : Theme.dp(5), 0, i == 2 ? 0 : Theme.dp(5), 0);
                tiles.addView(t, lp);
            }
            Ui.Group mine = new Ui.Group(c, T.t("Suas pastas"), null);
            List<String[]> all = r.rows(5);
            all.sort((a, b) -> a[0].compareToIgnoreCase(b[0]));
            for (String[] x : all)
                if (x[1].equals("d") && !x[0].startsWith(".") && !x[0].equals("Vault") && !Arrays.asList(MAIN).contains(x[0]))
                    mine.add(Ui.nextRow(c, R.drawable.ic_folder, x[0], null, v -> place(h + "/" + x[0])));
            mine.add(Ui.nextRow(c, R.drawable.ic_home, T.t("Pasta pessoal"), h, v -> place(h)));
            Ui.Group places = new Ui.Group(c, T.t("Locais"), null)
                    .add(Ui.nextRow(c, R.drawable.ic_lock, T.t("Cofre"), T.t("Visível quando está aberto"), v -> place(h + "/Vault")))
                    .add(Ui.nextRow(c, R.drawable.ic_trash, T.t("Lixeira"), T.t("Apagados há menos de 30 dias"), v -> Trash.open(this, () -> {})))
                    .add(Ui.nextRow(c, R.drawable.ic_restart, T.t("Temporários"), T.t("Apagados ao desligar"), v -> place("/tmp")))
                    .add(Ui.nextRow(c, R.drawable.ic_shield, T.t("Sistema"), "/", v -> place("/")));
            for (String[] u : shell.platform.usbVolumes())
                places.add(Ui.nextRow(c, R.drawable.ic_usb, u[1], Long.parseLong(u[2]) > 0 ? T.t("Pen drive  ·  %s livres", Ui.size(Long.parseLong(u[3]))) : T.t("Pen drive"), v -> usb(u[0])));
            // partitions that are mounted: virtual disks and pen drives (Disks app, mount)
            Session.call(m -> {
                if (m.ok()) for (String l : m.text().split("\n")) {
                    java.util.regex.Matcher dev = java.util.regex.Pattern.compile("NAME=\"([^\"]*)\".*MOUNTPOINT=\"(/[^\"]*)\"").matcher(l);
                    if (!dev.find()) continue;
                    String name = dev.group(1), mp = dev.group(2);
                    boolean pen = name.startsWith("sd");  // a pen drive or HD, read by Shield OS itself (FAT)
                    places.add(Ui.nextRow(c, pen ? R.drawable.ic_usb : R.drawable.ic_disk, mp.substring(mp.lastIndexOf('/') + 1),
                            pen ? T.t("Pen drive %s  ·  %s", name, mp) : T.t("Partição %s  ·  %s", name, mp), v -> place(mp)));
                }
                root.body(Ui.page(c, tiles, mine, places));
            }, "run", "", "lsblk", "-P");
        }, "ls", h);
    }

    @Override
    public void open(Object arg) {
        if (arg instanceof ShellApp.Pick) {
            asked = (ShellApp.Pick) arg;
            chosen.clear();
            chosen.addAll(asked.chosen);
            selecting = false;
            opening = true;
            mode = CHOOSE;
            place(shell.home());
            return;
        }
        String a = String.valueOf(arg);
        opening = true;
        mode = a.startsWith("only:") ? ONLY : a.startsWith("pick:") ? PICK : 0;
        if (mode == ONLY) place(a.substring(5));
        else if (mode == PICK) {  // from the home, starting in the folder of now
            String at = a.substring(5), h = shell.home();
            place(h);
            if (at.startsWith(h + "/")) go(at);
        } else if (a.startsWith("usb:")) usb(a.substring(4));
        else place(a);
    }

    // ---------- USB drives (reached through Android: never a folder of Shield OS) ----------

    /** Opens a drive; an empty id opens the only one, or asks which. */
    private void usb(String id) {
        boolean ext = opening;
        opening = false;
        List<String[]> all = shell.platform.usbVolumes();
        if (all.isEmpty()) {
            shell.toast(T.t("Nenhum pen drive conectado"));
            return;
        }
        if (id.isEmpty() && all.size() > 1) {
            String[] names = new String[all.size()];
            int[] icons = new int[all.size()];
            Runnable[] acts = new Runnable[all.size()];
            for (int i = 0; i < all.size(); i++) {
                String[] u = all.get(i);
                names[i] = u[1];
                icons[i] = R.drawable.ic_usb;
                acts[i] = () -> {
                    opening = ext;
                    usb(u[0]);
                };
            }
            shell.menu(T.t("Pen drives"), names, icons, acts);
            return;
        }
        String[] vol = all.get(0);
        for (String[] u : all) if (u[0].equals(id)) vol = u;
        String label = vol[1];
        shell.platform.usbAccess(vol[0], tree -> {
            if (tree == null) shell.toast(T.t("Sem acesso ao pen drive. Permita quando o Android perguntar."));
            else {
                opening = ext;
                usbFolder(tree, null, label);
            }
        });
    }

    private void usbFolder(String tree, String doc, String title) {
        Page p = page(title);
        p.title(title, T.t("Pen drive"));
        p.body(Ui.status(c, R.drawable.ic_usb, T.t("Abrindo…"), null));
        if (doc == null) {
            outside = opening ? p : null;
            opening = false;
            detail(p);
        } else push(p);
        shell.platform.usbList(tree, doc, items -> {
            if (items == null) {
                p.body(Ui.status(c, R.drawable.ic_usb, T.t("Pen drive indisponível"), T.t("Ele foi removido ou o Android tirou o acesso.")));
                return;
            }
            items.removeIf(x -> x[1].startsWith("."));
            items.sort((a, b) -> a[2].equals(b[2]) ? a[1].compareToIgnoreCase(b[1]) : a[2].equals("d") ? -1 : 1);
            Ui.Group g = new Ui.Group(c, null, null);
            for (String[] x : items) {
                boolean d = x[2].equals("d");
                long when = Long.parseLong(x[4]);
                String date = when > 0 ? DateFormat.getDateInstance(DateFormat.MEDIUM, T.locale()).format(new Date(when)) : "";
                String[] ls = {x[1], d ? "d" : "f"};
                View end = d ? null : Ui.iconButton(c, R.drawable.ic_more, T.t("Opções de %s", x[1]), Theme.dim(), v -> usbItemMenu(tree, x));
                g.add(Ui.row(c, iconOf(ls), x[1], d ? date : Ui.size(Long.parseLong(x[3])) + (date.isEmpty() ? "" : "  ·  " + date), end, v -> {
                    if (d) usbFolder(tree, x[0], x[1]);
                    else usbOpen(tree, x);
                }));
            }
            p.body(items.isEmpty() ? Ui.status(c, R.drawable.ic_folder, T.t("Pasta vazia"), null) : Ui.page(c, g));
        });
    }

    /** A file of the drive opens from a copy in the temporary folder. */
    private void usbOpen(String tree, String[] x) {
        Session.call(r -> shell.platform.usbImport(tree, Arrays.asList(x[0]), "/tmp/usb", saved -> {
            if (!saved.isEmpty()) openFile(saved.get(0), name(saved.get(0)));
        }), "run", "", "mkdir", "-p", "/tmp/usb");
    }

    private void usbItemMenu(String tree, String[] x) {
        String h = shell.home();
        String[] to = {h + "/" + MAIN[0], h + "/" + MAIN[1], h + "/" + MAIN[2], h};
        shell.menu(x[1], new String[] {T.t("Abrir"), T.t("Copiar para %s", mainLabel(0)), T.t("Copiar para %s", mainLabel(1)), T.t("Copiar para %s", mainLabel(2)), T.t("Copiar para a pasta pessoal")},
                new int[] {R.drawable.ic_file, R.drawable.ic_download, R.drawable.ic_media, R.drawable.ic_text, R.drawable.ic_home}, new Runnable[] {
                        () -> usbOpen(tree, x),
                        () -> usbCopy(tree, x, to[0]), () -> usbCopy(tree, x, to[1]), () -> usbCopy(tree, x, to[2]), () -> usbCopy(tree, x, to[3])});
    }

    private void usbCopy(String tree, String[] x, String folder) {
        shell.platform.usbImport(tree, Arrays.asList(x[0]), folder, saved -> {
            if (!saved.isEmpty()) shell.toast(T.t("Copiado para %s", saved.get(0)));
        });
    }

    /** Sends the chosen files of Shield OS to the top of a drive. */
    private void sendToUsb(List<String> names) {
        List<String[]> all = shell.platform.usbVolumes();
        if (all.isEmpty()) {
            shell.toast(T.t("Nenhum pen drive conectado"));
            return;
        }
        List<String> paths = new ArrayList<>();
        for (String n : names) {
            for (String[] x : rows) if (x[0].equals(n) && x[1].equals("d")) {
                shell.toast(T.t("Pastas não podem ser enviadas: compacte antes"));
                return;
            }
            paths.add(child(n));
        }
        String[] vol = all.get(0);
        shell.platform.usbAccess(vol[0], tree -> {
            if (tree == null) {
                shell.toast(T.t("Sem acesso ao pen drive. Permita quando o Android perguntar."));
                return;
            }
            shell.toast(T.t("Enviando para %s…", vol[1]));
            shell.platform.usbExport(tree, null, paths, () -> {
                shell.toast(T.t("Enviado para %s", vol[1]));
                picked.clear();
                fill();
            });
        });
    }

    private void place(String at) {
        base = at;
        picked.clear();
        if (!opening) mode = 0;  // opened here, not by another program
        list = page("");
        outside = opening ? list : null;
        opening = false;
        list.action(R.drawable.ic_folder_new, T.t("Nova pasta"), v -> newFolder());
        if (mode == 0) list.action(R.drawable.ic_plus, T.t("Adicionar"), v -> addMenu());
        list.onBack = () -> {
            if (mode == CHOOSE) {  // folder by folder up to the start of the choice, then back to who asked
                if (selecting) {  // first out of choosing several
                    endSelecting(true);
                    return true;
                }
                if (dir == null) return false;
                if (dir.equals(shell.home()) || parent(dir).equals(shell.home())) chooseHome();
                else go(parent(dir));
                return true;
            }
            if (!picked.isEmpty()) {
                picked.clear();
                fill();
                return true;
            }
            if (dir.equals(base)) {
                dir = null;
                mode = 0;
                home();
                return false;
            }
            go(parent(dir));
            return true;
        };
        detail(list);
        if (mode == ONLY) hideBack(list);
        if (mode == CHOOSE) chooseHome();
        else go(at);
    }

    /** Without the back button in the bar: the Back of the phone still works. */
    private void hideBack(Page p) {
        android.view.ViewGroup bar = (android.view.ViewGroup) ((android.view.ViewGroup) p.body.getParent()).getChildAt(0);
        for (int i = bar.getChildCount() - 1; i >= 0; i--)
            if (T.t("Voltar").contentEquals(String.valueOf(bar.getChildAt(i).getContentDescription()))) bar.removeViewAt(i);
    }

    /** The folder on the screen is the answer: written for the program that asked, which comes back to the front. */
    private void choose() {
        String d = dir;
        Session.call(r -> {
            if (!r.ok()) {
                shell.toast(r.error());
                return;
            }
            if (mode != PICK || top() != list) return;
            picked.clear();
            dir = base;  // Back leaves from any folder
            shell.back();
        }, "write", shell.home() + "/.cache/pasta-escolhida", d);
    }

    @Override
    public boolean back() {
        if (outside == null || top() != outside) return super.back();
        if (outside.onBack != null && outside.onBack.getAsBoolean()) return true;
        outside = null;
        pop();
        return false;  // the Shell goes back to the app that opened this page
    }

    private static String parent(String p) {
        int i = p.lastIndexOf('/');
        return i <= 0 ? "/" : p.substring(0, i);
    }

    private static String name(String p) { return p.substring(p.lastIndexOf('/') + 1); }

    private static String ext(String n) { return n.substring(n.lastIndexOf('.') + 1).toLowerCase(Locale.ROOT); }

    private static boolean isArchive(String n) { return n.toLowerCase(Locale.ROOT).matches(".*\\.(zip|tar|tar\\.gz|tgz|gz)"); }

    private String child(String n) { return dir.equals("/") ? "/" + n : dir + "/" + n; }

    private void go(String d) {
        if (!d.equals(dir)) picked.clear();
        dir = d;
        String n = d.equals("/") ? T.t("Sistema") : d.equals(shell.home()) ? T.t("Pasta pessoal") : name(d);
        for (int i = 0; i < MAIN.length; i++) if (d.equals(shell.home() + "/" + MAIN[i])) n = mainLabel(i);
        if (mode == PICK) list.title(tr("Pasta de download", "Download folder"), d.equals(shell.home()) ? n : d.substring(shell.home().length() + 1));
        else if (mode == CHOOSE) list.title(asked.title, d.equals(shell.home()) ? n : d.substring(shell.home().length() + 1));
        else list.title(n, d);
        Session.call(r -> {
            if (!d.equals(dir)) return;
            if (!r.ok()) {
                list.body(Ui.status(c, R.drawable.ic_lock, r.status == Session.ENOENT ? T.t("Pasta indisponível") : T.t("Sem acesso"), r.error()));
                return;
            }
            rows = r.rows(5);
            rows.removeIf(x -> x[0].startsWith("."));
            // only folders can be chosen; the Vault keeps nothing while it is closed
            if (mode == PICK) rows.removeIf(x -> !x[1].equals("d") || d.equals(shell.home()) && x[0].equals("Vault"));
            if (mode == CHOOSE && d.equals(shell.home())) rows.removeIf(x -> NOT_FILES.contains(x[0]));
            rows.sort((a, b) -> a[1].equals("d") != b[1].equals("d") ? (a[1].equals("d") ? -1 : 1) : a[0].compareToIgnoreCase(b[0]));
            fill();
        }, "ls", d);
    }

    private int iconOf(String[] x) {
        return x[1].equals("d") ? R.drawable.ic_folder : x[0].endsWith(".spi") ? R.drawable.ic_package : isArchive(x[0]) ? R.drawable.ic_archive
                : MEDIA.contains(ext(x[0])) ? R.drawable.ic_media : R.drawable.ic_file;
    }

    private void fill() {
        shown.clear();
        LinearLayout col = Ui.column(c);
        View content;
        if (rows.isEmpty()) {
            content = Ui.status(c, R.drawable.ic_folder, mode == PICK ? tr("Nenhuma pasta aqui", "No folders here") : T.t("Pasta vazia"),
                    mode == 0 ? T.t("Use os botões acima para criar pastas ou importar arquivos.") : null);
        } else {
            Ui.Group g = new Ui.Group(c, null, null);
            for (String[] x : rows) {
                if (mode == CHOOSE) {
                    g.add(chooseRow(x, child(x[0])));
                    continue;
                }
                boolean d = x[1].equals("d"), sel = picked.contains(x[0]);
                String when = DateFormat.getDateInstance(DateFormat.MEDIUM, T.locale()).format(new Date(Long.parseLong(x[3]) * 1000));
                View end = mode == PICK || !picked.isEmpty() ? null : Ui.iconButton(c, R.drawable.ic_more, T.t("Opções de %s", x[0]), Theme.dim(), v -> itemMenu(x));
                LinearLayout row = Ui.row(c, iconOf(x), x[0], d ? when : Ui.size(Long.parseLong(x[2])) + "  ·  " + when, end, v -> {
                    if (picked.isEmpty()) openItem(x);
                    else toggle(x[0]);
                });
                if (!picked.isEmpty()) row.addView(circle(sel, false, x[0]), 0);  // choosing: a round mark on every row
                if (mode != PICK) row.setOnLongClickListener(v -> {
                    toggle(x[0]);
                    return true;
                });
                g.add(row);
            }
            ScrollView old = list.body.findViewWithTag("files");
            int at = old == null ? 0 : old.getScrollY();
            ScrollView sc = Ui.page(c, g);
            sc.setTag("files");
            sc.post(() -> sc.scrollTo(0, at));
            content = sc;
        }
        if (mode == 0 && !picked.isEmpty()) {
            List<String> every = new ArrayList<>();
            for (String[] x : rows) every.add(x[0]);
            col.addView(selectTop(T.t("%s selecionados", picked.size()), picked.containsAll(every), () -> {
                picked.clear();
                fill();
            }, all -> {
                if (all) picked.addAll(every);
                else picked.clear();
                fill();
            }));
        }
        if (mode == CHOOSE && selecting) col.addView(chooseTop());
        if (mode == 0 && picked.isEmpty() && !clip.isEmpty()) {  // copied or cut: a round button at the bottom right pastes here
            FrameLayout over = new FrameLayout(c);
            over.addView(content, new FrameLayout.LayoutParams(-1, -1));
            ImageView fab = Ui.icon(c, R.drawable.ic_paste, 0xFFFFFFFF, 56);
            fab.setPadding(Theme.dp(16), Theme.dp(16), Theme.dp(16), Theme.dp(16));
            fab.setBackground(Ui.press(Ui.round(Theme.accent, 28), 28, 0xFFFFFFFF));
            fab.setElevation(Theme.dp(8));
            fab.setContentDescription(T.t("Colar aqui"));
            fab.setTooltipText(T.t("Colar aqui"));
            fab.setOnClickListener(v -> paste(new ArrayList<>(clip), dir));
            FrameLayout.LayoutParams fp = new FrameLayout.LayoutParams(Theme.dp(56), Theme.dp(56), Gravity.BOTTOM | Gravity.END);
            fp.setMargins(0, 0, Theme.dp(20), Theme.dp(20));
            over.addView(fab, fp);
            content = over;
        }
        col.addView(content, new LinearLayout.LayoutParams(-1, 0, 1));
        if (mode == PICK) col.addView(chooseBar());
        else if (mode == CHOOSE) col.addView(chosenBar());
        else if (!picked.isEmpty()) col.addView(selectionBar());
        else if (!clip.isEmpty()) col.addView(pasteBar());
        list.body(col);
    }

    // ---------- the round mark and the strip at the top, while choosing ----------

    /** A round mark: blue with a check when chosen, light blue when it goes with a folder chosen, a gray ring if not. */
    private View circle(boolean on, boolean part, String name) {
        FrameLayout f = new FrameLayout(c);
        android.graphics.drawable.GradientDrawable g = new android.graphics.drawable.GradientDrawable();
        g.setShape(android.graphics.drawable.GradientDrawable.OVAL);
        if (on) g.setColor(Theme.accent);
        else if (part) g.setColor((Theme.accent & 0xFFFFFF) | 0x66000000);
        else g.setStroke(Theme.dp(2), Theme.dim());
        f.setBackground(g);
        if (on || part) f.addView(Ui.icon(c, R.drawable.ic_check, 0xFFFFFFFF, 16), new FrameLayout.LayoutParams(Theme.dp(16), Theme.dp(16), Gravity.CENTER));
        f.setContentDescription(on || part ? T.t("Marcado: %s", name) : T.t("Desmarcado: %s", name));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(Theme.dp(22), Theme.dp(22));
        lp.setMarginEnd(Theme.dp(14));
        f.setLayoutParams(lp);
        return f;
    }

    private TextView link(String text, View.OnClickListener l) {
        TextView t = Ui.bold(Ui.text(c, text, 15, Theme.accentText()));
        t.setPadding(Theme.dp(12), Theme.dp(12), Theme.dp(12), Theme.dp(12));
        t.setBackground(Ui.press(null, 10, Theme.accentText()));
        t.setOnClickListener(l);
        return t;
    }

    /** At the top while choosing: Cancelar, how many, and Selecionar tudo (when all are: Desmarcar tudo, or Remover tudo while choosing for a backup). */
    private View selectTop(String count, boolean every, Runnable cancel, java.util.function.Consumer<Boolean> all) {
        LinearLayout b = new LinearLayout(c);
        b.setGravity(Gravity.CENTER_VERTICAL);
        b.setBackgroundColor(Theme.sidebar());
        b.setPadding(Theme.dp(4), 0, Theme.dp(4), 0);
        b.addView(link(T.t("Cancelar"), v -> cancel.run()));
        TextView n = Ui.text(c, count, 14, Theme.fg());
        n.setGravity(Gravity.CENTER);
        n.setSingleLine(true);
        b.addView(n, new LinearLayout.LayoutParams(0, -2, 1));
        b.addView(link(every ? (asked != null ? T.t("Remover tudo") : T.t("Desmarcar tudo")) : T.t("Selecionar tudo"), v -> all.accept(!every)));  // for a backup: Remover tudo
        return b;
    }

    // ---------- choosing files for another app (CHOOSE) ----------

    // choosing several (after a long touch): the round marks and the strip at the top; before: what was chosen then
    private boolean selecting;
    private final Set<String> before = new LinkedHashSet<>();

    /** Chosen itself, or inside a chosen folder. */
    private boolean isChosen(String path) {
        for (String p = path; p.length() > shell.home().length(); p = parent(p)) if (chosen.contains(p)) return true;
        return false;
    }

    /** What is on the screen while choosing (the start or a folder), for Selecionar tudo. */
    private final List<String> shown = new ArrayList<>();

    private void startSelecting() {
        if (selecting) return;
        selecting = true;
        before.clear();
        before.addAll(chosen);
    }

    /** Out of choosing several; undo: back to what was chosen before it. */
    private void endSelecting(boolean undo) {
        if (undo) {
            chosen.clear();
            chosen.addAll(before);
        }
        selecting = false;
        refresh();
    }

    /** A row like the ones of the app: a tap opens a folder or takes the file to who asked; a long touch starts
     * choosing several, with a round mark on every row. */
    private View chooseRow(String[] x, String path) {
        boolean d = x[1].equals("d");
        boolean on = chosen.contains(path), part = !on && isChosen(path);
        shown.add(path);
        String when = DateFormat.getDateInstance(DateFormat.MEDIUM, T.locale()).format(new Date(Long.parseLong(x[3]) * 1000));
        LinearLayout row = Ui.row(c, iconOf(x), x[0], d ? when : Ui.size(Long.parseLong(x[2])) + "  ·  " + when, null, v -> {
            if (selecting) flip(path);
            else if (d) go(path);
            else {  // one file: it goes to the list of who asked, and the app goes back there
                if (!isChosen(path)) chosen.add(path);
                answer();
            }
        });
        if (selecting) row.addView(circle(on, part, x[0]), 0);
        row.setOnLongClickListener(v -> {
            startSelecting();
            if (!isChosen(path)) flip(path);
            else refresh();
            return true;
        });
        return row;
    }

    private void flip(String path) {
        if (!chosen.remove(path)) {
            if (isChosen(path)) {  // inside a folder already chosen: it goes with it
                shell.toast(T.t("Já entra com a pasta escolhida"));
                return;
            }
            chosen.removeIf(p -> p.startsWith(path + "/"));  // a folder takes the place of what was chosen inside it
            chosen.add(path);
        }
        refresh();
    }

    private void refresh() {
        if (dir == null) chooseHome();
        else fill();
    }

    /** The start of the choice, like the first page of the app: Download and Documentos at the top, then the other
     * folders and files of the home. Mídia goes in the backup with the Gallery; the Vault, the Trash, the system and
     * pen drives stay out. */
    private void chooseHome() {
        dir = null;
        String h = shell.home();
        list.title(asked.title, T.t("Arquivos"));
        Session.call(r -> {
            if (dir != null || mode != CHOOSE) return;
            shown.clear();
            LinearLayout tiles = new LinearLayout(c);
            int[] icons = {R.drawable.ic_download, R.drawable.ic_media, R.drawable.ic_text};
            int[] colors = {0xFF3584E4, 0xFF9141AC, 0xFFC88800};
            int n = 0;
            for (int i = 0; i < MAIN.length; i++) {
                if (NOT_FILES.contains(MAIN[i])) continue;
                String path = h + "/" + MAIN[i];
                boolean on = chosen.contains(path);
                shown.add(path);
                FrameLayout t = new FrameLayout(c);
                t.setBackground(Ui.press(Ui.round(Theme.card(), 14), 14, Theme.fg()));
                LinearLayout inner = Ui.column(c);
                inner.setGravity(Gravity.CENTER);
                inner.setPadding(0, Theme.dp(16), 0, Theme.dp(14));
                FrameLayout disc = new FrameLayout(c);
                disc.setBackground(Ui.round(colors[i], 26));
                disc.addView(Ui.icon(c, icons[i], 0xFFFFFFFF, 24), new FrameLayout.LayoutParams(Theme.dp(24), Theme.dp(24), Gravity.CENTER));
                inner.addView(disc, new LinearLayout.LayoutParams(Theme.dp(52), Theme.dp(52)));
                TextView name = Ui.text(c, mainLabel(i), 14, Theme.fg());
                name.setGravity(Gravity.CENTER);
                name.setSingleLine(true);
                inner.addView(name, Ui.wide(8));
                t.addView(inner, new FrameLayout.LayoutParams(-1, -2));
                if (selecting) {
                    View mark = circle(on, false, mainLabel(i));
                    FrameLayout.LayoutParams mp = new FrameLayout.LayoutParams(Theme.dp(22), Theme.dp(22), Gravity.TOP | Gravity.END);
                    mp.setMargins(0, Theme.dp(10), Theme.dp(10), 0);
                    t.addView(mark, mp);
                }
                t.setContentDescription(mainLabel(i));
                t.setOnClickListener(v -> {
                    if (selecting) flip(path);
                    else go(path);
                });
                t.setOnLongClickListener(v -> {
                    startSelecting();
                    if (!isChosen(path)) flip(path);
                    else refresh();
                    return true;
                });
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
                lp.setMargins(n == 0 ? 0 : Theme.dp(5), 0, Theme.dp(5), 0);
                tiles.addView(t, lp);
                n++;
            }
            Ui.Group others = new Ui.Group(c, T.t("Suas pastas"), null);
            List<String[]> all = r.ok() ? r.rows(5) : new ArrayList<>();
            all.removeIf(x -> x[0].startsWith(".") || NOT_FILES.contains(x[0]) || Arrays.asList(MAIN).contains(x[0]));
            all.sort((a, b) -> a[1].equals("d") != b[1].equals("d") ? (a[1].equals("d") ? -1 : 1) : a[0].compareToIgnoreCase(b[0]));
            for (String[] x : all) others.add(chooseRow(x, h + "/" + x[0]));
            LinearLayout col = Ui.column(c);
            col.addView(tiles, Ui.wide(0));
            if (!all.isEmpty()) col.addView(others, Ui.wide(18));
            LinearLayout screen = Ui.column(c);
            if (selecting) screen.addView(chooseTop());
            screen.addView(Ui.page(c, col), new LinearLayout.LayoutParams(-1, 0, 1));
            screen.addView(chosenBar());
            list.body(screen);
        }, "ls", h);
    }

    /** The strip at the top while choosing several: Selecionar tudo is what is on the screen. */
    private View chooseTop() {
        List<String> here = new ArrayList<>(shown);
        boolean inside = dir != null && isChosen(dir);
        boolean every = inside || !here.isEmpty() && chosen.containsAll(here);
        return selectTop(chosen.isEmpty() ? T.t("Nada escolhido") : T.t("%s escolhidos", chosen.size()), every, () -> endSelecting(true), all -> {
            if (inside) {
                shell.toast(T.t("Já entra com a pasta escolhida"));
                return;
            }
            if (!all) chosen.removeAll(here);
            else for (String p : here) {
                chosen.removeIf(q -> q.startsWith(p + "/"));
                chosen.add(p);
            }
            refresh();
        });
    }

    /** At the bottom while choosing for another app: Cancelar (nothing changes there) and Selecionar. */
    private View chosenBar() {
        LinearLayout b = new LinearLayout(c);
        b.setBackgroundColor(Theme.sidebar());
        b.setPadding(Theme.dp(12), Theme.dp(8), Theme.dp(12), Theme.dp(8));
        TextView cancel = Ui.button(c, T.t("Cancelar"), Ui.FLAT, v -> {
            asked = null;
            mode = 0;
            selecting = false;
            dir = base;
            shell.returnFrom(this);  // from any folder: Back would go up one
        });
        TextView use = Ui.button(c, T.t("Selecionar"), Ui.SUGGESTED, v -> answer());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
        lp.setMarginEnd(Theme.dp(6));
        b.addView(cancel, lp);
        LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(0, -2, 1);
        rp.setMarginStart(Theme.dp(6));
        b.addView(use, rp);
        return b;
    }

    /** What was chosen goes to who asked, and the app goes back there. */
    private void answer() {
        ShellApp.Pick p = asked;
        List<String> out = new ArrayList<>(chosen);
        asked = null;
        mode = 0;
        selecting = false;
        dir = base;
        shell.returnFrom(this);
        if (p != null) p.done.accept(out);
    }

    private void toggle(String n) {
        if (!picked.remove(n)) picked.add(n);
        fill();
    }

    private LinearLayout bar(String label) {
        LinearLayout b = new LinearLayout(c);
        b.setGravity(Gravity.CENTER_VERTICAL);
        b.setBackgroundColor(Theme.sidebar());
        b.setPadding(Theme.dp(16), Theme.dp(4), Theme.dp(4), Theme.dp(4));
        TextView t = Ui.text(c, label, 14, Theme.fg());
        t.setSingleLine(true);
        b.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
        return b;
    }

    private View selectionBar() {
        LinearLayout b = bar(T.t("%s selecionados", picked.size()));
        b.addView(Ui.iconButton(c, R.drawable.ic_copy, T.t("Copiar"), Theme.fg(), v -> take(false, picked)));
        b.addView(Ui.iconButton(c, R.drawable.ic_move, T.t("Recortar"), Theme.fg(), v -> take(true, picked)));
        b.addView(Ui.iconButton(c, R.drawable.ic_archive, T.t("Compactar"), Theme.fg(), v -> compress(new ArrayList<>(picked))));
        if (!shell.platform.usbVolumes().isEmpty()) b.addView(Ui.iconButton(c, R.drawable.ic_usb, T.t("Enviar para o pen drive"), Theme.fg(), v -> sendToUsb(new ArrayList<>(picked))));
        b.addView(Ui.iconButton(c, R.drawable.ic_trash, T.t("Apagar"), Theme.danger(), v -> delete(new ArrayList<>(picked))));
        return b;
    }

    private View chooseBar() {
        FrameLayout b = new FrameLayout(c);
        b.setBackgroundColor(Theme.sidebar());
        b.setPadding(Theme.dp(16), Theme.dp(8), Theme.dp(16), Theme.dp(8));
        b.addView(Ui.button(c, tr("Usar esta pasta", "Use this folder"), Ui.SUGGESTED, v -> choose()), new FrameLayout.LayoutParams(-1, -2));
        return b;
    }

    private View pasteBar() {
        LinearLayout b = bar(T.t("%s para colar", clip.size()));  // the button that pastes floats over the list
        b.addView(Ui.iconButton(c, R.drawable.ic_close, T.t("Cancelar"), Theme.fg(), v -> {
            clip.clear();
            fill();
        }));
        return b;
    }

    private void take(boolean move, Iterable<String> names) {
        clip.clear();
        for (String n : names) clip.add(child(n));
        cut = move;
        picked.clear();
        fill();
    }

    /** One item at a time, always with a free name: nothing is overwritten. */
    private void paste(List<String> items, String to) {
        if (items.isEmpty()) {
            clip.clear();  // pasted: the round Colar aqui goes away (copied or cut)
            go(dir);
            return;
        }
        String src = items.remove(0);
        if ((to + "/").startsWith(src + "/")) {
            shell.toast(T.t("Não dá para colar uma pasta dentro dela mesma"));
            paste(items, to);
            return;
        }
        unused(to, name(src), 0, p -> {
            Session.Callback next = r -> {
                if (!r.ok()) shell.toast(r.error());
                paste(items, to);
            };
            if (cut) Session.call(next, "run", "", "mv", "--", src, p);
            else Session.call(next, "run", "", "cp", "-r", "--", src, p);
        });
    }

    private void openItem(String[] x) {
        String p = child(x[0]);
        if (x[1].equals("d")) go(p);
        else if (dir.equals("/usr/share/applications") && x[0].endsWith(".app")) shell.launch(x[0].substring(0, x[0].length() - 4), null);
        else if (isArchive(x[0])) shell.dialog(T.t("Extrair “%s”?", x[0]), T.t("O conteúdo vai para uma pasta nova aqui mesmo."), null)
                .button(T.t("Extrair"), Ui.SUGGESTED, () -> extract(p)).button(T.t("Cancelar"), Ui.FLAT, null);
        else openFile(p, x[0]);
    }

    /** Opens a file with the app of its type. */
    private void openFile(String p, String n) {
        String e = ext(n);
        if (n.endsWith(".spi")) shell.launch("installer", p);
        else if (Media.kind(e) == Media.PHOTO || Media.kind(e) == Media.VIDEO) shell.launch("gallery", p);  // videos play in the Gallery
        else if (Media.kind(e) == Media.AUDIO) shell.launch("music", p);
        else if (n.endsWith(".sbk") && child(n).equals(p)) {  // a backup of Shield Backup: opened there, not as text; here, copy or compress it
            List<String> one = new ArrayList<>(Arrays.asList(n));
            shell.menu(n, new String[] {T.t("Copiar"), T.t("Compactar")}, new int[] {R.drawable.ic_copy, R.drawable.ic_archive},
                    new Runnable[] {() -> take(false, one), () -> compress(one)});
        }
        else if (MEDIA.contains(e) || NO_APP.contains(e) || n.endsWith(".sbk")) shell.dialog(T.t("Nenhum aplicativo abre este arquivo"), n, null).button(T.t("Fechar"), Ui.FLAT, null);
        else shell.launch("editor", p);
    }

    private void extract(String p) {
        shell.toast(T.t("Extraindo…"));
        Session.call(r -> {
            shell.toast(r.ok() ? T.t("Extraído em “%s”", name(r.text().trim())) : r.error());
            go(dir);
        }, "run", "", "extract", "--", p);
    }

    private void compress(List<String> names) {
        String first = names.get(0);
        shell.ask(T.t("Compactar"), null, T.t("Nome do arquivo"), (names.size() == 1 ? first : name(dir)) + ".zip", false, T.t("Compactar"), n -> {
            if (badName(n)) return;
            unused(dir, n.endsWith(".zip") ? n : n + ".zip", 0, out -> {
                Object[] a = new Object[5 + names.size()];
                System.arraycopy(new Object[] {"run", "", "zip", "--", out}, 0, a, 0, 5);
                for (int i = 0; i < names.size(); i++) a[5 + i] = child(names.get(i));
                Session.call(this::finish, a);
            });
        });
    }

    private void delete(List<String> names) {
        List<String> paths = new ArrayList<>();
        for (String n : names) paths.add(child(n));
        Trash.delete(shell, paths, () -> {
            picked.clear();
            go(dir);
        });
    }

    private void finish(Session.Result r) {
        if (!r.ok()) shell.toast(r.error());
        picked.clear();
        go(dir);
    }

    private boolean badName(String n) {
        if (!n.contains("/") && !n.equals(".") && !n.equals("..")) return false;
        shell.toast(T.t("Nome inválido"));
        return true;
    }

    private void newFolder() {
        shell.ask(T.t("Nova pasta"), null, T.t("Nome da pasta"), null, false, T.t("Criar"), n -> {
            if (!badName(n)) Session.call(this::finish, "run", "", "mkdir", "--", child(n));
        });
    }

    private void addMenu() {
        shell.menu(T.t("Adicionar"), new String[] {T.t("Novo arquivo de texto"), T.t("Importar do Android")}, new int[] {R.drawable.ic_text, R.drawable.ic_download}, new Runnable[] {
                () -> shell.ask(T.t("Novo arquivo de texto"), null, T.t("Nome do arquivo"), T.t("documento.txt"), false, T.t("Criar"), n -> {
                    if (!badName(n)) unused(dir, n, 0, p -> Session.call(r -> {
                        if (r.ok()) shell.launch("editor", p);
                        else finish(r);
                    }, "write", p, ""));
                }),
                () -> importFile(dir)});
    }

    /** Without a set folder, each file goes to the folder of its type. */
    private void importFile(String to) {
        String h = shell.home();
        shell.platform.importFiles(new String[] {"*/*"}, n -> to != null ? to : h + "/" + MAIN[MEDIA.contains(ext(n)) ? 1 : DOCS.contains(ext(n)) ? 2 : 0], saved -> {
            if (saved.isEmpty()) return;
            shell.toast(saved.size() == 1 ? T.t("%s importado", name(saved.get(0))) : T.t("%s arquivos importados", saved.size()));
            if (dir != null) go(dir);
            else place(parent(saved.get(0)));
        });
    }

    private void unused(String d, String n, int i, java.util.function.Consumer<String> cb) {
        int dot = n.lastIndexOf('.');
        String stem = dot > 0 ? n.substring(0, dot) : n, e = dot > 0 ? n.substring(dot) : "";
        String p = (d.equals("/") ? "" : d) + "/" + (i == 0 ? n : stem + " (" + i + ")" + e);
        Session.call(r -> {
            if (r.ok()) unused(d, n, i + 1, cb);
            else cb.accept(p);
        }, "exists", p);
    }

    private void itemMenu(String[] x) {
        String p = child(x[0]);
        List<String> one = new ArrayList<>(Arrays.asList(x[0]));
        boolean arc = !x[1].equals("d") && isArchive(x[0]);
        shell.menu(x[0], new String[] {T.t("Selecionar"), arc ? T.t("Extrair") : T.t("Compactar"), T.t("Renomear"), T.t("Copiar"), T.t("Recortar"), T.t("Detalhes"), T.t("Apagar")},
                new int[] {R.drawable.ic_check, R.drawable.ic_archive, R.drawable.ic_edit, R.drawable.ic_copy, R.drawable.ic_move, R.drawable.ic_info, R.drawable.ic_trash}, new Runnable[] {
                        () -> toggle(x[0]),
                        () -> {
                            if (arc) extract(p);
                            else compress(one);
                        },
                        () -> rename(x),
                        () -> take(false, one),
                        () -> take(true, one),
                        () -> {
                            TextView t = Ui.text(c, p + "\n\n" + x[4] + "\n" + Ui.size(Long.parseLong(x[2])), 15, Theme.fg());
                            t.setTextIsSelectable(true);
                            shell.dialog(x[0], null, t).button(T.t("Fechar"), Ui.FLAT, null);
                        },
                        () -> delete(one)});
    }

    /** Ctrl+C, Ctrl+X, Ctrl+V, Ctrl+A, Delete and F2 in a folder. */
    @Override
    public boolean key(android.view.KeyEvent e) {
        if (dir == null || list == null || mode == PICK) return false;
        int k = e.getKeyCode();
        boolean ctrl = e.isCtrlPressed();
        if (ctrl && k == android.view.KeyEvent.KEYCODE_A) {
            for (String[] x : rows) picked.add(x[0]);
            fill();
        } else if (ctrl && (k == android.view.KeyEvent.KEYCODE_C || k == android.view.KeyEvent.KEYCODE_X)) {
            if (!picked.isEmpty()) take(k == android.view.KeyEvent.KEYCODE_X, new ArrayList<>(picked));
        } else if (ctrl && k == android.view.KeyEvent.KEYCODE_V) {
            if (!clip.isEmpty()) paste(new ArrayList<>(clip), dir);
        } else if (k == android.view.KeyEvent.KEYCODE_FORWARD_DEL || (k == android.view.KeyEvent.KEYCODE_DEL && !picked.isEmpty())) {
            if (!picked.isEmpty()) delete(new ArrayList<>(picked));
        } else if (k == android.view.KeyEvent.KEYCODE_F2) {
            if (picked.size() == 1) {
                String n = picked.iterator().next();
                for (String[] x : rows) if (x[0].equals(n)) rename(x);
            }
        } else return false;
        return true;
    }

    private void rename(String[] x) {
        String p = child(x[0]);
        shell.ask(T.t("Renomear"), null, T.t("Novo nome"), x[0], false, T.t("Renomear"), n -> {
            if (badName(n) || n.equals(x[0])) return;
            Session.call(r -> {
                if (r.ok()) shell.toast(T.t("Já existe um item com esse nome"));
                else Session.call(this::finish, "run", "", "mv", "--", p, child(n));
            }, "exists", child(n));
        });
    }

    @Override
    public void resumed() {
        if (dir != null) go(dir);
        else if (root != null) home();
    }
}
