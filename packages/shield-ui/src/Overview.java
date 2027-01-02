package com.shield.os.ui;

import com.shield.app.R;
import com.shield.app.ui.AppIcon;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import android.content.Context;
import android.graphics.Color;
import android.text.Editable;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;


import java.util.ArrayList;
import java.util.Date;
import java.util.List;

/** shieldUI: outside the apps, the home screen (with the bar), the app menu and the open windows. */
public final class Overview extends LinearLayout implements Modules.Home {
    private final Shell shell;
    private final EditText search;
    private final FrameLayout content;
    private final LinearLayout dots;
    final Dock dock;
    final Shelf home;
    private final View searchBox;
    private final IconDrag drag;
    static final int HOME = Modules.HOME, APPS = Modules.APPS, WINDOWS = Modules.WINDOWS;
    private int mode = HOME;
    private TextView time, date;

    public Overview(Shell s) {
        super(s.getContext());
        shell = s;
        Context c = getContext();
        setOrientation(VERTICAL);
        setGravity(Gravity.CENTER_HORIZONTAL);
        // absorbs the focus so the keyboard only opens when the person taps the search
        setFocusableInTouchMode(true);

        search = new EditText(c);
        search.setHint(T.t("Buscar aplicativos"));
        search.setContentDescription(T.t("Buscar aplicativos"));
        search.setSingleLine(true);
        search.setTextSize(Theme.sp(16));
        search.setTextColor(Color.WHITE);
        search.setHintTextColor(0xCCFFFFFF);
        search.setGravity(Gravity.CENTER);
        search.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        search.setImeOptions(EditorInfo.IME_ACTION_GO | EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING);
        search.setBackground(Ui.round(0x40FFFFFF, 24));
        search.setPadding(Ui.dp(20), 0, Ui.dp(20), 0);
        search.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence t, int a, int b, int d) {}
            @Override public void onTextChanged(CharSequence t, int a, int b, int d) {}
            @Override public void afterTextChanged(Editable e) { rebuild(); }
        });
        search.setOnEditorActionListener((v, id, ev) -> {
            List<Shell.Entry> f = filtered();
            if (!f.isEmpty()) shell.launch(f.get(0), null);
            return true;
        });
        Ui.Clamp box = new Ui.Clamp(c, 420);
        box.setPadding(Ui.dp(24), Ui.dp(10), Ui.dp(24), Ui.dp(6));
        box.addView(search, new LayoutParams(-1, Ui.dp(48)));
        addView(box, new LayoutParams(-1, -2));

        searchBox = box;

        home = new Shelf(s, "home", 200, this::rebuild);
        drag = new IconDrag(this, s);
        content = new FrameLayout(c);
        addView(content, new LayoutParams(-1, 0, 1));
        dots = new LinearLayout(c);
        dots.setGravity(Gravity.CENTER);
        addView(dots, new LayoutParams(-1, Ui.dp(22)));
        dock = new Dock(s, this);
        LayoutParams dp = new LayoutParams(-2, -2);
        dp.bottomMargin = Ui.dp(6);
        addView(dock, dp);
    }

    @Override public View view() { return this; }

    @Override public int mode() { return mode; }

    @Override
    public void loggedIn() {
        dock.shelf.load();
        home.load();
    }

    /** Options when holding an icon in the bar or in the menu. */
    void entryMenu(Shell.Entry e) {
        boolean atHome = home.has(e.id), atDock = dock.shelf.has(e.id);
        java.util.List<String> labels = new ArrayList<>();
        java.util.List<Runnable> acts = new ArrayList<>();
        labels.add(atHome ? T.t("Remover da tela inicial") : T.t("Adicionar à tela inicial"));
        acts.add(() -> pin(home, e.id, atHome));
        labels.add(atDock ? T.t("Remover da barra") : T.t("Adicionar à barra"));
        acts.add(() -> pin(dock.shelf, e.id, atDock));
        if (e.pkg != null && shell.isAdmin()) {
            labels.add(T.t("Desinstalar"));
            acts.add(() -> shell.uninstall(e.pkg, e.command == null ? e.name : e.pkg, null));
        }
        int[] icons = {atHome ? R.drawable.ic_close : R.drawable.ic_home, atDock ? R.drawable.ic_close : R.drawable.ic_plus, R.drawable.ic_trash};
        shell.menu(e.name, labels.toArray(new String[0]), icons, acts.toArray(new Runnable[0]));
    }

    private static void pin(Shelf s, String id, boolean there) {
        if (there) s.remove(id);
        else s.add(id);
    }

    @Override
    public void show(int m) {
        mode = m == WINDOWS && shell.windows.isEmpty() ? HOME : m;
        search.setText("");
        search.setHint(T.t("Buscar aplicativos"));
        search.setContentDescription(T.t("Buscar aplicativos"));
        requestFocus();
        rebuild();
    }

    // ---------- touch ----------

    private float downX, downY, touchX, touchY;
    private boolean touching, pulling, owned;

    boolean lift(Shell.Entry e, Shelf from) {
        if (touching) drag.lift(e, from, touchX, touchY);
        else entryMenu(e);  // accessibility: long press without a finger on the screen
        return true;
    }

    @Override
    public boolean dispatchTouchEvent(MotionEvent e) {
        int a = e.getActionMasked();
        float x = touchX = e.getX(), y = touchY = e.getY();
        if (a == MotionEvent.ACTION_DOWN) {
            downX = x;
            downY = y;
            touching = true;
            pulling = owned = false;
        }
        boolean end = a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL;
        if (end) touching = false;
        if (mode == APPS && !drag.active() && !owned && a == MotionEvent.ACTION_MOVE
                && y - downY > 2 * ViewConfiguration.get(getContext()).getScaledTouchSlop() && y - downY > 1.5f * Math.abs(x - downX)) pulling = true;
        if (!drag.active() && !pulling && !owned) return super.dispatchTouchEvent(e) || a == MotionEvent.ACTION_DOWN;
        if (!owned) {
            // from here on the touch belongs to this screen: whoever was below is told once
            owned = true;
            MotionEvent c = MotionEvent.obtain(e);
            c.setAction(MotionEvent.ACTION_CANCEL);
            super.dispatchTouchEvent(c);
            c.recycle();
        }
        if (drag.active()) drag.event(e);
        else if (pulling) pull(y - downY, end, a == MotionEvent.ACTION_CANCEL);
        return true;
    }

    /** Pulling the app menu down goes back to the home screen. */
    private void pull(float dy, boolean end, boolean cancelled) {
        dy = Math.max(0, dy);
        if (!end) {
            content.setTranslationY(dy * 0.6f);
            content.setAlpha(Math.max(0.2f, 1 - dy / Math.max(1, getHeight()) * 1.6f));
            return;
        }
        pulling = false;
        content.animate().translationY(0).alpha(1).setDuration(150).start();
        if (cancelled || dy < Ui.dp(72)) return;
        shell.hideKeyboard();
        show(HOME);
    }

    @Override
    public void tick() {
        if (time == null) return;
        Date now = new Date();
        time.setText(T.time(getContext()).format(now));
        date.setText(java.text.DateFormat.getDateInstance(java.text.DateFormat.FULL, T.locale()).format(now));
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        super.onSizeChanged(w, h, ow, oh);
        post(this::rebuild);
    }

    private List<Shell.Entry> filtered() {
        String q = search.getText().toString().trim().toLowerCase();
        List<Shell.Entry> out = new ArrayList<>();
        for (Shell.Entry e : shell.entries) if (!e.hidden && (q.isEmpty() || e.name.toLowerCase().contains(q))) out.add(e);
        return out;
    }

    @Override
    public void rebuild() {
        Context c = getContext();
        if (mode == WINDOWS && shell.windows.isEmpty()) mode = HOME;
        searchBox.setVisibility(mode == APPS ? VISIBLE : GONE);
        dock.setVisibility(mode == HOME ? VISIBLE : GONE);
        if (mode == HOME) dock.rebuild();
        // the content area changes with the mode: recalculates now, so the old size does not flash
        if (isLayoutRequested() && getWidth() > 0 && getHeight() > 0) {
            measure(MeasureSpec.makeMeasureSpec(getWidth(), MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(getHeight(), MeasureSpec.EXACTLY));
            layout(getLeft(), getTop(), getRight(), getBottom());
        }
        if (content.getHeight() == 0 || content.getWidth() == 0) return;
        content.removeAllViews();
        dots.removeAllViews();
        int w = content.getWidth(), h = content.getHeight();
        if (mode == APPS) buildGrid(c, content, filtered(), w, h, null);
        else if (mode == WINDOWS) buildWindows(c);
        else buildHome(c, w, h);
    }

    /** Clock on top, in the middle, and the icons chosen by the person below it. */
    private void buildHome(Context c, int w, int h) {
        boolean side = w > h;  // lying down there is little height: a smaller clock
        int cw = w, ch = side ? Math.min(h / 2, Ui.dp(124)) : Math.max(Ui.dp(170), h * 2 / 5);
        LinearLayout l = Ui.column(c);
        l.setGravity(Gravity.CENTER);
        time = Ui.text(c, "", side ? 54 : 72, Color.WHITE);
        time.setTypeface(android.graphics.Typeface.create("sans-serif-light", android.graphics.Typeface.NORMAL));
        date = Ui.text(c, "", side ? 15 : 17, Color.WHITE);
        for (TextView t : new TextView[] {time, date}) {
            t.setGravity(Gravity.CENTER);
            t.setShadowLayer(8, 0, 2, 0x66000000);
            l.addView(t, Ui.wide(0));
        }
        l.setContentDescription(T.t("Tela inicial"));
        content.addView(l, new FrameLayout.LayoutParams(cw, ch));
        tick();
        gridX = 0;
        gridY = ch;
        FrameLayout icons = new FrameLayout(c);
        FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(w - gridX, h - gridY);
        p.leftMargin = gridX;
        p.topMargin = gridY;
        content.addView(icons, p);
        buildGrid(c, icons, home.shown(), w - gridX, h - gridY, home);
    }

    // grid measures of the home screen, to know where a dragged icon will land
    private int gridX, gridY, gridW, gridCols, gridRows, gridRowH, homePage;
    private SnapScroll homePages;

    int homeIndexAt(float x, float y) {
        if (gridCols == 0) return 0;
        int col = (int) ((x - content.getLeft() - gridX) * gridCols / Math.max(1, gridW));
        int row = (int) ((y - content.getTop() - gridY) / Math.max(1, gridRowH));
        col = Math.max(0, Math.min(gridCols - 1, col));
        row = Math.max(0, Math.min(gridRows - 1, row));
        int n = homePage * gridCols * gridRows + row * gridCols + col;
        // the open space itself does not count as an app
        return Math.min(n, home.shown().size());
    }

    /** Center of the clock, where the remove target appears. */
    float clockX() { return content.getLeft() + content.getWidth() / 2f; }

    void turnPage(int d) {
        if (homePages != null) homePages.go(homePage + d, true);
    }

    private void buildDots(int n, int cur) {
        dots.removeAllViews();
        for (int i = 0; n > 1 && i < n; i++) {
            View d = new View(getContext());
            d.setBackground(Ui.round(i == cur ? 0xFFFFFFFF : 0x66FFFFFF, 4));
            LayoutParams p = new LayoutParams(Ui.dp(8), Ui.dp(8));
            p.setMargins(Ui.dp(4), 0, Ui.dp(4), 0);
            dots.addView(d, p);
        }
    }

    private void buildGrid(Context c, FrameLayout into, List<Shell.Entry> list, int w, int h, Shelf shelf) {
        if (list.isEmpty() && shelf == null) {
            TextView t = Ui.text(c, T.t("Nenhum aplicativo encontrado"), 16, Color.WHITE);
            t.setGravity(Gravity.CENTER);
            into.addView(t, new FrameLayout.LayoutParams(-1, -1));
            return;
        }
        int cols = Math.max(4, Math.min(8, w / Ui.dp(112))), rows = Math.max(1, Math.min(5, h / Ui.dp(112)));
        int per = cols * rows, pages = Math.max(1, (list.size() + per - 1) / per), rowH = Math.min(Ui.dp(124), (h - Ui.dp(8)) / rows);
        SnapScroll sc = new SnapScroll(c);
        LinearLayout strip = new LinearLayout(c);
        for (int p = 0; p < pages; p++) {
            LinearLayout pg = Ui.column(c);
            pg.setGravity(Gravity.CENTER_HORIZONTAL);
            pg.setPadding(Ui.dp(8), Ui.dp(8), Ui.dp(8), 0);
            for (int r = 0; r < rows; r++) {
                LinearLayout line = new LinearLayout(c);
                for (int k = 0; k < cols; k++) {
                    int i = p * per + r * cols + k;
                    View cell = i < list.size() ? tile(c, list.get(i), shelf) : new View(c);
                    line.addView(cell, new LayoutParams(0, -1, 1));
                }
                pg.addView(line, new LayoutParams(-1, rowH));
            }
            strip.addView(pg, new LayoutParams(w, h));
        }
        sc.addView(strip);
        sc.step = w;
        sc.count = pages;
        if (shelf == null) {
            sc.changed = p -> buildDots(pages, p);
            buildDots(pages, 0);
        } else {
            gridW = w;
            gridCols = cols;
            gridRows = rows;
            gridRowH = rowH;
            homePages = sc;
            int page = homePage = Math.min(homePage, pages - 1);
            buildDots(pages, page);
            sc.changed = p -> {
                homePage = p;
                buildDots(pages, p);
            };
            sc.post(() -> sc.go(page, false));
        }
        into.addView(sc, new FrameLayout.LayoutParams(-1, -1));
    }

    private View tile(Context c, Shell.Entry e, Shelf shelf) {
        LinearLayout l = Ui.column(c);
        // icons of a row on the same line: the cell starts at the top and the name always takes two lines
        l.setGravity(Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        l.setPadding(0, Ui.dp(10), 0, 0);
        if (e == null) {  // space opened by the drag
            View gap = new View(c);
            gap.setBackground(Ui.round(0x33FFFFFF, 16));
            l.addView(gap, new LayoutParams(Ui.dp(58), Ui.dp(58)));
            return l;
        }
        ImageView i = new ImageView(c);
        i.setImageDrawable(new AppIcon(c, e.icon, e.color));
        l.addView(i, new LayoutParams(Ui.dp(58), Ui.dp(58)));
        TextView t = Ui.text(c, e.name, 13, Color.WHITE);
        t.setGravity(Gravity.CENTER_HORIZONTAL | Gravity.TOP);
        t.setLines(2);
        t.setEllipsize(android.text.TextUtils.TruncateAt.END);
        t.setShadowLayer(4, 0, 1, 0x99000000);
        l.addView(t, Ui.wide(6));
        l.setBackground(Ui.press(null, 16, Color.WHITE));
        l.setContentDescription(e.name);
        l.setOnClickListener(v -> shell.launch(e, null));
        l.setOnLongClickListener(v -> lift(e, shelf));
        return l;
    }

    private void buildWindows(Context c) {
        int w = content.getWidth(), h = content.getHeight(), label = Ui.dp(44);
        int cardH = h - label - Ui.dp(12);
        int cardW = Math.min((int) (w * 0.72f), Math.max(Ui.dp(120), cardH * shell.windowHost.getWidth() / Math.max(1, shell.windowHost.getHeight())));
        cardH = Math.min(cardH, cardW * shell.windowHost.getHeight() / Math.max(1, shell.windowHost.getWidth()));
        int gap = Ui.dp(16), n = shell.windows.size();
        SnapScroll sc = new SnapScroll(c);
        LinearLayout strip = new LinearLayout(c);
        strip.setGravity(Gravity.CENTER_VERTICAL);
        strip.setPadding((w - cardW) / 2 - gap / 2, 0, (w - cardW) / 2 - gap / 2, 0);
        int current = n - 1;
        for (int i = 0; i < n; i++) {
            Shell.Window win = shell.windows.get(i);
            if (win == shell.last) current = i;
            LinearLayout col = Ui.column(c);
            col.setGravity(Gravity.CENTER_HORIZONTAL);
            LinearLayout head = new LinearLayout(c);
            head.setGravity(Gravity.CENTER);
            ImageView ic = new ImageView(c);
            ic.setImageDrawable(new AppIcon(c, win.entry.icon, win.entry.color));
            head.addView(ic, new LayoutParams(Ui.dp(28), Ui.dp(28)));
            TextView t = Ui.bold(Ui.text(c, win.entry.name, 15, Color.WHITE));
            t.setPadding(Ui.dp(8), 0, 0, 0);
            head.addView(t);
            head.addView(Ui.iconButton(c, R.drawable.ic_close, T.t("Fechar %s", win.entry.name), Color.WHITE, v -> shell.close(win)), new LayoutParams(Ui.dp(44), Ui.dp(44)));
            head.setOnClickListener(v -> shell.focus(win));  // its name opens it too, not the empty space behind
            col.addView(head, new LayoutParams(-1, label));
            ImageView shot = new ImageView(c);
            shot.setImageBitmap(win.thumb);
            shot.setScaleType(ImageView.ScaleType.CENTER_CROP);
            shot.setBackgroundColor(Theme.window());
            shot.setContentDescription(T.t("Janela: %s", win.entry.name));
            shot.setElevation(Ui.dp(8));
            Ui.clip(shot, 16);
            swipeAway(shot, win);
            col.addView(shot, new LayoutParams(cardW, cardH));
            LayoutParams p = new LayoutParams(cardW, -2);
            p.setMargins(gap / 2, 0, gap / 2, 0);
            strip.addView(col, p);
        }
        strip.setOnClickListener(v -> show(HOME));  // a tap outside the windows goes to the home screen, as on the phones
        sc.setOnClickListener(v -> show(HOME));
        sc.addView(strip, new FrameLayout.LayoutParams(-2, -1));
        sc.step = cardW + gap;
        sc.count = n;
        sc.changed = p -> buildDots(n, p);
        content.addView(sc, new FrameLayout.LayoutParams(-1, -1));
        int cur = current;
        sc.post(() -> sc.go(cur, false));
    }

    /** A tap opens the window; dragging up closes it. */
    private void swipeAway(View v, Shell.Window win) {
        int slop = ViewConfiguration.get(getContext()).getScaledTouchSlop();
        float[] start = new float[2];
        boolean[] drag = {false};
        v.setOnClickListener(x -> shell.focus(win));
        v.setOnTouchListener((x, e) -> {
            float dy = e.getRawY() - start[1];
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    start[0] = e.getRawX();
                    start[1] = e.getRawY();
                    drag[0] = false;
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (!drag[0] && -dy > slop && -dy > Math.abs(e.getRawX() - start[0])) {
                        drag[0] = true;
                        x.getParent().requestDisallowInterceptTouchEvent(true);
                    }
                    if (drag[0]) {
                        x.setTranslationY(Math.min(0, dy));
                        x.setAlpha(1 + Math.min(0, dy) / x.getHeight());
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                    if (!drag[0]) x.performClick();
                    else if (-dy > x.getHeight() / 4f) shell.close(win);
                    if (!drag[0]) return true;
                    // fallthrough: goes back to its place (if the app asked for confirmation, the card stays)
                case MotionEvent.ACTION_CANCEL:
                    x.animate().translationY(0).alpha(1).setDuration(150).start();
                    return true;
            }
            return false;
        });
    }
}
