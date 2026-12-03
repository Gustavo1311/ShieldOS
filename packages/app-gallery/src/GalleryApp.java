package com.shield.app.ui.apps;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.media.ExifInterface;
import android.media.MediaMetadataRetriever;
import android.os.ParcelFileDescriptor;
import android.system.Os;
import android.system.OsConstants;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ListView;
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
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.function.Consumer;

/** Fotos e videos do Shield OS. Cada album e uma pasta dentro de Midia. */
public final class GalleryApp extends ShellApp {
    static final class Item {
        final String path, name;
        final long size, date;
        final int kind;

        Item(String dir, String[] x) {
            name = x[0];
            path = dir + "/" + name;
            size = Long.parseLong(x[2]);
            date = Long.parseLong(x[3]);
            kind = Media.kind(name);
        }
    }

    private Page root, albumPage, viewer;
    private boolean albumsTab;
    private String album;  // pasta do album aberto
    private List<Item> all = new ArrayList<>();
    private Map<String, List<Item>> albums = new LinkedHashMap<>();
    private final Set<String> picked = new LinkedHashSet<>();
    private Grid grid;

    public GalleryApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    private String base() { return shell.home() + "/Midia"; }

    private static String parent(String p) { return p.substring(0, Math.max(1, p.lastIndexOf('/'))); }

    private static String leaf(String p) { return p.substring(p.lastIndexOf('/') + 1); }

    private String label(String dir) {
        return dir.equals(base() + "/Camera") ? T.t("Câmera") : dir.equals(shell.home() + "/Download") ? T.t("Download") : leaf(dir);
    }

    @Override
    public void start() {
        root = page(T.t("Galeria"));
        root.action(R.drawable.ic_folder_new, T.t("Novo álbum"), v -> newAlbum(d -> refresh()));
        root.action(R.drawable.ic_download, T.t("Importar do Android"), v -> bring(base()));
        root.onBack = this::unpick;
        albumPage = viewer = null;
        album = null;
        grid = null;
        push(root);
        show();
        refresh();
    }

    @Override
    public void resumed() {
        if (viewer != null) shell.fullscreen(true, false);
        refresh();
    }

    private boolean unpick() {
        if (picked.isEmpty()) return false;
        picked.clear();
        show();
        return true;
    }

    private static void list(String dir, List<Item> into, List<String> folders) {
        for (String[] x : Session.now("ls", dir).rows(5)) {
            if (x[0].startsWith(".")) continue;
            if (x[1].equals("d")) {
                if (folders != null) folders.add(dir + "/" + x[0]);
            } else if (Media.kind(x[0]) == Media.PHOTO || Media.kind(x[0]) == Media.VIDEO) into.add(new Item(dir, x));
        }
        into.sort((a, b) -> a.date != b.date ? Long.compare(b.date, a.date) : b.name.compareTo(a.name));
    }

    private void refresh() {
        String b = base(), down = shell.home() + "/Download";
        Media.async(() -> {
            Session.now("run", "", "mkdir", "-p", "--", b);
            List<Item> found = new ArrayList<>();
            List<String> dirs = new ArrayList<>();
            list(b, found, dirs);
            dirs.sort(String::compareToIgnoreCase);
            Map<String, List<Item>> by = new LinkedHashMap<>();
            dirs.add(down);
            for (String d : dirs) {
                List<Item> in = new ArrayList<>();
                list(d, in, null);
                if (d.equals(down) && in.isEmpty()) continue;
                by.put(d, in);
                found.addAll(in);
            }
            found.sort((x, y) -> x.date != y.date ? Long.compare(y.date, x.date) : y.name.compareTo(x.name));
            Media.ui(() -> {
                all = found;
                albums = by;
                show();
            });
        });
    }

    // ---------------- listas ----------------

