package com.shield.app.ui.apps;

import android.content.Context;
import android.graphics.Color;
import android.graphics.SurfaceTexture;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.MediaPlayer;
import android.os.ParcelFileDescriptor;
import android.view.Gravity;
import android.view.Surface;
import android.view.TextureView;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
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
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** Lists and plays Shield OS videos. */
public final class VideoApp extends ShellApp {
    private static final float[] SPEEDS = {0.5f, 1, 1.25f, 1.5f, 2};

    private Page root, screen;
    private final AudioManager audio = (AudioManager) c.getSystemService(Context.AUDIO_SERVICE);
    private final AudioFocusRequest focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN_TRANSIENT)
            .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build())
            .setOnAudioFocusChangeListener(f -> {
                if (f == AudioManager.AUDIOFOCUS_LOSS || f == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT) pause();
            }).build();
    private MediaPlayer player;
    private Surface surface;
    private TextureView picture;
    private String path;
    private boolean ready, external, loop, wide, full, dragging;
    private int speed = 1, request;
    private View top, bottom, middle;
    private ImageView playButton, loopButton;
    private TextView elapsed, total, speedLabel;
    private SeekBar bar;
    private final Runnable ticker = this::tick, hider = () -> controls(false);

    public VideoApp(Shell s) { super(s); }

    @Override
    public boolean rotates() { return true; }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        release();
        screen = null;
        root = page(T.t("Vídeo"));
        root.action(R.drawable.ic_download, T.t("Importar do Android"), v ->
                shell.platform.importFiles(new String[] {"video/*"}, n -> shell.home() + "/Midia", saved -> refresh()));
        root.action(R.drawable.ic_trash, T.t("Lixeira"), v -> Trash.open(this, this::refresh, Media.VIDEO));
        push(root);
        refresh();
    }

    @Override
    public void resumed() {
        if (screen == null) refresh();
        else controls(true);
    }

    @Override
    public void paused() {
        full = false;
        pause();
        remember();
    }

    @Override
    public void closed() { release(); }

    private void refresh() {
        String h = shell.home();
        Media.async(() -> {
            Session.now("run", "", "mkdir", "-p", "--", h + "/Midia");
            List<String[]> found = new ArrayList<>();
            for (String d : new String[] {h + "/Midia", h + "/Download"}) scan(d, found, true);
            found.sort((a, b) -> Long.compare(Long.parseLong(b[3]), Long.parseLong(a[3])));
            Media.ui(() -> {
                if (found.isEmpty()) {
                    root.body(Ui.status(c, R.drawable.ic_video, T.t("Nenhum vídeo ainda"), T.t("Grave um vídeo com a Câmera ou importe do Android.")));
                    return;
                }
                Ui.Group g = new Ui.Group(c, null, null);
                for (String[] x : found) {
                    LinearLayout r = Ui.row(c, 0, x[0], Ui.size(Long.parseLong(x[2])), null, v -> play(x[5], false));
                    ImageView i = new ImageView(c);
                    i.setScaleType(ImageView.ScaleType.CENTER_CROP);
                    i.setBackground(Ui.round(Theme.button(), 8));
                    Ui.clip(i, 8);
                    Media.thumb(i, x[5], x[2] + "." + x[3], Theme.dp(96));
                    LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(Theme.dp(96), Theme.dp(56));
                    p.setMarginEnd(Theme.dp(14));
                    r.addView(i, 0, p);
                    r.setOnLongClickListener(v -> {
                        shell.menu(x[0], new String[] {T.t("Assistir"), T.t("Apagar")}, new int[] {R.drawable.ic_play, R.drawable.ic_trash},
                                new Runnable[] {() -> play(x[5], false), () -> Trash.delete(shell, java.util.Collections.singletonList(x[5]), this::refresh)});
                        return true;
                    });
                    g.add(r);
                }
                root.body(Ui.page(c, g));
            });
        });
    }

    private static void scan(String dir, List<String[]> into, boolean deep) {
        for (String[] x : Session.now("ls", dir).rows(5)) {
            if (x[0].startsWith(".")) continue;
            String p = dir + "/" + x[0];
            if (x[1].equals("d")) {
                if (deep) scan(p, into, false);
            } else if (Media.kind(x[0]) == Media.VIDEO) into.add(new String[] {x[0], x[1], x[2], x[3], x[4], p});
        }
    }

    // ---------------- playback ----------------

    @Override
    public void open(Object arg) { play((String) arg, true); }

    private void play(String p, boolean from) {
        if (screen != null) closeScreen();
        path = p;
        external = from;
        FrameLayout f = new FrameLayout(c);
        f.setBackgroundColor(Color.BLACK);
        f.setKeepScreenOn(true);
        picture = new TextureView(c);
        picture.setContentDescription(T.t("Vídeo"));
        picture.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(SurfaceTexture t, int w, int h) {
                surface = new Surface(t);
                if (player != null) player.setSurface(surface);
            }

            @Override
            public boolean onSurfaceTextureDestroyed(SurfaceTexture t) {
                if (player != null) player.setSurface(null);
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
        TextView name = Ui.text(c, p.substring(p.lastIndexOf('/') + 1), 15, Color.WHITE);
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
                if (ready) player.seekTo(s.getProgress(), MediaPlayer.SEEK_CLOSEST);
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
            if (ready) player.setLooping(loop);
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
            boolean leave = external;
            remember();
            closeScreen();
            refresh();
            return !leave || back();
        };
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
                if (r.ok()) close(Session.adopt(r));
                return;
            }
            if (!r.ok()) {
                shell.toast(r.error());
                return;
            }
            Integer at = positions(saved.ok() ? saved.text() : "").get(p);
            ParcelFileDescriptor f = Session.adopt(r);
            MediaPlayer m = player = new MediaPlayer();
            try {
                m.setOnPreparedListener(x -> {
                    if (id != request) return;
                    ready = true;
                    bar.setMax(Math.max(1, m.getDuration()));
                    total.setText(Media.time(m.getDuration()));
                    m.setLooping(loop);
                    if (at != null) m.seekTo(at, MediaPlayer.SEEK_CLOSEST);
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
                m.setDataSource(f.getFileDescriptor());
                if (surface != null) m.setSurface(surface);
                m.prepareAsync();
            } catch (IOException | RuntimeException e) {
                broken(id);
            } finally {
                close(f);
            }
        }, "fd", p), "read", store());
    }

    private static void close(ParcelFileDescriptor f) {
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
        if (player == null || screen == null || picture.getParent() == null) return;
        int vw = player.getVideoWidth(), vh = player.getVideoHeight();
        View box = (View) picture.getParent();
        if (vw == 0 || vh == 0 || box.getWidth() == 0) return;
        float s = Math.min((float) box.getWidth() / vw, (float) box.getHeight() / vh);
        FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(Math.round(vw * s), Math.round(vh * s), Gravity.CENTER);
        if (picture.getLayoutParams().width != p.width || picture.getLayoutParams().height != p.height) picture.setLayoutParams(p);
    }

    private void resume() {
        if (!ready || audio.requestAudioFocus(focus) != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) return;
        player.start();
        player.setPlaybackParams(player.getPlaybackParams().setSpeed(SPEEDS[speed]));
        controls(true);
        tick();
    }

    private void pause() {
        if (ready && player.isPlaying()) player.pause();
        audio.abandonAudioFocusRequest(focus);
        if (screen != null) controls(true);
    }

    private void toggle() {
        if (!ready) return;
        if (player.isPlaying()) pause();
        else resume();
    }

    private void jump(int d) {
        if (!ready) return;
        player.seekTo(Math.max(0, Math.min(player.getDuration(), player.getCurrentPosition() + d)), MediaPlayer.SEEK_CLOSEST);
        controls(true);
    }

    private void chooseSpeed() {
        String[] names = new String[SPEEDS.length];
        int[] icons = new int[SPEEDS.length];
        Runnable[] acts = new Runnable[SPEEDS.length];
        for (int i = 0; i < SPEEDS.length; i++) {
            int n = i;
            names[i] = label(i);
            icons[i] = i == speed ? R.drawable.ic_check : R.drawable.ic_speed;
            acts[i] = () -> {
                speed = n;
                if (ready && player.isPlaying()) player.setPlaybackParams(player.getPlaybackParams().setSpeed(SPEEDS[n]));
                paint();
            };
        }
        shell.menu(T.t("Velocidade"), names, icons, acts);
    }

    private static String label(int i) { return (SPEEDS[i] == Math.round(SPEEDS[i]) ? String.valueOf(Math.round(SPEEDS[i])) : String.valueOf(SPEEDS[i])) + "×"; }

    private void controls(boolean on) {
        if (screen == null) return;
        top.removeCallbacks(hider);
        for (View v : new View[] {top, middle, bottom}) v.setVisibility(on ? View.VISIBLE : View.GONE);
        paint();
        if (on && ready && player.isPlaying()) top.postDelayed(hider, 3500);
    }

    private void paint() {
        boolean on = ready && player.isPlaying();
        playButton.setImageResource(on ? R.drawable.ic_pause : R.drawable.ic_play);
        playButton.setContentDescription(on ? T.t("Pausar") : T.t("Reproduzir"));
        loopButton.setImageTintList(android.content.res.ColorStateList.valueOf(loop ? Theme.mix(Theme.accent, 0xFFFFFFFF, 0.35f) : Color.WHITE));
        speedLabel.setText(speed == 1 ? "" : label(speed));
    }

    private void tick() {
        if (screen == null || !ready) return;
        bar.removeCallbacks(ticker);
        if (!dragging) {
            bar.setProgress(player.getCurrentPosition());
            elapsed.setText(Media.time(player.getCurrentPosition()));
        }
        if (player.isPlaying()) bar.postDelayed(ticker, 400);
    }

    // ---------------- continue where it stopped ----------------

    private String store() { return shell.dataDir("app-video") + "/posicoes"; }

    private static Map<String, Integer> positions(String s) {
        Map<String, Integer> m = new LinkedHashMap<>();
        for (String l : s.split("\n")) {
            int t = l.indexOf('\t');
            if (t > 0) m.put(l.substring(t + 1), Integer.parseInt(l.substring(0, t)));
        }
        return m;
    }

    private void remember() {
        if (!ready) return;
        int at = player.getCurrentPosition(), len = player.getDuration();
        String p = path;
        Session.call(d -> Session.call(r -> {
            Map<String, Integer> m = positions(r.ok() ? r.text() : "");
            m.remove(p);
            if (at > 5000 && at < len - 5000) m.put(p, at);
            StringBuilder s = new StringBuilder();
            int skip = m.size() - 50;
            for (Map.Entry<String, Integer> e : m.entrySet()) if (skip-- <= 0) s.append(e.getValue()).append('\t').append(e.getKey()).append('\n');
            Session.call(null, "write", store(), s.toString());
        }, "read", store()), "run", "", "mkdir", "-p", "--", shell.dataDir("app-video"));
    }

    private void release() {
        request++;
        ready = false;
        if (player != null) player.release();
        player = null;
        audio.abandonAudioFocusRequest(focus);
    }

    private void closeScreen() {
        release();
        screen = null;
        external = false;
        pop();
    }
}
