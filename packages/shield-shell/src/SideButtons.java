package com.shield.app.ui;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.drawable.GradientDrawable;
import android.media.AudioManager;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.shield.app.R;

/**
 * The buttons on the side of a phone, for Shield OS: a thin grip on the left edge, always there (start, Shield
 * Boot, lock screen, system). Dragged to the right (or touched), it shows power, volume +, volume − and recovery.
 * Volume + and volume − held together for 4 seconds restart the system at once, as phones do.
 */
final class SideButtons extends FrameLayout {
    private static final long FORCE_MS = 4000, HIDE_MS = 5000;
    private final Shell shell;
    private final View grip;
    private final LinearLayout panel;
    private final View up, down;
    private final LinearLayout volume;  // the level of the sound, for a moment after a button
    private final VBar volumeLevel;
    private final Ring ring;            // the 4 seconds of the forced restart
    private final Runnable hide = this::close;
    private final Runnable hideVolume;
    private long holdingSince;          // volume + and − both pressed since then (0: not now)
    private boolean open;

    SideButtons(Shell s) {
        super(s.getContext());
        shell = s;
        Context c = getContext();
        setClipChildren(false);
        // the grip: thin, but its touch area is wider
        FrameLayout touch = new Labeled(c, "Botões do aparelho");
        grip = new View(c);
        grip.setBackground(Ui.round(0x80FFFFFF, 2));
        grip.setElevation(Ui.dp(2));
        touch.addView(grip, new LayoutParams(Ui.dp(4), Ui.dp(56), Gravity.CENTER_VERTICAL | Gravity.START));
        touch.setOnTouchListener(new OnTouchListener() {
            private float x0;

            @Override
            public boolean onTouch(View v, MotionEvent e) {
                if (e.getActionMasked() == MotionEvent.ACTION_DOWN) x0 = e.getRawX();
                else if (e.getActionMasked() == MotionEvent.ACTION_MOVE && e.getRawX() - x0 > Ui.dp(24)) show();
                else if (e.getActionMasked() == MotionEvent.ACTION_UP) {
                    if (Math.abs(e.getRawX() - x0) < Ui.dp(8)) v.performClick();
                }
                return true;
            }
        });
        touch.setOnClickListener(v -> show());
        addView(touch, new LayoutParams(Ui.dp(20), Ui.dp(96), Gravity.CENTER_VERTICAL | Gravity.START));

        panel = new LinearLayout(c) {
            @Override
            public boolean onInterceptTouchEvent(MotionEvent e) {
                follow(e);
                return false;
            }
        };
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setGravity(Gravity.CENTER_HORIZONTAL);
        panel.setPadding(Ui.dp(10), Ui.dp(12), Ui.dp(10), Ui.dp(12));
        panel.setBackground(Ui.round(0xE6202024, 28));
        panel.setElevation(Ui.dp(10));
        panel.setVisibility(GONE);
        View power = button(R.drawable.ic_power, null, /* translate */ "Energia");
        power.setOnClickListener(v -> {
            close();
            shell.lock();
        });
        power.setOnLongClickListener(v -> {
            close();
            shell.confirmPower();
            return true;
        });
        up = button(R.drawable.ic_sound, "+", /* translate */ "Volume +");
        up.setOnClickListener(v -> volume(AudioManager.ADJUST_RAISE));
        down = button(R.drawable.ic_sound, "−", /* translate */ "Volume −");
        down.setOnClickListener(v -> volume(AudioManager.ADJUST_LOWER));
        View recovery = button(R.drawable.ic_restart, null, /* translate */ "Recuperação");
        recovery.setOnClickListener(v -> {
            close();
            shell.dialog(T.t("Reiniciar no modo de recuperação?"), T.t("O Shield OS reinicia e abre a recuperação do Shield Boot."), null)
                    .button(T.t("Reiniciar"), Ui.SUGGESTED, () -> shell.restartTo("recuperacao"))
                    .button(T.t("Cancelar"), Ui.FLAT, null);
        });
        for (View b : new View[] {power, up, down, recovery}) panel.addView(b, new LinearLayout.LayoutParams(Ui.dp(52), Ui.dp(52)) {{ topMargin = Ui.dp(6); bottomMargin = Ui.dp(6); }});
        addView(panel, new LayoutParams(-2, -2, Gravity.CENTER_VERTICAL | Gravity.START) {{ leftMargin = Ui.dp(10); }});

        volume = new LinearLayout(c);
        volume.setOrientation(LinearLayout.VERTICAL);
        volume.setGravity(Gravity.CENTER_HORIZONTAL);
        volume.setPadding(Ui.dp(10), Ui.dp(12), Ui.dp(10), Ui.dp(12));
        volume.setBackground(Ui.round(0xE6202024, 22));
        volume.setElevation(Ui.dp(10));
        volume.addView(Ui.icon(c, R.drawable.ic_sound, Color.WHITE, 22));
        volumeLevel = new VBar(c);
        volume.addView(volumeLevel, new LinearLayout.LayoutParams(Ui.dp(8), Ui.dp(120)) {{ topMargin = Ui.dp(10); }});
        volume.setVisibility(GONE);
        volume.setContentDescription(T.t("Volume"));
        addView(volume, new LayoutParams(-2, -2, Gravity.CENTER_VERTICAL | Gravity.START) {{ leftMargin = Ui.dp(84); }});
        hideVolume = () -> volume.animate().alpha(0).setDuration(200).withEndAction(() -> volume.setVisibility(GONE)).start();

        ring = new Ring(c);
        ring.setVisibility(GONE);
        addView(ring, new LayoutParams(-1, -1));
    }

