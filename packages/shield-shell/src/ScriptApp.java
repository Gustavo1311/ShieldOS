package com.shield.app.ui;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.drawable.GradientDrawable;
import android.util.Base64;
import android.view.MotionEvent;
import android.text.Editable;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.ViewGroup;
import android.view.VelocityTracker;
import android.view.inputmethod.EditorInfo;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ShieldNative;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Window of a program made with Shield Tools.
 * The program runs inside Shield OS and only says what to show; this class draws it and sends back
 * taps and typing. It never runs code from the program.
 */
final class ScriptApp extends ShellApp {
    private final String program, name;
    private final boolean anon;  // another kind of window of the program (an anonymous tab of Véu)
    private long win;
    private boolean opened, closed, failed, dark;
    private Page page;
    private Item root, head, foot;  // the content that scrolls, and the bars fixed above and below it
    private ImageView fab;          // the floating button, over the content
    private TextView dock;          // a button fixed at the bottom of the content, centered ("dock")
    private int paperKind;          // what paper() last painted: 0 screens, 1 web page, 2 gray (suggestions, history)
    private ScrollView scroll;      // what scrolls, and the column inside it (white and without margins for a web page)
    private ViewGroup column;
    private FrameLayout middle;     // the content, with the floating button and the sheet over it
    private FrameLayout sheetLayer; // a "sheet": a card above the bottom bar, over the content
    private Item sheet;
    private String sheetId = "";
    private final java.util.Map<String, Bitmap> entryIcons = new java.util.HashMap<>();
    private String menuKey = "";    // the options of the ⋮ button now in the title bar
    private String[] shown;  // last content, to draw again when the theme changes
    /** What the window understands, told to the program when it opens: newer programs check it. */
    // 3: "list" with icons, the ⋮ button "more", no title bar with "head"
    // 4: "pill" (a field with buttons inside), "sheet" (a menu above the bottom bar), "entry" and the "focus" event
    // 5: "dock", entries swiped to either side send "remove", icons in a "grid" sit in a circle (":on" colors it)
    // 6: "auth" (the phone confirms who uses it: fingerprint, face or PIN), icons ":on" green and ":off" gray in a circle
    // 7: the program picks the look ("style": colors of the bars, the menu and the circles) and gets "hold" (touch
    //    and hold an icon: "hold=1" every icon, "hold=24,30" only those, so the others do not vibrate when held);
    //    "ui" also says the theme of the phone ("7 dark" or "7 light")
    // 8: a "title" in the bar at the top (in the color of the bar), pictures ("img:WxH:") as icons of items, and
    //    "choose": a menu in the center of the screen whose options have a name and a line under it
    // 9: the program decides, the app only obeys while its window is in front: every color of the window is a key of
    //    "style" ("gray" the gray paper and its rows, "pill" the search field on it, "entrytext"/"entrydim" the lines
    //    of an "entry", "text" loose texts, besides the older head, bar, foot, sheet, sheettext, ring, on, off and
    //    their "...icon"); "status" the color of the status bar of the system; "capture=1" lets the screen be captured;
    //    the action "launch <app> [argument]" opens an installed app
    // 10: "theme=light|dark" in "style": the whole window (and its menus and questions) in that theme, whatever the
    //    one of the system; more keys: "window", "card", "fg", "dim" and "paper" (behind a web page); "form": a
    //    question in the center with fields; "pin": a notification that stays while the program shows it
    // 11: "pick": a choice in the center with round marks (extra: the option now, \x1e, the options by tab); "text" with the extra "lead":
    //    centered at the top of a screen; "pin" with a percentage (0 to 100) in its extra: how far it is
    // 12: "head" with the extra "hide": the bar at the top hides while the page scrolls down; "progress" with the extra
    //    "thin:RRGGBB": a thin bar of that color, edge to edge (under the search bar)
    // 13: "head" with the extra "pull:ID" too: the finger pulling down at the top of the page shows a ring that, let go
    //    far enough, sends a tap on ID (Véu: reload)
    // 14: "empty": a screen with nothing to show (text the line, extra the icon), faint and not touchable
    static final int UI_LEVEL = 14;
    /** The element of events that belong to no element: programs made before them ignore it. */
    private static final String NOWHERE = "0:-1";
    private int sent;
    private final Map<Integer, Bitmap> pictures = new HashMap<>();  // pictures of web pages (Véu), sent once
    private String caption = "";      // the title the program shows now (Véu: the tab)
    private long programMemory = -1;  // what the program said it keeps (the answer to "memoria?"), -1: not said
    /** The look the program asked for in its last frame ("style"): what it leaves out keeps the look of the theme. */
    private final Map<String, Integer> style = new HashMap<>();
    private Boolean skin;       // the theme the program picked (true: dark), or null for the one of the system
    private boolean built;      // the theme the views on the screen were made with
    private boolean wearing;    // Theme.dark holds the theme of this window right now,
    private boolean system;     // and this was the one of the system
    private boolean hold;  // the program wants "hold" when an icon is touched and held
    private java.util.Set<String> holdIds;  // only these icons ("hold=8,12"); null: all of them ("hold=1")
    private boolean capture;  // the program lets the screen be captured while its window is in front
    private FrameLayout sheetCard;

    /** What the program asked to show, and the view that shows it. */
    private static final class Item {
        String type, id = "-1", text = "", extra = "";
        final List<Item> kids = new ArrayList<>();
        View view;
        LinearLayout box;
        int typed;
        boolean compact;  // inside a "list": a short row with an icon
        String parent = "";  // the type of the container it is in

        Item(String type) { this.type = type; }
    }

    ScriptApp(Shell s, String program, String name) { this(s, program, name, false); }

    ScriptApp(Shell s, String program, String name, boolean anon) {
        super(s);
        this.program = program;
        this.name = name;
        this.anon = anon;
    }

    // the login window of Véu for another app: opens url, and the address that starts with back is handed to done
    private String loginUrl, loginBack;
    private java.util.function.Consumer<String> loginDone;

    ScriptApp(Shell s, String program, String name, String url, String back, java.util.function.Consumer<String> done) {
        this(s, program, name, false);
        loginUrl = url;
        loginBack = back;
        loginDone = done;
        login = true;
    }

    private boolean login;
    private boolean loginNoted;  // the note "JavaScript ativado" was shown and went away
    private static String loginJs() { return T.t("JavaScript ativado"); }  // in the language of now

    /** A window of the program, of that kind (normal or anonymous): the tab manager lists them. */
    boolean isTab(String program, boolean anon) { return !login && this.program.equals(program) && this.anon == anon; }

    @Override
    protected boolean splits() { return false; }

    /** Runs r with the colors of the theme the program picked. Theme is shared: the one of the system comes back. */
    private void skinned(Runnable r) {
        if (wearing || skin == null) {
            r.run();
            return;
        }
        system = Theme.dark;
        wearing = true;
        Theme.dark = skin;
        try {
            r.run();
        } finally {
            Theme.dark = system;
            wearing = false;
        }
    }

    /** Runs r with the theme of the system: what goes outside the window (a banner at the top, a toast). */
    private void unskinned(Runnable r) {
        if (!wearing) {
            r.run();
            return;
        }
        Theme.dark = system;
        try {
            r.run();
        } finally {
            Theme.dark = skin;
        }
    }

    private int fg() { return look("fg", Theme.fg()); }

    private int dim() { return look("dim", Theme.dim()); }

    @Override
    public void start() { skinned(this::build); }

