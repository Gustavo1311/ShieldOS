package com.shield.app.ui.apps;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.pm.PackageManager;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ImageFormat;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraExtensionCharacteristics;
import android.hardware.camera2.CameraExtensionSession;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CameraMetadata;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.TotalCaptureResult;
import android.hardware.camera2.params.MeteringRectangle;
import android.hardware.camera2.params.ExtensionSessionConfiguration;
import android.hardware.camera2.params.OutputConfiguration;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.media.MediaRecorder;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.util.Range;
import android.util.Size;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.OrientationEventListener;
import android.view.ScaleGestureDetector;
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
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * Photos and videos. The image comes from Android; the kernel checks the privacy
 * switches, records the use and stores the result in the account folder. The location is never recorded.
 */
public final class CameraApp extends ShellApp {
    private static final int OFF = 0, AUTO = 1, ON = 2, TORCH = 3;

    private final CameraManager manager = (CameraManager) c.getSystemService(Context.CAMERA_SERVICE);
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Handler timers = new Handler(Looper.getMainLooper());  // separate: Android reports through "main" and nothing there may be lost
    private final OrientationEventListener tilt;
    private int device;  // degrees the phone is turned, even with screen rotation locked

    private boolean visible, asked, micAsked, video, grid, wideFormat, sound, recording, busy;
    /** Night photos: the night mode of the phone (extension) when it has one, else several frames added (NightShot). */
    private boolean night, ownNight, lowLightTold, noExtension;
    private static final int NIGHT_FRAMES = 8;
    private CameraExtensionSession extension;
    private NightShot shot;
    private android.os.HandlerThread nightThread;
    private long lastExposure;  // of the live image, for the night frames and the low light hint
    private int lastIso;
    private TextView notice;
    private int flash = OFF, timer, quality = 1080, exposure, opening;
    private float zoom = 1;
    private List<Lens> lenses = new ArrayList<>();
    private Lens lens;

    private Page page;
    private FrameLayout frame;
    private TextureView view;
    private Lines lines;
    private LinearLayout tools, shutterBar, modes, lensBar;
    private ImageView shutter, last, flashButton, timerButton, pauseButton;
    private TextView clock, countdown, zoomLabel;
    private SeekBar light;
    private View ring;

    private CameraDevice camera;
    private CameraCharacteristics info;
    private CameraCaptureSession session;
    private CaptureRequest.Builder preview;
    private ImageReader reader;
    private MediaRecorder recorder;
    private Size previewSize;
    private String videoPath, lastPath;
    private long started, spent;
    private boolean held;  // recording paused
    private Runnable afterMetering;
    private long meteringUntil;

    @Override
    public boolean rotates() { return true; }

    public CameraApp(Shell s) {
        super(s);
        tilt = new OrientationEventListener(c) {
            @Override
            public void onOrientationChanged(int d) {
                if (d != ORIENTATION_UNKNOWN) device = (d + 45) / 90 * 90 % 360;
            }
        };
    }

    @Override
    protected boolean splits() { return false; }

    private String folder() { return shell.home() + "/Midia/Camera"; }

    // ---------------- screen ----------------

    @Override
    public void start() {
        close();
        page = page(T.t("Câmera")).plain(true);
        push(page);
        screen();
        if (visible) ready();
    }