    private View button(int icon, String sign, String name) {
        Context c = getContext();
        FrameLayout b = new Labeled(c, name);
        GradientDrawable round = new GradientDrawable();
        round.setShape(GradientDrawable.OVAL);
        round.setColor(0xFF3A3A40);
        b.setBackground(Ui.press(round, 26, Color.WHITE));
        b.addView(Ui.icon(c, icon, Color.WHITE, 24), new LayoutParams(Ui.dp(24), Ui.dp(24), Gravity.CENTER));
        if (sign != null) {
            TextView t = Ui.bold(Ui.text(c, sign, 15, Color.WHITE));
            b.addView(t, new LayoutParams(-2, -2, Gravity.END | Gravity.TOP) {{ rightMargin = Ui.dp(7); topMargin = Ui.dp(2); }});
        }
        b.setClickable(true);
        return b;
    }

    /** Shows the four buttons; they go away by themselves after a while. */
    void show() {
        removeCallbacks(hide);
        postDelayed(hide, HIDE_MS);
        if (open) return;
        open = true;
        bringToFront();
        panel.setVisibility(VISIBLE);
        panel.setAlpha(0);
        panel.setTranslationX(-Ui.dp(60));
        panel.animate().alpha(1).translationX(0).setDuration(180).start();
        grip.animate().alpha(0).setDuration(120).start();
    }

    void close() {
        removeCallbacks(hide);
        stopHolding();
        if (!open) return;
        open = false;
        panel.animate().alpha(0).translationX(-Ui.dp(60)).setDuration(160).withEndAction(() -> panel.setVisibility(GONE)).start();
        grip.animate().alpha(1).setDuration(160).start();
    }

    /** A touch outside the buttons closes them. */
    @Override
    public boolean onInterceptTouchEvent(MotionEvent e) {
        if (open && e.getActionMasked() == MotionEvent.ACTION_DOWN && !inside(panel, e.getX(), e.getY()) && !inside(volume, e.getX(), e.getY())) close();
        return false;
    }

    private static boolean inside(View v, float x, float y) {
        return v.getVisibility() == VISIBLE && x >= v.getLeft() && x < v.getRight() && y >= v.getTop() && y < v.getBottom();
    }

    private void volume(int direction) {
        removeCallbacks(hide);
        postDelayed(hide, HIDE_MS);
        AudioManager audio = (AudioManager) getContext().getSystemService(Context.AUDIO_SERVICE);
        audio.adjustStreamVolume(AudioManager.STREAM_MUSIC, direction, 0);
        int max = Math.max(1, audio.getStreamMaxVolume(AudioManager.STREAM_MUSIC)), now = audio.getStreamVolume(AudioManager.STREAM_MUSIC);
        volumeLevel.set(now / (float) max);
        volume.setContentDescription(T.t("Volume: %s de %s", now, max));
        removeCallbacks(hideVolume);
        volume.animate().cancel();
        volume.setAlpha(1);
        volume.setVisibility(VISIBLE);
        volume.bringToFront();
        postDelayed(hideVolume, 2000);
    }