    private void build() {
        built = Theme.dark;
        menuKey = "";
        page = page(name);
        root = new Item("root");
        root.box = Ui.column(c);
        head = new Item("head");
        head.box = Ui.column(c);
        head.box.setPadding(Ui.dp(14), 0, Ui.dp(14), 0);
        foot = new Item("foot");
        foot.box = new LinearLayout(c);
        foot.box.setGravity(Gravity.CENTER_VERTICAL);
        ScrollView s = Ui.page(c, root.box);
        scroll = s;
        headShown = true;
        s.setOnScrollChangeListener((v, x, y, ox, oy) -> {
            if (!headHides || y <= 0) {
                headRun = 0;
                headShow(true);
                return;
            }
            // while the bar folds or unfolds the page changes height, and the ScrollView may move by itself to keep
            // what has the focus in sight: that is not the finger, and would fold the bar again
            if (headAnim != null && headAnim.isRunning()) return;
            // the last frame of the animation is laid out after it ends: the page got shorter or taller then, and
            // the move that comes with the new height is not the finger either
            if (v.getHeight() != headPageH) {
                headPageH = v.getHeight();
                headRun = 0;
                return;
            }
            int d = y - oy;
            if (d == 0) return;
            if ((d > 0) != (headRun > 0)) headRun = 0;  // the other way: start counting again
            headRun += d;
            if (headRun > Ui.dp(12)) headShow(false);
            else if (headRun < -Ui.dp(12)) headShow(true);
        });
        column = (ViewGroup) s.getChildAt(0);
        middle = new FrameLayout(c);
        sheetLayer = null;
        sheet = null;
        middle.addView(s, new FrameLayout.LayoutParams(-1, -1));
        pullRing = new ImageView(c);
        pullRing.setImageResource(R.drawable.ic_restart);
        pullRing.setColorFilter(Theme.accent);
        pullRing.setPadding(Ui.dp(9), Ui.dp(9), Ui.dp(9), Ui.dp(9));
        pullRing.setBackground(Ui.round(Theme.dark ? 0xFF2A2A30 : 0xFFFFFFFF, 20));
        pullRing.setElevation(Ui.dp(6));
        pullRing.setContentDescription(T.t("Solte para recarregar"));
        pullRing.setVisibility(View.GONE);
        middle.addView(pullRing, new FrameLayout.LayoutParams(Ui.dp(40), Ui.dp(40), Gravity.TOP | Gravity.CENTER_HORIZONTAL));
        pullSpinning = false;
        s.setOnTouchListener((v, e) -> pullTouch(s, e));
        fab = new ImageView(c);
        fab.setPadding(Ui.dp(16), Ui.dp(16), Ui.dp(16), Ui.dp(16));
        fab.setBackground(Ui.press(Ui.round(Theme.accent, 28), 28, 0xFFFFFFFF));
        fab.setElevation(Ui.dp(8));
        fab.setVisibility(View.GONE);
        middle.addView(fab, new FrameLayout.LayoutParams(Ui.dp(56), Ui.dp(56), Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL) {{ bottomMargin = Ui.dp(22); }});
        dock = Ui.button(c, "", Ui.DESTRUCTIVE, null);
        dock.setElevation(Ui.dp(6));
        dock.setVisibility(View.GONE);
        middle.addView(dock, new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL) {{ bottomMargin = Ui.dp(16); }});
        LinearLayout all = Ui.column(c);
        all.addView(head.box, new LinearLayout.LayoutParams(-1, -2));
        all.addView(middle, new LinearLayout.LayoutParams(-1, 0, 1));
        if (login && !loginNoted) {  // floating at the bottom for a few seconds when the login opens: JavaScript is on only here
            LinearLayout note = new LinearLayout(c);
            note.setGravity(Gravity.CENTER_VERTICAL);
            note.setPadding(Ui.dp(14), Ui.dp(10), Ui.dp(18), Ui.dp(10));
            note.setBackground(Ui.round(0xF02E2E32, 22));
            note.setElevation(Ui.dp(8));
            ImageView mark = new ImageView(c);
            mark.setImageResource(R.drawable.ic_lock);
            mark.setColorFilter(0xFFFFFFFF);
            note.addView(mark, new LinearLayout.LayoutParams(Ui.dp(18), Ui.dp(18)) {{ setMarginEnd(Ui.dp(8)); }});
            TextView t = Ui.text(c, loginJs(), 14, 0xFFFFFFFF);
            note.addView(t);
            note.setContentDescription(loginJs());
            middle.addView(note, new FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL) {{
                bottomMargin = Ui.dp(24);
                leftMargin = rightMargin = Ui.dp(16);
            }});
            loginNoted = true;  // not again when the window is drawn again
            note.setAlpha(0);
            note.setTranslationY(Ui.dp(24));
            note.animate().alpha(1).translationY(0).setDuration(200).start();  // rises, stays a few seconds, goes down
            note.postDelayed(() -> note.animate().alpha(0).translationY(Ui.dp(24)).setDuration(200).withEndAction(() -> note.setVisibility(View.GONE)).start(), 3000);
        }
        all.addView(foot.box, new LinearLayout.LayoutParams(-1, -2));
        push(page.body(all));
        if (shown != null) paint(shown, false);
        if (opened) {  // drawn again, maybe because the theme changed: the program picks its look again
            ui();
            return;
        }
        opened = true;
        Session.call(r -> {
            if (!r.ok()) {
                page.body(Ui.status(c, R.drawable.ic_package, T.t("O aplicativo não abriu"),
                        r.status == Session.EPERM || r.status == Session.EACCES ? T.t("O arquivo dele foi alterado ou não pode ser executado.") : r.error()));
                return;
            }
            win = Long.parseLong(r.text());
            if (closed) Session.call(null, "win_close", win);
            else {
                ui();
                new Thread(this::listen, "window").start();
            }
        }, loginDone != null ? new Object[] {"win_open", program, "login", loginUrl, loginBack}
                : anon ? new Object[] {"win_open", program, "anon"} : new Object[] {"win_open", program});
    }

    private void listen() {
        int seen = 0;
        byte[] f;
        while (!closed && (f = ShieldNative.windowFrame(win, seen, 1000)) != null) {
            if (f.length == 0) continue;
            String[] v = new String(f, StandardCharsets.UTF_8).split("\0", -1);
            seen = Integer.parseInt(v[0]);
            page.root.post(() -> {
                if (!closed) draw(v, true);
            });
        }
        page.root.post(() -> {
            if (!closed && !failed) shell.close(this);
        });
    }

    /** What the window understands, and the theme of the phone, for the program to pick its look. */
    private void ui() { send("ui", NOWHERE, UI_LEVEL + " " + ((wearing ? system : Theme.dark) ? "dark" : "light")); }

    /** A color of the look the program picked, or the one of the theme. */
    private int look(String key, int theme) {
        Integer v = style.get(key);
        return v == null ? theme : v;
    }

    /** "key=#RRGGBB;key=#AARRGGBB;hold=1": only colors and "hold"; anything else is ignored. */
    private void parseStyle(String s) {
        for (String kv : s.split(";")) {
            int eq = kv.indexOf('=');
            if (eq <= 0) continue;
            String k = kv.substring(0, eq).trim(), v = kv.substring(eq + 1).trim();
            if (k.equals("hold")) {  // "1": every icon; a list of ids: only those (the others do not even vibrate)
                hold = !v.isEmpty() && !v.equals("0");
                holdIds = null;
                if (hold && !v.equals("1")) {
                    holdIds = new java.util.HashSet<>();
                    for (String id : v.split(",")) holdIds.add(id.trim());  // as the ids of the items come: text
                }
                continue;
            }
            if (k.equals("capture")) {
                capture = v.equals("1");
                continue;
            }
            if (!v.startsWith("#") || (v.length() != 7 && v.length() != 9)) continue;
            try {
                long n = Long.parseLong(v.substring(1), 16);
                style.put(k, (int) (v.length() == 7 ? 0xFF000000L | n : n));
            } catch (NumberFormatException ignored) {
            }
        }
    }

    private void send(String kind, String id, String value) {
        if (win != 0) ShieldNative.windowEvent(win, (++sent + "\0" + kind + "\0" + id + "\0" + value).getBytes(StandardCharsets.UTF_8));
    }

    // ---------------- drawing ----------------

    /** frame, last event seen by the program, title, open screens, notice; then type, id, text and extra of each element. */
    private boolean drawnOnce;  // the first frame of the program came: the screen of its icon can go

    boolean drawn() { return drawnOnce; }

    private void draw(String[] f, boolean fresh) {
        if (!drawnOnce) {
            drawnOnce = true;
            shell.post(() -> shell.ready(this));
        }
        shown = f;
        Boolean want = null;
        for (int i = 5; i + 3 < f.length; i += 4)
            if (f[i].equals("style")) want = f[i + 2].contains("theme=dark") ? Boolean.TRUE : f[i + 2].contains("theme=light") ? Boolean.FALSE : null;
        skin = want;
        if (built != (skin == null ? Theme.dark : skin)) restyle();  // every view again, in the other theme
        List<String> actions = new ArrayList<>();
        skinned(() -> actions.addAll(paint(f, fresh)));
        for (String a : actions) act(a);  // may open other apps: with the theme of the system
    }

    private List<String> paint(String[] f, boolean fresh) {
        page.title(f[2], null);
        caption = f[2];
        page.back.setVisibility(f[3].equals("1") ? View.GONE : View.VISIBLE);
        if (fresh && !f[4].isEmpty() && !(login && f[4].equals(loginJs()))) unskinned(() -> shell.toast(f[4]));
        Item now = new Item("root");
        List<Item> open = new ArrayList<>();
        open.add(now);
        StringBuilder got = new StringBuilder();
        for (int i = 5; i + 3 < f.length; i += 4) {
            if (f[i].equals("pageimg")) {  // id, "WxH", RGBA in base64
                if (fresh && picture(f[i + 1], f[i + 2], f[i + 3])) got.append(got.length() > 0 ? "," : "").append(f[i + 1]);
                continue;
            }
        }
        if (got.length() > 0) send("got", f[0] + ":1", got.toString());
        dark = false;
        style.clear();
        hold = false;
        capture = false;
        String menu = null, menuDesc = "", fabIcon = null, fabDesc = "", fabId = "", dockId = null, dockText = "", pin = null;
        int pinPct = -1;
        List<String> actions = new ArrayList<>();
        for (int i = 5; i + 3 < f.length; i += 4) {
            if (f[i].equals("pageimg")) continue;
            if (f[i].equals("mode")) {  // the look of the bars: "dark" in anonymous tabs
                dark = f[i + 2].equals("dark");
                continue;
            }
            if (f[i].equals("style")) {  // the look the program picks for this frame
                parseStyle(f[i + 2]);
                continue;
            }
            if (f[i].equals("memory")) {  // the answer to "memoria?": how much the program keeps
                try {
                    programMemory = Long.parseLong(f[i + 2].trim());
                } catch (NumberFormatException ignored) {
                }
                continue;
            }
            if (f[i].equals("action")) {  // something only the system can do, asked once
                if (fresh) actions.add(f[i + 2]);
                continue;
            }
            if (f[i].equals("menu")) {  // a ⋮ button in the title bar: the options, one per tab
                menu = f[0] + ":" + f[i + 1] + "\0" + f[i + 3];
                menuDesc = f[i + 2];
                continue;
            }
            if (f[i].equals("dialog")) {  // a question, asked once: the answer is the number of the button, or -1
                if (fresh) ask(f[0] + ":" + f[i + 1], f[i + 2], f[i + 3]);
                continue;
            }
            if (f[i].equals("choose")) {  // a menu in the center, asked once: the answer is the number of the option, or -1
                if (fresh) choose(f[0] + ":" + f[i + 1], f[i + 2], f[i + 3]);
                continue;
            }
            if (f[i].equals("pick")) {  // a choice with round marks in the center, asked once
                int cut = f[i + 3].indexOf('\u001e');  // extra: the option now, \x1e, the options
                if (fresh) pick(f[0] + ":" + f[i + 1], f[i + 2], cut < 0 ? f[i + 3] : f[i + 3].substring(cut + 1), cut < 0 ? "" : f[i + 3].substring(0, cut));
                continue;
            }
            if (f[i].equals("form")) {  // a question with fields in the center, asked once
                if (fresh) form(f[0] + ":" + f[i + 1], f[i + 2], f[i + 3]);
                continue;
            }
            if (f[i].equals("pin")) {
                pin = f[i + 2];
                try {
                    pinPct = f[i + 3].isEmpty() ? -1 : Math.max(0, Math.min(100, Integer.parseInt(f[i + 3])));
                } catch (NumberFormatException e) {
                    pinPct = -1;
                }
                continue;
            }
            if (f[i].equals("dock")) {  // a button fixed at the bottom, centered
                dockId = f[0] + ":" + f[i + 1];
                dockText = f[i + 2];
                continue;
            }
            if (f[i].equals("fab")) {  // the floating button at the bottom
                fabId = f[0] + ":" + f[i + 1];
                fabDesc = f[i + 2];
                fabIcon = f[i + 3];
                continue;
            }
            Item parent = open.get(open.size() - 1);
            if (f[i].equals("end")) {
                if (open.size() > 1) open.remove(open.size() - 1);
                continue;
            }
            Item x = new Item(f[i]);
            x.id = f[0] + ":" + f[i + 1];
            x.text = f[i + 2];
            x.extra = f[i + 3];
            parent.kids.add(x);
            if (x.type.equals("head") || x.type.equals("foot") || x.type.equals("sheet") || box(x.type)) open.add(x);
            if (x.type.equals("error")) failed = true;
        }
        // the bars stay fixed above and below what scrolls
        Item top = new Item("head"), bottom = new Item("foot"), over = null;
        boolean bar = false;
        for (int i = now.kids.size() - 1; i >= 0; i--) {
            Item x = now.kids.get(i);
            if (x.type.equals("sheet")) over = now.kids.remove(i);
            else if (x.type.equals("head")) {
                top = now.kids.remove(i);
                bar = true;
            } else if (x.type.equals("foot")) bottom = now.kids.remove(i);
        }
        // a program with its own bar at the top (Véu: the search bar) has no title bar
        page.plain(bar);
        int ack = Integer.parseInt(f[1]);
        update(root, now, ack);
        Item first = root.kids.isEmpty() ? null : root.kids.get(0);
        paper(first == null ? 0 : first.type.equals("page") ? 1 : first.type.equals("list") && first.extra.equals("gray") ? 2 : 0);
        sheet(over, ack);
        update(head, top, ack);
        headHides = top.extra.contains("hide");
        if (!headHides) headShow(true);
        java.util.regex.Matcher pm = java.util.regex.Pattern.compile("pull:(\\d+)").matcher(top.extra);
        pullId = pm.find() ? f[0] + ":" + pm.group(1) : null;
        if (pullSpinning && pullId == null) pullEnd();  // the page is loading again: the ring has done its job
        update(foot, bottom, ack);
        foot.box.setVisibility(bottom.kids.isEmpty() ? View.GONE : View.VISIBLE);  // no bar at the bottom (Véu: the login)
        paintBars();
        shell.statusBar(this, style.get("status"));  // the bar of the system, while this window is in front
        shell.capture(this, capture);
        titleMenu(menu, menuDesc);
        floating(fabId, fabIcon, fabDesc);
        docked(dockId, dockText);
        page.root.setBackgroundColor(look("window", Theme.window()));
        Shell.Window me = myWindow();
        if (me != null) {
            String pinText = pin;
            int pinLevel = pinPct;
            unskinned(() -> shell.pin(this, me.entry.id, pinText, pinLevel));
        }
        if (got.length() > 0)
            for (Item x : root.kids)
                if (x.type.equals("page"))
                    for (String id : got.toString().split(",")) ((PageView) x.view).arrived(Integer.parseInt(id));
        return actions;
    }

    private boolean picture(String id, String size, String data) {
        try {
            int key = Integer.parseInt(id);
            if (pictures.containsKey(key)) return true;
            String[] wh = size.split("x");
            int w = Integer.parseInt(wh[0]), h = Integer.parseInt(wh[1]);
            if (w <= 0 || h <= 0 || w > 4096 || h > 4096) return false;
            byte[] px = Base64.decode(data, Base64.DEFAULT);
            if (px.length != w * h * 4) return false;
            int[] argb = new int[w * h];
            for (int i = 0, j = 0; i < argb.length; i++, j += 4)
                argb[i] = (px[j + 3] & 0xff) << 24 | (px[j] & 0xff) << 16 | (px[j + 1] & 0xff) << 8 | (px[j + 2] & 0xff);
            Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            b.setPixels(argb, 0, w, 0, 0, w, h);
            pictures.put(key, b);
            return true;
        } catch (RuntimeException | OutOfMemoryError e) {
            return false;
        }
    }

    /** A web page is white paper from edge to edge (1); suggestions sit on a gray page (2); the other screens keep the
     * margins of the theme (0). */
    private void paper(int kind) {
        paperKind = kind;
        boolean on = kind == 1;
        scroll.setBackgroundColor(on ? look("paper", 0xFFFFFFFF) : kind == 2 ? gray() : 0);
        if (on) column.setPadding(0, 0, 0, 0);
        else column.setPadding(Ui.dp(14), Ui.dp(6), Ui.dp(14), Ui.dp(28));
        ViewGroup.LayoutParams lp = root.box.getLayoutParams();
        if (lp instanceof LinearLayout.LayoutParams) {
            int top = on ? 0 : Ui.dp(16);
            if (((LinearLayout.LayoutParams) lp).topMargin != top) {
                ((LinearLayout.LayoutParams) lp).topMargin = top;
                root.box.setLayoutParams(lp);
            }
        }
    }

    /** Containers whose children are elements too. */
    /** The gray of the suggestions and the history: the whole screen, bars included. */
    private int gray() { return look("gray", dark ? 0xFF1E1E24 : 0xFFDCDFE3); }

    private void docked(String id, String text) {
        if (id == null) {
            dock.setVisibility(View.GONE);
            return;
        }
        dock.setText(text);
        dock.setContentDescription(text);
        dock.setBackground(Ui.press(Ui.round(dark ? 0xFF3A2A2E : 0xFFFDE7E9, 24), 24, Theme.danger()));
        dock.setOnClickListener(v -> {
            shell.hideKeyboard();
            send("tap", id, "");
        });
        dock.setVisibility(View.VISIBLE);
        // the last row is not hidden under it
        column.setPadding(column.getPaddingLeft(), column.getPaddingTop(), column.getPaddingRight(), Ui.dp(88));
    }

    private static boolean box(String type) {
        return type.equals("row") || type.equals("grid") || type.equals("list") || type.equals("pill");
    }

    /** The menu over the content, right above the bottom bar; a tap outside it goes back as a tap on the sheet. */
    private void sheet(Item now, int ack) {
        if (now == null) {
            if (sheetLayer != null) middle.removeView(sheetLayer);
            sheetLayer = null;
            sheet = null;
            return;
        }
        sheetId = now.id;
        if (sheetLayer == null) {
            sheetLayer = new FrameLayout(c);
            sheetLayer.setBackgroundColor(0x40000000);
            sheetLayer.setClickable(true);
            sheetLayer.setOnClickListener(v -> send("tap", sheetId, ""));
            sheet = new Item("sheet");
            sheet.box = Ui.column(c);
            ScrollView sc = new ScrollView(c);
            sc.addView(sheet.box, new FrameLayout.LayoutParams(-1, -2));
            FrameLayout card = new FrameLayout(c);
            sheetCard = card;
            card.setElevation(Ui.dp(8));
            card.setClickable(true);
            Ui.clip(card, 28);
            sheet.box.setPadding(Ui.dp(8), Ui.dp(14), Ui.dp(8), Ui.dp(4));
            card.addView(sc, new FrameLayout.LayoutParams(-1, -2));
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM);
            lp.setMargins(Ui.dp(12), Ui.dp(24), Ui.dp(12), Ui.dp(12));
            sheetLayer.addView(card, lp);
            middle.addView(sheetLayer, new FrameLayout.LayoutParams(-1, -1));
        }
        update(sheet, now, ack);
        sheetCard.setBackground(Ui.round(look("sheet", look("card", Theme.card())), 28));
        if (style.containsKey("sheettext")) tintSheet(sheet, style.get("sheettext"));
    }

    /** The texts and icons of the menu in the color the program picked; the circles keep theirs. */
    private void tintSheet(Item parent, int fg) {
        for (Item x : parent.kids) {
            if (box(x.type)) tintSheet(x, fg);
            else if (x.type.equals("text") || x.type.equals("title")) ((TextView) x.view).setTextColor(fg);
            else if (x.type.equals("icon") && !(x.view instanceof CircleIcon))
                ((ImageView) x.view).setImageTintList(android.content.res.ColorStateList.valueOf(fg));
            else if (x.type.equals("item") && x.compact) {
                View[] v = (View[]) x.view.getTag();
                ((ImageView) v[0]).setImageTintList(android.content.res.ColorStateList.valueOf(fg));
                ((TextView) v[1]).setTextColor(fg);
            }
        }
    }

    private static boolean same(Item a, Item b) {
        // the label of a switch is part of its row, and an item is only tappable when it has an action
        // a field is only reused for the same field: the search bar in place of Find in page is a new one, not focused
        boolean field = a.type.equals("input") || a.type.equals("password");
        return a.type.equals(b.type) && (!a.type.equals("switch") || a.text.equals(b.text)) && (!a.type.equals("item") || a.id.endsWith(":-1") == b.id.endsWith(":-1"))
                && (!field || a.id.substring(a.id.indexOf(':') + 1).equals(b.id.substring(b.id.indexOf(':') + 1)));  // "<frame>:<id>"
    }

    /** Reuses the views already on screen: the field being typed in is never replaced. */
    private void update(Item old, Item now, int ack) {
        int at = 0;
        for (Item x : now.kids) {
            int found = -1;
            for (int i = at; i < old.kids.size(); i++) {
                if (same(old.kids.get(i), x)) found = i;
                if (found >= 0 || old.kids.get(i).view.hasFocus()) break;
            }
            for (; found > at; found--) remove(old, at);
            if (found < 0) {
                x.compact = old.type.equals("list");
                x.parent = old.type;
                x.view = make(x);
                old.kids.add(at, x);
                old.box.addView(x.view, at, params(old, x));
                if (box(x.type)) {
                    Item copy = new Item(x.type);
                    copy.kids.addAll(x.kids);
                    x.kids.clear();
                    update(x, copy, ack);
                }
            } else {
                Item o = old.kids.get(at);
                o.id = x.id;
                o.text = x.text;
                if (box(o.type)) {
                    o.extra = x.extra;
                    update(o, x, ack);
                }
                else if (o.typed <= ack) {  // otherwise the program is still answering older letters
                    o.extra = x.extra;
                    fill(o);
                }
            }
            at++;
        }
        while (old.kids.size() > at) remove(old, at);
    }

    private static void remove(Item old, int i) {
        old.kids.remove(i);
        old.box.removeViewAt(i);
    }

    private static LinearLayout.LayoutParams params(Item parent, Item x) {
        if (parent.type.equals("grid") || parent.type.equals("list") || parent.type.equals("sheet")) return new LinearLayout.LayoutParams(-1, -2);  // the grid places them; a list is tight
        if (parent.type.equals("pill")) {  // buttons inside the field, the field takes the rest
            if (x.type.equals("icon")) return new LinearLayout.LayoutParams(Ui.dp(36), Ui.dp(36));
            return new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);
        }
        if (parent.type.equals("head") && x.type.equals("pill")) return Ui.wide(0);
        if (x.type.equals("page")) return Ui.wide(0);  // the web page touches the bar
        if (parent.type.equals("foot")) return new LinearLayout.LayoutParams(0, Ui.dp(54), 1);
        if (parent.type.equals("head") && x.type.equals("progress") && x.extra.startsWith("thin"))  // edge to edge, under the bar
            return new LinearLayout.LayoutParams(-1, Ui.dp(3)) {{ leftMargin = -Ui.dp(12); rightMargin = -Ui.dp(12); topMargin = Ui.dp(4); }};  // inside the bar's own height: outside it would be cut off
        if (parent.type.equals("head")) return Ui.wide(x.type.equals("text") ? 2 : 8);
        if (!parent.type.equals("row")) return Ui.wide(x.type.equals("title") || x.type.equals("text") ? 8 : 10);
        if (x.type.equals("title")) return new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);  // the name of the screen, next to back
        if (x.type.equals("icon") || x.type.equals("more")) return new LinearLayout.LayoutParams(Ui.dp(48), Ui.dp(48));  // an icon next to a field keeps its size
        return new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);
    }

    // ---------- pull to reload (Véu, on a site): the finger goes down with the page at its top ----------
    private String pullId;         // what a pull sends (the reload of the program), null: no pull here
    private ImageView pullRing;
    // where the finger was when the pull could start; NaN: not seen yet in this touch (the page sees the finger go down
    // first, the ScrollView only from its first move), -1: an ordinary scroll this time
    private float pullFrom = Float.NaN;
    private boolean pulling, pullSpinning;

    /** Follows the finger at the top of the page: the ring comes down and turns with it; let go far enough, it reloads. */
    private boolean pullTouch(ScrollView s, android.view.MotionEvent e) {
        if (pullId == null || pullSpinning) return false;
        float max = Ui.dp(64);
        switch (e.getActionMasked()) {
            case android.view.MotionEvent.ACTION_DOWN:
                pullFrom = s.getScrollY() == 0 ? e.getRawY() : -1;
                pulling = false;
                return false;
            case android.view.MotionEvent.ACTION_MOVE: {
                if (Float.isNaN(pullFrom)) pullFrom = s.getScrollY() == 0 ? e.getRawY() - Ui.dp(8) : -1;  // the touch slop
                if (pullFrom < 0) return false;
                float d = e.getRawY() - pullFrom;
                if (!pulling) {
                    if (s.getScrollY() != 0 || d < -Ui.dp(4)) {  // the page goes down: an ordinary scroll
                        pullFrom = -1;
                        return false;
                    }
                    if (d < Ui.dp(12)) return false;
                    pulling = true;
                    pullRing.animate().cancel();
                    pullRing.setRotation(0);
                    pullRing.setAlpha(1f);
                    pullRing.setVisibility(View.VISIBLE);
                }
                float go = Math.max(0, Math.min(max * 1.6f, (d - Ui.dp(12)) * 0.6f));  // it resists a little
                pullRing.setTranslationY(go);
                pullRing.setRotation(go * 2.2f);
                pullRing.setAlpha(go >= max ? 1f : 0.45f + 0.55f * go / max);
                return true;
            }
            case android.view.MotionEvent.ACTION_UP:
            case android.view.MotionEvent.ACTION_CANCEL: {
                boolean was = pulling;
                pulling = false;
                pullFrom = Float.NaN;
                if (!was) return false;
                if (e.getActionMasked() == android.view.MotionEvent.ACTION_UP && pullRing.getTranslationY() >= max) {
                    pullSpinning = true;
                    pullRing.animate().translationY(max).setDuration(120).start();
                    android.animation.ObjectAnimator spin = android.animation.ObjectAnimator.ofFloat(pullRing, "rotation", pullRing.getRotation(), pullRing.getRotation() + 360 * 20);
                    spin.setDuration(20000);
                    spin.setInterpolator(new android.view.animation.LinearInterpolator());
                    spin.start();
                    pullRing.setTag(spin);
                    pullRing.performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY);
                    send("tap", pullId, "");
                    pullRing.postDelayed(() -> { if (pullSpinning) pullEnd(); }, 8000);  // nothing came back: not forever
                } else {
                    pullRing.animate().translationY(0).alpha(0f).setDuration(180).withEndAction(() -> pullRing.setVisibility(View.GONE)).start();
                }
                return true;
            }
        }
        return false;
    }

    /** The reload began (or never answered): the ring goes away. */
    private void pullEnd() {
        pullSpinning = false;
        if (pullRing == null) return;
        if (pullRing.getTag() instanceof android.animation.Animator) ((android.animation.Animator) pullRing.getTag()).cancel();
        pullRing.setTag(null);
        pullRing.animate().translationY(0).alpha(0f).setDuration(200).withEndAction(() -> pullRing.setVisibility(View.GONE)).start();
    }

    // ---------- the bar at the top that hides while the page scrolls down (Véu, on a site) ----------
    private boolean headHides, headShown = true;
    private int headPageH;  // the height of the page at the last move, to tell a move made by a new height
    private int headRun;  // how far the page went the same way, to tell a swipe from a small move
    private android.animation.ValueAnimator headAnim;

    /** Shows (the finger goes down, or the top of the page) or hides (the finger goes up) the bar at the top: its
     * height folds with it, so what is under it does not jump. */
    private void headShow(boolean on) {
        if (on == headShown || head == null || head.box == null) return;
        headShown = on;
        View b = head.box;
        ViewGroup.LayoutParams lp = b.getLayoutParams();
        int from = b.getHeight();
        int to = 0;
        if (on) {
            b.measure(View.MeasureSpec.makeMeasureSpec(Math.max(1, ((View) b.getParent()).getWidth()), View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
            to = b.getMeasuredHeight();
        }
        if (headAnim != null) headAnim.cancel();
        headAnim = android.animation.ValueAnimator.ofInt(from, to).setDuration(160);
        headAnim.addUpdateListener(a -> {
            lp.height = (int) a.getAnimatedValue();
            b.setLayoutParams(lp);
        });
        headAnim.addListener(new android.animation.AnimatorListenerAdapter() {
            private boolean cancelled;

            @Override public void onAnimationCancel(android.animation.Animator a) { cancelled = true; }

            @Override
            public void onAnimationEnd(android.animation.Animator a) {
                headRun = 0;  // count the next swipe from here
                if (cancelled || !headShown) return;
                lp.height = ViewGroup.LayoutParams.WRAP_CONTENT;  // shown: follows what the program puts in it again
                b.setLayoutParams(lp);
            }
        });
        headAnim.start();
    }

    /** For the Monitor (≈): the pictures of the window and of the page, and what the program says it keeps; asks it
     * again for the next time. */
    @Override
    public long memory() {
        long n = bitmaps(host);
        for (Bitmap b : pictures.values()) if (b != null && !b.isRecycled()) n += b.getAllocationByteCount();
        if (UI_LEVEL >= 12) send("memoria?", NOWHERE, "");
        return n + Math.max(0, programMemory);
    }

    /** The title the program shows now. */
    public String caption() { return caption; }

    /** Whether the program answered how much it keeps (older programs do not). */
    public boolean memoryKnown() { return programMemory >= 0; }

    /** A thin progress bar of one color, edge to edge (Véu: the page loading). */
    private static final class Thin extends View {
        private final android.graphics.Paint p = new android.graphics.Paint();
        private float value;

        Thin(Context c, int color) {
            super(c);
            p.setColor(color);
        }

        void set(float v) {
            value = Math.max(0, Math.min(1, v));
            invalidate();
        }

        @Override
        protected void onDraw(android.graphics.Canvas c) { c.drawRect(0, 0, getWidth() * value, getHeight(), p); }
    }

    private static int thinColor(String extra) {
        int i = extra.indexOf("thin:");
        try {
            return i < 0 ? 0xFFFFC107 : 0xFF000000 | Integer.parseInt(extra.substring(i + 5, Math.min(extra.length(), i + 11)), 16);
        } catch (NumberFormatException e) {
            return 0xFFFFC107;
        }
    }

    /** The bars of anonymous tabs are dark, in any theme. */
    private void paintBars() {
        int bg = look("head", paperKind == 2 ? gray() : dark ? 0xFF2A2A30 : Theme.window()), fg = look("bar", dark ? 0xFFFFFFFF : fg());
        head.box.setBackgroundColor(bg);
        foot.box.setBackgroundColor(look("foot", dark ? 0xFF2A2A30 : 0xFFFFFFFF));  // white, unless the program picks
        head.box.setPadding(Ui.dp(12), Ui.dp(6), Ui.dp(12), Ui.dp(5));
        for (Item bar : new Item[] {head, foot}) tint(bar, fg);
    }

    private void tint(Item parent, int fg) {
        for (Item x : parent.kids) {
            if (x.type.equals("row")) tint(x, fg);
            else if (x.type.equals("pill")) {  // the search bar with its buttons inside
                // on the gray screen the bar stands out in the color of cards
                x.box.setBackground(Ui.round(look("pill", dark ? 0xFF3A3A42 : paperKind == 2 ? look("card", Theme.card()) : Theme.button()), 20));
                tint(x, fg);
            } else if (x.type.equals("input") && parent != root) {  // the search bar: a pill
                EditText e = (EditText) x.view;
                boolean inside = parent.type.equals("pill");
                e.setBackground(inside ? null : Ui.round(dark ? 0xFF3A3A42 : Theme.button(), 20));
                e.setTextColor(fg);
                e.setHintTextColor(dark ? 0xFFA8A8B0 : Theme.dim());  // a hint never looks like something typed
                e.setTextSize(15);
                e.setMinHeight(Ui.dp(40));
                boolean before = inside && parent.kids.indexOf(x) > 0, after = inside && parent.kids.indexOf(x) < parent.kids.size() - 1;
                e.setPadding(before ? Ui.dp(4) : Ui.dp(16), Ui.dp(7), after ? Ui.dp(4) : Ui.dp(16), Ui.dp(7));
            } else if (x.type.equals("icon") || x.type.equals("more")) {
                ImageView i = (ImageView) x.view;
                i.setImageTintList(android.content.res.ColorStateList.valueOf(fg));
                if (parent.type.equals("pill")) i.setPadding(Ui.dp(7), Ui.dp(7), Ui.dp(7), Ui.dp(7));  // a 22dp icon inside the field
            }
            else if (x.type.equals("count")) ((CountButton) x.view).color(fg);
            else if (x.type.equals("text")) ((TextView) x.view).setTextColor(look("dim", dark ? 0xFFC8C8D0 : Theme.dim()));
            else if (x.type.equals("title")) ((TextView) x.view).setTextColor(fg);  // the name of the screen: big, like the bar
        }
    }

    /** The ⋮ button of the title bar: options separated by tabs; the choice goes back as "menu". */
    private void titleMenu(String menu, String desc) {
        String key = menu == null ? "" : menu + "\0" + desc;
        if (key.equals(menuKey)) return;
        menuKey = key;
        page.actions.removeAllViews();
        if (menu == null) return;
        String id = menu.substring(0, menu.indexOf('\0'));
        String[] options = menu.substring(menu.indexOf('\0') + 1).split("\t");
        page.action(R.drawable.ic_more, desc, v -> {
            Runnable[] run = new Runnable[options.length];
            for (int i = 0; i < options.length; i++) {
                String n = String.valueOf(i);
                run[i] = () -> send("menu", id, n);
            }
            skinned(() -> shell.menu(desc, options, null, run));
        });
    }

    /** A question with buttons (separated by tabs); the first one is the one that does something. */
    private void ask(String id, String title, String buttons) {
        String[] b = buttons.split("\t");
        Shell.Dialog d = shell.dialog(title, null, null);
        for (int i = 0; i < b.length; i++) {
            String n = String.valueOf(i);
            d.button(b[i], i == 0 && b.length > 1 ? Ui.DESTRUCTIVE : Ui.FLAT, () -> send("dialog", id, n));
        }
    }

    /** A menu in the center: options separated by tabs, each "name \x1f line under it"; then Cancel (-1). */
    private void choose(String id, String title, String options) {
        String[] o = options.split("\t");
        LinearLayout list = Ui.column(c);
        Shell.Dialog[] d = new Shell.Dialog[1];
        for (int i = 0; i < o.length; i++) {
            String[] p = o[i].split("\u001f", 2);
            LinearLayout r = Ui.column(c);
            r.setPadding(Ui.dp(16), Ui.dp(12), Ui.dp(16), Ui.dp(12));
            r.setBackground(Ui.press(Ui.round(Theme.button(), 14), 14, fg()));
            r.addView(Ui.bold(Ui.text(c, p[0], 16, fg())));
            if (p.length > 1 && !p[1].isEmpty()) r.addView(Ui.text(c, p[1], 13, dim()), Ui.wide(2));
            String n = String.valueOf(i);
            r.setOnClickListener(v -> {
                if (d[0] != null) d[0].close();
                send("dialog", id, n);
            });
            list.addView(r, Ui.wide(i == 0 ? 0 : 8));
        }
        d[0] = shell.dialog(title, null, list);
        d[0].button(T.t("Cancelar"), Ui.FLAT, () -> send("dialog", id, "-1"));
    }

    /** A choice in the center: each option a line with a round mark, the one now blue and full. A tap marks it,
     * and the question closes a moment later so the mark is seen; the answer is its number, or -1. */
    private void pick(String id, String title, String options, String now) {
        String[] o = options.split("\t");
        int was;
        try {
            was = Integer.parseInt(now.trim());
        } catch (NumberFormatException e) {
            was = -1;
        }
        LinearLayout list = Ui.column(c);
        Shell.Dialog[] d = new Shell.Dialog[1];
        RadioMark[] marks = new RadioMark[o.length];
        boolean[] answered = {false};
        for (int i = 0; i < o.length; i++) {
            LinearLayout r = new LinearLayout(c);
            r.setGravity(Gravity.CENTER_VERTICAL);
            r.setMinimumHeight(Ui.dp(52));
            r.setPadding(Ui.dp(8), Ui.dp(6), Ui.dp(12), Ui.dp(6));
            r.setBackground(Ui.press(null, 14, fg()));
            marks[i] = new RadioMark(c, i == was, fg());
            r.addView(marks[i], new LinearLayout.LayoutParams(Ui.dp(24), Ui.dp(24)));
            TextView t = Ui.text(c, o[i], 16, fg());
            t.setPadding(Ui.dp(16), 0, 0, 0);
            r.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
            r.setContentDescription(i == was ? T.t("%s, selecionado", o[i]) : o[i]);
            String n = String.valueOf(i);
            int k = i;
            r.setOnClickListener(v -> {
                if (answered[0]) return;
                answered[0] = true;
                for (int j = 0; j < marks.length; j++) marks[j].set(j == k);
                send("dialog", id, n);
                v.postDelayed(() -> {
                    if (d[0] != null) d[0].close();
                }, 250);
            });
            list.addView(r, Ui.wide(i == 0 ? 0 : 2));
        }
        d[0] = shell.dialog(title, null, list).closed(() -> {
            if (!answered[0]) {
                answered[0] = true;
                send("dialog", id, "-1");
            }
        });
        d[0].button(T.t("Cancelar"), Ui.FLAT, () -> {});
    }

    /** The round mark of an option: a ring, and blue and full with a white dot when it is the one chosen. */
    static final class RadioMark extends View {
        private final android.graphics.Paint paint = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG);
        private final int ring;
        private boolean on;

        RadioMark(Context c, boolean on, int ring) {
            super(c);
            this.on = on;
            this.ring = ring;
        }

        void set(boolean v) {
            if (on == v) return;
            on = v;
            invalidate();
        }

        @Override
        protected void onDraw(android.graphics.Canvas cv) {
            float cx = getWidth() / 2f, cy = getHeight() / 2f, r = Math.min(cx, cy) - Ui.dp(2);
            if (on) {
                paint.setStyle(android.graphics.Paint.Style.FILL);
                paint.setColor(Theme.accent);
                cv.drawCircle(cx, cy, r + Ui.dp(1), paint);
                paint.setColor(0xFFFFFFFF);
                cv.drawCircle(cx, cy, r * 0.42f, paint);
            } else {
                paint.setStyle(android.graphics.Paint.Style.STROKE);
                paint.setStrokeWidth(Ui.dp(2));
                paint.setColor((ring & 0x00FFFFFF) | 0x99000000);
                cv.drawCircle(cx, cy, r, paint);
            }
        }
    }

    /** A question with fields: title is "title \t button", fields are separated by tabs, each "name \x1f value". The
     * answer is "form" with the values separated by \x1f, or "dialog" -1 when it was closed. */
    private void form(String id, String title, String fields) {
        String[] t = title.split("\t", 2), fs = fields.split("\t", -1);
        LinearLayout list = Ui.column(c);
        List<EditText> typed = new ArrayList<>();
        for (String one : fs) {
            String[] p = one.split("\u001f", 2);
            EditText e = Ui.entry(c, p[0], false);
            e.setTextColor(fg());
            if (p.length > 1) e.setText(p[1]);
            e.setSelection(e.length());
            e.setImeOptions((typed.size() < fs.length - 1 ? EditorInfo.IME_ACTION_NEXT : EditorInfo.IME_ACTION_DONE)
                    | EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING);
            list.addView(e, Ui.wide(typed.isEmpty() ? 0 : 10));
            typed.add(e);
        }
        boolean[] sent = {false};
        Runnable ok = () -> {
            StringBuilder b = new StringBuilder();
            for (EditText e : typed) b.append(b.length() == 0 && e == typed.get(0) ? "" : "\u001f").append(e.getText());
            sent[0] = true;
            send("form", id, b.toString());
        };
        Shell.Dialog d = shell.dialog(t[0], null, list);
        d.closed(() -> page.root.post(() -> {
            if (!sent[0]) send("dialog", id, "-1");
        }));
        d.button(t.length > 1 ? t[1] : "OK", Ui.SUGGESTED, ok).button(T.t("Cancelar"), Ui.FLAT, null);
        typed.get(typed.size() - 1).setOnEditorActionListener((v, action, ev) -> {
            if (sent[0]) return true;
            ok.run();
            d.close();
            return true;
        });
        shell.showKeyboard(typed.get(0));
    }

    private void floating(String id, String icon, String desc) {
        if (icon == null) {
            fab.setVisibility(View.GONE);
            return;
        }
        fab.setImageDrawable(icon(icon, 0xFFFFFFFF));
        fab.setContentDescription(desc);
        fab.setOnClickListener(v -> {
            shell.hideKeyboard();
            send("tap", id, "");
        });
        fab.setVisibility(View.VISIBLE);
    }

    /** An icon of the program: an SVG path ("path:..."), or one of the app by name. ":off" dims it. */
    private android.graphics.drawable.Drawable icon(String spec, int color) {
        String s = spec.endsWith(":off") ? spec.substring(0, spec.length() - 4) : spec.endsWith(":on") ? spec.substring(0, spec.length() - 3) : spec;
        if (s.startsWith("path:")) return new PathIcon(s.substring(5), color);
        android.graphics.drawable.Drawable d = Icons.named(c, s, color);  // of the system, or of the APK
        return d != null ? d : Icons.of(c, R.drawable.ic_package, color);
    }

    /** Touch and hold an icon: "hold" goes to programs that asked for it; the others keep the tap only. */
    private boolean held(Item x) {
        if (!hold || x.extra.endsWith(":off") || holdIds != null && !holdIds.contains(x.id.substring(x.id.indexOf(':') + 1))) return false;  // "frame:id"
        shell.hideKeyboard();
        send("hold", x.id, "");
        return true;
    }

    private void fill(Item x) {
        switch (x.type) {
            case "input": case "password": {
                EditText e = (EditText) x.view;
                e.setHint(x.text);
                e.setContentDescription(x.text);
                if (!e.getText().toString().equals(x.extra)) {
                    e.setText(x.extra);
                    e.setSelection(e.length());
                }
                return;
            }
            case "switch": {
                Ui.Toggle t = (Ui.Toggle) x.view.getTag();
                if (t.on != on(x.extra)) t.setOn(!t.on);
                return;
            }
            case "more": x.view.setContentDescription(x.text); return;
            case "entry": fillEntry(x); return;
            case "item": {
                if (x.compact) {  // icon and text side by side
                    View[] v = (View[]) x.view.getTag();
                    ImageView i = (ImageView) v[0];
                    if (!x.extra.equals(i.getTag())) {
                        if (x.extra.startsWith("img:")) {  // a picture, as it is (the icon of a site)
                            Bitmap b = entryIcon(x.extra);
                            if (b != null) i.setImageBitmap(b);
                            else i.setImageDrawable(null);
                        } else i.setImageDrawable(x.extra.isEmpty() ? null : icon(x.extra, fg()));
                        i.setTag(x.extra);
                    }
                    if (!((TextView) v[1]).getText().toString().equals(x.text)) ((TextView) v[1]).setText(x.text);
                } else if (!((TextView) x.view).getText().toString().equals(x.text)) ((TextView) x.view).setText(x.text);
                return;
            }
            case "progress": {
                float v;
                try {
                    v = Math.max(0, Float.parseFloat(x.text) / 100);
                } catch (NumberFormatException e) {
                    v = 1;
                }
                if (x.view instanceof Thin) ((Thin) x.view).set(v);
                else ((Ui.Level) x.view).set(v);
                x.view.setContentDescription(T.t("Carregando: %s%%", Math.round(v * 100)));
                return;
            }
            case "space": case "row": return;
            case "grid": {
                int n = 2;
                try {
                    n = Math.max(1, Math.min(6, Integer.parseInt(x.extra.trim())));
                } catch (NumberFormatException ignored) {
                }
                ((Grid) x.box).columns(n);
                return;
            }
            case "icon": {
                ImageView i = (ImageView) x.view;
                boolean ring = i instanceof CircleIcon;
                String state = x.extra.endsWith(":on") ? "on" : x.extra.endsWith(":off") ? "off" : "ring";
                int color = ring ? look(state + "icon", 0xFFFFFFFF) : dark ? 0xFFFFFFFF : fg();
                String key = x.extra + "\0" + color;
                if (!key.equals(i.getTag())) {  // the same icon is not parsed again every frame
                    i.setImageDrawable(icon(x.extra, color));
                    i.setTag(key);
                }
                // in a circle: green when it is on, gray when it cannot be used here, black otherwise (or the program's colors)
                if (ring) ((CircleIcon) i).color(look(state, state.equals("on") ? 0xFF2E9D4A : state.equals("off") ? 0xFFBDBDBD : 0xFF000000));
                i.setAlpha(x.extra.endsWith(":off") && !ring ? 0.3f : 1f);
                i.setContentDescription(x.text);
                return;
            }
            case "empty": {
                LinearLayout e = (LinearLayout) x.view;
                ImageView i = (ImageView) e.getChildAt(0);
                TextView t = (TextView) e.getChildAt(1);
                String key = x.extra + "\0" + dim();
                if (!key.equals(i.getTag())) {
                    i.setImageDrawable(x.extra.isEmpty() ? null : icon(x.extra, dim()));
                    i.setTag(key);
                }
                i.setVisibility(x.extra.isEmpty() ? View.GONE : View.VISIBLE);
                i.setAlpha(0.25f);
                t.setTextColor(dim());
                t.setAlpha(0.35f);
                if (!t.getText().toString().equals(x.text)) t.setText(x.text);
                e.setContentDescription(x.text);
                return;
            }
            case "count": {
                int n = 0;
                try {
                    n = Integer.parseInt(x.extra.trim());
                } catch (NumberFormatException ignored) {
                }
                ((CountButton) x.view).count(n);
                x.view.setContentDescription(x.text);
                return;
            }
            case "choice": fillChoice(x); return;
            case "tile": fillTile(x); return;
            case "canvas": ((Picture) x.view).set(x.text, x.extra); return;
            case "page":
                ((PageView) x.view).paper(look("paper", 0xFFFFFFFF));
                ((PageView) x.view).set(x.text, x.extra);
                return;
            case "text": {
                TextView t = (TextView) x.view;
                boolean center = x.extra.equals("center"), lead = x.extra.equals("lead");  // a message alone; a line at the top
                t.setGravity(center || lead ? Gravity.CENTER : Gravity.START);
                t.setPadding(center || lead ? Ui.dp(20) : 0, center ? Ui.dp(60) : lead ? Ui.dp(4) : 0, center || lead ? Ui.dp(20) : 0, lead ? Ui.dp(12) : 0);
                t.setTextColor(center ? dim() : look("text", fg()));
                if (x.parent.equals("grid")) {  // the name under an icon of a grid: centered, the same size in every column
                    t.setGravity(Gravity.CENTER_HORIZONTAL);
                    t.setPadding(Ui.dp(4), Ui.dp(2), Ui.dp(4), Ui.dp(12));
                    t.setTextSize(12);
                    t.setMaxLines(2);
                    t.setEllipsize(android.text.TextUtils.TruncateAt.END);
                    t.setTextColor(fg());
                }
                if (x.compact) {  // the title of a part of a list
                    t.setPadding(Ui.dp(16), Ui.dp(10), Ui.dp(16), Ui.dp(2));
                    t.setTextSize(13);
                    t.setTextColor(dim());
                    t.setTypeface(null, android.graphics.Typeface.BOLD);
                }
                if (!t.getText().toString().equals(x.text)) t.setText(x.text);
                return;
            }
            default:
                if (!((TextView) x.view).getText().toString().equals(x.text)) ((TextView) x.view).setText(x.text);  // a frame a second must not lay out the page again
        }
    }

    private View make(Item x) {
        switch (x.type) {
            case "row":
                x.box = new LinearLayout(c);
                x.box.setGravity(Gravity.CENTER_VERTICAL);
                GradientDrawable gap = new GradientDrawable();
                gap.setSize(Ui.dp(10), 0);
                x.box.setDividerDrawable(gap);
                x.box.setShowDividers(LinearLayout.SHOW_DIVIDER_MIDDLE);
                return x.box;
            case "space": {
                View v = new View(c);
                v.setMinimumHeight(Ui.dp(20));
                return v;
            }
            case "progress": x.view = x.extra.startsWith("thin") ? new Thin(c, thinColor(x.extra)) : new Ui.Level(c, 0); break;
            case "canvas": x.view = new Picture(c, (kind, value) -> send(kind, x.id, value)); break;
            case "page": x.view = new PageView(c, pictures, (kind, value) -> send(kind, x.id, value)); break;
            case "button":
                x.view = Ui.button(c, "", Ui.FLAT, v -> {
                    shell.hideKeyboard();  // a button ends the typing (Save, Send)
                    send("tap", x.id, "");
                });
                break;
            case "grid":
                x.box = new Grid(c);
                fill(x);
                return x.box;
            case "pill":  // a field with buttons inside it
                x.box = new LinearLayout(c);
                x.box.setGravity(Gravity.CENTER_VERTICAL);
                x.box.setMinimumHeight(Ui.dp(40));
                x.box.setPadding(Ui.dp(4), 0, Ui.dp(4), 0);
                return x.box;
            case "entry":  // a suggestion: icon, title over the address, and the time
                x.view = entryRow(x);
                break;
            case "list":  // a card with short rows
                x.box = Ui.column(c);
                if (x.extra.equals("gray")) return x.box;  // only says the screen is gray: nothing to see
                x.box.setBackground(Ui.round(look("card", Theme.card()), 14));
                x.box.setPadding(0, Ui.dp(4), 0, Ui.dp(4));
                Ui.clip(x.box, 14);
                return x.box;
            case "more":  // ⋮: its options (separated by tabs) open right below it, and the choice goes back as "menu"
                x.view = Ui.iconButton(c, R.drawable.ic_more, x.text, dark ? 0xFFFFFFFF : fg(), v -> {
                    shell.hideKeyboard();
                    String[] options = x.extra.split("\t");
                    Runnable[] run = new Runnable[options.length];
                    for (int i = 0; i < options.length; i++) {
                        String n = String.valueOf(i);
                        run[i] = () -> send("menu", x.id, n);
                    }
                    skinned(() -> shell.popup(v, options, run));
                });
                break;
            case "icon":
                if (x.parent.equals("grid")) {  // an option of a menu: a white icon in a black circle
                    CircleIcon ci = new CircleIcon(c);
                    ci.setContentDescription(x.text);
                    ci.setOnClickListener(v -> {
                        if (x.extra.endsWith(":off")) return;
                        shell.hideKeyboard();
                        send("tap", x.id, "");
                    });
                    ci.setOnLongClickListener(v -> held(x));
                    x.view = ci;
                    break;
                }
                x.view = Ui.iconButton(c, R.drawable.ic_package, x.text, dark ? 0xFFFFFFFF : fg(), v -> {
                    if (x.extra.endsWith(":off")) return;
                    shell.hideKeyboard();
                    send("tap", x.id, "");
                });
                x.view.setOnLongClickListener(v -> held(x));
                break;
            case "count":  // how many of something, like the windows of the program; a picture of the window is kept first
                x.view = new CountButton(c, dark ? 0xFFFFFFFF : fg());
                x.view.setOnClickListener(v -> {
                    shell.hideKeyboard();
                    Shell.Window me = myWindow();
                    if (me != null) shell.snapshot(me);
                    send("tap", x.id, "");
                });
                break;
            case "choice": x.view = makeChoice(x); break;
            case "tile": x.view = makeTile(x); break;
            case "input": case "password": {
                EditText e = Ui.entry(c, x.text, x.type.equals("password"));
                e.setText(x.extra);
                e.setImeOptions(EditorInfo.IME_ACTION_GO | EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING);
                e.setOnEditorActionListener((v, action, ev) -> {  // Enter or the Go key of the keyboard
                    shell.hideKeyboard();
                    send("submit", x.id, x.extra);
                    if (x.parent.equals("pill")) e.clearFocus();
                    return true;
                });
                if (x.parent.equals("pill"))  // the search bar says when it is being typed in
                    e.setOnFocusChangeListener((v, has) -> send("focus", x.id, has ? "1" : ""));
                e.addTextChangedListener(new TextWatcher() {
                    @Override
                    public void beforeTextChanged(CharSequence s, int a, int b, int n) {}

                    @Override
                    public void onTextChanged(CharSequence s, int a, int b, int n) {}

                    @Override
                    public void afterTextChanged(Editable s) {
                        if (s.toString().equals(x.extra)) return;  // came from the program
                        x.extra = s.toString();
                        send("value", x.id, x.extra);
                        x.typed = sent;
                    }
                });
                x.view = e;
                return e;
            }
            case "switch": {
                Ui.Toggle t = new Ui.Toggle(c, on(x.extra));
                t.setContentDescription(x.text);
                View.OnClickListener l = v -> {
                    t.setOn(!t.on);
                    send("value", x.id, t.on ? "1" : "");
                    x.typed = sent;
                };
                t.setOnClickListener(l);
                if (x.compact) {
                    LinearLayout r = shortRow(switchIcon(x.extra), x.text);
                    r.addView(t);
                    r.setPadding(r.getPaddingLeft(), 0, Ui.dp(10), 0);
                    r.setOnClickListener(l);
                    r.setTag(t);
                    return r;
                }
                LinearLayout r = Ui.row(c, 0, x.text, null, t, l);
                r.setBackground(Ui.press(Ui.round(look("card", Theme.card()), 12), 12, fg()));
                r.setTag(t);
                return r;
            }
            case "item": {
                if (x.compact) {
                    LinearLayout r = shortRow("", "");
                    if (!x.id.endsWith(":-1")) r.setOnClickListener(v -> {
                        shell.hideKeyboard();
                        send("tap", x.id, "");
                    });
                    x.view = r;
                    break;
                }
                TextView t = Ui.text(c, "", 16, fg());
                t.setGravity(Gravity.CENTER_VERTICAL);
                t.setMinHeight(Ui.dp(52));
                t.setPadding(Ui.dp(14), Ui.dp(10), Ui.dp(14), Ui.dp(10));
                t.setBackground(Ui.press(Ui.round(look("card", Theme.card()), 12), 12, fg()));
                if (!x.id.endsWith(":-1")) t.setOnClickListener(v -> {
                    shell.hideKeyboard();
                    send("tap", x.id, "");
                });
                x.view = t;
                break;
            }
            case "title": x.view = Ui.bold(Ui.text(c, "", 26, fg())); break;
            case "empty": {  // nothing there: an icon and a line almost invisible, no touch and no effect
                LinearLayout e = Ui.column(c);
                e.setGravity(Gravity.CENTER_HORIZONTAL);
                e.setPadding(Ui.dp(20), Ui.dp(120), Ui.dp(20), 0);
                e.setClickable(false);
                e.setFocusable(false);
                ImageView i = new ImageView(c);
                i.setClickable(false);
                e.addView(i, new LinearLayout.LayoutParams(Ui.dp(48), Ui.dp(48)));
                TextView t = Ui.text(c, "", 14, dim());
                t.setGravity(Gravity.CENTER);
                e.addView(t, Ui.wide(10));
                x.view = e;
                break;
            }
            case "error": x.view = Ui.text(c, "", 16, Theme.danger()); break;
            default: x.view = Ui.text(c, "", 16, fg());
        }
        fill(x);
        return x.view;
    }

    /** A row of suggestions: text is "title \t address", extra "time \t icon" (a path, or "img:WxH:" and RGBA in base64).
     * Swiped to either side, it shows red under it and goes away ("remove"). */
    private View entryRow(Item x) {
        LinearLayout r = new LinearLayout(c);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setMinimumHeight(Ui.dp(58));
        r.setPadding(Ui.dp(14), Ui.dp(6), Ui.dp(16), Ui.dp(6));
        ImageView i = new ImageView(c);
        i.setBackground(Ui.round(dark ? 0xFF3A3A42 : 0xFFFFFFFF, 18));
        i.setPadding(Ui.dp(6), Ui.dp(6), Ui.dp(6), Ui.dp(6));
        i.setScaleType(ImageView.ScaleType.FIT_CENTER);
        r.addView(i, new LinearLayout.LayoutParams(Ui.dp(36), Ui.dp(36)));
        LinearLayout words = Ui.column(c);
        words.setPadding(Ui.dp(14), 0, Ui.dp(10), 0);
        TextView title = Ui.text(c, "", 15, fg()), link = Ui.text(c, "", 13, dim());
        for (TextView t : new TextView[] {title, link}) {
            t.setSingleLine(true);
            t.setEllipsize(android.text.TextUtils.TruncateAt.END);
            words.addView(t);
        }
        r.addView(words, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        TextView when = Ui.text(c, "", 13, dim());
        r.addView(when);
        r.setOnClickListener(v -> {
            shell.hideKeyboard();
            View f = page.root.findFocus();
            if (f != null) f.clearFocus();
            send("tap", x.id, "");
        });
        SwipeRow box = new SwipeRow(c, r, () -> send("remove", x.id, ""));
        box.setBackgroundColor(0xFFE53935);
        for (int side : new int[] {Gravity.START, Gravity.END}) {
            ImageView bin = new ImageView(c);
            bin.setImageResource(R.drawable.ic_trash);
            bin.setImageTintList(android.content.res.ColorStateList.valueOf(0xFFFFFFFF));
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(Ui.dp(24), Ui.dp(24), side | Gravity.CENTER_VERTICAL);
            lp.setMarginStart(Ui.dp(20));
            lp.setMarginEnd(Ui.dp(20));
            box.addView(bin, lp);
        }
        box.addView(r, new FrameLayout.LayoutParams(-1, -2));
        box.setTag(new View[] {i, title, link, when, r});  // r: painted in fillEntry, the program may change its colors
        return box;
    }

    private void fillEntry(Item x) {
        ((SwipeRow) x.view).reset();  // the view may be reused for the next row after one was swiped away
        View[] v = (View[]) x.view.getTag();
        String[] t = x.text.split("\t", 2), e = x.extra.split("\t", 2);
        int bg = gray();
        if (!Integer.valueOf(bg).equals(v[4].getTag())) {  // opaque: the red only shows where it moved away
            v[4].setBackground(Ui.press(Ui.round(bg, 0), 0, fg()));
            v[4].setTag(bg);
        }
        ((TextView) v[1]).setTextColor(look("entrytext", fg()));
        ((TextView) v[2]).setTextColor(look("entrydim", dim()));
        ((TextView) v[3]).setTextColor(look("entrydim", dim()));
        ((TextView) v[1]).setText(t[0]);
        ((TextView) v[2]).setText(t.length > 1 ? t[1] : "");
        ((TextView) v[3]).setText(e[0]);
        String spec = e.length > 1 ? e[1] : "";
        ImageView i = (ImageView) v[0];
        if (spec.equals(i.getTag())) return;
        i.setTag(spec);
        if (spec.startsWith("img:")) {
            Bitmap b = entryIcon(spec);
            i.setPadding(Ui.dp(4), Ui.dp(4), Ui.dp(4), Ui.dp(4));
            i.setBackground(Ui.round(dark ? 0xFF3A3A42 : 0xFFFFFFFF, 18));  // the pictures of sites expect white behind them
            if (b != null) i.setImageBitmap(b);
            else i.setImageDrawable(null);
        } else {
            i.setPadding(Ui.dp(8), Ui.dp(8), Ui.dp(8), Ui.dp(8));
            i.setBackground(Ui.round(look("pill", dark ? 0xFF3A3A42 : 0xFFFFFFFF), 18));  // the globe has the color of the texts
            i.setImageDrawable(spec.isEmpty() ? null : icon(spec, dim()));
        }
    }

    /** The picture of a site in a suggestion, decoded once. */
    private Bitmap entryIcon(String spec) {
        Bitmap b = entryIcons.get(spec);
        if (b != null) return b;
        try {
            int a = spec.indexOf(':', 4);
            String[] wh = spec.substring(4, a).split("x");
            int w = Integer.parseInt(wh[0]), h = Integer.parseInt(wh[1]);
            if (w <= 0 || h <= 0 || w > 256 || h > 256) return null;
            byte[] px = Base64.decode(spec.substring(a + 1), Base64.DEFAULT);
            if (px.length != w * h * 4) return null;
            int[] argb = new int[w * h];
            for (int k = 0, j = 0; k < argb.length; k++, j += 4)
                argb[k] = (px[j + 3] & 0xff) << 24 | (px[j] & 0xff) << 16 | (px[j + 1] & 0xff) << 8 | (px[j + 2] & 0xff);
            b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            b.setPixels(argb, 0, w, 0, 0, w, h);
            if (entryIcons.size() > 120) entryIcons.clear();
            entryIcons.put(spec, b);
            return b;
        } catch (RuntimeException | OutOfMemoryError ex) {
            return null;
        }
    }

    /** The state of a switch: "1" (on) or "" (off), then, after a space, its icon. */
    private static boolean on(String extra) { return extra.equals("1") || extra.startsWith("1 "); }

    private static String switchIcon(String extra) {
        int sp = extra.indexOf(' ');
        return sp < 0 ? "" : extra.substring(sp + 1);
    }

    /** A row of a "list": icon and one line of text; the tag keeps both. */
    private LinearLayout shortRow(String iconSpec, String text) {
        LinearLayout r = new LinearLayout(c);
        r.setGravity(Gravity.CENTER_VERTICAL);
        r.setMinimumHeight(Ui.dp(46));
        r.setPadding(Ui.dp(16), 0, Ui.dp(16), 0);
        r.setBackground(Ui.press(null, 0, fg()));
        ImageView i = new ImageView(c);
        if (!iconSpec.isEmpty()) i.setImageDrawable(icon(iconSpec, fg()));
        i.setTag(iconSpec);
        r.addView(i, new LinearLayout.LayoutParams(Ui.dp(20), Ui.dp(20)));
        TextView t = Ui.text(c, text, 15, fg());
        t.setMaxLines(3);  // a long name breaks the line instead of being cut
        t.setEllipsize(android.text.TextUtils.TruncateAt.END);
        t.setPadding(Ui.dp(16), Ui.dp(8), Ui.dp(8), Ui.dp(8));
        r.addView(t, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        r.setTag(new View[] {i, t});
        return r;
    }

    /** A picture the program draws (RGB565, little-endian, in base64); drags and taps go back to it. */
    static final class Picture extends View {
        interface Out { void send(String kind, String value); }

        private final Out out;
        private final Paint paint = new Paint(Paint.FILTER_BITMAP_FLAG);
        private final Rect dst = new Rect();
        private Bitmap bmp;
        private ByteBuffer buf;
        private float lastX, lastY, startX, startY, accX, accY;
        private long downAt, sentAt;
        private boolean moved;

        Picture(Context c, Out out) {
            super(c);
            this.out = out;
            setContentDescription(T.t("Imagem do programa"));
        }

        void set(String size, String data) {
            String[] wh = size.split("x");
            int w, h;
            try {
                w = Integer.parseInt(wh[0]);
                h = Integer.parseInt(wh[1]);
            } catch (RuntimeException e) {
                return;
            }
            if (w <= 0 || h <= 0 || w > 2048 || h > 2048) return;
            byte[] px;
            try {
                px = Base64.decode(data, Base64.DEFAULT);
            } catch (IllegalArgumentException e) {
                return;
            }
            if (px.length != w * h * 2) return;
            if (bmp == null || bmp.getWidth() != w || bmp.getHeight() != h) {
                bmp = Bitmap.createBitmap(w, h, Bitmap.Config.RGB_565);
                requestLayout();
            }
            if (buf == null || buf.capacity() != px.length) buf = ByteBuffer.allocate(px.length);
            buf.clear();
            buf.put(px);
            buf.rewind();
            bmp.copyPixelsFromBuffer(buf);
            invalidate();
        }

        @Override
        protected void onMeasure(int ws, int hs) {
            int w = MeasureSpec.getSize(ws);
            int h = bmp == null ? w * 3 / 4 : w * bmp.getHeight() / bmp.getWidth();
            setMeasuredDimension(w, h);
        }

        @Override
        protected void onDraw(Canvas cv) {
            if (bmp == null) return;
            dst.set(0, 0, getWidth(), getHeight());
            cv.drawBitmap(bmp, null, dst, paint);
        }

        @SuppressLint("ClickableViewAccessibility")
        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (bmp == null || getWidth() == 0) return false;
            float scale = (float) bmp.getWidth() / getWidth();
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    getParent().requestDisallowInterceptTouchEvent(true);  // the page does not scroll while turning
                    lastX = startX = e.getX();
                    lastY = startY = e.getY();
                    accX = accY = 0;
                    moved = false;
                    downAt = e.getEventTime();
                    return true;
                case MotionEvent.ACTION_MOVE:
                    accX += (e.getX() - lastX) * scale;
                    accY += (e.getY() - lastY) * scale;
                    lastX = e.getX();
                    lastY = e.getY();
                    if (Math.abs(e.getX() - startX) + Math.abs(e.getY() - startY) > Ui.dp(8)) moved = true;
                    if (moved && e.getEventTime() - sentAt >= 30 && (Math.abs(accX) >= 1 || Math.abs(accY) >= 1)) {
                        out.send("drag", Math.round(accX) + " " + Math.round(accY));
                        accX = accY = 0;
                        sentAt = e.getEventTime();
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                    if (!moved && e.getEventTime() - downAt < 500) {
                        performClick();
                        out.send("tap", Math.round(e.getX() * scale) + " " + Math.round(e.getY() * scale));
                    } else if (Math.abs(accX) >= 1 || Math.abs(accY) >= 1) out.send("drag", Math.round(accX) + " " + Math.round(accY));
                    return true;
                default:
                    return true;
            }
        }

        @Override
        public boolean performClick() { return super.performClick(); }
    }

    // ---------------- window ----------------

    @Override
    public boolean back() {
        if (loginDone != null) {  // Voltar leaves the login: the window closes and the app that asked hears it
            shell.close(this);
            return true;
        }
        if (shown == null || failed || shown[3].equals("1")) return false;
        shell.hideKeyboard();
        send("back", "", "");
        return true;
    }

    @Override
    public void resumed() {
        send("resume", "", "");
    }

    // ---------------- windows of the same program (tabs, for example) ----------------

    private static final int MAX_WINDOWS = 16;  // of one program; the program may keep fewer

    /** The window of this program with that number, or null: a program only reaches its own windows. */
    private Shell.Window sibling(String id) {
        long n;
        try {
            n = Long.parseLong(id);
        } catch (NumberFormatException e) {
            return null;
        }
        for (Shell.Window w : shell.windows)
            if (w.app instanceof ScriptApp && ((ScriptApp) w.app).program.equals(program) && ((ScriptApp) w.app).win == n) return w;
        return null;
    }

    private Shell.Window myWindow() {
        for (Shell.Window w : shell.windows) if (w.app == this) return w;
        return null;
    }

    /** Requests of the program that only the system can do, with its own windows. */
    private void act(String what) {
        String[] a = what.split(" ");
        switch (a[0]) {
            case "open": {  // another window of the program: "open" or "open anon"
                boolean other = a.length > 1 && a[1].equals("anon");
                if (shell.tabsOf(program, false).size() + shell.tabsOf(program, true).size() >= MAX_WINDOWS) return;
                shell.openTab(program, other);
                return;
            }
            case "focus": {  // "focus <window> [message]": the message goes to that window
                Shell.Window w = a.length > 1 ? sibling(a[1]) : null;
                if (w == null) return;
                if (w.app != this) shell.focus(w);
                if (a.length > 2) ((ScriptApp) w.app).send("message", NOWHERE, a[2]);
                return;
            }
            case "blur": {  // the field typed in is done: the keyboard closes
                shell.hideKeyboard();
                View f = page.root.findFocus();
                if (f != null) f.clearFocus();
                return;
            }
            case "auth": {  // "auth <why>": the phone confirms who uses it; the answer goes back as "auth" ok, fail or none
                String why = what.length() > 5 ? what.substring(5) : name;
                com.shield.app.hal.Biometric.confirm(c, why, T.t("Cancelar"), (st, token, msg) -> {
                    if (!closed) send("auth", NOWHERE, st == com.shield.app.hal.Biometric.Status.OK ? "ok" : st == com.shield.app.hal.Biometric.Status.NOT_ENROLLED ? "none" : "fail");
                });
                return;
            }
            case "launch": {  // "launch <app> [argument]": an installed app with a window, opened with the argument
                if (a.length < 2) return;
                String arg = what.length() > 8 + a[1].length() ? what.substring(8 + a[1].length()).trim() : null;
                shell.launchInstalled(a[1], arg == null || arg.isEmpty() ? null : arg);
                return;
            }
            case "close": {  // "close <window>", this one included
                Shell.Window w = a.length > 1 ? sibling(a[1]) : null;
                if (w != null) shell.close(w.app);
                return;
            }
            default:
        }
    }

    // ---------------- more elements ----------------

    /** Options side by side, one chosen ("choice"): text has them separated by tabs, extra the chosen one
     * (and " dark" to show it dark). Choosing sends "choice" with its number. */
    private View makeChoice(Item x) {
        LinearLayout box = new LinearLayout(c);
        box.setPadding(0, Ui.dp(4), 0, Ui.dp(4));
        return box;
    }

    private void fillChoice(Item x) {
        LinearLayout box = (LinearLayout) x.view;
        String[] opts = x.text.split("\t");
        String[] e = x.extra.trim().split(" ");
        int chosen = -1;
        try {
            chosen = Integer.parseInt(e[0]);
        } catch (NumberFormatException ignored) {
        }
        boolean darkOne = e.length > 1 && e[1].equals("dark");
        box.removeAllViews();
        for (int k = 0; k < opts.length; k++) {
            boolean on = k == chosen;
            TextView t = Ui.bold(Ui.text(c, opts[k], 14, on ? 0xFFFFFFFF : fg()));
            t.setGravity(Gravity.CENTER);
            t.setMinHeight(Ui.dp(40));
            t.setPadding(Ui.dp(14), 0, Ui.dp(14), 0);
            t.setBackground(Ui.press(Ui.round(on ? (darkOne ? 0xFF2A2A30 : Theme.accent) : Theme.button(), 20), 20, fg()));
            t.setContentDescription(opts[k].replaceAll("\\s+\\d+$", ""));  // without the number at the end
            t.setSelected(on);
            String n = String.valueOf(k);
            t.setOnClickListener(v -> send("choice", x.id, n));
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
            if (k < opts.length - 1) lp.rightMargin = Ui.dp(8);
            box.addView(t, lp);
        }
    }

    /** A square picture with its name below and an X at the top ("tile"). extra: "window:<number>" shows
     * the last picture of that window of the program; " current" marks it. Tap: "tap"; the X: "close". */
    private View makeTile(Item x) {
        LinearLayout box = Ui.column(c);
        box.setPadding(Ui.dp(6), Ui.dp(6), Ui.dp(6), Ui.dp(10));
        FrameLayout square = new FrameLayout(c) {
            @Override
            protected void onMeasure(int ws, int hs) { super.onMeasure(ws, ws); }  // as tall as it is wide
        };
        ImageView preview = new ImageView(c);
        Ui.clip(preview, 12);
        square.addView(preview, new FrameLayout.LayoutParams(-1, -1));
        ImageView close = Ui.iconButton(c, R.drawable.ic_close, "", 0xFFFFFFFF, v -> send("close", x.id, ""));
        close.setBackground(Ui.press(Ui.round(0xA0202124, 18), 18, 0xFFFFFFFF));
        close.setPadding(Ui.dp(9), Ui.dp(9), Ui.dp(9), Ui.dp(9));
        square.addView(close, new FrameLayout.LayoutParams(Ui.dp(36), Ui.dp(36), Gravity.TOP | Gravity.END) {{ topMargin = Ui.dp(6); rightMargin = Ui.dp(6); }});
        square.setOnClickListener(v -> send("tap", x.id, ""));
        box.addView(square, new LinearLayout.LayoutParams(-1, -2));
        TextView name = Ui.text(c, "", 13, fg());
        name.setSingleLine(true);
        name.setEllipsize(android.text.TextUtils.TruncateAt.END);
        name.setGravity(Gravity.CENTER);
        name.setPadding(Ui.dp(4), Ui.dp(6), Ui.dp(4), 0);
        box.addView(name, new LinearLayout.LayoutParams(-1, -2));
        box.setTag(new View[] {square, preview, close, name});
        return box;
    }

    private void fillTile(Item x) {
        View[] v = (View[]) x.view.getTag();
        FrameLayout square = (FrameLayout) v[0];
        ImageView preview = (ImageView) v[1];
        boolean current = (" " + x.extra + " ").contains(" current ");
        GradientDrawable frame = Ui.round(0xFFFFFFFF, 14);
        frame.setStroke(Ui.dp(current ? 3 : 1), current ? Theme.accent : Theme.line());
        square.setBackground(frame);
        int pad = Ui.dp(current ? 3 : 1);
        square.setPadding(pad, pad, pad, pad);
        Bitmap pic = null;
        Shell.Window w = null;
        for (String part : x.extra.split(" ")) if (part.startsWith("window:")) w = sibling(part.substring(7));
        if (w != null) pic = topSquare(w.thumb);
        if (pic != null) {
            preview.setImageBitmap(pic);
            preview.setScaleType(ImageView.ScaleType.CENTER_CROP);
            preview.setPadding(0, 0, 0, 0);
        } else {
            preview.setImageResource(w != null ? w.entry.icon : R.drawable.ic_package);
            preview.setScaleType(ImageView.ScaleType.CENTER_INSIDE);
            preview.setPadding(Ui.dp(36), Ui.dp(36), Ui.dp(36), Ui.dp(36));
        }
        square.setContentDescription(x.text);
        v[2].setContentDescription(T.t("Fechar") + ": " + x.text);
        ((TextView) v[3]).setText(x.text);
    }

    /** The top of the window, square: the preview shows the start of the page. */
    private static Bitmap topSquare(Bitmap b) {
        if (b == null || b.getWidth() == 0 || b.getHeight() == 0) return null;
        int side = Math.min(b.getWidth(), b.getHeight());
        return Bitmap.createBitmap(b, 0, 0, side, side);
    }

    /** An icon of a menu grid: a circle (black, or the accent when it is on) with the icon in white inside it. */
    static final class CircleIcon extends ImageView {
        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);

        CircleIcon(Context c) {
            super(c);
            fill.setColor(0xFF000000);
            setScaleType(ScaleType.FIT_CENTER);
            setPadding(0, Ui.dp(16), 0, Ui.dp(16));  // a 24dp icon inside a 48dp circle, in a 56dp row
            setMinimumHeight(Ui.dp(56));
            setClickable(true);
        }

        void color(int c) {
            if (fill.getColor() == c) return;
            fill.setColor(c);
            invalidate();
        }

        @Override
        protected void onMeasure(int ws, int hs) {
            super.onMeasure(ws, hs);
            setMeasuredDimension(getMeasuredWidth(), Math.max(getMeasuredHeight(), Ui.dp(56)));
        }

        @Override
        protected void onDraw(Canvas cv) {
            float r = Math.min(Ui.dp(24), Math.min(getWidth(), getHeight()) / 2f);
            cv.drawCircle(getWidth() / 2f, getHeight() / 2f, isPressed() ? r * 0.92f : r, fill);
            super.onDraw(cv);
        }

        @Override
        protected void drawableStateChanged() {
            super.drawableStateChanged();
            invalidate();  // the circle shrinks a little while pressed
        }
    }

    /** Places its children in columns of the same width, row after row ("grid"). */
    static final class Grid extends LinearLayout {
        private int cols = 2;

        Grid(Context c) {
            super(c);
            setOrientation(VERTICAL);
        }

        void columns(int n) {
            if (n == cols) return;
            cols = n;
            requestLayout();
        }

        @Override
        protected void onMeasure(int ws, int hs) {
            int w = MeasureSpec.getSize(ws), cw = w / cols, h = 0, rowH = 0;
            for (int i = 0; i < getChildCount(); i++) {
                View v = getChildAt(i);
                v.measure(MeasureSpec.makeMeasureSpec(cw, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED));
                rowH = Math.max(rowH, v.getMeasuredHeight());
                if (i % cols == cols - 1 || i == getChildCount() - 1) {
                    h += rowH;
                    rowH = 0;
                }
            }
            setMeasuredDimension(w, h + getPaddingTop() + getPaddingBottom());
        }

        @Override
        protected void onLayout(boolean changed, int l, int t, int r, int b) {
            int cw = (r - l) / cols, y = getPaddingTop(), rowH = 0;
            for (int i = 0; i < getChildCount(); i++) {
                View v = getChildAt(i);
                int x = (i % cols) * cw;
                v.layout(x, y, x + v.getMeasuredWidth(), y + v.getMeasuredHeight());
                rowH = Math.max(rowH, v.getMeasuredHeight());
                if (i % cols == cols - 1) {
                    y += rowH;
                    rowH = 0;
                }
            }
        }
    }

    /** A rounded square with a number ("count"), like the tab button of browsers. */
    static final class CountButton extends View {
        private final Paint line = new Paint(Paint.ANTI_ALIAS_FLAG), digits = new Paint(Paint.ANTI_ALIAS_FLAG);
        private int n = 1;

        CountButton(Context c, int color) {
            super(c);
            line.setStyle(Paint.Style.STROKE);
            line.setStrokeWidth(Ui.dp(2));
            digits.setTextAlign(Paint.Align.CENTER);
            digits.setTextSize(Ui.dp(12));
            digits.setFakeBoldText(true);
            color(color);
            setBackground(Ui.press(null, 24, color));
            setClickable(true);
        }

        void color(int c) {
            line.setColor(c);
            digits.setColor(c);
            invalidate();
        }

        void count(int k) {
            if (k == n) return;
            n = k;
            invalidate();
        }

        @Override
        protected void onDraw(Canvas cv) {
            float s = Ui.dp(20), x = (getWidth() - s) / 2f, y = (getHeight() - s) / 2f;
            cv.drawRoundRect(x, y, x + s, y + s, Ui.dp(4), Ui.dp(4), line);
            String t = n > 99 ? "99+" : String.valueOf(Math.max(n, 0));
            cv.drawText(t, getWidth() / 2f, y + s / 2f - (digits.descent() + digits.ascent()) / 2f, digits);
        }
    }

    @Override
    public void paused() {
        send("pause", "", "");
        if (loginDone != null && !closed) page.root.post(() -> {  // the login is not left open behind the others
            if (!closed) shell.close(this);
        });
    }

    @Override
    public void closed() {
        closed = true;
        unskinned(() -> shell.pin(this, null, null, -1));
        if (win != 0) Session.call(null, "win_close", win);
        if (loginDone != null) {
            java.util.function.Consumer<String> done = loginDone;
            loginDone = null;
            String file = shell.home() + "/.cache/veu-login-" + win;
            if (win == 0) done.accept(null);
            else Session.call(r -> Session.call(x -> {
                String to = r.ok() ? r.text().trim() : "";
                done.accept(to.startsWith(loginBack) ? to : null);
            }, "run", "", "rm", "-f", "--", file), "read", file);
        }
    }
}