    private void screen() {
        frame = new FrameLayout(c) {
            @Override
            protected void onSizeChanged(int w, int h, int ow, int oh) {
                super.onSizeChanged(w, h, ow, oh);
                post(() -> {
                    arrange();
                    fit();
                });
            }
        };
        frame.setBackgroundColor(Color.BLACK);
        frame.setKeepScreenOn(true);
        view = new TextureView(c);
        view.setContentDescription(T.t("Imagem da câmera"));
        TextureView mine = view;
        view.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            @Override
            public void onSurfaceTextureAvailable(SurfaceTexture t, int w, int h) {
                if (mine == view) open();
            }

            @Override
            public boolean onSurfaceTextureDestroyed(SurfaceTexture t) {
                if (mine == view) close();
                return true;
            }

            @Override
            public void onSurfaceTextureSizeChanged(SurfaceTexture t, int w, int h) {
                // Android changes the size of the frames along with the screen: goes back to the camera size
                if (mine != view || previewSize == null) return;
                t.setDefaultBufferSize(previewSize.getWidth(), previewSize.getHeight());
                timers.removeCallbacks(refit);
                timers.postDelayed(refit, 150);
            }

            @Override public void onSurfaceTextureUpdated(SurfaceTexture t) {}
        });
        ScaleGestureDetector pinch = new ScaleGestureDetector(c, new ScaleGestureDetector.SimpleOnScaleGestureListener() {
            @Override
            public boolean onScale(ScaleGestureDetector d) {
                setZoom(zoom * d.getScaleFactor());
                return true;
            }
        });
        boolean[] pinched = {false};
        view.setOnTouchListener((v, e) -> {
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN) pinched[0] = false;
            if (e.getPointerCount() > 1) pinched[0] = true;
            pinch.onTouchEvent(e);
            if (e.getActionMasked() == MotionEvent.ACTION_UP && !pinched[0]) focusAt(e.getX(), e.getY());
            return true;
        });
        frame.addView(view, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));
        lines = new Lines(c);
        frame.addView(lines, new FrameLayout.LayoutParams(-1, -1, Gravity.CENTER));
        ring = new View(c);
        android.graphics.drawable.GradientDrawable r = Ui.round(0, 36);
        r.setStroke(Theme.dp(2), Color.WHITE);
        ring.setBackground(r);
        ring.setVisibility(View.GONE);
        frame.addView(ring, new FrameLayout.LayoutParams(Theme.dp(72), Theme.dp(72)));

        countdown = Ui.text(c, "", 110, Color.WHITE);
        countdown.setShadowLayer(10, 0, 2, 0x99000000);
        frame.addView(countdown, new FrameLayout.LayoutParams(-2, -2, Gravity.CENTER));
        notice = Ui.bold(Ui.text(c, "", 15, Color.WHITE));
        notice.setBackground(Ui.round(0xB3000000, 18));
        notice.setPadding(Theme.dp(16), Theme.dp(8), Theme.dp(16), Theme.dp(8));
        notice.setVisibility(View.GONE);
        frame.addView(notice, new FrameLayout.LayoutParams(-2, -2, Gravity.CENTER));
        clock = Ui.bold(Ui.text(c, "", 15, Color.WHITE));
        clock.setBackground(Ui.round(0xCCE01B24, 14));
        clock.setPadding(Theme.dp(12), Theme.dp(4), Theme.dp(12), Theme.dp(4));
        clock.setVisibility(View.GONE);
        clock.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);  // otherwise the screen reader talks non-stop
        zoomLabel = Ui.bold(Ui.text(c, "", 14, Color.WHITE));
        zoomLabel.setBackground(Ui.round(0x99000000, 14));
        zoomLabel.setPadding(Theme.dp(10), Theme.dp(4), Theme.dp(10), Theme.dp(4));
        zoomLabel.setVisibility(View.GONE);
        light = new SeekBar(c);
        light.setContentDescription(T.t("Brilho"));
        light.setBackground(Ui.round(0x99000000, 20));
        light.setVisibility(View.GONE);
        light.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar s, int v, boolean user) {
                if (!user || info == null) return;
                exposure = v + info.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE).getLower();
                repeat();
            }

            @Override public void onStartTrackingTouch(SeekBar s) {}
            @Override public void onStopTrackingTouch(SeekBar s) {}
        });

        tools = new LinearLayout(c);
        tools.setGravity(Gravity.CENTER);
        // a tap lights the lamp at once; holding shows every flash option
        flashButton = Ui.iconButton(c, R.drawable.ic_flash, "", Color.WHITE, v -> toggleFlash());
        flashButton.setOnLongClickListener(v -> {
            chooseFlash();
            return true;
        });
        timerButton = Ui.iconButton(c, R.drawable.ic_timer, "", Color.WHITE, v -> {
            timer = timer == 0 ? 3 : timer == 3 ? 10 : 0;
            shell.toast(timer == 0 ? T.t("Temporizador desligado") : T.t("Temporizador de %s segundos", timer));
            paint();
        });
        tools.addView(flashButton);
        tools.addView(timerButton);
        tools.addView(Ui.iconButton(c, R.drawable.ic_grid, T.t("Grade"), Color.WHITE, v -> {
            grid = !grid;
            paint();
        }));
        tools.addView(Ui.iconButton(c, R.drawable.ic_sun, T.t("Brilho"), Color.WHITE, v -> light.setVisibility(light.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE)));
        tools.addView(Ui.iconButton(c, R.drawable.ic_settings, T.t("Formato e resolução"), Color.WHITE, v -> chooseFormat()));
        frame.addView(tools);

        modes = new LinearLayout(c);
        modes.setGravity(Gravity.CENTER);
        frame.addView(modes);
        lensBar = new LinearLayout(c);
        lensBar.setGravity(Gravity.CENTER);
        frame.addView(lensBar);

        shutterBar = new LinearLayout(c);
        shutterBar.setGravity(Gravity.CENTER);
        last = new ImageView(c);
        last.setScaleType(ImageView.ScaleType.CENTER_CROP);
        last.setBackground(Ui.round(0x33FFFFFF, 26));
        Ui.clip(last, 26);
        last.setContentDescription(T.t("Última foto"));
        last.setOnClickListener(v -> {
            if (!recording) shell.launch("gallery", lastPath);
        });
        shutter = new ImageView(c);
        shutter.setOnClickListener(v -> shoot());
        ImageView flip = Ui.iconButton(c, R.drawable.ic_flip, T.t("Trocar de câmera"), Color.WHITE, v -> {
            if (recording || busy) return;
            if (lens == null) return;
            for (int k = 1, s = lens.side; k <= 3; k++) {
                s = s == CameraMetadata.LENS_FACING_BACK ? CameraMetadata.LENS_FACING_FRONT : s == CameraMetadata.LENS_FACING_FRONT ? CameraMetadata.LENS_FACING_EXTERNAL : CameraMetadata.LENS_FACING_BACK;
                if (Lens.side(lenses, s).isEmpty()) continue;
                use(Lens.side(lenses, s).get(0));
                return;
            }
        });
        pauseButton = Ui.iconButton(c, R.drawable.ic_pause, T.t("Pausar gravação"), Color.WHITE, v -> hold());
        FrameLayout side = new FrameLayout(c);
        side.addView(flip);
        side.addView(pauseButton);
        pauseButton.setTag(flip);
        shutterBar.addView(last, new LinearLayout.LayoutParams(Theme.dp(52), Theme.dp(52)));
        shutterBar.addView(shutter, new LinearLayout.LayoutParams(Theme.dp(76), Theme.dp(76)));
        shutterBar.addView(side, new LinearLayout.LayoutParams(Theme.dp(52), Theme.dp(52)));
        frame.addView(shutterBar);
        frame.addView(clock);
        frame.addView(zoomLabel);
        frame.addView(light);
        page.body(frame);
        paint();
        newest();
    }

    /** Controls at the bottom in portrait and on the right in landscape. */
    private void arrange() {
        boolean side = frame.getWidth() > frame.getHeight();
        int o = side ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL;
        tools.setOrientation(o);
        shutterBar.setOrientation(o);
        FrameLayout.LayoutParams t = side ? new FrameLayout.LayoutParams(Theme.dp(56), -1, Gravity.START) : new FrameLayout.LayoutParams(-1, Theme.dp(56), Gravity.TOP);
        tools.setLayoutParams(t);
        shutterBar.setLayoutParams(side ? new FrameLayout.LayoutParams(Theme.dp(100), -1, Gravity.END) : new FrameLayout.LayoutParams(-1, Theme.dp(100), Gravity.BOTTOM));
        for (int i = 0; i < 3; i++) {
            LinearLayout.LayoutParams p = (LinearLayout.LayoutParams) shutterBar.getChildAt(i).getLayoutParams();
            int m = i == 1 ? Theme.dp(side ? 24 : 40) : 0;
            p.setMargins(side ? 0 : m, side ? m : 0, side ? 0 : m, side ? m : 0);
        }
        FrameLayout.LayoutParams m = new FrameLayout.LayoutParams(-2, Theme.dp(44), Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        m.bottomMargin = Theme.dp(side ? 8 : 104);
        modes.setLayoutParams(m);
        FrameLayout.LayoutParams n = new FrameLayout.LayoutParams(-2, Theme.dp(44), Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        n.bottomMargin = Theme.dp(side ? 60 : 156);
        lensBar.setLayoutParams(n);
        FrameLayout.LayoutParams k = new FrameLayout.LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        k.topMargin = Theme.dp(side ? 12 : 64);
        clock.setLayoutParams(k);
        FrameLayout.LayoutParams z = new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        z.bottomMargin = Theme.dp(side ? 112 : 208);
        zoomLabel.setLayoutParams(z);
        FrameLayout.LayoutParams l = new FrameLayout.LayoutParams(Theme.dp(260), Theme.dp(44), Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        l.topMargin = Theme.dp(side ? 44 : 100);
        light.setLayoutParams(l);
    }

    private void paint() {
        String[] names = {T.t("Flash desligado"), T.t("Flash automático"), T.t("Flash ligado"), T.t("Lanterna")};
        int on = Theme.mix(Theme.accent, 0xFFFFFFFF, 0.4f);
        flashButton.setContentDescription(names[flash]);
        flashButton.setImageTintList(android.content.res.ColorStateList.valueOf(flash == OFF ? Color.WHITE : flash == AUTO ? on : 0xFFF8E45C));
        timerButton.setContentDescription(timer == 0 ? T.t("Temporizador desligado") : T.t("Temporizador de %s segundos", timer));
        timerButton.setImageTintList(android.content.res.ColorStateList.valueOf(timer == 0 ? Color.WHITE : on));
        lines.setVisibility(grid ? View.VISIBLE : View.GONE);
        tools.setVisibility(recording ? View.INVISIBLE : View.VISIBLE);
        flashButton.setVisibility(night ? View.GONE : View.VISIBLE);
        last.setVisibility(recording ? View.INVISIBLE : View.VISIBLE);
        pauseButton.setVisibility(recording ? View.VISIBLE : View.GONE);
        ((View) pauseButton.getTag()).setVisibility(recording ? View.GONE : View.VISIBLE);
        pauseButton.setImageResource(held ? R.drawable.ic_play : R.drawable.ic_pause);
        pauseButton.setContentDescription(held ? T.t("Continuar gravação") : T.t("Pausar gravação"));
        shutter.setContentDescription(night ? T.t("Tirar foto noturna") : !video ? T.t("Tirar foto") : recording ? T.t("Parar gravação") : T.t("Gravar vídeo"));
        if (recording) {  // a ring with a small red square in the middle, not a red square the size of the button
            android.graphics.drawable.GradientDrawable ring = Ui.round(Color.TRANSPARENT, 38);
            ring.setStroke(Theme.dp(5), Color.WHITE);
            android.graphics.drawable.LayerDrawable l = new android.graphics.drawable.LayerDrawable(
                    new android.graphics.drawable.Drawable[] {ring, Ui.round(0xFFE01B24, 6)});
            l.setLayerInset(1, Theme.dp(24), Theme.dp(24), Theme.dp(24), Theme.dp(24));
            shutter.setBackground(l);
        } else {
            android.graphics.drawable.GradientDrawable g = Ui.round(video ? 0xFFE01B24 : Color.WHITE, 38);
            g.setStroke(Theme.dp(5), 0x99FFFFFF);
            shutter.setBackground(g);
        }
        paintLenses();
        modes.removeAllViews();
        modes.setVisibility(recording ? View.INVISIBLE : View.VISIBLE);
        boolean back = info != null && !facingFront();
        for (int i = 0; i < 3; i++) {
            boolean v = i == 2, n = i == 1;
            if (n && !back) continue;
            boolean chosen = n ? night : v ? video : !video && !night;
            TextView t = Ui.bold(Ui.text(c, v ? T.t("Vídeo") : n ? T.t("Noite") : T.t("Foto"), 15, Color.WHITE));
            t.setGravity(Gravity.CENTER);
            t.setPadding(Theme.dp(18), 0, Theme.dp(18), 0);
            t.setBackground(Ui.round(chosen ? 0x99000000 : 0x33000000, 22));
            t.setSelected(chosen);
            t.setOnClickListener(x -> {
                if (chosen || busy) return;
                video = v;
                night = n;
                if (flash == AUTO || flash == ON || night) flash = OFF;
                open();
            });
            modes.addView(t, new LinearLayout.LayoutParams(-2, -1));
        }
    }

    private void paintLenses() {
        lensBar.removeAllViews();
        List<Lens> all = lens == null ? new ArrayList<>() : Lens.ordered(lenses, lens.side);
        lensBar.setVisibility(recording || all.size() < 2 ? View.GONE : View.VISIBLE);
        for (Lens l : all) {
            TextView t = Ui.bold(Ui.text(c, l.label, 13, l == lens ? Color.BLACK : Color.WHITE));
            t.setGravity(Gravity.CENTER);
            t.setMinWidth(Theme.dp(44));
            t.setPadding(Theme.dp(8), 0, Theme.dp(8), 0);
            t.setBackground(Ui.round(l == lens ? Color.WHITE : 0x66000000, 22));
            t.setContentDescription(T.t("Lente %s", l.label));
            t.setSelected(l == lens);
            t.setOnClickListener(v -> use(l));
            LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(-2, -1);
            p.setMargins(Theme.dp(4), 0, Theme.dp(4), 0);
            lensBar.addView(t, p);
        }
    }

    private void use(Lens l) {
        if (recording || busy) return;
        boolean same = l.sameCamera(lens) && session != null;
        lens = l;
        if (same) {
            setZoom(l.zoom);
            paintLenses();
            return;
        }
        zoom = l.zoom;
        exposure = 0;
        open();
    }

    /** This lens cannot be used: goes back to the main one. */
    private boolean drop() {
        if (lens == null || !lenses.contains(lens) || lens == Lens.side(lenses, lens.side).get(0)) return false;
        Lens bad = lens;
        lenses.remove(bad);
        shell.toast(T.t("O aparelho não deixa usar esta lente"));
        lens = null;
        use(Lens.side(lenses, bad.side).get(0));
        return true;
    }

    private static final class Lines extends View {
        private final Paint p = new Paint();

        Lines(Context c) {
            super(c);
            p.setColor(0x80FFFFFF);
            p.setStrokeWidth(Theme.dp(1));
        }

        @Override
        protected void onDraw(Canvas k) {
            float w = getWidth() / 3f, h = getHeight() / 3f;
            for (int i = 1; i < 3; i++) {
                k.drawLine(w * i, 0, w * i, getHeight(), p);
                k.drawLine(0, h * i, getWidth(), h * i, p);
            }
        }
    }

    private void newest() {
        String d = folder();
        Media.async(() -> {
            Session.now("run", "", "mkdir", "-p", "--", d);
            String[] best = null;
            for (String[] x : Session.now("ls", d).rows(5))
                if (Media.kind(x[0]) != Media.OTHER && (best == null || Long.parseLong(x[3]) >= Long.parseLong(best[3]))) best = x;
            String[] b = best;
            Media.ui(() -> {
                lastPath = b == null ? null : d + "/" + b[0];
                if (b == null) last.setImageBitmap(null);
                else Media.thumb(last, lastPath, b[2] + "." + b[3], Theme.dp(52));
            });
        });
    }

    // ---------------- permissions ----------------

    @Override
    public void resumed() {
        visible = true;
        lenses = new ArrayList<>();  // a USB camera may have been connected
        if (tilt.canDetectOrientation()) tilt.enable();
        ready();
    }

    @Override
    public void paused() {
        visible = false;
        tilt.disable();
        close();
    }

    @Override
    public void closed() {
        visible = false;
        tilt.disable();
        close();
        if (nightThread != null) nightThread.quitSafely();
        nightThread = null;
    }

    private void ready() {
        Session.call(cam -> {
            if (!visible) return;
            if (!cam.ok()) {
                refuse(T.t("Câmera desligada"), T.t("A câmera está desligada na privacidade do Shield OS."), T.t("Abrir configurações"), v -> shell.launch("settings", null));
                return;
            }
            if (c.checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
                refuse(T.t("Sem permissão"), T.t("O Android não liberou a câmera para o Shield App."), T.t("Permitir"), v -> shell.permission(Manifest.permission.CAMERA, T.t("câmera")));
                // only once by itself, so coming back from the settings does not reopen them
                if (!asked) shell.permission(Manifest.permission.CAMERA, T.t("câmera"));
                asked = true;
                return;
            }
            if (frame.getParent() == null) page.plain(true).body(frame);
            open();
            newest();
        }, "device", "camera");
    }

    private void refuse(String title, String why, String action, View.OnClickListener l) {
        LinearLayout col = Ui.column(c);
        col.setGravity(Gravity.CENTER);
        col.setPadding(Theme.dp(24), 0, Theme.dp(24), Theme.dp(24));
        col.addView(Ui.status(c, R.drawable.ic_camera, title, why));
        if (action != null) col.addView(Ui.button(c, action, Ui.SUGGESTED, l));
        page.plain(false).body(col);
    }

    // ---------------- camera ----------------

    private StreamConfigurationMap sizes() { return lens.optics.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP); }

    private boolean pick() throws CameraAccessException {
        if (lenses.isEmpty()) {
            Lens old = lens;
            lenses = Lens.all(manager);
            lens = null;
            for (Lens l : lenses) if (l.sameCamera(old) && l.zoom == old.zoom) lens = l;
            if (lens == null && !lenses.isEmpty()) {
                List<Lens> back = Lens.side(lenses, CameraMetadata.LENS_FACING_BACK);
                lens = back.isEmpty() ? lenses.get(0) : back.get(0);
                zoom = lens.zoom;
            }
        }
        return lens != null;
    }

    private static Size choose(Size[] all, float ratio, int maxLong) {
        Size best = null, any = null;
        for (Size s : all) {
            if (Math.max(s.getWidth(), s.getHeight()) > maxLong) continue;
            long area = (long) s.getWidth() * s.getHeight();
            if (any == null || area > (long) any.getWidth() * any.getHeight()) any = s;
            if (Math.abs((float) s.getWidth() / s.getHeight() - ratio) < 0.03f && (best == null || area > (long) best.getWidth() * best.getHeight())) best = s;
        }
        return best != null ? best : any != null ? any : all[0];
    }

    private void open() {
        close();
        if (!visible || !view.isAvailable() || c.checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) return;
        int id = ++opening;
        try {
            if (!pick()) {
                frame.post(() -> refuse(T.t("Nenhuma câmera"), T.t("Este aparelho não tem câmera."), null, null));
                return;
            }
            info = lens.info;
            if (night && (facingFront() || video)) night = false;
            ownNight = night && (noExtension || !hasNightMode());
            StreamConfigurationMap map = sizes();
            float ratio;
            if (video) {
                Size v = videoSize();
                ratio = (float) v.getWidth() / v.getHeight();
            } else if (night && !ownNight) {
                CameraExtensionCharacteristics x = manager.getCameraExtensionCharacteristics(lens.id);
                Size photo = choose(x.getExtensionSupportedSizes(CameraExtensionCharacteristics.EXTENSION_NIGHT, ImageFormat.JPEG).toArray(new Size[0]), wideFormat ? 16 / 9f : 4 / 3f, Integer.MAX_VALUE);
                ratio = (float) photo.getWidth() / photo.getHeight();
                reader = ImageReader.newInstance(photo.getWidth(), photo.getHeight(), ImageFormat.JPEG, 2);
                reader.setOnImageAvailableListener(this::save, main);
                previewSize = choose(x.getExtensionSupportedSizes(CameraExtensionCharacteristics.EXTENSION_NIGHT, SurfaceTexture.class).toArray(new Size[0]), ratio, 1920);
            } else if (night) {
                // own night photo: frames of moderate size, added one at a time
                Size frame = choose(map.getOutputSizes(ImageFormat.YUV_420_888), wideFormat ? 16 / 9f : 4 / 3f, 3264);
                ratio = (float) frame.getWidth() / frame.getHeight();
                reader = ImageReader.newInstance(frame.getWidth(), frame.getHeight(), ImageFormat.YUV_420_888, 3);
                if (nightThread == null) {
                    nightThread = new android.os.HandlerThread("noite");
                    nightThread.start();
                }
                reader.setOnImageAvailableListener(this::nightFrame, new Handler(nightThread.getLooper()));
            } else {
                Size photo = choose(map.getOutputSizes(ImageFormat.JPEG), wideFormat ? 16 / 9f : 4 / 3f, Integer.MAX_VALUE);
                ratio = (float) photo.getWidth() / photo.getHeight();
                reader = ImageReader.newInstance(photo.getWidth(), photo.getHeight(), ImageFormat.JPEG, 2);
                reader.setOnImageAvailableListener(this::save, main);
            }
            if (!night || ownNight) previewSize = choose(map.getOutputSizes(SurfaceTexture.class), ratio, 1920);
            Range<Integer> ev = info.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE);
            light.setMax(ev.getUpper() - ev.getLower());
            light.setProgress(exposure - ev.getLower());
            fit();
            paint();
            manager.openCamera(lens.id, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice d) {
                    if (id != opening) {
                        d.close();
                        return;
                    }
                    camera = d;
                    startPreview(null);
                }

                @Override public void onDisconnected(CameraDevice d) { lost(d, id); }

                @Override
                public void onError(CameraDevice d, int e) {
                    if (id == opening && e == ERROR_CAMERA_DEVICE) {
                        d.close();
                        if (drop()) return;
                    }
                    lost(d, id);
                }
            }, main);
        } catch (CameraAccessException | SecurityException | IllegalArgumentException e) {
            if (!drop()) shell.toast(T.t("Não foi possível abrir a câmera"));
        }
    }

    private void lost(CameraDevice d, int id) {
        d.close();
        if (id != opening) return;
        close();
        shell.toast(T.t("A câmera está em uso por outro aplicativo"));
    }

    private void close() {
        opening++;
        timers.removeCallbacksAndMessages(null);
        spot = null;
        if (countdown != null) countdown.setText("");
        busy = false;
        afterMetering = null;
        if (recorder != null) finishRecording(false);
        if (session != null) session.close();
        session = null;
        if (extension != null) {
            try {
                extension.close();
            } catch (CameraAccessException | IllegalStateException ignored) {
                // already closed
            }
        }
        extension = null;
        shot = null;
        if (notice != null) notice.setVisibility(View.GONE);
        preview = null;
        if (camera != null) camera.close();
        camera = null;
        releaseEnded();
        if (reader != null) reader.close();
        reader = null;
    }

    private final Runnable refit = this::fit;

    private final List<Surface> outputs = new ArrayList<>();

    /** then: called when the image is ready (used by recording). */
    private void startPreview(Runnable then) {
        if (camera == null || !view.isAvailable()) return;
        int id = opening;
        try {
            SurfaceTexture t = view.getSurfaceTexture();
            t.setDefaultBufferSize(previewSize.getWidth(), previewSize.getHeight());
            for (Surface s : outputs) s.release();
            outputs.clear();
            Surface show = new Surface(t);
            outputs.add(show);
            List<Surface> all = new ArrayList<>(Collections.singletonList(show));
            CaptureRequest.Builder b = camera.createCaptureRequest(then != null ? CameraDevice.TEMPLATE_RECORD : CameraDevice.TEMPLATE_PREVIEW);
            b.addTarget(show);
            if (then != null) {
                b.addTarget(recorder.getSurface());
                all.add(recorder.getSurface());
            } else if (reader != null) all.add(reader.getSurface());
            if (night && !ownNight && then == null && Build.VERSION.SDK_INT >= 31) {
                startNight(show, b, id);
                return;
            }
            CameraCaptureSession.StateCallback ready = new CameraCaptureSession.StateCallback() {
                @Override
                public void onConfigured(CameraCaptureSession s) {
                    if (id != opening || camera == null) return;
                    session = s;
                    preview = b;
                    releaseEnded();
                    repeat();
                    if (then != null) then.run();
                }

                @Override
                public void onConfigureFailed(CameraCaptureSession s) {
                    if (id != opening) return;
                    failed(then != null);
                }
            };
            if (lens.physical == null || Build.VERSION.SDK_INT < 28) camera.createCaptureSession(all, ready, main);
            else {
                List<OutputConfiguration> one = new ArrayList<>();
                for (Surface s : all) {
                    OutputConfiguration o = new OutputConfiguration(s);
                    o.setPhysicalCameraId(lens.physical);
                    one.add(o);
                }
                camera.createCaptureSessionByOutputConfigurations(one, ready, main);
            }
        } catch (CameraAccessException | IllegalStateException | IllegalArgumentException e) {
            failed(then != null);
        }
    }

    private void failed(boolean record) {
        if (recorder != null) finishRecording(record);
        if (!record && drop()) return;
        shell.toast(record ? T.t("Não foi possível gravar") : T.t("Não foi possível abrir a câmera"));
    }

    private boolean has(CameraCharacteristics.Key<int[]> key, int mode) {
        int[] all = info.get(key);
        if (all != null) for (int m : all) if (m == mode) return true;
        return false;
    }

    /** Settings shared by the live image and the photo. */
    private void tune(CaptureRequest.Builder b) {
        b.set(CaptureRequest.CONTROL_MODE, CameraMetadata.CONTROL_MODE_AUTO);
        boolean lamp = Boolean.TRUE.equals(info.get(CameraCharacteristics.FLASH_INFO_AVAILABLE));
        b.set(CaptureRequest.CONTROL_AE_MODE, lamp && flash == AUTO ? CameraMetadata.CONTROL_AE_MODE_ON_AUTO_FLASH
                : lamp && flash == ON ? CameraMetadata.CONTROL_AE_MODE_ON_ALWAYS_FLASH : CameraMetadata.CONTROL_AE_MODE_ON);
        if (lamp) b.set(CaptureRequest.FLASH_MODE, flash == TORCH ? CameraMetadata.FLASH_MODE_TORCH : CameraMetadata.FLASH_MODE_OFF);
        b.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, exposure);
        int af = spot != null ? CameraMetadata.CONTROL_AF_MODE_AUTO : video ? CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO : CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE;
        if (has(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES, af)) b.set(CaptureRequest.CONTROL_AF_MODE, af);
        if (spot != null && max(CameraCharacteristics.CONTROL_MAX_REGIONS_AF)) b.set(CaptureRequest.CONTROL_AF_REGIONS, spot);
        if (spot != null && max(CameraCharacteristics.CONTROL_MAX_REGIONS_AE)) b.set(CaptureRequest.CONTROL_AE_REGIONS, spot);
        Range<Float> z = zoomRange();
        if (Build.VERSION.SDK_INT >= 30 && info.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) != null) {
            b.set(CaptureRequest.CONTROL_ZOOM_RATIO, z.clamp(zoom));
        } else b.set(CaptureRequest.SCALER_CROP_REGION, crop());
    }

    private boolean max(CameraCharacteristics.Key<Integer> k) {
        Integer n = info.get(k);
        return n != null && n > 0;
    }

    private void repeat() {
        if (session == null || preview == null) return;
        tune(preview);
        try {
            session.setRepeatingRequest(preview.build(), new CameraCaptureSession.CaptureCallback() {
                @Override
                public void onCaptureCompleted(CameraCaptureSession s, CaptureRequest q, TotalCaptureResult r) {
                    Long exp = r.get(CaptureResult.SENSOR_EXPOSURE_TIME);
                    Integer iso = r.get(CaptureResult.SENSOR_SENSITIVITY);
                    if (exp != null && iso != null) {
                        lastExposure = exp;
                        lastIso = iso;
                        // a dark scene in the photo mode: suggests the night mode once
                        if (!night && !video && !lowLightTold && !facingFront() && (exp >= 60_000_000L || iso >= 3200)) {
                            lowLightTold = true;
                            hint(T.t("Pouca luz: toque em Noite"), 4000);
                        }
                    }
                    if (afterMetering == null) return;
                    Integer ae = r.get(CaptureResult.CONTROL_AE_STATE);
                    long now = SystemClock.uptimeMillis();
                    boolean done = ae == null || ae == CameraMetadata.CONTROL_AE_STATE_CONVERGED || ae == CameraMetadata.CONTROL_AE_STATE_FLASH_REQUIRED;
                    if ((done && now > meteringUntil - 1700) || now > meteringUntil) {
                        Runnable a = afterMetering;
                        afterMetering = null;
                        a.run();
                    }
                }
            }, main);
        } catch (CameraAccessException | IllegalStateException ignored) {
            // the camera is closing
        }
    }

    // ---------------- zoom, focus and position ----------------

    private Range<Float> zoomRange() {
        if (Build.VERSION.SDK_INT >= 30) {
            Range<Float> r = info.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE);
            // a lens inside a camera starts at its own 1×
            if (r != null) return lens.physical == null ? r : new Range<>(1f, Math.max(1f, r.getUpper()));
        }
        Float m = info.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM);
        return new Range<>(1f, m == null ? 1f : Math.max(1f, m));
    }

    private Rect crop() {
        Rect a = info.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE);
        float z = zoomRange().clamp(zoom);
        int w = Math.round(a.width() / z / 2), h = Math.round(a.height() / z / 2), x = a.width() / 2, y = a.height() / 2;
        return new Rect(x - w, y - h, x + w, y + h);
    }

    private final Runnable hideZoom = () -> zoomLabel.setVisibility(View.GONE);

    private void setZoom(float z) {
        if (info == null) return;
        zoom = zoomRange().clamp(z);
        zoomLabel.setText(String.format(Locale.ROOT, "%.1f×", zoom));
        zoomLabel.setVisibility(View.VISIBLE);
        zoomLabel.removeCallbacks(hideZoom);
        zoomLabel.postDelayed(hideZoom, 1500);
        repeat();
        Lens now = null;  // with the fingers, the button follows the zoom
        for (Lens l : Lens.side(lenses, lens.side)) if (l.sameCamera(lens) && l.zoom <= zoom + 0.01f && (now == null || l.zoom > now.zoom)) now = l;
        if (now != null && now != lens) {
            lens = now;
            paintLenses();
        }
    }

    private MeteringRectangle[] spot;
    private final Runnable unfocus = () -> {
        spot = null;
        repeat();
    };

    private void focusAt(float px, float py) {
        if (session == null || info == null) return;
        ring.setX(view.getLeft() + px - Theme.dp(36));
        ring.setY(view.getTop() + py - Theme.dp(36));
        ring.setVisibility(View.VISIBLE);
        ring.postDelayed(() -> ring.setVisibility(View.GONE), 900);
        // from the point on the screen to the point on the sensor
        float u = px / view.getWidth(), v = py / view.getHeight(), x, y;
        if (facingFront()) u = 1 - u;
        switch (turned(screenAngle())) {
            case 90: x = v; y = 1 - u; break;
            case 180: x = 1 - u; y = 1 - v; break;
            case 270: x = 1 - v; y = u; break;
            default: x = u; y = v;
        }
        boolean ratio = Build.VERSION.SDK_INT >= 30 && info.get(CameraCharacteristics.CONTROL_ZOOM_RATIO_RANGE) != null;
        Rect a = info.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE), in = ratio ? new Rect(0, 0, a.width(), a.height()) : crop();
        int s = in.width() / 10, l = in.left + Math.round(x * in.width()) - s / 2, t = in.top + Math.round(y * in.height()) - s / 2;
        l = Math.max(0, Math.min(a.width() - s - 1, l));
        t = Math.max(0, Math.min(a.height() - s - 1, t));
        spot = new MeteringRectangle[] {new MeteringRectangle(l, t, s, s, MeteringRectangle.METERING_WEIGHT_MAX)};
        repeat();
        try {
            preview.set(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_START);
            session.capture(preview.build(), null, main);
        } catch (CameraAccessException | IllegalStateException ignored) {
            // the camera is closing
        } finally {
            preview.set(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_IDLE);
        }
        timers.removeCallbacks(unfocus);
        timers.postDelayed(unfocus, 5000);
    }

    private boolean facingFront() {
        Integer f = info.get(CameraCharacteristics.LENS_FACING);
        return f != null && f == CameraMetadata.LENS_FACING_FRONT;
    }

    private int sensor() {
        Integer s = info.get(CameraCharacteristics.SENSOR_ORIENTATION);
        return s == null ? 0 : s;
    }

    private int screenAngle() { return ((Activity) c).getWindowManager().getDefaultDisplay().getRotation() * 90; }

    /** How much to rotate the sensor image with the screen (or the phone) at this angle. */
    private int turned(int angle) { return (sensor() + (facingFront() ? angle : 360 - angle)) % 360; }

    /** OrientationEventListener counts in the opposite direction of the screen. */
    private int photoAngle() { return turned((360 - (tilt.canDetectOrientation() ? device : (360 - screenAngle()) % 360)) % 360); }

    /** Whole image, undistorted, and in the right position when the screen rotates. */
    private void fit() {
        if (previewSize == null || info == null || frame.getWidth() == 0) return;
        int angle = screenAngle();
        boolean upright = sensor() % 180 != 0, swap = upright != (angle % 180 != 0);
        float bw = swap ? previewSize.getHeight() : previewSize.getWidth(), bh = swap ? previewSize.getWidth() : previewSize.getHeight();
        float s = Math.min(frame.getWidth() / bw, frame.getHeight() / bh);
        int w = Math.round(bw * s), h = Math.round(bh * s);
        for (View v : new View[] {view, lines}) {
            if (v.getLayoutParams().width != w || v.getLayoutParams().height != h) v.setLayoutParams(new FrameLayout.LayoutParams(w, h, Gravity.CENTER));
        }
        Matrix m = new Matrix();
        if (angle != 0) {
            // the texture arrives in the natural position of the device and stretched to the view
            RectF to = new RectF(0, 0, w, h);
            if (angle % 180 != 0) {
                RectF natural = new RectF(0, 0, h, w);
                natural.offset(to.centerX() - natural.centerX(), to.centerY() - natural.centerY());
                m.setRectToRect(to, natural, Matrix.ScaleToFit.FILL);
            }
            m.postRotate(-angle, to.centerX(), to.centerY());
        }
        view.setTransform(m);
    }

    // ---------------- options ----------------

    private boolean hasFlash() {
        if (info == null) return false;
        if (Boolean.TRUE.equals(info.get(CameraCharacteristics.FLASH_INFO_AVAILABLE))) return true;
        shell.toast(T.t("Esta câmera não tem flash"));
        return false;
    }

    private void toggleFlash() {
        if (!hasFlash()) return;
        flash = flash == OFF ? TORCH : OFF;
        paint();
        repeat();
    }

    private void chooseFlash() {
        if (!hasFlash()) return;
        int[] kinds = video ? new int[] {OFF, TORCH} : new int[] {OFF, AUTO, ON, TORCH};
        String[] all = {T.t("Flash desligado"), T.t("Flash automático"), T.t("Flash ligado"), T.t("Lanterna")}, names = new String[kinds.length];
        int[] icons = new int[kinds.length];
        Runnable[] acts = new Runnable[kinds.length];
        for (int i = 0; i < kinds.length; i++) {
            int k = kinds[i];
            names[i] = all[k];
            icons[i] = k == flash ? R.drawable.ic_check : R.drawable.ic_flash;
            acts[i] = () -> {
                flash = k;
                paint();
                repeat();
            };
        }
        shell.menu("Flash", names, icons, acts);
    }

    private void chooseFormat() {
        if (info == null || busy) return;
        List<String> names = new ArrayList<>();
        List<Integer> icons = new ArrayList<>();
        List<Runnable> acts = new ArrayList<>();
        if (video) {
            for (int q : new int[] {720, 1080, 2160}) {
                if (find(q) == null) continue;
                names.add(q == 2160 ? "4K" : q + "p");
                icons.add(q == quality ? R.drawable.ic_check : R.drawable.ic_video);
                acts.add(() -> {
                    quality = q;
                    open();
                });
            }
        } else {
            for (boolean w : new boolean[] {false, true}) {
                names.add(w ? "16:9" : "4:3");
                icons.add(w == wideFormat ? R.drawable.ic_check : R.drawable.ic_media);
                acts.add(() -> {
                    wideFormat = w;
                    open();
                });
            }
        }
        int[] ic = new int[icons.size()];
        for (int i = 0; i < ic.length; i++) ic[i] = icons.get(i);
        shell.menu(video ? T.t("Resolução do vídeo") : T.t("Formato da foto"), names.toArray(new String[0]), ic, acts.toArray(new Runnable[0]));
    }

    private Size find(int height) {
        for (Size s : sizes().getOutputSizes(MediaRecorder.class))
            if (s.getHeight() == height && s.getWidth() == height * 16 / 9) return s;
        return null;
    }

    private Size videoSize() {
        Size s = find(quality);
        if (s == null) s = find(1080);
        if (s == null) s = find(720);
        return s != null ? s : choose(sizes().getOutputSizes(MediaRecorder.class), 4 / 3f, 1920);
    }

    // ---------------- photo ----------------

    private void shoot() {
        if (recording) {
            if (SystemClock.elapsedRealtime() - started > 1000 || held) finishRecording(true);  // there is no video before that
            return;
        }
        if (busy || (session == null && extension == null)) return;
        busy = true;
        count(timer);
    }

    private void count(int n) {
        countdown.setText(n > 0 ? String.valueOf(n) : "");
        if (n > 0) timers.postDelayed(() -> count(n - 1), 1000);
        else if (video) record();
        else if (night) nightCapture();
        else if (flash == AUTO || flash == ON) meter();
        else capture();
    }

    /** With flash, Android needs to measure the light before the photo. */
    private void meter() {
        meteringUntil = SystemClock.uptimeMillis() + 2000;
        afterMetering = this::capture;
        try {
            preview.set(CaptureRequest.CONTROL_AE_PRECAPTURE_TRIGGER, CameraMetadata.CONTROL_AE_PRECAPTURE_TRIGGER_START);
            session.capture(preview.build(), null, main);
        } catch (CameraAccessException | IllegalStateException e) {
            busy = false;
            afterMetering = null;
        } finally {
            preview.set(CaptureRequest.CONTROL_AE_PRECAPTURE_TRIGGER, CameraMetadata.CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
        }
    }

    private void capture() {
        if (camera == null || session == null || reader == null) {
            busy = false;
            return;
        }
        try {
            CaptureRequest.Builder b = camera.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
            b.addTarget(reader.getSurface());
            tune(b);
            b.set(CaptureRequest.JPEG_ORIENTATION, photoAngle());
            b.set(CaptureRequest.JPEG_QUALITY, (byte) 95);
            session.capture(b.build(), new CameraCaptureSession.CaptureCallback() {
                @Override
                public void onCaptureFailed(CameraCaptureSession s, CaptureRequest q, android.hardware.camera2.CaptureFailure f) {
                    busy = false;
                    shell.toast(T.t("A foto falhou. Tente de novo."));
                }
            }, main);
            view.animate().alpha(0.2f).setDuration(60).withEndAction(() -> view.animate().alpha(1).setDuration(120).start()).start();
        } catch (CameraAccessException | IllegalStateException e) {
            busy = false;
        }
    }

    // ---------------- night ----------------

    /** The phone has a night mode of its own for this camera (Android 12+). */
    private boolean hasNightMode() {
        if (Build.VERSION.SDK_INT < 31 || lens.physical != null) return false;
        try {
            CameraExtensionCharacteristics x = manager.getCameraExtensionCharacteristics(lens.id);
            return x.getSupportedExtensions().contains(CameraExtensionCharacteristics.EXTENSION_NIGHT)
                    && !x.getExtensionSupportedSizes(CameraExtensionCharacteristics.EXTENSION_NIGHT, ImageFormat.JPEG).isEmpty()
                    && !x.getExtensionSupportedSizes(CameraExtensionCharacteristics.EXTENSION_NIGHT, SurfaceTexture.class).isEmpty();
        } catch (CameraAccessException | RuntimeException e) {
            return false;
        }
    }

    /** Live image and photos through the night mode of the phone. */
    private void startNight(Surface show, CaptureRequest.Builder b, int id) throws CameraAccessException {
        List<OutputConfiguration> outs = new ArrayList<>();
        outs.add(new OutputConfiguration(show));
        outs.add(new OutputConfiguration(reader.getSurface()));
        java.util.concurrent.Executor run = main::post;
        camera.createExtensionSession(new ExtensionSessionConfiguration(CameraExtensionCharacteristics.EXTENSION_NIGHT, outs, run, new CameraExtensionSession.StateCallback() {
            @Override
            public void onConfigured(CameraExtensionSession s) {
                if (id != opening || camera == null) {
                    try {
                        s.close();
                    } catch (CameraAccessException | IllegalStateException ignored) {
                        // closing anyway
                    }
                    return;
                }
                extension = s;
                preview = b;
                releaseEnded();
                try {
                    s.setRepeatingRequest(b.build(), run, new CameraExtensionSession.ExtensionCaptureCallback() {});
                } catch (CameraAccessException | IllegalStateException e) {
                    useOwnNight();
                }
            }

            @Override
            public void onConfigureFailed(CameraExtensionSession s) {
                if (id == opening) useOwnNight();
            }
        }));
    }

    /** The night mode of the phone failed: Shield OS makes the night photo itself. */
    private void useOwnNight() {
        noExtension = true;
        open();
    }

    private void nightCapture() {
        if (camera == null || reader == null) {
            busy = false;
            return;
        }
        hint(T.t("Fique parado…"), 0);
        try {
            if (!ownNight) {
                if (extension == null) throw new IllegalStateException();
                CaptureRequest.Builder b = camera.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
                b.addTarget(reader.getSurface());
                if (Build.VERSION.SDK_INT >= 33 && manager.getCameraExtensionCharacteristics(lens.id)
                        .getAvailableCaptureRequestKeys(CameraExtensionCharacteristics.EXTENSION_NIGHT).contains(CaptureRequest.JPEG_ORIENTATION))
                    b.set(CaptureRequest.JPEG_ORIENTATION, photoAngle());
                extension.capture(b.build(), main::post, new CameraExtensionSession.ExtensionCaptureCallback() {
                    @Override
                    public void onCaptureFailed(CameraExtensionSession s, CaptureRequest q) {
                        busy = false;
                        hint(null, 0);
                        shell.toast(T.t("A foto falhou. Tente de novo."));
                    }
                });
                return;
            }
            if (session == null) throw new IllegalStateException();
            shot = new NightShot(reader.getWidth(), reader.getHeight(), NIGHT_FRAMES);
            List<CaptureRequest> burst = new ArrayList<>();
            CaptureRequest.Builder b = camera.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
            b.addTarget(reader.getSurface());
            tune(b);
            int[] caps = info.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES);
            boolean manual = false;
            if (caps != null) for (int k : caps) if (k == CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR) manual = true;
            Range<Long> times = info.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE);
            Range<Integer> isos = info.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE);
            if (manual && times != null && isos != null && lastExposure > 0 && lastIso > 0) {
                // longer frames than the live image, up to 1/4 s, at least as bright: the sum takes the noise away
                long t = Math.min(times.getUpper(), Math.max(lastExposure, 250_000_000L));
                double light = (double) lastExposure * lastIso * 2.5;
                int iso = isos.clamp((int) Math.round(light / t));
                b.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF);
                b.set(CaptureRequest.SENSOR_EXPOSURE_TIME, times.clamp(t));
                b.set(CaptureRequest.SENSOR_SENSITIVITY, iso);
                b.set(CaptureRequest.SENSOR_FRAME_DURATION, times.clamp(t));
            } else {
                Range<Integer> ev = info.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE);
                if (ev != null) b.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, ev.getUpper());
            }
            for (int i = 0; i < NIGHT_FRAMES; i++) burst.add(b.build());
            session.captureBurst(burst, new CameraCaptureSession.CaptureCallback() {
                @Override
                public void onCaptureFailed(CameraCaptureSession s, CaptureRequest q, android.hardware.camera2.CaptureFailure f) {
                    main.post(() -> nightFailed());
                }
            }, main);
        } catch (CameraAccessException | IllegalStateException | IllegalArgumentException e) {
            nightFailed();
        }
    }

    private void nightFailed() {
        if (!busy) return;
        busy = false;
        shot = null;
        hint(null, 0);
        shell.toast(T.t("A foto falhou. Tente de novo."));
    }

    /** A frame of the own night photo (thread "noite"). The last one makes the photo. */
    private void nightFrame(ImageReader r) {
        NightShot s = shot;
        try (Image i = r.acquireNextImage()) {
            if (i == null || s == null || s.added() >= s.frames) return;
            s.add(i);
        } catch (IllegalStateException e) {
            return;  // the camera closed
        }
        if (s.added() < s.frames) return;
        int angle = photoAngle();
        byte[] data;
        try {
            data = s.jpeg(angle);
        } catch (OutOfMemoryError e) {
            main.post(this::nightFailed);
            return;
        }
        main.post(() -> {
            if (shot != s) return;
            shot = null;
            hint(null, 0);
            store(data);
        });
    }

    private final Runnable hideHint = () -> notice.setVisibility(View.GONE);

    /** A short message over the image; null hides it, ms 0 keeps it. */
    private void hint(String text, long ms) {
        timers.removeCallbacks(hideHint);
        if (text == null) {
            notice.setVisibility(View.GONE);
            return;
        }
        notice.setText(text);
        notice.setVisibility(View.VISIBLE);
        if (ms > 0) timers.postDelayed(hideHint, ms);
    }

    private static String stamp() { return new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.ROOT).format(new Date()); }

    private void save(ImageReader r) {
        byte[] data;
        try (Image i = r.acquireNextImage()) {
            if (i == null) return;
            ByteBuffer b = i.getPlanes()[0].getBuffer();
            data = new byte[b.remaining()];
            b.get(data);
        } catch (IllegalStateException e) {
            return;  // the camera closed before
        }
        if (night) hint(null, 0);
        store(data);
    }

    private void store(byte[] data) {
        busy = false;
        String d = folder(), name = (night ? "NIGHT_" : "IMG_") + stamp() + ".jpg";
        Media.async(() -> {
            String p = Media.unused(d, name), error = null;
            try (OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(Session.open(p, true))) {
                out.write(data);
            } catch (java.io.IOException e) {
                error = e.getMessage();
            }
            String err = error;
            Media.ui(() -> {
                if (err != null) shell.toast(T.t("Não foi possível salvar: %s", err));
                else newest();
            });
        });
    }

    // ---------------- video ----------------

    private void record() {
        if (!micAsked && c.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            micAsked = true;  // the next try records without sound
            busy = false;
            shell.permission(Manifest.permission.RECORD_AUDIO, T.t("microfone"));
            return;
        }
        int id = opening;
        String d = folder(), name = "VID_" + stamp() + ".mp4";
        Media.async(() -> {
            boolean mic = c.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED && Session.now("device", "microphone").ok();
            String p = Media.unused(d, name);
            ParcelFileDescriptor f;
            try {
                f = Session.open(p, true);
            } catch (java.io.IOException e) {
                Media.ui(() -> {
                    busy = false;
                    shell.toast(T.t("Não foi possível salvar: %s", e.getMessage()));
                });
                return;
            }
            Media.ui(() -> {
                sound = mic;
                try {
                    if (id == opening && camera != null) begin(p, f);
                    else discard(p);
                } finally {
                    try {
                        f.close();  // the recorder already has its own copy
                    } catch (java.io.IOException ignored) {
                    }
                }
            });
        });
    }

    private void begin(String p, ParcelFileDescriptor f) {
        Size s = videoSize();
        MediaRecorder m = new MediaRecorder();
        try {
            if (sound) m.setAudioSource(MediaRecorder.AudioSource.CAMCORDER);
            m.setVideoSource(MediaRecorder.VideoSource.SURFACE);
            m.setOutputFormat(MediaRecorder.OutputFormat.MPEG_4);
            m.setVideoEncoder(MediaRecorder.VideoEncoder.H264);
            m.setVideoSize(s.getWidth(), s.getHeight());
            m.setVideoFrameRate(30);
            m.setVideoEncodingBitRate(s.getHeight() >= 2160 ? 45_000_000 : s.getHeight() >= 1080 ? 16_000_000 : 8_000_000);
            if (sound) {
                m.setAudioEncoder(MediaRecorder.AudioEncoder.AAC);
                m.setAudioEncodingBitRate(128_000);
                m.setAudioSamplingRate(44_100);
            }
            m.setOrientationHint(photoAngle());
            m.setOutputFile(f.getFileDescriptor());
            m.setOnErrorListener((x, w, e) -> finishRecording(true));
            m.prepare();
        } catch (java.io.IOException | RuntimeException e) {
            m.release();
            discard(p);
            busy = false;
            shell.toast(T.t("Não foi possível gravar"));
            return;
        }
        recorder = m;
        videoPath = p;
        startPreview(() -> {
            try {
                m.start();
            } catch (RuntimeException e) {
                recorder = null;
                m.release();
                discard(p);
                busy = false;
                shell.toast(T.t("Não foi possível gravar"));
                startPreview(null);
                return;
            }
            recording = true;
            held = false;
            spent = 0;
            started = SystemClock.elapsedRealtime();
            busy = false;
            if (!sound) shell.toast(T.t("Gravando sem som: o microfone está desligado"));
            clock.setVisibility(View.VISIBLE);
            paint();
            tick();
        });
    }

    private final Runnable ticker = this::tick;

    private void tick() {
        if (!recording) return;
        clock.removeCallbacks(ticker);
        clock.setText(Media.time(spent + (held ? 0 : SystemClock.elapsedRealtime() - started)));
        clock.postDelayed(ticker, 300);
    }

    private void hold() {
        if (!recording) return;
        try {
            if (held) recorder.resume();
            else recorder.pause();
        } catch (IllegalStateException e) {
            return;
        }
        if (held) started = SystemClock.elapsedRealtime();
        else spent += SystemClock.elapsedRealtime() - started;
        held = !held;
        paint();
    }

    private void finishRecording(boolean again) {
        if (recorder == null) return;
        MediaRecorder m = recorder;
        recorder = null;
        recording = held = busy = false;
        boolean ok = true;
        try {
            // the camera has to let go of the recorder before it stops, otherwise it freezes
            if (session != null) {
                session.stopRepeating();
                session.abortCaptures();
            }
        } catch (CameraAccessException | IllegalStateException ignored) {
            // the camera already closed
        }
        try {
            m.stop();
        } catch (RuntimeException e) {
            ok = false;  // stopped before the first frame
        }
        ended = m;
        if (!ok) discard(videoPath);
        clock.setVisibility(View.GONE);
        paint();
        if (again) startPreview(null);
        newest();
    }

    private MediaRecorder ended;  // only released when the camera already uses another session

    private void releaseEnded() {
        if (ended != null) ended.release();
        ended = null;
    }

    private static void discard(String p) { Session.call(null, "run", "", "rm", "-f", "--", p); }
}