    // ---------- volume + and − together: forced restart ----------

    /** Every finger on the panel: when both volume buttons are held, the 4 seconds start. */
    private void follow(MotionEvent e) {
        boolean onUp = false, onDown = false;
        int lifted = e.getActionMasked() == MotionEvent.ACTION_POINTER_UP || e.getActionMasked() == MotionEvent.ACTION_UP ? e.getActionIndex() : -1;
        if (e.getActionMasked() != MotionEvent.ACTION_CANCEL)
            for (int i = 0; i < e.getPointerCount(); i++) {
                if (i == lifted) continue;
                float x = e.getX(i), y = e.getY(i);
                onUp |= inside(up, x, y);
                onDown |= inside(down, x, y);
            }
        if (onUp && onDown) startHolding();
        else stopHolding();
    }

    /** Also the test: holds (true) or lets go of (false) both volume buttons. */
    void holdBoth(boolean on) {
        if (on) {
            show();
            startHolding();
        } else stopHolding();
    }

    private void startHolding() {
        if (holdingSince != 0) return;
        removeCallbacks(hide);
        holdingSince = android.os.SystemClock.uptimeMillis();
        ring.setVisibility(VISIBLE);
        ring.bringToFront();
        ring.setContentDescription(T.t("Segure para forçar o reinício"));
        ring.invalidate();
    }

    private void stopHolding() {
        if (holdingSince == 0) return;
        holdingSince = 0;
        ring.setVisibility(GONE);
        if (open) postDelayed(hide, HIDE_MS);
    }

    private float held() {
        return holdingSince == 0 ? 0 : Math.min(1f, (android.os.SystemClock.uptimeMillis() - holdingSince) / (float) FORCE_MS);
    }

    /** A view whose name is translated when it is read: the shell is made before the language is loaded. */
    private static final class Labeled extends FrameLayout {
        private final String key;

        Labeled(Context c, String key) {
            super(c);
            this.key = key;
        }

        @Override
        public CharSequence getContentDescription() { return T.t(key); }
    }

    /** The level of the sound, standing: fills from the bottom. */
    private static final class VBar extends View {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private float value;

        VBar(Context c) { super(c); }

        void set(float v) {
            value = Math.max(0, Math.min(1, v));
            invalidate();
        }

        @Override
        protected void onDraw(Canvas canvas) {
            float w = getWidth(), h = getHeight(), r = w / 2;
            p.setColor(0x33FFFFFF);
            canvas.drawRoundRect(new RectF(0, 0, w, h), r, r, p);
            if (value <= 0) return;
            p.setColor(Theme.accent);
            canvas.drawRoundRect(new RectF(0, h - Math.max(w, h * value), w, h), r, r, p);
        }
    }

    /** The ring in the middle of the screen, filling in 4 seconds; full, the system restarts. */
    private final class Ring extends View {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        private boolean done;

        Ring(Context c) {
            super(c);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeCap(Paint.Cap.ROUND);
        }

        @Override
        protected void onDraw(Canvas c) {
            float f = held();
            float cx = getWidth() / 2f, cy = getHeight() / 2f, r = Ui.dp(44);
            c.drawColor(0x99000000);
            p.setStrokeWidth(Ui.dp(6));
            p.setColor(0x33FFFFFF);
            c.drawCircle(cx, cy, r, p);
            p.setColor(Theme.accent);
            c.drawArc(new RectF(cx - r, cy - r, cx + r, cy + r), -90, 360 * f, false, p);
            Paint t = new Paint(Paint.ANTI_ALIAS_FLAG);
            t.setColor(Color.WHITE);
            t.setTextAlign(Paint.Align.CENTER);
            t.setTextSize(Ui.dp(13));
            c.drawText(T.t("Segure para forçar o reinício"), cx, cy + r + Ui.dp(56), t);
            if (holdingSince == 0) return;
            if (f >= 1f && !done) {
                done = true;
                shell.restartTo("");
                return;
            }
            postInvalidateOnAnimation();
        }
    }
}
