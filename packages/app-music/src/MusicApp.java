package com.shield.app.ui.apps;

import android.media.MediaMetadataRetriever;
import android.os.ParcelFileDescriptor;
import android.text.Editable;
import android.text.TextUtils;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.SeekBar;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.hal.Music;
import com.shield.app.ui.Media;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Trash;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;

/** Music library. Music does the playing, so it continues with the screen off. */
public final class MusicApp extends ShellApp {
    private final Music music = Music.get(c);
    private final Map<String, Music.Track> known = new HashMap<>();
    private List<Music.Track> songs = new ArrayList<>();
    private Page root, playing;
    private LinearLayout list, mini;
    private int tab, scan;
    private String query = "";
    private boolean external, dragging;

    private ImageView cover, toggle, shuffle, repeat;
    private TextView title, artist, elapsed, total;
    private SeekBar bar;
    private String shown;
    private final Runnable ticker = this::tick;

    public MusicApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        playing = null;
        root = page(T.t("Música"));
        root.action(R.drawable.ic_download, T.t("Importar do Android"), v ->
                shell.platform.importFiles(new String[] {"audio/*"}, n -> shell.home() + "/Midia", saved -> refresh()));
        root.action(R.drawable.ic_trash, T.t("Lixeira"), v -> Trash.open(this, this::refresh, Media.AUDIO));
        LinearLayout col = Ui.column(c), tabs = new LinearLayout(c);
        EditText search = Ui.entry(c, T.t("Buscar músicas"), false);
        search.setText(query);
        search.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int d) {}
            @Override public void onTextChanged(CharSequence s, int a, int b, int d) {}

            @Override
            public void afterTextChanged(Editable e) {
                query = e.toString().trim().toLowerCase();
                show();
            }
        });
        LinearLayout.LayoutParams sp = Ui.wide(10);
        sp.setMarginStart(Theme.dp(14));
        sp.setMarginEnd(Theme.dp(14));
        col.addView(search, sp);
        String[] names = {T.t("Músicas"), T.t("Artistas"), T.t("Álbuns")};
        TextView[] buttons = new TextView[3];
        Runnable paint = () -> {
            tabs.removeAllViews();
            for (int i = 0; i < 3; i++) {
                buttons[i] = Ui.button(c, names[i], tab == i ? Ui.SUGGESTED : Ui.FLAT, null);
                buttons[i].setPadding(0, 0, 0, 0);
                LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, -2, 1);
                p.setMargins(Theme.dp(4), 0, Theme.dp(4), 0);
                tabs.addView(buttons[i], p);
            }
        };
        paint.run();
        View.OnClickListener[] pick = new View.OnClickListener[1];
        pick[0] = v -> {
            for (int i = 0; i < 3; i++) if (buttons[i] == v) tab = i;
            paint.run();
            for (TextView b : buttons) b.setOnClickListener(pick[0]);
            show();
        };
        for (TextView b : buttons) b.setOnClickListener(pick[0]);
        tabs.setPadding(Theme.dp(10), Theme.dp(10), Theme.dp(10), Theme.dp(6));
        col.addView(tabs);
        list = Ui.column(c);
        col.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        mini = new LinearLayout(c);
        col.addView(mini);
        push(root.body(col));
        show();
        changed();
        refresh();
    }

    @Override
    public void resumed() {
        music.listener = this::changed;
        music.failed = t -> shell.toast(T.t("Não foi possível tocar %s", t.title));
        changed();
        refresh();
    }

    @Override
    public void paused() {
        music.listener = null;
        music.failed = null;
    }

    @Override
    public void closed() {
        music.listener = null;
        music.stop();
    }

    // ---------------- library ----------------

    private static void find(String dir, List<String[]> into, boolean deep) {
        for (String[] x : Session.now("ls", dir).rows(5)) {
            if (x[0].startsWith(".")) continue;
            String p = dir + "/" + x[0];
            if (x[1].equals("d")) {
                if (deep) find(p, into, false);
            } else if (Media.kind(x[0]) == Media.AUDIO) into.add(new String[] {p, x[2] + "." + x[3]});
        }
    }

    private static String clean(String s) { return s == null ? "" : s.trim(); }

    private static Music.Track read(String p) {
        String n = p.substring(p.lastIndexOf('/') + 1);
        if (n.lastIndexOf('.') > 0) n = n.substring(0, n.lastIndexOf('.'));
        MediaMetadataRetriever m = new MediaMetadataRetriever();
        try (ParcelFileDescriptor f = Session.open(p, false)) {
            m.setDataSource(f.getFileDescriptor());
            String t = clean(m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_TITLE)), d = m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_DURATION);
            return new Music.Track(p, t.isEmpty() ? n : t, clean(m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_ARTIST)),
                    clean(m.extractMetadata(MediaMetadataRetriever.METADATA_KEY_ALBUM)), d == null ? 0 : Long.parseLong(d));
        } catch (Exception e) {
            return new Music.Track(p, n, "", "", 0);
        } finally {
            try {
                m.release();
            } catch (Exception ignored) {
            }
        }
    }

    private void refresh() {
        int id = ++scan;
        String h = shell.home();
        Map<String, Music.Track> have = new HashMap<>(known);
        Media.async(() -> {
            Session.now("run", "", "mkdir", "-p", "--", h + "/Midia");
            List<String[]> files = new ArrayList<>();
            for (String d : new String[] {h + "/Midia", h + "/Download"}) find(d, files, true);
            List<Music.Track> out = new ArrayList<>();
            for (String[] f : files) {
                if (id != scan) return;
                String key = f[0] + "|" + f[1];
                Music.Track t = have.get(key);
                if (t == null) have.put(key, t = read(f[0]));
                out.add(t);
                if (out.size() % 40 == 0) publish(id, out, have);
            }
            publish(id, out, have);
        });
    }

    private void publish(int id, List<Music.Track> found, Map<String, Music.Track> have) {
        List<Music.Track> copy = new ArrayList<>(found);
        Map<String, Music.Track> k = new HashMap<>(have);
        copy.sort((a, b) -> a.title.compareToIgnoreCase(b.title));
        Media.ui(() -> {
            if (id != scan) return;
            known.putAll(k);
            songs = copy;
            show();
        });
    }

    private void show() {
        List<Music.Track> in = new ArrayList<>();
        for (Music.Track t : songs) if ((t.title + " " + t.artist + " " + t.album).toLowerCase().contains(query)) in.add(t);
        View v;
        if (in.isEmpty()) v = Ui.status(c, R.drawable.ic_music, songs.isEmpty() ? T.t("Nenhuma música ainda") : T.t("Nada encontrado"),
                songs.isEmpty() ? T.t("Importe suas músicas com o botão acima.") : "");
        else if (tab == 0) v = new Songs(in);
        else {
            Map<String, List<Music.Track>> by = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);
            for (Music.Track t : in) {
                String k = tab == 1 ? t.artist : t.album;
                by.computeIfAbsent(k.isEmpty() ? T.t("Desconhecido") : k, x -> new ArrayList<>()).add(t);
            }
            Ui.Group g = new Ui.Group(c, null, null);
            for (Map.Entry<String, List<Music.Track>> e : by.entrySet()) {
                int n = e.getValue().size();
                g.add(Ui.nextRow(c, tab == 1 ? R.drawable.ic_user : R.drawable.ic_music, e.getKey(), n == 1 ? T.t("1 música") : T.t("%s músicas", n), x ->
                        push(page(e.getKey()).body(new Songs(e.getValue())))));
            }
            v = Ui.page(c, g);
        }
        list.removeAllViews();
        list.addView(v, new LinearLayout.LayoutParams(-1, 0, 1));
    }

    private final class Songs extends ListView {
        Songs(List<Music.Track> in) {
            super(MusicApp.this.c);
            setDivider(null);
            setAdapter(new BaseAdapter() {
                @Override public int getCount() { return in.size(); }
                @Override public Object getItem(int i) { return in.get(i); }
                @Override public long getItemId(int i) { return i; }

                @Override
                public View getView(int i, View old, ViewGroup p) {
                    Music.Track t = in.get(i);
                    String sub = t.artist.isEmpty() ? "" : t.artist + "  ·  ";
                    View r = Ui.row(c, R.drawable.ic_music, t.title, sub + Media.time(t.duration), null, v -> {
                        shell.hideKeyboard();
                        music.play(in, i);
                    });
                    r.setOnLongClickListener(v -> {
                        shell.menu(t.title, new String[] {T.t("Tocar"), T.t("Apagar")}, new int[] {R.drawable.ic_play, R.drawable.ic_trash},
                                new Runnable[] {() -> music.play(in, i), () -> Trash.delete(shell, java.util.Collections.singletonList(t.path), MusicApp.this::refresh)});
                        return true;
                    });
                    return r;
                }
            });
        }
    }

    @Override
    public void open(Object arg) {
        String p = (String) arg;
        Media.async(() -> {
            List<String[]> near = new ArrayList<>();
            find(p.substring(0, Math.max(1, p.lastIndexOf('/'))), near, false);
            List<Music.Track> q = new ArrayList<>();
            int at = 0;
            for (String[] f : near) {
                if (f[0].equals(p)) at = q.size();
                q.add(f[0].equals(p) ? read(p) : new Music.Track(f[0], f[0].substring(f[0].lastIndexOf('/') + 1), "", "", 0));
            }
            int start = at;
            Media.ui(() -> {
                if (q.isEmpty()) return;
                music.play(q, start);
                now();
                external = true;
            });
        });
    }

    // ---------------- now playing ----------------

    private void changed() {
        Music.Track t = music.track();
        mini.removeAllViews();
        mini.setVisibility(t == null ? View.GONE : View.VISIBLE);
        if (t == null) {
            if (playing != null) leaveNow();
            return;
        }
        mini.setGravity(Gravity.CENTER_VERTICAL);
        mini.setBackgroundColor(Theme.sidebar());
        mini.setPadding(Theme.dp(16), Theme.dp(4), Theme.dp(6), Theme.dp(4));
        LinearLayout names = Ui.column(c);
        for (TextView x : new TextView[] {Ui.bold(Ui.text(c, t.title, 15, Theme.fg())), Ui.text(c, t.artist, 13, Theme.dim())}) {
            if (x.length() == 0) continue;
            x.setSingleLine(true);
            x.setEllipsize(TextUtils.TruncateAt.END);
            names.addView(x);
        }
        names.setContentDescription(T.t("Tocando agora"));
        names.setPadding(0, Theme.dp(8), 0, Theme.dp(8));
        names.setOnClickListener(v -> now());
        mini.addView(names, new LinearLayout.LayoutParams(0, -2, 1));
        mini.addView(Ui.iconButton(c, music.playing() ? R.drawable.ic_pause : R.drawable.ic_play, music.playing() ? T.t("Pausar") : T.t("Tocar"), Theme.fg(), v -> music.toggle()));
        mini.addView(Ui.iconButton(c, R.drawable.ic_skip_next, T.t("Próxima"), Theme.fg(), v -> music.next()));
        paint();
    }

    private void now() {
        if (playing != null || music.track() == null) return;
        shell.hideKeyboard();
        shown = null;
        playing = page(T.t("Tocando agora"));
        playing.onBack = () -> {
            boolean leave = external;
            leaveNow();
            return !leave || back();
        };
        cover = new ImageView(c);
        cover.setScaleType(ImageView.ScaleType.CENTER_CROP);
        Ui.clip(cover, 18);
        android.widget.FrameLayout art = new android.widget.FrameLayout(c);
        art.setBackground(Ui.round(Theme.card(), 18));
        art.addView(Ui.icon(c, R.drawable.ic_music, Theme.dim(), 72), new android.widget.FrameLayout.LayoutParams(Theme.dp(72), Theme.dp(72), Gravity.CENTER));
        art.addView(cover, new android.widget.FrameLayout.LayoutParams(-1, -1));
        title = Ui.bold(Ui.text(c, "", 21, Theme.fg()));
        artist = Ui.text(c, "", 15, Theme.dim());
        LinearLayout times = new LinearLayout(c), keys = new LinearLayout(c), info = Ui.column(c);
        for (TextView t : new TextView[] {title, artist}) {
            t.setGravity(Gravity.CENTER);
            t.setMaxLines(2);
            info.addView(t, Ui.wide(4));
        }
        elapsed = Ui.text(c, "0:00", 13, Theme.dim());
        total = Ui.text(c, "0:00", 13, Theme.dim());
        bar = new SeekBar(c);
        bar.setContentDescription(T.t("Posição"));
        bar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar s, int v, boolean user) {
                if (user) elapsed.setText(Media.time(v));
            }

            @Override public void onStartTrackingTouch(SeekBar s) { dragging = true; }

            @Override
            public void onStopTrackingTouch(SeekBar s) {
                dragging = false;
                music.seek(s.getProgress());
            }
        });
        times.setGravity(Gravity.CENTER_VERTICAL);
        times.addView(elapsed);
        times.addView(bar, new LinearLayout.LayoutParams(0, Theme.dp(44), 1));
        times.addView(total);
        keys.setGravity(Gravity.CENTER);
        shuffle = Ui.iconButton(c, R.drawable.ic_shuffle, T.t("Aleatório"), Theme.fg(), v -> music.shuffle(!music.shuffle()));
        repeat = Ui.iconButton(c, R.drawable.ic_repeat, T.t("Repetir"), Theme.fg(), v -> {
            music.repeat((music.repeat() + 1) % 3);
            shell.toast(music.repeat() == Music.REPEAT_ALL ? T.t("Repetir todas") : music.repeat() == Music.REPEAT_ONE ? T.t("Repetir esta música") : T.t("Sem repetir"));
        });
        toggle = Ui.iconButton(c, R.drawable.ic_play, T.t("Tocar"), 0xFFFFFFFF, v -> music.toggle());
        toggle.setBackground(Ui.press(Ui.round(Theme.accent, 34), 34, 0xFFFFFFFF));
        toggle.setPadding(Theme.dp(20), Theme.dp(20), Theme.dp(20), Theme.dp(20));
        keys.addView(shuffle);
        keys.addView(Ui.iconButton(c, R.drawable.ic_skip_prev, T.t("Anterior"), Theme.fg(), v -> music.previous()));
        LinearLayout.LayoutParams tp = new LinearLayout.LayoutParams(Theme.dp(68), Theme.dp(68));
        tp.setMargins(Theme.dp(10), 0, Theme.dp(10), 0);
        keys.addView(toggle, tp);
        keys.addView(Ui.iconButton(c, R.drawable.ic_skip_next, T.t("Próxima"), Theme.fg(), v -> music.next()));
        keys.addView(repeat);
        info.addView(times, Ui.wide(14));
        info.addView(keys, Ui.wide(8));
        // in landscape the cover goes to the side
        LinearLayout all = new LinearLayout(c) {
            @Override
            protected void onMeasure(int w, int h) {
                int aw = MeasureSpec.getSize(w), ah = MeasureSpec.getSize(h);
                boolean side = aw > ah;
                setOrientation(side ? HORIZONTAL : VERTICAL);
                int s = side ? Math.min(aw * 2 / 5, ah - Theme.dp(40)) : Math.min(aw - Theme.dp(80), Math.max(Theme.dp(80), ah - Theme.dp(300)));
                LayoutParams a = (LayoutParams) art.getLayoutParams(), i = (LayoutParams) info.getLayoutParams();
                a.width = a.height = s;
                i.width = side ? 0 : -1;
                i.weight = side ? 1 : 0;
                i.setMarginStart(side ? Theme.dp(24) : 0);
                i.topMargin = side ? 0 : Theme.dp(20);
                super.onMeasure(w, h);
            }
        };
        all.setGravity(Gravity.CENTER);
        all.setPadding(Theme.dp(20), Theme.dp(12), Theme.dp(20), Theme.dp(12));
        all.addView(art, new LinearLayout.LayoutParams(1, 1));
        all.addView(info, new LinearLayout.LayoutParams(-1, -2));
        push(playing.body(all));
        paint();
    }

    private void leaveNow() {
        playing = null;
        external = false;
        pop();
    }

    private void paint() {
        Music.Track t = music.track();
        if (playing == null || t == null) return;
        title.setText(t.title);
        artist.setText(t.artist);
        artist.setVisibility(t.artist.isEmpty() ? View.GONE : View.VISIBLE);
        if (!t.path.equals(shown)) {
            shown = t.path;
            Media.thumb(cover, t.path, "capa", Theme.dp(300));
        }
        toggle.setImageResource(music.playing() ? R.drawable.ic_pause : R.drawable.ic_play);
        toggle.setContentDescription(music.playing() ? T.t("Pausar") : T.t("Tocar"));
        shuffle.setImageTintList(android.content.res.ColorStateList.valueOf(music.shuffle() ? Theme.accentText() : Theme.fg()));
        repeat.setImageTintList(android.content.res.ColorStateList.valueOf(music.repeat() != Music.REPEAT_OFF ? Theme.accentText() : Theme.fg()));
        tick();
    }

    private void tick() {
        if (playing == null) return;
        bar.removeCallbacks(ticker);
        bar.setMax(Math.max(1, music.duration()));
        total.setText(Media.time(music.duration()));
        if (!dragging) {
            bar.setProgress(music.position());
            elapsed.setText(Media.time(music.position()));
        }
        if (music.playing() && music.listener != null) bar.postDelayed(ticker, 500);
    }
}