    private void show() {
        if (albumPage != null && album != null) {
            List<Item> in = albums.get(album);
            albumPage.title(label(album), in == null ? "" : count(in.size()));
            albumPage.body(content(in == null ? new ArrayList<>() : in));
            return;
        }
        LinearLayout col = Ui.column(c), tabs = new LinearLayout(c);
        tabs.setPadding(Theme.dp(12), Theme.dp(8), Theme.dp(12), Theme.dp(8));
        for (int i = 0; i < 2; i++) {
            boolean mine = i == 1;
            TextView t = Ui.button(c, mine ? T.t("Álbuns") : T.t("Tudo"), albumsTab == mine ? Ui.SUGGESTED : Ui.FLAT, v -> {
                albumsTab = mine;
                picked.clear();
                show();
            });
            LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, -2, 1);
            p.setMargins(Theme.dp(4), 0, Theme.dp(4), 0);
            tabs.addView(t, p);
        }
        col.addView(tabs);
        col.addView(albumsTab ? albumList() : content(all), new LinearLayout.LayoutParams(-1, 0, 1));
        root.body(col);
    }

    private static String count(int n) { return n == 1 ? T.t("1 item") : T.t("%s itens", n); }

    private View content(List<Item> items) {
        if (items.isEmpty()) return Ui.status(c, R.drawable.ic_media, T.t("Nenhuma foto ainda"), T.t("Tire uma foto com a Câmera ou importe do Android."));
        int first = grid == null ? 0 : grid.getFirstVisiblePosition();
        LinearLayout col = Ui.column(c);
        grid = new Grid(items);
        col.addView(grid, new LinearLayout.LayoutParams(-1, 0, 1));
        Grid g = grid;
        g.post(() -> g.setSelection(first));
        if (!picked.isEmpty()) col.addView(pickedBar());
        return col;
    }

    private View albumList() {
        Ui.Group g = new Ui.Group(c, null, null);
        for (Map.Entry<String, List<Item>> e : albums.entrySet()) {
            LinearLayout r = Ui.row(c, 0, label(e.getKey()), count(e.getValue().size()), Ui.icon(c, R.drawable.ic_next, Theme.dim(), 18), v -> openAlbum(e.getKey()));
            ImageView i = new ImageView(c);
            i.setScaleType(ImageView.ScaleType.CENTER_CROP);
            i.setBackground(Ui.round(Theme.button(), 10));
            Ui.clip(i, 10);
            if (!e.getValue().isEmpty()) {
                Item x = e.getValue().get(0);
                Media.thumb(i, x.path, x.size + "." + x.date, Theme.dp(64));
            }
            LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(Theme.dp(64), Theme.dp(64));
            p.setMarginEnd(Theme.dp(14));
            r.addView(i, 0, p);
            g.add(r);
        }
        if (albums.isEmpty()) return Ui.status(c, R.drawable.ic_folder, T.t("Nenhum álbum"), T.t("Crie um álbum com o botão acima."));
        return Ui.page(c, g);
    }

    private void openAlbum(String dir) {
        album = dir;
        picked.clear();
        grid = null;
        albumPage = page(label(dir));
        albumPage.action(R.drawable.ic_download, T.t("Importar do Android"), v -> bring(dir));
        if (!dir.equals(shell.home() + "/Download")) albumPage.action(R.drawable.ic_more, T.t("Opções do álbum"), v -> albumMenu(dir));
        albumPage.onBack = () -> {
            if (unpick()) return true;
            albumPage = null;
            album = null;
            grid = null;
            pop();
            show();
            return true;
        };
        push(albumPage);
        show();
    }

    private void albumMenu(String dir) {
        shell.menu(label(dir), new String[] {T.t("Renomear álbum"), T.t("Apagar álbum")}, new int[] {R.drawable.ic_edit, R.drawable.ic_trash}, new Runnable[] {
                () -> shell.ask(T.t("Renomear álbum"), null, T.t("Nome do álbum"), leaf(dir), false, T.t("Renomear"), n -> {
                    if (bad(n) || n.equals(leaf(dir))) return;
                    String to = base() + "/" + n;
                    rename(dir, to, () -> {
                        album = to;
                        refresh();
                    });
                }),
                () -> {
                    List<Item> in = albums.get(dir);
                    shell.dialog(T.t("Apagar o álbum “%s”?", label(dir)), T.t("%s serão apagados. Não é possível desfazer.", count(in == null ? 0 : in.size())), null)
                            .button(T.t("Apagar"), Ui.DESTRUCTIVE, () -> Session.call(r -> {
                                if (!r.ok()) shell.toast(r.error());
                                back();
                                refresh();
                            }, "run", "", "rm", "-r", "--", dir))
                            .button(T.t("Cancelar"), Ui.FLAT, null);
                }});
    }

    private boolean bad(String n) {
        if (!n.contains("/") && !n.startsWith(".")) return false;
        shell.toast(T.t("Nome inválido"));
        return true;
    }

    private void rename(String from, String to, Runnable then) {
        Session.call(r -> {
            if (r.ok()) shell.toast(T.t("Já existe um item com esse nome"));
            else Session.call(m -> {
                if (m.ok()) then.run();
                else shell.toast(m.error());
            }, "run", "", "mv", "--", from, to);
        }, "exists", to);
    }

    private void newAlbum(Consumer<String> then) {
        shell.ask(T.t("Novo álbum"), null, T.t("Nome do álbum"), null, false, T.t("Criar"), n -> {
            if (bad(n)) return;
            String d = base() + "/" + n;
            Session.call(r -> {
                if (r.ok()) then.accept(d);
                else shell.toast(r.error());
            }, "run", "", "mkdir", "--", d);
        });
    }

    private void bring(String to) {
        shell.platform.importFiles(new String[] {"image/*", "video/*"}, n -> to, saved -> {
            if (!saved.isEmpty()) shell.toast(saved.size() == 1 ? T.t("%s importado", leaf(saved.get(0))) : T.t("%s arquivos importados", saved.size()));
            refresh();
        });
    }

    private View pickedBar() {
        LinearLayout b = new LinearLayout(c);
        b.setGravity(Gravity.CENTER_VERTICAL);
        b.setBackgroundColor(Theme.sidebar());
        b.setPadding(Theme.dp(16), Theme.dp(4), Theme.dp(4), Theme.dp(4));
        TextView t = Ui.text(c, T.t("%s selecionados", picked.size()), 14, Theme.fg());
        t.setSingleLine(true);
        b.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
        List<String> now = new ArrayList<>(picked);
        b.addView(Ui.iconButton(c, R.drawable.ic_move, T.t("Mover para álbum"), Theme.fg(), v -> transfer(now, false)));
        b.addView(Ui.iconButton(c, R.drawable.ic_copy, T.t("Copiar para álbum"), Theme.fg(), v -> transfer(now, true)));
        b.addView(Ui.iconButton(c, R.drawable.ic_upload, T.t("Salvar no celular"), Theme.fg(), v -> export(now)));
        b.addView(Ui.iconButton(c, R.drawable.ic_trash, T.t("Apagar"), Theme.danger(), v -> delete(now)));
        b.addView(Ui.iconButton(c, R.drawable.ic_close, T.t("Cancelar seleção"), Theme.fg(), v -> unpick()));
        return b;
    }

    // ---------------- acoes ----------------

    private void transfer(List<String> files, boolean copy) {
        List<String> dirs = new ArrayList<>(albums.keySet()), names = new ArrayList<>();
        dirs.remove(shell.home() + "/Download");
        List<Runnable> acts = new ArrayList<>();
        for (String d : dirs) {
            names.add(label(d));
            acts.add(() -> transfer(files, d, copy));
        }
        names.add(T.t("Novo álbum"));
        acts.add(() -> newAlbum(d -> transfer(files, d, copy)));
        int[] icons = new int[names.size()];
        java.util.Arrays.fill(icons, R.drawable.ic_folder);
        icons[icons.length - 1] = R.drawable.ic_folder_new;
        shell.menu(copy ? T.t("Copiar para álbum") : T.t("Mover para álbum"), names.toArray(new String[0]), icons, acts.toArray(new Runnable[0]));
    }

    private void transfer(List<String> files, String to, boolean copy) {
        Media.async(() -> {
            String error = null;
            for (String f : files) {
                if (!copy && parent(f).equals(to)) continue;
                String p = Media.unused(to, leaf(f));
                try {
                    if (copy) Media.copy(f, p);
                    else {
                        Session.Result r = Session.now("run", "", "mv", "--", f, p);
                        if (!r.ok()) error = r.error();
                    }
                } catch (java.io.IOException e) {
                    error = e.getMessage();
                }
            }
            String err = error;
            Media.ui(() -> {
                shell.toast(err != null ? err : copy ? T.t("Copiado para %s", label(to)) : T.t("Movido para %s", label(to)));
                picked.clear();
                if (viewer != null && !copy) closeViewer();
                refresh();
            });
        });
    }

    private void export(List<String> files) {
        shell.dialog(T.t("Salvar no celular?"), T.t("Outros aplicativos do Android poderão ver a cópia."), null)
                .button(T.t("Salvar"), Ui.SUGGESTED, () -> {
                    shell.platform.exportFiles(files);
                    unpick();
                }).button(T.t("Cancelar"), Ui.FLAT, null);
    }

    private void delete(List<String> files) {
        shell.dialog(files.size() == 1 ? T.t("Apagar “%s”?", leaf(files.get(0))) : T.t("Apagar %s itens?", files.size()), T.t("Não é possível desfazer."), null)
                .button(T.t("Apagar"), Ui.DESTRUCTIVE, () -> {
                    Object[] a = new Object[4 + files.size()];
                    System.arraycopy(new Object[] {"run", "", "rm", "--"}, 0, a, 0, 4);
                    for (int i = 0; i < files.size(); i++) a[4 + i] = files.get(i);
                    Session.call(r -> {
                        if (!r.ok()) shell.toast(r.error());
                        picked.clear();
                        if (viewer != null) closeViewer();
                        refresh();
                    }, a);
                }).button(T.t("Cancelar"), Ui.FLAT, null);
    }

    private void info(Item x) {
        Media.async(() -> {
            StringBuilder s = new StringBuilder();
            line(s, T.t("Nome"), x.name);
            line(s, T.t("Formato"), Media.ext(x.name).toUpperCase(Locale.ROOT) + " (" + Media.mime(x.name) + ")");
            line(s, T.t("Tamanho"), Ui.size(x.size));
            String taken = null, device = null;
            boolean place = false;
            try (ParcelFileDescriptor f = Session.open(x.path, false)) {
                if (x.kind == Media.PHOTO) {
                    BitmapFactory.Options o = new BitmapFactory.Options();
                    o.inJustDecodeBounds = true;
                    BitmapFactory.decodeFileDescriptor(f.getFileDescriptor(), null, o);
                    if (o.outWidth > 0) line(s, T.t("Resolução"), o.outWidth + " × " + o.outHeight);
                    Os.lseek(f.getFileDescriptor(), 0, OsConstants.SEEK_SET);
                    ExifInterface e = new ExifInterface(f.getFileDescriptor());
                    taken = e.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL);
                    if (e.getAttribute(ExifInterface.TAG_MODEL) != null)
                        device = (e.getAttribute(ExifInterface.TAG_MAKE) == null ? "" : e.getAttribute(ExifInterface.TAG_MAKE) + " ") + e.getAttribute(ExifInterface.TAG_MODEL);
                    place = e.getLatLong(new float[2]);
                } else {
                    MediaMetadataRetriever m = new MediaMetadataRetriever();
                    try {
                        m.setDataSource(f.getFileDescriptor());
                        String w = m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_WIDTH), h = m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_HEIGHT);
                        if (w != null && h != null) line(s, T.t("Resolução"), w + " × " + h);
                        String d = m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_DURATION);
                        if (d != null) line(s, T.t("Duração"), Media.time(Long.parseLong(d)));
                        place = m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_LOCATION) != null;
                    } finally {
                        m.release();
                    }
                }
            } catch (Exception ignored) {
                // arquivo danificado: mostra o que der
            }
            line(s, T.t("Data"), taken != null ? taken.replaceFirst("(\\d+):(\\d+):(\\d+)", "$3/$2/$1")
                    : DateFormat.getDateTimeInstance(DateFormat.LONG, DateFormat.SHORT, T.locale()).format(new Date(x.date * 1000)));
            line(s, T.t("Pasta"), parent(x.path));
            if (device != null) line(s, T.t("Aparelho"), device);
            line(s, T.t("Localização"), place ? T.t("gravada no arquivo") : T.t("não gravada"));
            Media.ui(() -> {
                TextView t = Ui.text(c, s.toString().trim(), 15, Theme.fg());
                t.setTextIsSelectable(true);
                t.setLineSpacing(Theme.dp(4), 1);
                shell.dialog(T.t("Informações"), null, t).button(T.t("Fechar"), Ui.FLAT, null);
            });
        });
    }

    private static void line(StringBuilder s, String k, String v) { s.append(k).append(": ").append(v).append("\n"); }

    // ---------------- foto em tela cheia ----------------

    private List<Item> roll;
    private int at;
    private PhotoView photo;
    private TextView caption;
    private View play, top, bottom;
    private boolean external;  // aberta por outro aplicativo: Voltar devolve a ele

    @Override
    public void open(Object arg) {
        String p = (String) arg;
        Media.async(() -> {
            List<Item> near = new ArrayList<>();
            list(parent(p), near, null);
            Media.ui(() -> {
                for (int i = 0; i < near.size(); i++) if (near.get(i).path.equals(p)) {
                    view(near, i);
                    external = true;
                    return;
                }
                shell.toast(T.t("Não encontrado"));
            });
        });
    }

    private void view(List<Item> items, int index) {
        if (viewer != null) closeViewer();
        roll = items;
        at = index;
        FrameLayout f = new FrameLayout(c);
        f.setBackgroundColor(Color.BLACK);
        photo = new PhotoView(c, this::turn, () -> {
            int v = top.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE;
            top.setVisibility(v);
            bottom.setVisibility(v);
        });
        f.addView(photo, new FrameLayout.LayoutParams(-1, -1));
        play = Ui.iconButton(c, R.drawable.ic_play, T.t("Reproduzir"), Color.WHITE, v -> shell.launch("video", roll.get(at).path));
        play.setBackground(Ui.round(0x99000000, 40));
        play.setPadding(Theme.dp(20), Theme.dp(20), Theme.dp(20), Theme.dp(20));
        f.addView(play, new FrameLayout.LayoutParams(Theme.dp(80), Theme.dp(80), Gravity.CENTER));
        LinearLayout t = new LinearLayout(c);
        t.setGravity(Gravity.CENTER_VERTICAL);
        t.setBackgroundColor(0x99000000);
        t.setPadding(Theme.dp(4), Theme.dp(28), Theme.dp(16), 0);
        t.addView(Ui.iconButton(c, R.drawable.ic_back, T.t("Voltar"), Color.WHITE, v -> shell.back()));
        caption = Ui.text(c, "", 15, Color.WHITE);
        caption.setSingleLine(true);
        caption.setEllipsize(android.text.TextUtils.TruncateAt.MIDDLE);
        t.addView(caption, new LinearLayout.LayoutParams(0, -2, 1));
        f.addView(top = t, new FrameLayout.LayoutParams(-1, -2, Gravity.TOP));
        LinearLayout b = new LinearLayout(c);
        b.setGravity(Gravity.CENTER);
        b.setBackgroundColor(0x99000000);
        b.setPadding(0, Theme.dp(4), 0, Theme.dp(12));
        int[] icons = {R.drawable.ic_info, R.drawable.ic_edit, R.drawable.ic_move, R.drawable.ic_upload, R.drawable.ic_trash};
        String[] names = {T.t("Informações"), T.t("Renomear"), T.t("Mover para álbum"), T.t("Salvar no celular"), T.t("Apagar")};
        Consumer<?>[] acts = {(Consumer<Item>) this::info, (Consumer<Item>) this::renameItem, (Consumer<Item>) x -> transfer(one(x), false),
                (Consumer<Item>) x -> export(one(x)), (Consumer<Item>) x -> delete(one(x))};
        for (int i = 0; i < icons.length; i++) {
            @SuppressWarnings("unchecked") Consumer<Item> a = (Consumer<Item>) acts[i];
            b.addView(Ui.iconButton(c, icons[i], names[i], Color.WHITE, v -> a.accept(roll.get(at))), new LinearLayout.LayoutParams(0, Theme.dp(52), 1));
        }
        for (int i = 0; i < b.getChildCount(); i++) ((ImageView) b.getChildAt(i)).setScaleType(ImageView.ScaleType.FIT_CENTER);
        f.addView(bottom = b, new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM));
        viewer = page("").plain(true).body(f);
        viewer.onBack = () -> {
            boolean leave = external;
            closeViewer();
            return !leave || back();
        };
        push(viewer);
        shell.fullscreen(true, false);
        turn(0);
    }

    private static List<String> one(Item x) { return new ArrayList<>(java.util.Collections.singletonList(x.path)); }

    private void closeViewer() {
        viewer = null;
        external = false;
        photo.set(null);
        shell.fullscreen(false, false);
        pop();
        show();
    }

    private void turn(int d) {
        int n = at + d;
        if (n < 0 || n >= roll.size()) return;
        at = n;
        Item x = roll.get(at);
        caption.setText(x.name);
        photo.setContentDescription(x.name);
        play.setVisibility(x.kind == Media.VIDEO ? View.VISIBLE : View.GONE);
        photo.set(null);
        Media.async(() -> {
            Bitmap b = x.kind == Media.VIDEO ? Media.still(x.path, 2048) : Media.image(x.path, 4096);
            Media.ui(() -> {
                if (viewer == null || roll.get(at) != x) return;
                photo.set(b);
                if (b == null) caption.setText(T.t("%s (não foi possível abrir)", x.name));
            });
        });
    }

    private void renameItem(Item x) {
        int dot = x.name.lastIndexOf('.');
        String e = dot > 0 ? x.name.substring(dot) : "";
        shell.ask(T.t("Renomear"), null, T.t("Novo nome"), x.name.substring(0, x.name.length() - e.length()), false, T.t("Renomear"), n -> {
            String full = n.toLowerCase(Locale.ROOT).endsWith(e.toLowerCase(Locale.ROOT)) ? n : n + e;
            if (bad(full) || full.equals(x.name)) return;
            String to = parent(x.path) + "/" + full;
            rename(x.path, to, () -> {
                int i = at;
                roll = new ArrayList<>(roll);
                roll.set(i, new Item(parent(to), new String[] {full, "f", "" + x.size, "" + x.date}));
                turn(0);
                refresh();
            });
        });
    }

    // ---------------- grade ----------------

    /** Linhas recicladas: so as miniaturas visiveis ficam na memoria. */
    private final class Grid extends ListView {
        private final List<Item> items;
        private final List<Object> rows = new ArrayList<>();  // String (data) ou int[] {inicio, fim}
        private int cols;

        Grid(List<Item> items) {
            super(GalleryApp.this.c);
            this.items = items;
            setDivider(null);
            setSelector(new android.graphics.drawable.ColorDrawable(0));
        }

        @Override
        protected void onSizeChanged(int w, int h, int ow, int oh) {
            super.onSizeChanged(w, h, ow, oh);
            int n = Math.max(3, w / Theme.dp(130));
            if (n != cols) post(() -> build(n));
        }

        private void build(int n) {
            cols = n;
            rows.clear();
            DateFormat day = DateFormat.getDateInstance(DateFormat.LONG, T.locale());
            String last = null;
            int[] line = null;
            for (int i = 0; i < items.size(); i++) {
                String d = day.format(new Date(items.get(i).date * 1000));
                if (!d.equals(last)) {
                    rows.add(d);
                    line = null;
                }
                last = d;
                if (line == null || line[1] - line[0] == cols) rows.add(line = new int[] {i, i});
                line[1]++;
            }
            setAdapter(new Rows());
        }

        private final class Rows extends BaseAdapter {
            @Override public int getCount() { return rows.size(); }
            @Override public Object getItem(int i) { return rows.get(i); }
            @Override public long getItemId(int i) { return i; }
            @Override public int getViewTypeCount() { return 2; }
            @Override public int getItemViewType(int i) { return rows.get(i) instanceof String ? 0 : 1; }
            @Override public boolean areAllItemsEnabled() { return false; }
            @Override public boolean isEnabled(int i) { return false; }

            @Override
            public View getView(int i, View old, ViewGroup p) {
                if (rows.get(i) instanceof String) {
                    TextView t = old != null ? (TextView) old : Ui.bold(Ui.text(c, "", 14, Theme.fg()));
                    t.setPadding(Theme.dp(14), Theme.dp(14), Theme.dp(14), Theme.dp(8));
                    t.setText((String) rows.get(i));
                    return t;
                }
                LinearLayout l = (LinearLayout) old;
                if (l == null || l.getChildCount() != cols) {
                    l = new LinearLayout(c);
                    for (int k = 0; k < cols; k++) l.addView(new Cell(), new LinearLayout.LayoutParams(0, -2, 1));
                }
                int[] r = (int[]) rows.get(i);
                for (int k = 0; k < cols; k++) ((Cell) l.getChildAt(k)).bind(items, r[0] + k < r[1] ? r[0] + k : -1);
                return l;
            }
        }
    }

    private final class Cell extends FrameLayout {
        private final ImageView img = new ImageView(GalleryApp.this.c), badge, check;

        Cell() {
            super(GalleryApp.this.c);
            img.setScaleType(ImageView.ScaleType.CENTER_CROP);
            img.setBackgroundColor(Theme.button());
            LayoutParams p = new LayoutParams(-1, -1);
            p.setMargins(Theme.dp(1), Theme.dp(1), Theme.dp(1), Theme.dp(1));
            addView(img, p);
            badge = Ui.icon(c, R.drawable.ic_play, Color.WHITE, 22);
            badge.setBackground(Ui.round(0x99000000, 14));
            badge.setPadding(Theme.dp(6), Theme.dp(6), Theme.dp(6), Theme.dp(6));
            LayoutParams b = new LayoutParams(Theme.dp(28), Theme.dp(28), Gravity.BOTTOM | Gravity.START);
            b.setMargins(Theme.dp(6), 0, 0, Theme.dp(6));
            addView(badge, b);
            check = Ui.icon(c, R.drawable.ic_check, Color.WHITE, 26);
            check.setBackground(Ui.round(Theme.accent, 14));
            check.setPadding(Theme.dp(5), Theme.dp(5), Theme.dp(5), Theme.dp(5));
            LayoutParams k = new LayoutParams(Theme.dp(28), Theme.dp(28), Gravity.TOP | Gravity.END);
            k.setMargins(0, Theme.dp(6), Theme.dp(6), 0);
            addView(check, k);
        }

        @Override
        protected void onMeasure(int w, int h) { super.onMeasure(w, MeasureSpec.makeMeasureSpec(MeasureSpec.getSize(w), MeasureSpec.EXACTLY)); }

        void bind(List<Item> items, int i) {
            setVisibility(i < 0 ? INVISIBLE : VISIBLE);
            if (i < 0) return;
            Item x = items.get(i);
            boolean on = picked.contains(x.path);
            setContentDescription(x.name);
            Media.thumb(img, x.path, x.size + "." + x.date, Theme.dp(130));
            badge.setVisibility(x.kind == Media.VIDEO ? VISIBLE : GONE);
            check.setVisibility(on ? VISIBLE : GONE);
            img.setAlpha(on ? 0.6f : 1);
            setOnClickListener(v -> {
                if (picked.isEmpty()) view(items, i);
                else toggle(x.path);
            });
            setOnLongClickListener(v -> {
                toggle(x.path);
                return true;
            });
        }
    }

    private void toggle(String path) {
        if (!picked.remove(path)) picked.add(path);
        show();
    }
}
