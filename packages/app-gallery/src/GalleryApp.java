package com.shield.app.ui.apps;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.content.Context;
import android.graphics.Color;
import android.graphics.SurfaceTexture;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.ExifInterface;
import android.media.MediaMetadataRetriever;
import android.media.MediaPlayer;
import android.os.ParcelFileDescriptor;
import android.system.Os;
import android.system.OsConstants;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.Surface;
import android.view.TextureView;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.SeekBar;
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

import java.io.IOException;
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

/** Photos and videos of Shield OS. Each album is a folder inside Midia. Videos play here too. */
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
    private String album;  // folder of the open album
    private List<Item> all = new ArrayList<>();
    private Map<String, List<Item>> albums = new LinkedHashMap<>();
    private final Set<String> picked = new LinkedHashSet<>();
    private Grid grid;

    public GalleryApp(Shell s) { super(s); }

    @Override
    public boolean rotates() { return true; }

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
        root.action(R.drawable.ic_trash, T.t("Lixeira"), v -> Trash.open(this, this::refresh, Media.PHOTO, Media.VIDEO));
        root.onBack = this::unpick;
        player.reset();
        albumPage = viewer = null;
        album = null;
        grid = null;
        push(root);
        show();
        refresh();
    }

    @Override
    public void resumed() {
        if (player.on()) player.controls(true);
        else if (viewer != null) shell.fullscreen(true, false);
        refresh();
    }

    @Override
    public void paused() { player.paused(); }

    @Override
    public void closed() { player.release(); }

    private boolean unpick() {
        if (asked != null && selecting) {  // first out of choosing several, back to what was chosen before
            endSelecting(true);
            return true;
        }
        if (asked != null) {  // Back while choosing for another app: nothing changes there, and it goes back to it
            asked = null;
            selecting = false;
            picked.clear();
            root.title(T.t("Galeria"), null);
            show();
            return false;
        }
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

    // ---------------- lists ----------------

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
                if (asked == null) picked.clear();
                show();
            });
            LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, -2, 1);
            p.setMargins(Theme.dp(4), 0, Theme.dp(4), 0);
            tabs.addView(t, p);
        }
        if (asked != null && selecting && albumsTab) col.addView(chooseTop());
        col.addView(tabs);
        col.addView(albumsTab ? albumList() : content(all), new LinearLayout.LayoutParams(-1, 0, 1));
        if (asked != null && albumsTab) col.addView(chosenBar());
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
        if (asked == null && !picked.isEmpty()) {  // choosing: Cancelar and Selecionar tudo at the top
            List<String> every = new ArrayList<>();
            for (Item x : items) every.add(x.path);
            col.addView(selectTop(T.t("%s selecionados", picked.size()), picked.containsAll(every), this::unpick, on -> {
                if (on) picked.addAll(every);
                else picked.clear();
                show();
            }), 0);
        }
        if (asked != null && selecting) col.addView(chooseTop(), 0);
        if (asked != null) col.addView(chosenBar());
        else if (!picked.isEmpty()) col.addView(pickedBar());
        return col;
    }

    private View albumList() {
        Ui.Group g = new Ui.Group(c, null, null);
        LinearLayout framed = Ui.column(c);  // choosing: each album in its frame, blue when chosen
        for (Map.Entry<String, List<Item>> e : albums.entrySet()) {
            if (asked != null && !e.getKey().startsWith(base())) continue;  // choosing for a backup: only what is in Mídia
            View end = Ui.icon(c, R.drawable.ic_next, Theme.dim(), 18);
            boolean on = asked != null && picked.contains(e.getKey());
            String key = e.getKey();
            if (asked != null && selecting) {  // choosing several: the box chooses the whole album
                FrameLayout hit = new FrameLayout(c);
                hit.addView(Ui.checkBox(c, on, false), new FrameLayout.LayoutParams(Theme.dp(22), Theme.dp(22), Gravity.CENTER));
                hit.setContentDescription(on ? T.t("Marcado: %s", label(key)) : T.t("Desmarcado: %s", label(key)));
                hit.setOnClickListener(v -> toggle(key));
                hit.setLayoutParams(new LinearLayout.LayoutParams(Theme.dp(48), Theme.dp(48)));
                end = hit;
            }
            LinearLayout r = Ui.row(c, 0, label(key), count(e.getValue().size()), end, v -> {
                if (asked != null && selecting) toggle(key);
                else openAlbum(key);
            });
            if (asked != null) r.setOnLongClickListener(v -> {
                startSelecting();
                if (!picked.contains(key)) toggle(key);
                else show();
                return true;
            });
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
            if (asked != null && selecting) {
                r.setBackground(Ui.press(Ui.chosenFrame(on, 12, 2), 12, Theme.fg()));
                LinearLayout.LayoutParams fp = Ui.wide(0);
                fp.bottomMargin = Theme.dp(6);
                framed.addView(r, fp);
            } else g.add(r);
        }
        if (albums.isEmpty()) return Ui.status(c, R.drawable.ic_folder, T.t("Nenhum álbum"), T.t("Crie um álbum com o botão acima."));
        return Ui.page(c, asked != null && selecting ? framed : g);
    }

    private void openAlbum(String dir) {
        album = dir;
        if (asked == null) picked.clear();  // choosing for another app: what was chosen stays
        grid = null;
        albumPage = page(label(dir));
        albumPage.action(R.drawable.ic_download, T.t("Importar do Android"), v -> bring(dir));
        if (!dir.equals(shell.home() + "/Download")) albumPage.action(R.drawable.ic_more, T.t("Opções do álbum"), v -> albumMenu(dir));
        albumPage.onBack = () -> {
            if (asked != null) {  // choosing for another app: Back goes to the albums, still choosing
                if (selecting) {
                    endSelecting(true);
                    return true;
                }
            } else if (unpick()) return true;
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
                    // the photos go to the trash; the folder only goes away if nothing else is left in it
                    List<String> files = new ArrayList<>();
                    for (Item x : albums.getOrDefault(dir, new ArrayList<>())) files.add(x.path);
                    Runnable gone = () -> Session.call(r -> {
                        back();
                        refresh();
                    }, "run", "", "rmdir", "--", dir);
                    if (files.isEmpty()) gone.run();
                    else Trash.delete(shell, files, gone);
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
        return b;
    }

    // ---------------- actions ----------------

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
        Trash.delete(shell, files, () -> {
            picked.clear();
            if (viewer != null) closeViewer();
            refresh();
        });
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
                // damaged file: shows what it can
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

    // ---------------- full screen photo ----------------

    private List<Item> roll;
    private int at;
    private PhotoView photo;
    private TextView caption;
    private View play, top, bottom;
    private boolean external;  // opened by another app: Back returns to it
    // another app asked for photos (Shield Backup): a tap chooses, albums are chosen whole with their mark
    private ShellApp.Pick asked;

    @Override
    public void open(Object arg) {
        if (arg instanceof ShellApp.Pick) {
            asked = (ShellApp.Pick) arg;
            picked.clear();
            picked.addAll(asked.chosen);
            selecting = false;
            albumsTab = true;
            albumPage = null;
            album = null;
            root.title(asked.title, null);
            show();
            return;
        }
        String p = (String) arg;
        Media.async(() -> {
            List<Item> near = new ArrayList<>();
            list(parent(p), near, null);
            Media.ui(() -> {
                for (int i = 0; i < near.size(); i++) if (near.get(i).path.equals(p)) {
                    view(near, i);
                    external = true;
                    if (near.get(i).kind == Media.VIDEO) player.play(p);  // a video from another app starts playing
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
        play = Ui.iconButton(c, R.drawable.ic_play, T.t("Reproduzir"), Color.WHITE, v -> player.play(roll.get(at).path));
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
        if (player.on()) player.close();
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

    // ---------------- grid ----------------

    /** Recycled rows: only the visible thumbnails stay in memory. */
    private final class Grid extends ListView {
        private final List<Item> items;
        private final List<Object> rows = new ArrayList<>();  // String (date) or int[] {start, end}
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
        private final View ring = new View(GalleryApp.this.c);  // the blue frame of a photo chosen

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
            GradientDrawable frame = new GradientDrawable();
            frame.setStroke(Theme.dp(3), Theme.accent);
            frame.setCornerRadius(Theme.dp(4));
            ring.setBackground(frame);
            addView(ring, new LayoutParams(-1, -1));
            check = Ui.icon(c, R.drawable.ic_check, Color.WHITE, 26);
            check.setBackground(Ui.round(Theme.accent, 5));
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
            boolean mine = picked.contains(x.path);
            boolean on = mine || asked != null && picked.contains(x.path.substring(0, Math.max(0, x.path.lastIndexOf('/'))));
            setContentDescription(x.name);
            Media.thumb(img, x.path, x.size + "." + x.date, Theme.dp(130));
            badge.setVisibility(x.kind == Media.VIDEO ? VISIBLE : GONE);
            boolean marks = asked == null || selecting;  // for another app, the marks show only while choosing several
            check.setVisibility(on && marks ? VISIBLE : GONE);
            // chosen itself: blue frame and box; with its album: a light blue box (it goes with the album)
            check.setBackground(Ui.round(mine || asked == null ? Theme.accent : (Theme.accent & 0xFFFFFF) | 0x99000000, 5));
            ring.setVisibility(mine && marks ? VISIBLE : GONE);
            img.setAlpha(1f);  // float: ImageView.setAlpha(int) is 0..255 and 1 would leave it almost invisible
            setOnClickListener(v -> {
                if (asked != null && !selecting) {  // one photo: it goes to the list of who asked, and back there
                    if (!on) picked.add(x.path);
                    answer();
                } else if (asked == null && picked.isEmpty()) view(items, i);
                else toggle(x.path);
            });
            setOnLongClickListener(v -> {
                if (asked != null) {
                    startSelecting();
                    if (!on) toggle(x.path);
                    else show();
                } else toggle(x.path);
                return true;
            });
        }
    }

    private void toggle(String path) {
        String folder = path.substring(0, Math.max(0, path.lastIndexOf('/')));
        if (asked != null && picked.contains(folder)) {  // its whole album is chosen already
            shell.toast(T.t("Já entra com o álbum escolhido"));
            return;
        }
        if (!picked.remove(path)) {
            if (asked != null) picked.removeIf(p -> p.startsWith(path + "/"));  // an album takes the place of its photos
            picked.add(path);
        }
        show();
    }

    // ---------- choosing several ----------

    // choosing for another app, after a long touch: the boxes and the strip at the top; before: what was chosen then
    private boolean selecting;
    private final java.util.Set<String> before = new java.util.LinkedHashSet<>();

    private void startSelecting() {
        if (selecting) return;
        selecting = true;
        before.clear();
        before.addAll(picked);
    }

    private void endSelecting(boolean undo) {
        if (undo) {
            picked.clear();
            picked.addAll(before);
        }
        selecting = false;
        show();
    }

    private TextView link(String text, View.OnClickListener l) {
        TextView t = Ui.bold(Ui.text(c, text, 15, Theme.accentText()));
        t.setPadding(Theme.dp(12), Theme.dp(12), Theme.dp(12), Theme.dp(12));
        t.setBackground(Ui.press(null, 10, Theme.accentText()));
        t.setOnClickListener(l);
        return t;
    }

    /** At the top while choosing: Cancelar, how many, and Selecionar tudo (when all are: Desmarcar tudo, or Remover tudo while choosing for a backup). */
    private View selectTop(String count, boolean every, Runnable cancel, Consumer<Boolean> all) {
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

    /** For another app: Selecionar tudo takes every album of Mídia (in the list), or the whole album open. */
    private View chooseTop() {
        List<String> here = new ArrayList<>();
        if (album != null && top() == albumPage) here.add(album);
        else for (String k : albums.keySet()) if (k.startsWith(base())) here.add(k);
        boolean every = !here.isEmpty() && picked.containsAll(here);
        return selectTop(picked.isEmpty() ? T.t("Nada escolhido") : T.t("%s escolhidos", picked.size()), every, () -> endSelecting(true), on -> {
            if (!on) picked.removeAll(here);
            else for (String k : here) {
                picked.removeIf(p -> p.startsWith(k + "/"));  // an album takes the place of its photos
                picked.add(k);
            }
            show();
        });
    }

    /** At the bottom while choosing for another app: Cancelar (nothing changes there) and Selecionar. */
    private View chosenBar() {
        LinearLayout b = new LinearLayout(c);
        b.setBackgroundColor(Theme.sidebar());
        b.setPadding(Theme.dp(12), Theme.dp(8), Theme.dp(12), Theme.dp(8));
        TextView cancel = Ui.button(c, T.t("Cancelar"), Ui.FLAT, v -> {
            asked = null;
            selecting = false;
            picked.clear();
            leaveChoice();
        });
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
        lp.setMarginEnd(Theme.dp(6));
        b.addView(cancel, lp);
        LinearLayout.LayoutParams rp = new LinearLayout.LayoutParams(0, -2, 1);
        rp.setMarginStart(Theme.dp(6));
        b.addView(Ui.button(c, T.t("Selecionar"), Ui.SUGGESTED, v -> answer()), rp);
        return b;
    }

    /** What was chosen goes to who asked, and the app goes back there. */
    private void answer() {
        ShellApp.Pick p = asked;
        List<String> out = new ArrayList<>(picked);
        asked = null;
        selecting = false;
        picked.clear();
        leaveChoice();
        if (p != null) p.done.accept(out);
    }

    /** Out of choosing, from wherever it was (an album, a photo): the Gallery back at its start, and the app that
     * asked in front again (Back would only go out of the album). */
    private void leaveChoice() {
        if (viewer != null) closeViewer();
        albumPage = viewer = null;
        album = null;
        grid = null;
        popAll();
        root.title(T.t("Galeria"), null);
        show();
        shell.returnFrom(this);
    }

    // ---------------- video ----------------

    private final Player player = new Player();

    /** Plays a video on its own page, over the photo: Back goes back to it. It continues where it stopped. */
    private final class Player {
        private final float[] speeds = {0.5f, 1, 1.25f, 1.5f, 2};
        private final AudioManager audio = (AudioManager) c.getSystemService(Context.AUDIO_SERVICE);
        private final AudioFocusRequest focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT)
                .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build())
                .setOnAudioFocusChangeListener(f -> {
                    if (f == AudioManager.AUDIOFOCUS_LOSS || f == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT) pause();
                }).build();
        private Page screen;
        private MediaPlayer media;
        private Surface surface;
        private TextureView picture;
        private String path;
        private boolean ready, loop, wide, full, dragging;
        private int speed = 1, request;
        private View top, bottom, middle;
        private ImageView playButton, loopButton;
        private TextView elapsed, total, speedLabel;
        private SeekBar bar;
        private final Runnable ticker = this::tick, hider = () -> controls(false);

        boolean on() { return screen != null; }

        void play(String p) {
            if (screen != null) close();
            path = p;
            full = false;
            FrameLayout f = new FrameLayout(c);
            f.setBackgroundColor(Color.BLACK);
            f.setKeepScreenOn(true);
            picture = new TextureView(c);
            picture.setContentDescription(T.t("Vídeo"));
            picture.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
                @Override
                public void onSurfaceTextureAvailable(SurfaceTexture t, int w, int h) {
                    surface = new Surface(t);
                    if (media != null) media.setSurface(surface);
                }

                @Override
                public boolean onSurfaceTextureDestroyed(SurfaceTexture t) {
                    if (media != null) media.setSurface(null);
                    if (surface != null) surface.release();
                    surface = null;
                    return true;
                }

                @Override public void onSurfaceTextureSizeChanged(SurfaceTexture t, int w, int h) {}
                @Override public void onSurfaceTextureUpdated(SurfaceTexture t) {}
            });
            f.addView(picture, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));
            f.setOnClickListener(v -> controls(top.getVisibility() != View.VISIBLE));
            f.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
                if (r - l != or - ol || b - t != ob - ot) f.post(this::fit);
            });
            LinearLayout t = new LinearLayout(c);
            t.setGravity(Gravity.CENTER_VERTICAL);
            t.setBackgroundColor(0x99000000);
            t.setPadding(Theme.dp(4), 0, Theme.dp(16), 0);
            t.addView(Ui.iconButton(c, R.drawable.ic_back, T.t("Voltar"), Color.WHITE, v -> shell.back()));
            TextView name = Ui.text(c, leaf(p), 15, Color.WHITE);
            name.setSingleLine(true);
            t.addView(name, new LinearLayout.LayoutParams(0, -2, 1));
            f.addView(top = t, new FrameLayout.LayoutParams(-1, -2, Gravity.TOP));

            LinearLayout m = new LinearLayout(c);
            m.setGravity(Gravity.CENTER);
            m.addView(round(R.drawable.ic_rewind, T.t("Voltar 10 segundos"), v -> jump(-10000)));
            playButton = round(R.drawable.ic_pause, T.t("Pausar"), v -> toggle());
            m.addView(playButton);
            m.addView(round(R.drawable.ic_forward, T.t("Avançar 10 segundos"), v -> jump(10000)));
            f.addView(middle = m, new FrameLayout.LayoutParams(-2, -2, Gravity.CENTER));

            LinearLayout b = Ui.column(c), times = new LinearLayout(c), tools = new LinearLayout(c);
            b.setBackgroundColor(0x99000000);
            b.setPadding(Theme.dp(12), Theme.dp(6), Theme.dp(12), Theme.dp(6));
            times.setGravity(Gravity.CENTER_VERTICAL);
            elapsed = Ui.text(c, "0:00", 13, Color.WHITE);
            total = Ui.text(c, "0:00", 13, Color.WHITE);
            bar = new SeekBar(c);
            bar.setContentDescription(T.t("Posição"));
            bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                @Override
                public void onProgressChanged(SeekBar s, int v, boolean user) {
                    if (user) elapsed.setText(Media.time(v));
                }

                @Override
                public void onStartTrackingTouch(SeekBar s) {
                    dragging = true;
                    s.removeCallbacks(hider);
                }

                @Override
                public void onStopTrackingTouch(SeekBar s) {
                    dragging = false;
                    if (ready) media.seekTo(s.getProgress(), MediaPlayer.SEEK_CLOSEST);
                    controls(true);
                }
            });
            times.addView(elapsed);
            times.addView(bar, new LinearLayout.LayoutParams(0, Theme.dp(44), 1));
            times.addView(total);
            b.addView(times);
            tools.setGravity(Gravity.CENTER_VERTICAL | Gravity.END);
            speedLabel = Ui.bold(Ui.text(c, "", 14, Color.WHITE));
            tools.addView(speedLabel);
            tools.addView(Ui.iconButton(c, R.drawable.ic_speed, T.t("Velocidade"), Color.WHITE, v -> chooseSpeed()));
            loopButton = Ui.iconButton(c, R.drawable.ic_repeat, T.t("Repetir"), Color.WHITE, v -> {
                loop = !loop;
                if (ready) media.setLooping(loop);
                paint();
            });
            tools.addView(loopButton);
            tools.addView(Ui.iconButton(c, R.drawable.ic_fullscreen, T.t("Tela cheia"), Color.WHITE, v -> {
                full = !full;
                shell.fullscreen(full, wide);
            }));
            b.addView(tools);
            f.addView(bottom = b, new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM));
            screen = page("").plain(true).body(f);
            screen.onBack = () -> {
                if (full) {
                    full = false;
                    shell.fullscreen(false, false);
                    return true;
                }
                remember();
                close();
                return true;
            };
            shell.fullscreen(false, false);  // the photo is in full screen; the video starts with the bar, like before
            push(screen);
            paint();
            load();
        }

        private ImageView round(int icon, String desc, View.OnClickListener l) {
            ImageView i = Ui.iconButton(c, icon, desc, Color.WHITE, l);
            i.setBackground(Ui.press(Ui.round(0x99000000, 32), 32, Color.WHITE));
            LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(Theme.dp(60), Theme.dp(60));
            p.setMargins(Theme.dp(10), 0, Theme.dp(10), 0);
            i.setLayoutParams(p);
            i.setPadding(Theme.dp(17), Theme.dp(17), Theme.dp(17), Theme.dp(17));
            return i;
        }

        private void load() {
            int id = ++request;
            String p = path;
            Session.call(saved -> Session.call(r -> {
                if (id != request) {
                    if (r.ok()) shut(Session.adopt(r));
                    return;
                }
                if (!r.ok()) {
                    shell.toast(r.error());
                    return;
                }
                Integer from = positions(saved.ok() ? saved.text() : "").get(p);
                ParcelFileDescriptor fd = Session.adopt(r);
                MediaPlayer m = media = new MediaPlayer();
                try {
                    m.setOnPreparedListener(x -> {
                        if (id != request) return;
                        ready = true;
                        bar.setMax(Math.max(1, m.getDuration()));
                        total.setText(Media.time(m.getDuration()));
                        m.setLooping(loop);
                        if (from != null) m.seekTo(from, MediaPlayer.SEEK_CLOSEST);
                        resume();
                        fit();
                    });
                    m.setOnVideoSizeChangedListener((x, w, h) -> {
                        wide = w > h;
                        fit();
                    });
                    m.setOnCompletionListener(x -> {
                        audio.abandonAudioFocusRequest(focus);
                        controls(true);
                    });
                    m.setOnErrorListener((x, what, extra) -> {
                        broken(id);
                        return true;
                    });
                    m.setDataSource(fd.getFileDescriptor());
                    if (surface != null) m.setSurface(surface);
                    m.prepareAsync();
                } catch (IOException | RuntimeException e) {
                    broken(id);
                } finally {
                    shut(fd);
                }
            }, "fd", p), "read", store());
        }

        private void shut(ParcelFileDescriptor f) {
            try {
                f.close();
            } catch (IOException ignored) {
            }
        }

        private void broken(int id) {
            if (id != request || screen == null) return;
            release();
            shell.dialog(T.t("Não foi possível reproduzir"), T.t("O celular não reconhece o formato deste vídeo."), null).button(T.t("Fechar"), Ui.FLAT, null);
            controls(true);
        }

        /** Fits the image to the space without distortion. */
        private void fit() {
            if (media == null || screen == null || picture.getParent() == null) return;
            int vw = media.getVideoWidth(), vh = media.getVideoHeight();
            View box = (View) picture.getParent();
            if (vw == 0 || vh == 0 || box.getWidth() == 0) return;
            float s = Math.min((float) box.getWidth() / vw, (float) box.getHeight() / vh);
            FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(Math.round(vw * s), Math.round(vh * s), Gravity.CENTER);
            if (picture.getLayoutParams().width != p.width || picture.getLayoutParams().height != p.height) picture.setLayoutParams(p);
        }

        private void resume() {
            if (!ready || audio.requestAudioFocus(focus) != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) return;
            media.start();
            media.setPlaybackParams(media.getPlaybackParams().setSpeed(speeds[speed]));
            controls(true);
            tick();
        }

        private void pause() {
            if (ready && media.isPlaying()) media.pause();
            audio.abandonAudioFocusRequest(focus);
            if (screen != null) controls(true);
        }

        private void toggle() {
            if (!ready) return;
            if (media.isPlaying()) pause();
            else resume();
        }

        private void jump(int d) {
            if (!ready) return;
            media.seekTo(Math.max(0, Math.min(media.getDuration(), media.getCurrentPosition() + d)), MediaPlayer.SEEK_CLOSEST);
            controls(true);
        }

        private void chooseSpeed() {
            String[] names = new String[speeds.length];
            int[] icons = new int[speeds.length];
            Runnable[] acts = new Runnable[speeds.length];
            for (int i = 0; i < speeds.length; i++) {
                int n = i;
                names[i] = rate(i);
                icons[i] = i == speed ? R.drawable.ic_check : R.drawable.ic_speed;
                acts[i] = () -> {
                    speed = n;
                    if (ready && media.isPlaying()) media.setPlaybackParams(media.getPlaybackParams().setSpeed(speeds[n]));
                    paint();
                };
            }
            shell.menu(T.t("Velocidade"), names, icons, acts);
        }

        private String rate(int i) { return (speeds[i] == Math.round(speeds[i]) ? String.valueOf(Math.round(speeds[i])) : String.valueOf(speeds[i])) + "×"; }

        void controls(boolean show) {
            if (screen == null) return;
            top.removeCallbacks(hider);
            for (View v : new View[] {top, middle, bottom}) v.setVisibility(show ? View.VISIBLE : View.GONE);
            paint();
            if (show && ready && media.isPlaying()) top.postDelayed(hider, 3500);
        }

        private void paint() {
            boolean going = ready && media.isPlaying();
            playButton.setImageResource(going ? R.drawable.ic_pause : R.drawable.ic_play);
            playButton.setContentDescription(going ? T.t("Pausar") : T.t("Reproduzir"));
            loopButton.setImageTintList(android.content.res.ColorStateList.valueOf(loop ? Theme.mix(Theme.accent, 0xFFFFFFFF, 0.35f) : Color.WHITE));
            speedLabel.setText(speed == 1 ? "" : rate(speed));
        }

        private void tick() {
            if (screen == null || !ready) return;
            bar.removeCallbacks(ticker);
            if (!dragging) {
                bar.setProgress(media.getCurrentPosition());
                elapsed.setText(Media.time(media.getCurrentPosition()));
            }
            if (media.isPlaying()) bar.postDelayed(ticker, 400);
        }

        void paused() {
            if (screen == null) return;
            full = false;
            pause();
            remember();
        }

        // continue where it stopped: the last 50 videos, "milliseconds<TAB>path"
        private String store() { return shell.dataDir("app-gallery") + "/posicoes"; }

        private Map<String, Integer> positions(String s) {
            Map<String, Integer> m = new LinkedHashMap<>();
            for (String l : s.split("\n")) {
                int t = l.indexOf('\t');
                if (t <= 0) continue;
                try {
                    m.put(l.substring(t + 1), Integer.parseInt(l.substring(0, t)));
                } catch (NumberFormatException ignored) {
                }
            }
            return m;
        }

        private void remember() {
            if (!ready) return;
            int now = media.getCurrentPosition(), len = media.getDuration();
            String p = path, f = store();
            Session.call(r -> {
                Map<String, Integer> m = positions(r.ok() ? r.text() : "");
                m.remove(p);
                if (now > 5000 && now < len - 5000) m.put(p, now);
                StringBuilder s = new StringBuilder();
                int skip = m.size() - 50;
                for (Map.Entry<String, Integer> e : m.entrySet()) if (skip-- <= 0) s.append(e.getValue()).append('\t').append(e.getKey()).append('\n');
                Session.call(null, "write", f, s.toString());
            }, "read", f);
        }

        void release() {
            request++;
            ready = false;
            if (media != null) media.release();
            media = null;
            audio.abandonAudioFocusRequest(focus);
        }

        /** The Gallery starts again: no video page is left. */
        void reset() {
            release();
            screen = null;
            full = false;
        }

        /** Out of the video, back to the photo in full screen. */
        void close() {
            release();
            screen = null;
            full = false;
            pop();
            if (viewer != null) shell.fullscreen(true, false);
        }
    }
}
