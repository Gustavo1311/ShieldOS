package com.shield.app.ui;

import android.app.Activity;
import android.content.Context;
import android.content.pm.ActivityInfo;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Rect;
import android.media.AudioManager;
import android.os.Build;
import android.os.ParcelFileDescriptor;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PixelCopy;
import android.graphics.drawable.GradientDrawable;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.hal.Hal;
import com.shield.app.ui.apps.reserve.InstallerApp;
import com.shield.app.ui.apps.reserve.SettingsApp;

import java.io.IOException;
import java.io.OutputStream;
import com.shield.app.host.Desk;
import com.shield.app.host.Picked;
import com.shield.app.host.Platform;

import java.util.ArrayList;
import java.util.Date;
import java.util.List;
import java.util.Map;
import java.util.function.Consumer;
import java.util.function.Function;

/** Shield OS graphical environment: windows, top bar, overview and lock. */
public final class Shell extends FrameLayout implements Desk {

    public static final class Entry {
        public final String id, name, command;
        public final int icon, color, order;
        public String iconName;  // icon of the system by name (a package may bring one the APK does not have)
        public boolean hidden;
        public String pkg;  // owner package, when it can be uninstalled
        String module;      // part of the system loaded at startup (Modules), or null
        boolean part;       // part of the system: cannot be removed (/etc/spi/required)
        boolean opens = true;
        final Function<Shell, ShellApp> make;
        Function<Shell, ShellApp> reserve;  // the copy inside the APK, when the package cannot be loaded

        Entry(String id, String name, int icon, int color, Function<Shell, ShellApp> make, String command, int order) {
            this.id = id;
            this.name = name;
            this.icon = icon;
            this.color = color;
            this.make = make;
            this.command = command;
            this.order = order;
        }
    }

    public static final class Window {
        public Entry entry;
        ShellApp app;
        public Bitmap thumb;
        Window from;  // app that opened this one; null if it was the home screen or the menu
        int mode = Modules.HOME;
    }

    public final Platform platform;
    private SideButtons side;  // the buttons of the side of the phone: above everything, always
    public final List<Entry> entries = new ArrayList<>();
    public final List<Window> windows = new ArrayList<>();
    private final List<Window> recent = new ArrayList<>();  // last used at the end, for Alt+Tab
    /** Where the window on the screen is. */
    public final FrameLayout windowHost;
    Window current;
    /** The last window that was on the screen. */
    public Window last;
    private ShellApp active;  // whoever is on the screen, unlocked and in the foreground
    private boolean away, full, wideVideo;
    boolean loggedIn;
    private boolean ready;  // the data of the account has been read (after moving it to /data)
    private String user = "";
    // parts of the system that come in packages; when one does not open, the simple one of the APK
    private Modules.Home desk;
    private Modules.Security security;
    private Modules.Touch touch;
    private Modules.Notify notify;
    private Modules.Update update;
    private Modules.Usb usb;
    private Modules.Background mail;
    private final java.util.Set<String> base = new java.util.HashSet<>(), required = new java.util.HashSet<>(), made = new java.util.HashSet<>();
    private final SafeHome safeHome;
    private final List<String> broken = new ArrayList<>();  // "package: reason"
    private boolean modulesLoaded;
    private final FrameLayout bar;
    private final TextView clock, battery;
    private final LinearLayout indicators;
    private final java.util.Set<String> usbDevices = new java.util.HashSet<>(), usbDrives = new java.util.HashSet<>();
    private final View handle;
    private final List<View> overlays = new ArrayList<>();
    private final java.util.Set<View> fixed = new java.util.HashSet<>();  // overlays that only their button closes
    private Modules.Lock lock;
    private BootScreen boot;
    private Bitmap wall;
    private int barHeight;
    private boolean resetAsked, administrator;
    private static String nextUser;  // account chosen before the screen is recreated
    private String notice;

    public Shell(Context c, Platform p) {
        super(c);
        platform = p;
        setWillNotDraw(false);
        setFocusableInTouchMode(true);
        setDefaultFocusHighlightEnabled(false);  // otherwise a physical keyboard lightens the whole screen
        barHeight = Ui.dp(36);
        baseEntries();

        desk = safeHome = new SafeHome(this);
        addView(desk.view());
        windowHost = new FrameLayout(c);
        windowHost.setVisibility(GONE);
        addView(windowHost);

        bar = new FrameLayout(c);
        clock = Ui.bold(Ui.text(c, "", 14, Color.WHITE));
        clock.setGravity(Gravity.CENTER);
        bar.addView(clock, new LayoutParams(-2, -1, Gravity.CENTER));
        indicators = new LinearLayout(c);
        indicators.setGravity(Gravity.CENTER_VERTICAL);
        battery = Ui.bold(Ui.text(c, "", 13, Color.WHITE));
        bar.addView(indicators, new LayoutParams(-2, -1, Gravity.END));
        bar.setPadding(Ui.dp(16), 0, Ui.dp(16), 0);
        // gestures come from shield-touchscreen; without it, a tap opens the panel
        bar.setOnTouchListener((v, e) -> touch != null && touch.bar(v, e));
        bar.setOnClickListener(v -> {
            if (lock == null && boot == null) quickSettings();
        });
        addView(bar);

        handle = new FrameLayout(c);
        View pill = new View(c);
        pill.setBackground(Ui.round(0xCCFFFFFF, 3));
        ((FrameLayout) handle).addView(pill, new LayoutParams(Ui.dp(110), Ui.dp(5), Gravity.CENTER));
        handle.setOnClickListener(v -> showOverview());
        handle.setOnTouchListener((v, e) -> touch != null && touch.handle(v, e));
        addView(handle);
        side = new SideButtons(this);
        addView(side, new LayoutParams(-1, -1));
        place();
        tick();
        orient();
        sense();
        brighten();
    }

    private void baseEntries() {
        entries.clear();
        // without these there would be no way to reinstall the others (Settings > Apps): the APK keeps a copy of
        // them, replaced by the packages app-settings and app-installer once they are installed
        entries.add(new Entry("settings", T.t("Configurações"), R.drawable.ic_settings, 0xFF6F8396, SettingsApp::new, null, 4));
        Entry installer = new Entry("installer", T.t("Instalador"), R.drawable.ic_package, 0xFF26A269, InstallerApp::new, null, 4);
        installer.hidden = true;
        entries.add(installer);
    }

    /** The copy in the APK of an app that also comes in a package (Settings, Installer). */
    private static Function<Shell, ShellApp> reserveOf(String id) {
        return id.equals("settings") ? SettingsApp::new : id.equals("installer") ? InstallerApp::new : null;
    }

    /** Builds the grid with what is installed: apps with a window and package commands. */
    public void refreshApps() { refreshApps(null); }

    /** Safe mode (Shield Boot, /boot/modo): only what came with the system shows up and opens, until restarting. */
    private boolean safeMode;
    private final java.util.Set<String> shipped = new java.util.HashSet<>();  // /etc/spi/preinstall and required

    public boolean safeMode() { return safeMode; }

    public void refreshApps(Runnable then) {
        // redone here because the language may have changed
        bar.setContentDescription(T.t("Barra superior"));
        handle.setContentDescription(T.t("Visão geral"));
        loadBase(() -> Session.call(apps -> Session.call(cmds -> Session.call(need -> Session.call(pre -> Session.call(mode -> Session.call(gone -> {
            required.clear();
            for (String l : need.text().split("\n")) if (!l.trim().isEmpty() && !l.trim().startsWith("#")) required.add(l.trim());
            shipped.clear();
            shipped.addAll(required);
            for (String l : pre.text().split("\n")) if (!l.trim().isEmpty() && !l.trim().startsWith("#")) shipped.add(l.trim());
            // packages that left the system (the Video app): spi preinstall removes them at boot, but the first start
            // after an update still runs the spi of the kernel that was installed, which does not know the list
            java.util.Set<String> retired = new java.util.HashSet<>();
            if (gone.ok()) for (String l : gone.text().split("\n")) if (!l.trim().isEmpty() && !l.trim().startsWith("#")) retired.add(l.trim());
            boolean wasSafe = safeMode;
            safeMode = mode.ok() && mode.text().trim().equals("seguranca");
            if (safeMode && !wasSafe) pinSystem(T.t("Modo de segurança: só o que veio com o sistema. Reinicie para sair."));
            baseEntries();
            for (String[] x : apps.rows(2)) {
                Function<Shell, ShellApp> reserve = reserveOf(x[0]);
                if (reserve != null) entries.remove(find(entries, x[0]));  // the package replaces the copy of the APK
                Map<String, String> d = AppLoader.parse(x[1]);
                int icon = getResources().getIdentifier("ic_" + d.get("icon"), "drawable", getContext().getPackageName());
                String iconName = d.get("icon");
                String name = d.get(T.lang().equals("en") && d.containsKey("name.en") ? "name.en" : "name");
                Entry a = new Entry(x[0], name == null ? x[0] : name, icon != 0 ? icon : R.drawable.ic_package,
                        0xFF000000 | AppLoader.number(d.get("color"), 16, 0x6F8396), "program".equals(d.get("type")) ? s -> new ScriptApp(s, x[0], name) : null, null, AppLoader.number(d.get("order"), 10, 50));
                a.iconName = iconName;
                a.reserve = reserve;
                a.pkg = d.containsKey("package") ? d.get("package") : x[0].startsWith("shield-") ? x[0] : "app-" + x[0];
                a.module = d.get("module");
                a.part = required.contains(a.pkg);
                // a part of the system with a module stays out of the menu; an app with one ("hidden=no") shows up
                a.hidden = "yes".equals(d.get("hidden")) || (a.module != null && !"no".equals(d.get("hidden")));
                a.opens = d.containsKey("class") || a.make != null;
                if (safeMode && !shipped.contains(a.pkg)) continue;  // installed by the person: not in safe mode
                if (retired.contains(a.pkg)) continue;  // left the system: goes away at the next start
                entries.add(a);
            }
            for (String[] x : cmds.rows(3)) {
                if (safeMode && !shipped.contains(x[2])) continue;
                Entry a = new Entry("cmd:" + x[0], x[0], R.drawable.ic_terminal, 0xFF2190A4, null, x[1], 100);
                a.pkg = x[2];
                a.hidden = true;  // command-line tools only show up in the Terminal
                entries.add(a);
            }
            entries.sort((p, q) -> p.order != q.order ? p.order - q.order : p.name.compareToIgnoreCase(q.name));
            desk.rebuild();
            if (then != null) then.run();
        }, "read", "/etc/spi/retired"), "read", "/boot/modo"), "read", "/etc/spi/preinstall"), "read", "/etc/spi/required"), "commands"), "apps"));
    }

    /** Opens a program that is still being made ("shield-tools run"), replacing its previous window. */
    public void openProgram(String path) {
        if (!loggedIn || lock != null) return;
        String name = path.replaceFirst("/build/run$", "");
        String title = name.substring(name.lastIndexOf('/') + 1);
        closeThen("run:" + path, () -> launch(new Entry("run:" + path, title, R.drawable.ic_package, 0xFF6F8396, s -> new ScriptApp(s, path, title), null, 100), null));
    }

    public Entry entry(String id) {
        for (Entry e : entries) if (e.id.equals(id)) return e;
        return null;
    }

    /** Opens what a package installed; false if it has nothing to open. */
    public boolean openPackage(String pkg) {
        for (Entry e : entries) if (pkg.equals(e.pkg)) {
            launch(e, null);
            return true;
        }
        return false;
    }

    /**
     * Apps with a window and parts of the system, for Settings: id, name, owner package (empty when it is
     * part of Shield App), "1" for a part of the system and "1" when it has something to open.
     */
    public List<String[]> windowApps() {
        List<String[]> out = new ArrayList<>();
        for (Entry e : entries)
            if (e.command == null && (!e.hidden || e.part))
                out.add(new String[] {e.id, e.name, e.pkg == null ? "" : e.pkg, e.part ? "1" : "", e.opens ? "1" : ""});
        out.sort((a, b) -> a[1].compareToIgnoreCase(b[1]));
        return out;
    }

    /** Part of the system that cannot be removed (/etc/spi/required). */
    public boolean required(String pkg) { return required.contains(pkg); }

    public android.graphics.drawable.Drawable appIcon(String id) {
        Entry e = find(entries, id);
        return e == null ? null : new AppIcon(getContext(), e, e.color);
    }

    private static Entry find(List<Entry> in, String id) {
        for (Entry e : in) if (e.id.equals(id)) return e;
        return null;
    }

    /** Asks, closes the open window and removes the package. */
    public void uninstall(String pkg, String name, Runnable done) {
        dialog(T.t("Remover %s?", name), T.t("Seus arquivos não são apagados."), null)
                .button(T.t("Remover"), Ui.DESTRUCTIVE, () -> Session.call(f -> {
                    // what came with the system always asks for the password
                    boolean factory = ("\n" + f.text() + "\n").contains("\n" + pkg + "\n");
                    Session.Callback end = r -> {
                        if (r.ok()) toast(T.t("Programa removido"));
                        else if (r.status != Session.EACCES) toast(r.error());
                        refreshApps();
                        if (done != null) done.run();
                    };
                    closeThen(pkg.startsWith("app-") ? pkg.substring(4) : pkg, () -> {
                        if (factory) admin(T.t("Este programa faz parte do sistema."), true, "", end, "spi", "remove", pkg);
                        else spi(T.t("Para remover o programa."), end, "remove", pkg);
                    });
                }, "read", "/etc/spi/preinstall"))
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    /** Missing app: offers to install the one that came with the system. */
    private void offerInstall(String id, Object arg) {
        Session.call(r -> {
            for (String[] x : r.rows(9)) {
                if (!(x[0].equals("app-" + id) || x[0].equals(id)) || x[7].equals("installed")) continue;
                dialog(T.t("Instalar %s?", x[5]), T.t("Este aplicativo é necessário e não está instalado."), null)
                        .button(T.t("Instalar"), Ui.SUGGESTED, () -> spi(T.t("Para instalar o aplicativo."), q -> {
                            if (!q.ok()) {
                                if (q.status != Session.EACCES) toast(q.error());
                                return;
                            }
                            refreshApps(() -> launch(id, arg));
                        }, "install", x[0]))
                        .button(T.t("Cancelar"), Ui.FLAT, null);
                return;
            }
            toast(T.t("Este aplicativo não está instalado"));
        }, "packages");
    }

    // ---------------- layout ----------------

    private void place() {
        LayoutParams main = new LayoutParams(-1, -1);
        main.topMargin = full ? 0 : barHeight;
        main.bottomMargin = handle.getVisibility() == VISIBLE ? Ui.dp(26) : 0;
        desk.view().setLayoutParams(main);
        windowHost.setLayoutParams(new LayoutParams(main));
        bar.setLayoutParams(new LayoutParams(-1, barHeight, Gravity.TOP));
        handle.setLayoutParams(new LayoutParams(-1, Ui.dp(26), Gravity.BOTTOM));
    }

    @Override
    public WindowInsets onApplyWindowInsets(WindowInsets in) {
        int l, r, b, top = 0;
        boolean ime;
        if (Build.VERSION.SDK_INT >= 30) {
            android.graphics.Insets s = in.getInsets(WindowInsets.Type.navigationBars() | WindowInsets.Type.displayCutout() | WindowInsets.Type.ime());
            l = s.left;
            r = s.right;
            b = s.bottom;
            ime = in.isVisible(WindowInsets.Type.ime());
        } else {
            l = in.getSystemWindowInsetLeft();
            r = in.getSystemWindowInsetRight();
            b = in.getSystemWindowInsetBottom();
            ime = b > Ui.dp(120);
        }
        typing = ime;
        // tests only: the debug app started with "cutout=center" pretends a camera hole in the middle
        boolean centered = (getContext().getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0
                && getContext() instanceof android.app.Activity && "center".equals(((android.app.Activity) getContext()).getIntent().getStringExtra("cutout"));
        if (Build.VERSION.SDK_INT >= 28) {
            DisplayCutout cut = in.getDisplayCutout();
            // some phones only tell the hole through the display
            if (cut == null && Build.VERSION.SDK_INT >= 29 && getContext() instanceof android.app.Activity)
                cut = ((android.app.Activity) getContext()).getWindowManager().getDefaultDisplay().getCutout();
            if (cut != null) {
                top = cut.getSafeInsetTop();
                int mid = getResources().getDisplayMetrics().widthPixels / 2;
                // half the clock and a margin; punch-hole cameras often start a few pixels below the edge
                int half = Math.max(clock.getWidth(), Ui.dp(64)) / 2 + Ui.dp(8);
                int reach = Math.max(Math.max(top, barHeight), Ui.dp(36));
                for (Rect q : cut.getBoundingRects())
                    if (q.top < reach && q.left < mid + half && q.right > mid - half) centered = true;
            }
        }
        if (full && !ime) l = r = b = 0;
        setPadding(l, 0, r, b);
        barHeight = Math.max(Ui.dp(36), top);
        // camera hole in the middle: the clock moves to the left
        clock.setLayoutParams(new LayoutParams(-2, -1, centered ? Gravity.START : Gravity.CENTER));
        handle.setVisibility(ime || full || lock != null || boot != null ? GONE : VISIBLE);
        place();
        return in;
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        super.onSizeChanged(w, h, ow, oh);
        showClock();
        if (w > 0 && h > 0 && w != ow) wall = Wallpaper.render(Theme.wallpaper, w, Math.max(h, getResources().getDisplayMetrics().heightPixels));
    }

    @Override
    protected void onDraw(Canvas c) {
        if (wall != null) c.drawBitmap(wall, null, new Rect(0, 0, getWidth(), Math.max(getHeight(), wall.getHeight() * 2)), null);
        if (boot != null) c.drawColor(Theme.window());
        else c.drawColor(current != null && lock == null ? 0xFF000000 : 0x38000000);
    }

    /** Applies theme, color and wallpaper to everything that is open. */
    public void restyle() {
        Theme.save();
        keepSettingsForBackup();
        wall = Wallpaper.render(Theme.wallpaper, getWidth(), Math.max(getHeight(), getResources().getDisplayMetrics().heightPixels));
        for (Window w : windows) w.app.restyle();
        refreshApps();
        invalidate();
    }

    /** The small clock of the bar: never on the lock screen, nor with the screen lying on its side. */
    private void showClock() {
        clock.setVisibility(lock == null && boot == null && getWidth() <= getHeight() ? VISIBLE : GONE);
    }

    private final Runnable ticker = this::tick;

    private void tick() {
        clock.setText(T.time(getContext()).format(new Date()));
        if (lock != null) lock.tick();
        if (desk != null) desk.tick();
        if (loggedIn && ready) {
            if (notify != null) notify.tick();
            if (update != null) update.tick();
            if (mail != null) mail.tick();
        }
        int[] b = Hal.battery();
        battery.setText(b == null ? "" : b[0] + "%" + (b[1] == 1 ? " ⚡" : ""));
        removeCallbacks(ticker);
        postDelayed(ticker, 60000 - System.currentTimeMillis() % 60000 + 50);
    }

    /** The time zone or the format of the hours changed: redraws the clocks now. */
    public void clockChanged() { tick(); }

    /** Shows in the bar what is exposed: location on and vault open. */
    public void refreshStatus() {
        Session.call(p -> Session.call(v -> {
            indicators.removeAllViews();
            List<String[]> vs = v.rows(2);
            if (p.text().contains("location=on")) addIndicator(R.drawable.ic_location, T.t("Localização ligada"));
            if (!vs.isEmpty() && vs.get(0)[1].equals("1")) addIndicator(R.drawable.ic_unlock, T.t("Cofre aberto"));
            int u = usbCount();
            if (u > 0) {
                View plug = Ui.icon(getContext(), R.drawable.ic_usb, barText, 16);
                plug.setContentDescription(u == 1 ? T.t("USB: 1 dispositivo") : T.t("USB: %s dispositivos", u));
                ((LinearLayout.LayoutParams) plug.getLayoutParams()).rightMargin = Ui.dp(8);
                plug.setOnClickListener(x -> {
                    if (lock == null && boot == null) launch("shield-usb", null);
                });
                indicators.addView(plug);
            }
            int n = notify != null && ready ? notify.count() : 0;
            if (n > 0) {
                View bell = Ui.icon(getContext(), R.drawable.ic_bell, barText, 16);
                bell.setContentDescription(T.t("Notificações: %s", n));
                indicators.addView(bell);
                TextView count = Ui.bold(Ui.text(getContext(), String.valueOf(n), 12, barText));
                count.setPadding(Ui.dp(2), 0, Ui.dp(8), 0);
                count.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
                indicators.addView(count);
            }
            indicators.addView(battery);
        }, "vault"), "read", "/sys/kernel/privacy");
    }

    private void addIndicator(int icon, String desc) {
        View i = Ui.icon(getContext(), icon, 0xFFFFA348, 16);
        i.setContentDescription(desc);
        ((LinearLayout.LayoutParams) i.getLayoutParams()).rightMargin = Ui.dp(8);
        indicators.addView(i);
    }

    // ---------------- startup, lock and session ----------------

    private BootScreen bootScreen() {
        if (boot == null) {
            boot = new BootScreen(this);
            addView(boot, new LayoutParams(-1, -1));
            invalidate();
        }
        return boot;
    }

    public void bootProgress(String text, int pct) { bootScreen().progress(text, pct); }

    public void bootLanguage(Runnable next) { bootScreen().language(next); }

    public void bootError(String text, Runnable retry) { bootScreen().error(text, retry); }

    @Override public void bootLoader(String[] lines, Runnable held) { bootScreen().loader(lines, held); }

    @Override public void bootMenu(Consumer<String> chosen) { bootScreen().bootMenu(chosen); }

    @Override public void bootReset() { confirmReset(); }

    /** Whatever comes over the screen (start, lock screen, panels, dialogs) stays under the side buttons. */
    @Override
    public void onViewAdded(View child) {
        super.onViewAdded(child);
        if (side != null && child != side) post(() -> {
            if (side.getParent() == this && indexOfChild(side) != getChildCount() - 1) side.bringToFront();
        });
    }

    /** The test: "abrir" shows the side buttons; "forcar" holds volume + and − together; "soltar" lets go. */
    @Override
    public void sideTest(String what) {
        if (what.equals("abrir")) side.show();
        else side.holdBoth(what.equals("forcar"));
    }

    @Override public void bootRecovery(String why, Consumer<String> chosen) { bootScreen().recovery(chosen, why); }

    /** Restarts now ("recuperacao": into the recovery of Shield Boot; "": forced). An older app does not know it. */
    void restartTo(String what) {
        try {
            platform.restartTo(what);
        } catch (LinkageError e) {
            if (what.isEmpty() || what.equals("recuperacao")) com.shield.app.ShieldNative.shutdown(com.shield.app.ShieldNative.POWER_REBOOT);
        }
    }

    /** The start worked (lock screen or account creation): tells the app, which stops counting it as failed. */
    void bootReached() {
        try {
            platform.bootReached();
        } catch (LinkageError ignored) {
        }
    }

    /** The start screen goes away fading, over what comes after it. */
    private void dropBoot() {
        BootScreen b = boot;
        boot = null;
        if (b == null) return;
        b.bringToFront();
        b.animate().alpha(0).setStartDelay(b.left()).setDuration(300).withEndAction(() -> removeView(b)).start();
    }

    /** Public key that signs the apps with a window. */
    public void appKey(String k) { AppLoader.key = k; }

    /** Notice shown after the first unlock. */
    public void notice(String s) { notice = s; }

    /** Kernel running: waits for the services and decides between creating an account and locking. */
    public void booted() {
        if (lock == null && !loggedIn && (boot == null || !boot.animating())) bootScreen().animation(false);  // until the lock screen
        Session.call(r -> {
            String[] f = r.text().split("\0");
            if (!f[0].equals("1")) postDelayed(this::booted, 300);
            else loadBase(() -> loadModules(() -> {
                bootReached();
                if (f.length < 2) bootScreen().setup();
                else {
                    showLock(nextUser != null && java.util.Arrays.asList(f).subList(1, f.length).contains(nextUser) ? nextUser : f[1]);
                    nextUser = null;
                }
            }));
        }, "state");
    }

    /** Translations and icons of the system (package shield-base): over the copies of the APK. Read again when
     * packages change, so a package that brings texts or icons works without a new app. */
    void loadBase(Runnable then) {
        Session.call(t -> Session.call(i -> {
            if (t.ok()) T.system(t.text());
            Icons.load(i);
            if (then != null) then.run();
        }, "base", "icons"), "base", "i18n");
    }

    // ---------------- parts of the system ----------------

    /** Lock screen, gestures and home screen, in this order. What does not open stays with the version of the APK. */
    private void loadModules(Runnable then) {
        if (modulesLoaded) {
            then.run();
            return;
        }
        modulesLoaded = true;
        broken.clear();
        String[] why = new String[1];
        AppLoader.module(this, Modules.SECURITY, Modules.Security.class, why, s -> {
            security = (Modules.Security) s;
            if (s == null) fail(Modules.SECURITY, why[0]);
            AppLoader.module(this, Modules.TOUCH, Modules.Touch.class, why, t -> {
                touch = (Modules.Touch) t;
                if (t == null) fail(Modules.TOUCH, why[0]);
                AppLoader.module(this, Modules.UI, Modules.Home.class, why, h -> {
                    if (h == null) fail(Modules.UI, why[0]);
                    useDesk(h != null ? (Modules.Home) h : safeHome);
                    AppLoader.module(this, Modules.NOTIFY, Modules.Notify.class, why, n -> {
                        notify = (Modules.Notify) n;
                        if (n == null) fail(Modules.NOTIFY, why[0]);
                        else if (systemPin != null) notify.pin("system", systemPin, -1);
                        AppLoader.module(this, Modules.UPDATE, Modules.Update.class, why, u -> {
                            update = (Modules.Update) u;
                            if (u == null) fail(Modules.UPDATE, why[0]);
                            AppLoader.module(this, Modules.USB, Modules.Usb.class, why, k -> {
                                usb = (Modules.Usb) k;
                                if (k == null) fail(Modules.USB, why[0]);
                                // optional: the Email app may have been removed, which is not a fault
                                AppLoader.module(this, Modules.MAIL, Modules.Background.class, new String[1], m -> {
                                    mail = (Modules.Background) m;
                                    if (ready) {  // reinstalled with the account open
                                        if (notify != null) notify.loggedIn();
                                        if (update != null) update.loggedIn();
                                        if (usb != null) usb.loggedIn();
                                        if (mail != null) mail.loggedIn();
                                    }
                                    then.run();
                                });
                            });
                        });
                    });
                });
            });
        });
    }

    private void fail(String pkg, String why) {
        for (String b : broken) if (b.startsWith(pkg + ":")) return;
        broken.add(pkg + ": " + why);
        safeHome.broken(broken);
    }

    private void useDesk(Modules.Home h) {
        if (h == desk) return;
        View old = desk.view();
        int at = indexOfChild(old);
        removeView(old);
        desk = h;
        addView(h.view(), Math.max(0, at));
        h.view().setVisibility(old.getVisibility());
        place();
        if (loggedIn) {
            h.loggedIn();
            h.show(Modules.HOME);
        }
    }

    /** Parts of the system that did not open: "package: reason". */
    public List<String> broken() { return new ArrayList<>(broken); }

    private void offerRepair() {
        StringBuilder b = new StringBuilder();
        for (String x : broken) b.append(x).append('\n');
        dialog(T.t("Parte do sistema com problema"), T.t("Não abriu, e o sistema está usando a versão simples:\n%s", b.toString().trim()), null)
                .button(T.t("Reinstalar"), Ui.SUGGESTED, this::repair)
                .button(T.t("Agora não"), Ui.FLAT, null);
    }

    /** Installs again the parts of the system that did not open and loads them, without leaving the account. */
    public void repair() {
        List<String> pkgs = new ArrayList<>();
        for (String b : broken) pkgs.add(b.substring(0, b.indexOf(':')));
        repair(pkgs, 0);
    }

    private void repair(List<String> pkgs, int i) {
        if (i == pkgs.size()) {
            modulesLoaded = false;
            loadModules(() -> {
                refreshApps();
                toast(broken.isEmpty() ? T.t("Sistema reparado") : T.t("Ainda com problema: %s", broken.get(0)));
            });
            return;
        }
        toast(T.t("Reinstalando %s…", pkgs.get(i)));
        spi(T.t("Para reinstalar uma parte do sistema."), r -> {
            if (!r.ok() && r.status != Session.EACCES) toast(r.error());
            repair(pkgs, i + 1);
        }, "install", "--reinstall", pkgs.get(i));
    }

    // ---------------- notifications and data ----------------

    /** Notification of Shield OS (shield-notify). app: id of the app opened by a tap, with arg. */
    public void notify(String app, String title, String text, String arg) {
        if (notify != null) notify.post(app, title, text, arg);
        else toast(text == null || text.isEmpty() ? title : title + "\n" + text);
    }

    private final Map<ShellApp, String[]> pins = new java.util.LinkedHashMap<>();  // window: app and text, the newest last

    /** A notification that stays while a window of the app wants it (text null: no longer); percent: how far it is
     * (0 to 100), or -1. */
    public void pin(ShellApp from, String app, String text, int percent) {
        if (app != null && app.indexOf('#') > 0) app = app.substring(0, app.indexOf('#'));  // a tab: "sxweb#3"
        String[] was = pins.get(from);
        String pct = String.valueOf(percent);
        if (was == null ? text == null : was[1].equals(text) && was[2].equals(pct)) return;
        pins.remove(from);
        if (text != null) pins.put(from, new String[] {app, text, pct});
        String now = null, id = text == null ? was[0] : app;
        int nowPct = -1;
        for (String[] p : pins.values())
            if (p[0].equals(id)) {
                now = p[1];
                nowPct = Integer.parseInt(p[2]);
            }
        if (notify != null) notify.pin(id, now, nowPct);
    }

    /** A notification of the system itself that stays until it is given null (the safe mode). */
    private String systemPin;  // kept for a notification module loaded later

    public void pinSystem(String text) {
        systemPin = text;
        if (notify != null) notify.pin("system", text, -1);
    }

    /** The notification that stays while the updates install (text null: done). */
    public void pinUpdate(String text, int percent) {
        if (notify != null) notify.pin("update-center", text, percent);
    }

    /** Notification at a time, while Shield App is open; what came due with it closed shows up when it opens. */
    public void remind(String id, long when, String title, String text, String app, String arg, String repeat) {
        if (notify != null) notify.schedule(id, when, title, text, app, arg, repeat);
    }

    public void forget(String id) {
        if (notify != null) notify.cancel(id);
    }

    /** The parts of the system for notifications and updates, or null when they did not open. */
    public Modules.Notify notifier() { return notify; }

    public Modules.Update updater() { return update; }

    /** For the Monitor: each open window, about how many bytes it keeps in the process of Shield App (≈):
     * {name, icon of the entry, bytes, "1" when the program itself said its part}. */
    public List<Object[]> memoryByWindow() {
        List<Object[]> out = new ArrayList<>();
        for (Window w : windows) {
            long n = w.thumb == null || w.thumb.isRecycled() ? 0 : w.thumb.getAllocationByteCount();
            boolean said = false;
            String name = w.entry.name;
            if (w.app != null) {
                n += w.app.memory();
                if (w.app instanceof ScriptApp) {
                    ScriptApp s = (ScriptApp) w.app;
                    said = s.memoryKnown();
                    if (!s.caption().isEmpty() && !s.caption().equals(name)) name += " · " + s.caption();
                }
            }
            out.add(new Object[] {name, w.entry, n, said});
        }
        return out;
    }

    // ---------------- Desk: what the Activity asks ----------------

    @Override
    public View view() { return this; }

    @Override
    public void close() { removeCallbacks(ticker); }

    @Override
    public void pretendUpdate(int build, String news) {
        if (update != null) update.pretend(build, news);
    }

    public Modules.Usb usbWatch() { return usb; }

    /** From Android: a USB device came or went. Only noticed with the account open. */
    public void usbChanged(boolean attached, String[] device) {
        String key = device[0] + "|" + device[3];
        boolean changed = attached ? usbDevices.add(key) : usbDevices.remove(key);
        if (changed) refreshStatus();
        if (usb != null && loggedIn && ready) usb.changed(attached, device);
    }

    /** From Android: a removable drive was mounted or taken away. */
    public void driveChanged(boolean on, String name) {
        boolean changed = on ? usbDrives.add(name) : usbDrives.remove(name);
        if (changed) refreshStatus();
        if (usb != null && loggedIn && ready) usb.drive(on, name);
    }

    /** What is plugged in now, for the icon in the bar: read again from Android. */
    private void usbScan() {
        usbDevices.clear();
        usbDrives.clear();
        try {
            for (String[] d : com.shield.app.hal.Usb.devices(getContext())) usbDevices.add(d[0] + "|" + d[3]);
            for (String[] v : com.shield.app.hal.Usb.volumes(getContext())) usbDrives.add(v[1]);
        } catch (RuntimeException ignored) {
            // without USB host the lists stay empty
        }
    }

    /** How many USB devices are connected now (a pen drive is both a device and a drive, so the larger list counts). */
    public int usbCount() { return Math.max(usbDevices.size(), usbDrives.size()); }

    /** Strip at the top for a few seconds; a tap runs tap. */
    public void banner(String title, String text, Runnable tap) { banner(title, text, -1, 5000, tap); }

    private final List<Banner> banners = new ArrayList<>();
    private FrameLayout panel;  // the quick settings, while open: no banner over it

    /** A notification at the top of the screen for a few seconds, as on phones: its text and how far it is can change
     * while it is there; swiped up, or when the panel opens, it goes away (the notification stays in the panel). */
    public final class Banner {
        private final LinearLayout box;
        private final TextView title, text;
        private final android.widget.ProgressBar bar;
        private final Runnable fade;
        private boolean gone;

        private Banner(String t, String x, int pct, Runnable tap) {
            Context c = getContext();
            boolean light = !Theme.dark;
            int fg = light ? 0xFF000000 : Color.WHITE;
            box = Ui.column(c);
            box.setBackground(Ui.press(Ui.round(light ? 0xFAFFFFFF : 0xF02E2E32, 18), 18, fg));
            box.setElevation(Ui.dp(10));
            box.setPadding(Ui.dp(16), Ui.dp(10), Ui.dp(16), Ui.dp(12));
            title = Ui.bold(Ui.text(c, "", 15, fg));
            box.addView(title, Ui.wide(0));
            text = Ui.text(c, "", 14, light ? 0x99000000 : 0xCCFFFFFF);
            box.addView(text, Ui.wide(2));
            bar = new android.widget.ProgressBar(c, null, android.R.attr.progressBarStyleHorizontal);
            bar.setMax(100);
            bar.setProgressTintList(android.content.res.ColorStateList.valueOf(Theme.accent));
            bar.setProgressBackgroundTintList(android.content.res.ColorStateList.valueOf(light ? 0x22000000 : 0x33FFFFFF));
            box.addView(bar, new LinearLayout.LayoutParams(-1, Ui.dp(6)) {{ topMargin = Ui.dp(8); }});
            set(t, x, pct);
            box.setOnClickListener(v -> {
                close();
                if (tap != null) tap.run();
            });
            float[] down = {0};
            box.setOnTouchListener((v, e) -> {  // up: it goes away
                switch (e.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        down[0] = e.getRawY();
                        return false;
                    case MotionEvent.ACTION_MOVE:
                        float dy = Math.min(0, e.getRawY() - down[0]);
                        v.setTranslationY(dy);
                        return dy < -Ui.dp(8);
                    case MotionEvent.ACTION_UP:
                    case MotionEvent.ACTION_CANCEL:
                        if (v.getTranslationY() < -Ui.dp(32)) {
                            close();
                            return true;
                        }
                        boolean moved = v.getTranslationY() < -Ui.dp(8);
                        v.animate().translationY(0).setDuration(120).start();
                        return moved;
                    default:
                        return false;
                }
            });
            fade = this::close;
            LayoutParams p = new LayoutParams(Math.min(getWidth() - Ui.dp(16), Ui.dp(520)), -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
            p.topMargin = barHeight + Ui.dp(4);
            addView(box, p);
            box.setTranslationY(-Ui.dp(24));
            box.setAlpha(0);
            box.animate().translationY(0).alpha(1).setDuration(160).start();
            banners.add(this);
        }

        /** New text; pct 0 to 99 shows a bar, anything else hides it. */
        public void set(String t, String x, int pct) {
            if (gone) return;
            title.setText(t);
            text.setText(x == null ? "" : x);
            text.setVisibility(x == null || x.isEmpty() ? GONE : VISIBLE);
            bar.setVisibility(pct >= 0 && pct < 100 ? VISIBLE : GONE);
            if (pct >= 0 && pct < 100) bar.setProgress(pct);
            box.setContentDescription(T.t("Notificação: %s", t + (x == null || x.isEmpty() ? "" : ". " + x)));
        }

        /** Goes away by itself after ms (0: only when closed). */
        public void closeIn(long ms) {
            box.removeCallbacks(fade);
            if (ms > 0) box.postDelayed(fade, ms);
        }

        public boolean open() { return !gone; }

        public void close() {
            if (gone) return;
            gone = true;
            banners.remove(this);
            box.removeCallbacks(fade);
            box.animate().translationY(-box.getHeight() - Ui.dp(24)).alpha(0).setDuration(180).withEndAction(() -> removeView(box)).start();
        }
    }

    /** A banner (null when it cannot be shown: locked, starting, or with the panel open). ms 0: stays until closed. */
    public Banner banner(String title, String text, int pct, long ms, Runnable tap) {
        if (lock != null || boot != null || panel != null || getWidth() == 0) return null;
        Banner b = new Banner(title, text, pct, tap);
        b.closeIn(ms);
        return b;
    }

    private void closeBanners() {
        for (Banner b : new ArrayList<>(banners)) b.close();
    }

    /** The app is on the screen right now. */
    public boolean showing(String id) { return active != null && current != null && current.entry.id.equals(id); }

    /**
     * Folder for the data of an app of the account: /data/System/<account>/<package> for what came with the
     * system, /data/user/<account>/<package> for what the person installed. Created the first time.
     */
    public String dataDir(String pkg) {
        String d = dataPath(pkg);
        if (made.add(d)) Session.call(null, "run", "", "mkdir", "-p", "--", d);
        return d;
    }

    private String dataPath(String pkg) { return "/data/" + (base.contains(pkg) ? "System" : "user") + "/" + user + "/" + pkg; }

    /** Before /data: moves what the apps kept in the personal folder. Only what is not in the new place yet. */
    private void migrate(Runnable then) {
        String h = home();
        Media.async(() -> {
            List<String[]> moves = new ArrayList<>();
            Session.Result ls = Session.now("ls", h + "/.appdata");
            if (ls.ok()) for (String[] x : ls.rows(5)) moves.add(new String[] {h + "/.appdata/" + x[0], dataPath(x[0]), null});
            moves.add(new String[] {h + "/.config/calendario/eventos.tsv", dataPath("shield-calendar") + "/eventos.tsv", dataPath("shield-calendar")});
            moves.add(new String[] {h + "/.config/dock", dataPath("shield-ui") + "/dock", dataPath("shield-ui")});
            moves.add(new String[] {h + "/.config/home", dataPath("shield-ui") + "/home", dataPath("shield-ui")});
            // the videos play in the Gallery: where each one stopped goes with them (the Video app no longer exists)
            moves.add(new String[] {h + "/.config/video", dataPath("app-gallery") + "/posicoes", dataPath("app-gallery")});
            moves.add(new String[] {"/data/System/" + user + "/app-video/posicoes", dataPath("app-gallery") + "/posicoes", dataPath("app-gallery")});
            for (String[] m : moves) {
                if (!Session.now("exists", m[0]).ok() || Session.now("exists", m[1]).ok()) continue;
                Session.now("run", "", "mkdir", "-p", "--", m[2] != null ? m[2] : m[1].substring(0, m[1].lastIndexOf('/')));
                Session.now("run", "", "mv", "--", m[0], m[1]);
            }
            Session.now("run", "", "rmdir", "--", h + "/.appdata");
            Session.now("run", "", "rmdir", "--", h + "/.config/calendario");
            Session.now("run", "", "rmdir", "--", "/data/System/" + user + "/app-video");  // the Video app left the system
            Media.ui(then);
        });
    }

    /** Chooses another account on the lock screen. The open session ends and the screen is recreated from scratch. */
    public void switchAccount() {
        Session.call(r -> {
            String[] f = r.text().split("\0");
            List<String> names = new ArrayList<>();
            List<Runnable> acts = new ArrayList<>();
            for (int i = 1; i < f.length; i++) {
                String n = f[i];
                if (n.equals(user)) continue;
                names.add(n);
                acts.add(() -> {
                    if (!loggedIn) enter(n);
                    else dialog(T.t("Sair da conta %s?", user), T.t("Os aplicativos abertos serão fechados. O que não foi salvo será perdido."), null)
                            .button(T.t("Sair"), Ui.DESTRUCTIVE, () -> enter(n))
                            .button(T.t("Cancelar"), Ui.FLAT, null);
                });
            }
            int[] icons = new int[names.size()];
            java.util.Arrays.fill(icons, R.drawable.ic_user);
            menu(T.t("Trocar de conta"), names.toArray(new String[0]), icons, acts.toArray(new Runnable[0]));
        }, "state");
    }

    private void enter(String who) {
        nextUser = who;
        for (Window w : windows) w.app.closed();
        windows.clear();
        Media.forget();
        Session.call(r -> {
            for (int i = 0; i < com.shield.app.ShieldNative.TABS; i++) com.shield.app.ShieldNative.emulator(i).clear();
            platform.restartUi();
        }, "logout");
    }

    public boolean isAdmin() { return administrator; }

    void showLock(String who) {
        user = who;
        if (lock != null) {
            dropBoot();
            return;
        }
        dismissAll();
        hideKeyboard();
        lock = null;
        if (security != null) {
            try {
                lock = security.lock(who);
            } catch (RuntimeException | LinkageError e) {
                android.util.Log.e("Shield", "lock screen", e);
                fail(Modules.SECURITY, String.valueOf(e));
            }
        }
        if (lock == null) lock = new SafeLock(this, who);
        addView(lock.view(), new LayoutParams(-1, -1));
        dropBoot();  // over the lock screen, fading
        // the content is invisible (and inaccessible) while locked
        windowHost.setVisibility(GONE);
        desk.view().setVisibility(GONE);
        handle.setVisibility(GONE);
        showClock();
        invalidate();
        sync();
    }

    public void lock() {
        if (loggedIn && lock == null) showLock(user);
    }

    /** The kernel accepted the password (or the fingerprint) of who. */
    public void unlocked(String who) {
        user = who;
        boolean first = !loggedIn;
        loggedIn = true;
        dropBoot();
        if (lock != null) removeView(lock.view());
        lock = null;
        handle.setVisibility(VISIBLE);
        showClock();
        place();
        windowHost.setVisibility(current != null ? VISIBLE : GONE);
        desk.view().setVisibility(current != null ? GONE : VISIBLE);
        invalidate();
        if (first) {
            desk.show(Modules.HOME);
            made.clear();
            Session.call(pre -> {
                for (String l : pre.text().split("\n")) if (!l.trim().isEmpty() && !l.trim().startsWith("#")) base.add(l.trim());
                migrate(() -> {
                    ready = true;
                    desk.loggedIn();
                    if (notify != null) notify.loggedIn();
                    if (update != null) update.loggedIn();
                    if (usb != null) usb.loggedIn();
                    if (mail != null) mail.loggedIn();
                    usbScan();
                    refreshStatus();
                    keepSettingsForBackup();
                });
            }, "read", "/etc/spi/preinstall");
            if (desk != safeHome && !broken.isEmpty()) offerRepair();
            Session.call(r -> administrator = r.ok(), "isadmin");
            refreshApps();
            String h = home();
            Media.async(() -> Trash.clean(h));  // what has been in the trash for 30 days
            if (notice != null) toast(notice);
            notice = null;
        }
        refreshStatus();
        sync();
    }

    public boolean isLoggedIn() { return loggedIn; }

    /** Whether the screen is locked (or the system still starting). */
    public boolean locked() { return lock != null || boot != null; }

    /** The open overlays (dialogs, menus, panel). */
    public boolean busy() { return !overlays.isEmpty(); }

    /** Android hid or showed Shield App. */
    public void away(boolean v) {
        away = v;
        sense();
        sync();
    }

    /** Tells the app that left the screen and the one that entered it. */
    // what the app in front asks of the system: the color of the status bar, and letting the screen be captured
    private final Map<ShellApp, Integer> barColors = new java.util.WeakHashMap<>();
    private final Map<ShellApp, Boolean> captures = new java.util.WeakHashMap<>();
    private int barText = Color.WHITE;

    /** The color of the status bar while this app is in front; null gives it back to the system. */
    public void statusBar(ShellApp app, Integer color) {
        if (java.util.Objects.equals(barColors.get(app), color)) return;
        if (color == null) barColors.remove(app);
        else barColors.put(app, color);
        if (app == active) paintStatus();
    }

    /** Lets the screen be captured (screenshots, recording) while this app is in front. */
    public void capture(ShellApp app, boolean on) {
        if (Boolean.valueOf(on).equals(captures.get(app))) return;
        captures.put(app, on);
        if (app == active) com.shield.app.MainActivity.secure(!on);
    }

    private void paintStatus() {
        Integer c = active == null ? null : barColors.get(active);
        bar.setBackgroundColor(c == null ? 0 : c);
        // on a light color, the clock and the icons go dark
        boolean light = c != null && Color.luminance(c) > 0.5f;
        int fg = light ? 0xFF202124 : Color.WHITE;
        if (fg == barText) return;
        barText = fg;
        clock.setTextColor(fg);
        battery.setTextColor(fg);
        refreshStatus();
    }

    /** Opens an installed app that has a window, with an argument (a program asked it); unknown ids do nothing. */
    public void launchInstalled(String id, Object arg) {
        Entry e = entry(id);
        if (e == null || e.command != null || !e.opens) return;
        launch(e, arg);
    }

    private void sync() {
        ShellApp want = current != null && lock == null && boot == null && !away ? current.app : null;
        if (want == active) return;
        ShellApp old = active;
        active = want;
        if (full) fullscreen(false, false);
        orient();
        paintStatus();
        com.shield.app.MainActivity.secure(want == null || !Boolean.TRUE.equals(captures.get(want)));
        if (old != null) old.paused();
        Window t = find("terminal");
        if (t != null && t.app == old) refreshApps();  // something may have been installed there
        if (want != null) want.resumed();
    }

    /** Hides the bars while the current app is on the screen. */
    public void fullscreen(boolean on, boolean landscape) {
        if (full == on) return;
        full = on;
        bar.setVisibility(on ? GONE : VISIBLE);
        handle.setVisibility(on || lock != null ? GONE : VISIBLE);
        wideVideo = on && landscape;
        orient();
        if (Build.VERSION.SDK_INT >= 30 && getWindowInsetsController() != null) {
            // the buttons of Android stay hidden also when it ends: Shield OS has its own bar at the bottom
            getWindowInsetsController().hide(WindowInsets.Type.navigationBars());
        }
        place();
        requestApplyInsets();
    }

    public String user() { return user; }

    /** Appearance and region live in Android: a copy in the folder of Shield Backup, so the automatic backup (run
     * by the system, with this app closed or not) takes them along. */
    private void keepSettingsForBackup() {
        if (user == null || !ready) return;
        int a = 0;
        for (int i = 0; i < Theme.ACCENTS.length; i++) if (Theme.ACCENTS[i] == Theme.accent) a = i;
        String d = dataDir("app-backup");
        Session.call(null, "write", d + "/aparencia.conf", "tema=" + (Theme.dark ? "escuro" : "claro") + "\ncor=" + a + "\npapel=" + Theme.wallpaper
                + "\ntexto=" + Theme.textScale + "\n");
        Session.call(null, "write", d + "/regiao.conf", "fuso=" + T.zone() + "\nhoras=" + T.hours() + "\nsemana=" + T.firstDay() + "\n");
    }

    public String home() { return "/home/" + user; }

    /** Android may end the app in the background: saves the open vault first. */
    public void background() {
        if (loggedIn) Session.call(v -> {
            List<String[]> s = v.rows(2);
            if (!s.isEmpty() && s.get(0)[1].equals("1")) Session.call(null, "run", "", "vault", "save");
        }, "vault");
    }

    // ---------------- windows ----------------

    public void launch(String id, Object arg) {
        if (id.equals("update-center") && "instalar".equals(arg) && update != null) {  // "Atualizações disponíveis": the message, not the app
            update.showNews();
            return;
        }
        Entry e = entry(id);
        if (e != null) launch(e, arg);
        else offerInstall(id, arg);
    }

    private Window find(String id) {
        for (Window x : windows) if (x.entry.id.equals(id)) return x;
        return null;
    }

    public void launch(Entry e, Object arg) {
        hideKeyboard();
        if (safeMode && e.pkg != null && !shipped.contains(e.pkg) && !e.id.startsWith("cmd:")) {
            toast(T.t("Modo de segurança: só o que veio com o sistema abre. Reinicie para sair."));
            return;
        }
        if (e.command != null) {
            launch("terminal", e.command);
            return;
        }
        if (find(e.id) == null && lock == null && boot == null) showSplash(e);  // its icon first, as in the phones
        if (find(e.id) != null) present(e, null, arg);
        else if (e.make != null) present(e, e.make.apply(this), arg);
        else AppLoader.load(this, e.id, app -> present(e, app, arg), e.reserve == null ? null : () -> present(e, e.reserve.apply(this), arg));
    }

    private void present(Entry e, ShellApp app, Object arg) {
        if (lock != null) {  // locked while the app was loading
            hideSplashNow();
            return;
        }
        Window w = find(e.id);
        if (w == null) {
            w = new Window();
            w.entry = e;
            w.app = app;
            app.start();
            windows.add(w);
        }
        if (w != current) origin(w);
        focus(w);
        if (arg != null) w.app.open(arg);
        if (splash != null && splashFor == e) {
            windowHost.addView(splash, new LayoutParams(-1, -1));  // over the app until it is ready
            if (!(w.app instanceof ScriptApp) || ((ScriptApp) w.app).drawn()) ready(w.app);
            else {
                View mine = splash;
                postDelayed(() -> { if (splash == mine) hideSplash(); }, 5000);  // a program that never draws
            }
        }
    }

    // ----- the screen of an app while it opens: its icon and name -----
    private View splash;
    private Entry splashFor;
    private long splashAt;

    private void showSplash(Entry e) {
        Context c = getContext();
        hideSplashNow();
        FrameLayout f = new FrameLayout(c);
        f.setBackgroundColor(Theme.window());
        f.setClickable(true);
        f.setContentDescription(T.t("Abrindo %s", e.name));
        LinearLayout col = Ui.column(c);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        android.widget.ImageView icon = new android.widget.ImageView(c);
        icon.setImageDrawable(new AppIcon(c, e.icon, e.color));
        col.addView(icon, new LinearLayout.LayoutParams(Ui.dp(96), Ui.dp(96)));
        TextView name = Ui.text(c, e.name, 16, Theme.fg());
        name.setGravity(Gravity.CENTER);
        col.addView(name, Ui.wide(14));
        f.addView(col, new LayoutParams(-2, -2, Gravity.CENTER));
        icon.setScaleX(0.8f);
        icon.setScaleY(0.8f);
        icon.setAlpha(0f);
        icon.animate().scaleX(1).scaleY(1).alpha(1).setDuration(150).start();
        splash = f;
        splashFor = e;
        splashAt = android.os.SystemClock.uptimeMillis();
        windowHost.animate().cancel();
        windowHost.removeAllViews();
        windowHost.addView(f, new LayoutParams(-1, -1));
        windowHost.setAlpha(1);
        windowHost.setScaleX(1);
        windowHost.setScaleY(1);
        windowHost.setTranslationY(0);
        windowHost.setVisibility(VISIBLE);
        desk.view().setVisibility(GONE);
        postDelayed(() -> { if (splash == f && find(e.id) == null) notOpened(); }, 30000);  // a load that never answers
    }

    /** The app did not open (refused, or its code never came): the screen of its icon goes, back to where it was. */
    void notOpened() {
        if (splash == null) return;
        hideSplashNow();
        if (lock != null || boot != null) return;
        if (current != null) focus(current);
        else {
            windowHost.setVisibility(GONE);
            desk.view().setVisibility(VISIBLE);
        }
    }

    /** The app drew itself (a program: its first frame): the screen of its icon goes, after it was seen a moment. */
    public void ready(ShellApp app) {
        if (splash == null || current == null || current.app != app) return;
        View mine = splash;
        long left = 300 - (android.os.SystemClock.uptimeMillis() - splashAt);
        postDelayed(() -> { if (splash == mine) hideSplash(); }, Math.max(0, left));
    }

    private void hideSplash() {
        View v = splash;
        splash = null;
        splashFor = null;
        if (v == null) return;
        v.animate().alpha(0).setDuration(150).withEndAction(() -> {
            if (v.getParent() != null) ((android.view.ViewGroup) v.getParent()).removeView(v);
        }).start();
    }

    private void hideSplashNow() {
        if (splash != null && splash.getParent() != null) ((android.view.ViewGroup) splash.getParent()).removeView(splash);
        splash = null;
        splashFor = null;
    }

    /** Remembers where the app was opened from, for the Back button. */
    private void origin(Window w) {
        for (Window x = current; x != null; x = x.from) if (x == w) return;  // going back to whoever opened the current one
        w.from = current;
        if (current == null) w.mode = desk.mode() == Modules.APPS ? Modules.APPS : Modules.HOME;
    }

    /** An app that answered another (a choice for Shield Backup) goes back to it, wherever it was inside. */
    public void returnFrom(ShellApp app) {
        if (current != null && current.app == app) leaveToOrigin(current);
    }

    /** Leaves the current app to where it was opened from. */
    private void leaveToOrigin(Window w) {
        if (w.from != null) focus(w.from);
        else leave(w.mode);
    }

    public void focus(Window w) {
        if (current != null && current != w) snapshot(current);
        current = last = w;
        recent.remove(w);
        recent.add(w);
        boolean fromIcon = splash != null && splashFor == w.entry;
        if (!fromIcon) hideSplashNow();
        windowHost.removeAllViews();
        windowHost.addView(w.app.host, new LayoutParams(-1, -1));
        desk.view().setVisibility(GONE);
        windowHost.setVisibility(VISIBLE);
        windowHost.setTranslationY(0);
        if (fromIcon) {  // the icon was already on the screen: the app comes out of it
            windowHost.animate().cancel();
            windowHost.setAlpha(1);
            windowHost.setScaleX(1);
            windowHost.setScaleY(1);
        } else {
            windowHost.setAlpha(0);
            windowHost.setScaleX(0.92f);
            windowHost.setScaleY(0.92f);
            windowHost.animate().alpha(1).scaleX(1).scaleY(1).setDuration(180).setListener(null).start();
        }
        invalidate();
        sync();
    }

    void snapshot(Window w) {
        View v = w.app.host;
        if (v.getWidth() == 0 || v.getHeight() == 0) return;
        w.thumb = Bitmap.createBitmap(Math.max(1, v.getWidth() / 2), Math.max(1, v.getHeight() / 2), Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(w.thumb);
        c.scale(0.5f, 0.5f);
        v.draw(c);
    }

    /** Open windows (gesture on the thin line). */
    public void showOverview() { leave(Modules.WINDOWS); }

    public void showHome() { leave(Modules.HOME); }

    /** The window on the screen, or null on the home screen. */
    public Window current() { return current; }

    private void leave(int mode) {
        if (lock != null || boot != null) return;
        hideKeyboard();
        if (current == null && splash != null) {  // left while an app was opening
            hideSplashNow();
            windowHost.setVisibility(GONE);
            desk.view().setVisibility(VISIBLE);
        }
        if (current == null) {
            // the gesture switches between the windows and the home screen
            desk.show(mode == desk.mode() ? Modules.HOME : mode);
            return;
        }
        snapshot(current);
        current = null;
        sync();
        windowHost.animate().alpha(0).scaleX(0.7f).scaleY(0.7f).setDuration(160).withEndAction(() -> {
            if (current == null) windowHost.setVisibility(GONE);
        }).start();
        desk.view().setVisibility(VISIBLE);
        desk.show(mode);
        invalidate();
    }

    /** Closes the app (respecting unsaved work) before removing it. */
    public void closeThen(String id, Runnable then) {
        Window w = find(id);
        if (w == null) then.run();
        else close(w, then);
    }

    public void close(Window w) { close(w, null); }

    private void close(Window w, Runnable then) {
        w.app.confirmClose(() -> {
            boolean front = current == w;
            if (front) leaveToOrigin(w);
            w.app.closed();
            windows.remove(w);
            recent.remove(w);
            for (Window x : windows) if (x.from == w) {
                x.from = w.from;
                x.mode = w.mode;
            }
            if (current == null) {
                // closed the last open window: goes back to where it was opened from
                if (!front && windows.isEmpty() && desk.mode() == Modules.WINDOWS) desk.show(w.mode);
                else desk.rebuild();
            }
            if (then != null) then.run();
        });
    }

    public void close(ShellApp a) {
        for (Window w : new ArrayList<>(windows)) if (w.app == a) close(w);
    }

    // ---------------- tabs: programs with many windows (Véu) ----------------

    private int tabSerial;

    /** The windows of a program that opens tabs, oldest first; anon picks its anonymous tabs. */
    public List<Window> tabsOf(String program, boolean anon) {
        List<Window> out = new ArrayList<>();
        for (Window w : windows)
            if (w.app instanceof ScriptApp && ((ScriptApp) w.app).isTab(program, anon)) out.add(w);
        return out;
    }

    /**
     * The login of an account in Véu, for an app (Email): a window of its own, with full JavaScript only in it and
     * nothing kept after it. When the site goes to an address that starts with back (http://127.0.0.1:...), Véu
     * closes and done gets that address; closed before, done gets null.
     */
    public void openLogin(String url, String back, java.util.function.Consumer<String> done) {
        Entry base = entry("sxweb");
        if (base == null) {
            done.accept(null);
            return;
        }
        Entry e = new Entry(base.id + "#login" + (++tabSerial), base.name, base.icon, base.color, s -> new ScriptApp(s, "sxweb", base.name, url, back, done), null, base.order);
        e.pkg = base.pkg;
        e.iconName = base.iconName;
        e.hidden = true;
        launch(e, null);
    }

    /** A new tab: a window of its own (and a process of its own) for the same program. */
    public void openTab(String program, boolean anon) {
        Entry base = entry(program);
        String name = base != null ? base.name : program;
        Entry e = new Entry((base != null ? base.id : program) + (anon ? "#anon" : "#") + (++tabSerial), name, base != null ? base.icon : R.drawable.ic_package,
                base != null ? base.color : 0xFF6F8396, s -> new ScriptApp(s, program, name, anon), null, base != null ? base.order : 100);
        e.pkg = base != null ? base.pkg : null;
        e.iconName = base != null ? base.iconName : null;
        e.hidden = true;
        launch(e, null);
    }

    // ---------------- keyboard and mouse ----------------

    // before the keyboard of Android: with a text field focused, it would take Ctrl+Tab and the others first
    @Override
    public boolean dispatchKeyEventPreIme(KeyEvent e) {
        if (e.getAction() == KeyEvent.ACTION_DOWN && shortcut(e)) return true;
        return super.dispatchKeyEventPreIme(e);
    }

    /** From the Activity, which gets every key even when no view of the Shell has the focus (a window just opened). */
    public boolean keyShortcut(KeyEvent e) { return e.getAction() == KeyEvent.ACTION_DOWN && shortcut(e); }

    /** Shortcuts of a physical keyboard, for the whole system; then the ones of the app in front. */
    private boolean shortcut(KeyEvent e) {
        if (lock != null || boot != null || !loggedIn || !overlays.isEmpty()) return false;
        int k = e.getKeyCode();
        boolean ctrl = e.isCtrlPressed(), alt = e.isAltPressed();
        boolean terminal = current != null && current.entry.id.equals("terminal");
        // Android keeps Alt+Tab and Ctrl+Tab for itself: Alt+Esc (as in Windows) and Alt+` also switch
        if ((alt && (k == KeyEvent.KEYCODE_ESCAPE || k == KeyEvent.KEYCODE_GRAVE)) || ((ctrl || alt) && k == KeyEvent.KEYCODE_TAB)) {
            Window to = current == null ? (recent.isEmpty() ? null : recent.get(recent.size() - 1)) : recent.size() > 1 ? recent.get(recent.size() - 2) : null;
            if (to != null) focus(to);
            return true;
        }
        if ((alt && k == KeyEvent.KEYCODE_F4) || (ctrl && !alt && k == KeyEvent.KEYCODE_W && !terminal)) {  // Ctrl+W erases a word in the Terminal
            if (current != null) close(current);
            return true;
        }
        if (ctrl && alt && k == KeyEvent.KEYCODE_T) {
            launch("terminal", null);
            return true;
        }
        if (ctrl && alt && k == KeyEvent.KEYCODE_L) {
            lock();
            return true;
        }
        if (k == KeyEvent.KEYCODE_META_LEFT || k == KeyEvent.KEYCODE_META_RIGHT) {
            if (current != null) leave(Modules.APPS);
            else desk.show(desk.mode() == Modules.APPS ? Modules.HOME : Modules.APPS);
            return true;
        }
        return current != null && !typing && current.app.key(e);
    }

    /** The right button of a mouse does what touching and holding does: the menu of the item. */
    private boolean secondary;

    @Override
    public boolean dispatchTouchEvent(MotionEvent e) {
        if (e.getActionMasked() == MotionEvent.ACTION_DOWN && (e.getButtonState() & MotionEvent.BUTTON_SECONDARY) != 0) {
            secondary = true;
            View v = holdable(this, (int) e.getRawX(), (int) e.getRawY());
            if (v != null) v.performLongClick();
            return true;
        }
        if (secondary) {
            if (e.getActionMasked() == MotionEvent.ACTION_UP || e.getActionMasked() == MotionEvent.ACTION_CANCEL) secondary = false;
            return true;
        }
        return super.dispatchTouchEvent(e);
    }

    /** The deepest visible view under the point that does something when held. */
    private static View holdable(View v, int x, int y) {
        if (v.getVisibility() != VISIBLE) return null;
        int[] at = new int[2];
        v.getLocationOnScreen(at);
        if (x < at[0] || y < at[1] || x >= at[0] + v.getWidth() || y >= at[1] + v.getHeight()) return null;
        if (v instanceof android.view.ViewGroup) {
            android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = g.getChildCount() - 1; i >= 0; i--) {
                View f = holdable(g.getChildAt(i), x, y);
                if (f != null) return f;
            }
        }
        return v.isLongClickable() ? v : null;
    }

    /** Android Back button. */
    public void back() {
        if (!overlays.isEmpty()) {
            View top = overlays.get(overlays.size() - 1);
            if (!fixed.contains(top)) dismiss(top);
        }
        else if (lock != null) lock.back();
        else if (boot != null) return;
        else if (current != null) {
            if (!current.app.back()) leaveToOrigin(current);
        } else if (desk.mode() != Modules.HOME) desk.show(Modules.HOME);
    }

    // ---------------- overlays ----------------

    private boolean typing;   // the keyboard is open
    private View typingInto;  // who gets it back when the panels close

    private FrameLayout overlay(int dim) {
        if (typing) {  // the keyboard would cover the panel
            if (overlays.isEmpty()) typingInto = findFocus();
            hideKeyboard();
        }
        FrameLayout f = new FrameLayout(getContext());
        f.setBackgroundColor(dim);
        f.setClickable(true);
        f.setOnClickListener(v -> dismiss(f));
        f.setAlpha(0);
        f.animate().alpha(1).setDuration(140).start();
        overlays.add(f);
        addView(f, new LayoutParams(-1, -1));
        return f;
    }

    private void dismiss(View v) {
        if (!overlays.remove(v)) return;
        fixed.remove(v);
        hideKeyboard();
        removeView(v);
        if (v.getTag() instanceof Runnable) ((Runnable) v.getTag()).run();
        View back = typingInto;
        if (back == null || !overlays.isEmpty()) return;
        typingInto = null;
        ShellApp was = active;
        postDelayed(() -> {  // unless closing the panel opened something else
            if (overlays.isEmpty() && lock == null && active == was && back.isShown()) showKeyboard(back);
        }, 150);
    }

    private void dismissAll() {
        for (View v : new ArrayList<>(overlays))
            if (!fixed.contains(v)) dismiss(v);  // Reiniciar stays, under the lock screen
    }

    public final class Dialog {
        private final FrameLayout layer;
        private final LinearLayout buttons;

        Dialog(String title, String body, View extra) {
            Context c = getContext();
            layer = overlay(0x80000000);
            Ui.Clamp card = new Ui.Clamp(c, 380);
            card.setBackground(Ui.round(Theme.popover(), 18));
            card.setElevation(Ui.dp(12));
            card.setClickable(true);
            card.setPadding(Ui.dp(22), Ui.dp(22), Ui.dp(22), Ui.dp(18));
            TextView t = Ui.bold(Ui.text(c, title, 19, Theme.fg()));
            t.setGravity(Gravity.CENTER);
            card.addView(t, Ui.wide(0));
            if (body != null) {
                TextView b = Ui.text(c, body, 15, Theme.dim());
                b.setGravity(Gravity.CENTER);
                card.addView(b, Ui.wide(8));
            }
            if (extra != null) card.addView(extra, Ui.wide(16));
            buttons = Ui.column(c);
            card.addView(buttons, Ui.wide(8));
            ScrollView sc = new ScrollView(c);
            sc.addView(card);
            LayoutParams p = new LayoutParams(-2, -2, Gravity.CENTER);
            p.setMargins(Ui.dp(22), Ui.dp(22), Ui.dp(22), Ui.dp(22));
            layer.addView(sc, p);
        }

        private final List<TextView> made = new ArrayList<>();
        private final List<Integer> kinds = new ArrayList<>();

        /** Two buttons, one of them Cancelar-like (FLAT): side by side, that one on the left and the action on the
         * right. Otherwise one under the other. */
        public Dialog button(String label, int kind, Runnable r) {
            made.add(Ui.button(getContext(), label, kind, v -> {
                dismiss(layer);
                if (r != null) r.run();
            }));
            kinds.add(kind);
            buttons.removeAllViews();
            for (TextView b : made)
                if (b.getParent() != null) ((android.view.ViewGroup) b.getParent()).removeView(b);
            boolean pair = made.size() == 2 && (kinds.get(0) == Ui.FLAT) != (kinds.get(1) == Ui.FLAT);
            if (pair) {
                int flat = kinds.get(0) == Ui.FLAT ? 0 : 1;
                buttons.addView(Ui.pair(getContext(), made.get(flat), made.get(1 - flat)), Ui.wide(12));
            } else
                for (TextView b : made) buttons.addView(b, Ui.wide(8));
            return this;
        }

        public void close() { dismiss(layer); }

        /** Runs when it goes away, however it was closed. */
        Dialog closed(Runnable r) {
            layer.setTag(r);
            return this;
        }
    }

    public Dialog dialog(String title, String body, View extra) { return new Dialog(title, body, extra); }

    /** What only a restart finishes (a restore of Shield Backup): one button, Reiniciar; neither a tap outside nor
     * Back closes it. At the start, init applies what was left before the start animation ends. */
    public void restartNeeded(String title, String body) {
        Dialog d = new Dialog(title, body, null);
        d.layer.setOnClickListener(null);
        fixed.add(d.layer);
        d.button(T.t("Reiniciar"), Ui.SUGGESTED, () -> platform.power(2));
    }

    /** Asks for a text or password. */
    public void ask(String title, String body, String hint, String initial, boolean password, String action, Consumer<String> cb) {
        ask(title, body, hint, initial, password, action, cb, null);
    }

    private void ask(String title, String body, String hint, String initial, boolean password, String action, Consumer<String> cb, Runnable cancelled) {
        EditText e = Ui.entry(getContext(), hint, password);
        if (initial != null) e.setText(initial);
        Dialog d = dialog(title, body, e);
        boolean[] sent = {false};
        Runnable ok = () -> {
            String s = e.getText().toString();
            if (s.trim().isEmpty()) return;
            sent[0] = true;
            hideKeyboard();  // a question that follows opens it again
            cb.accept(password ? s : s.trim());
        };
        d.layer.setTag((Runnable) () -> post(() -> {
            if (!sent[0] && cancelled != null) cancelled.run();
        }));
        d.button(action, Ui.SUGGESTED, ok).button(T.t("Cancelar"), Ui.FLAT, null);
        e.setOnEditorActionListener((v, i, ev) -> {
            d.close();
            ok.run();
            return true;
        });
        e.setSelection(e.length());
        showKeyboard(e);
    }

    /** Menu of options that rises from the bottom. */
    public void menu(String title, String[] labels, int[] icons, Runnable[] actions) {
        Context c = getContext();
        FrameLayout layer = overlay(0x80000000);
        Ui.Clamp sheet = new Ui.Clamp(c, 480);
        sheet.setBackground(Ui.round(Theme.popover(), 18));
        sheet.setClickable(true);
        sheet.setPadding(0, Ui.dp(14), 0, Ui.dp(10));
        TextView t = Ui.bold(Ui.text(c, title, 16, Theme.fg()));
        t.setGravity(Gravity.CENTER);
        t.setPadding(Ui.dp(16), 0, Ui.dp(16), Ui.dp(8));
        sheet.addView(t, Ui.wide(0));
        for (int i = 0; i < labels.length; i++) {
            Runnable a = actions[i];
            sheet.addView(Ui.row(c, icons == null ? 0 : icons[i], labels[i], null, null, v -> {
                dismiss(layer);
                a.run();
            }), Ui.wide(0));
        }
        ScrollView sc = new ScrollView(c);
        sc.addView(sheet);
        LayoutParams p = new LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        p.setMargins(Ui.dp(10), Ui.dp(40), Ui.dp(10), Ui.dp(10));
        layer.addView(sc, p);
    }

    /** A panel at the bottom with what an app puts in it (a checklist) and a button that closes it; done runs when it
     * goes away, however it was closed. */
    public void sheet(String title, View body, String button, Runnable done) {
        Context c = getContext();
        FrameLayout layer = overlay(0x80000000);
        Ui.Clamp sheet = new Ui.Clamp(c, 480);
        sheet.setBackground(Ui.round(Theme.popover(), 18));
        sheet.setClickable(true);
        sheet.setPadding(0, Ui.dp(14), 0, Ui.dp(12));
        TextView t = Ui.bold(Ui.text(c, title, 16, Theme.fg()));
        t.setGravity(Gravity.CENTER);
        t.setPadding(Ui.dp(16), 0, Ui.dp(16), Ui.dp(8));
        sheet.addView(t, Ui.wide(0));
        sheet.addView(body, Ui.wide(0));
        TextView ok = Ui.button(c, button, Ui.SUGGESTED, v -> dismiss(layer));
        LinearLayout.LayoutParams bp = Ui.wide(12);
        bp.setMargins(Ui.dp(16), Ui.dp(12), Ui.dp(16), 0);
        sheet.addView(ok, bp);
        layer.setTag(done);
        ScrollView sc = new ScrollView(c);
        sc.addView(sheet);
        LayoutParams p = new LayoutParams(-1, -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        p.setMargins(Ui.dp(10), Ui.dp(40), Ui.dp(10), Ui.dp(10));
        layer.addView(sc, p);
    }

    /** A list fixed to the bottom edge, the width of the screen: square check boxes with the name beside them (and
     * a detail under it), "Selecionar tudo"/"Desmarcar tudo" at the top and Pronto at the end. A tap anywhere on a row
     * flips it; Pronto, a tap outside or Back close it, and "on" says what stayed marked when done runs. */
    public void bottomList(String title, String[] labels, String[] details, boolean[] on, Runnable done) {
        Context c = getContext();
        FrameLayout layer = overlay(0x80000000);
        LinearLayout panel = Ui.column(c);
        GradientDrawable bg = new GradientDrawable();
        float r = Ui.dp(20);
        bg.setCornerRadii(new float[] {r, r, r, r, 0, 0, 0, 0});
        bg.setColor(Theme.popover());
        panel.setBackground(bg);
        panel.setClickable(true);
        panel.setPadding(0, Ui.dp(8), 0, Ui.dp(12));
        View handle = new View(c);
        handle.setBackground(Ui.round(Theme.line(), 3));
        LinearLayout.LayoutParams hp = new LinearLayout.LayoutParams(Ui.dp(36), Ui.dp(5));
        hp.gravity = Gravity.CENTER_HORIZONTAL;
        hp.bottomMargin = Ui.dp(6);
        panel.addView(handle, hp);
        LinearLayout top = new LinearLayout(c);
        top.setGravity(Gravity.CENTER_VERTICAL);
        top.setPadding(Ui.dp(20), 0, Ui.dp(8), Ui.dp(4));
        TextView t = Ui.bold(Ui.text(c, title, 17, Theme.fg()));
        t.setSingleLine(true);
        top.addView(t, new LinearLayout.LayoutParams(0, -2, 1));
        TextView all = Ui.bold(Ui.text(c, "", 15, Theme.accentText()));
        all.setPadding(Ui.dp(12), Ui.dp(10), Ui.dp(12), Ui.dp(10));
        all.setBackground(Ui.press(null, 10, Theme.accentText()));
        top.addView(all);
        panel.addView(top, Ui.wide(0));
        LinearLayout list = Ui.column(c);
        View[] rows = new View[labels.length];
        Runnable[] paint = new Runnable[1];
        for (int i = 0; i < labels.length; i++) {
            int k = i;
            LinearLayout row = new LinearLayout(c);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setMinimumHeight(Ui.dp(52));
            row.setPadding(Ui.dp(20), Ui.dp(6), Ui.dp(20), Ui.dp(6));
            row.setBackground(Ui.press(null, 0, Theme.fg()));
            row.setOnClickListener(v -> {
                on[k] = !on[k];
                paint[0].run();
            });
            rows[i] = row;
            list.addView(row, Ui.wide(0));
        }
        paint[0] = () -> {
            boolean every = true;
            for (int i = 0; i < labels.length; i++) {
                every &= on[i];
                LinearLayout row = (LinearLayout) rows[i];
                row.removeAllViews();
                row.addView(Ui.checkBox(c, on[i], false));
                LinearLayout col = Ui.column(c);
                col.setPadding(Ui.dp(16), 0, 0, 0);
                col.addView(Ui.text(c, labels[i], 16, Theme.fg()));
                if (details != null && details[i] != null && !details[i].isEmpty()) col.addView(Ui.text(c, details[i], 13, Theme.dim()));
                row.addView(col, new LinearLayout.LayoutParams(0, -2, 1));
                row.setContentDescription((on[i] ? T.t("Marcado: %s", labels[i]) : T.t("Desmarcado: %s", labels[i])));
            }
            boolean full = every && labels.length > 0;
            all.setText(full ? T.t("Desmarcar tudo") : T.t("Selecionar tudo"));
            all.setVisibility(labels.length > 1 ? VISIBLE : GONE);
            all.setOnClickListener(v -> {
                java.util.Arrays.fill(on, !full);
                paint[0].run();
            });
        };
        paint[0].run();
        ScrollView sc = new ScrollView(c);
        sc.addView(list);
        panel.addView(sc, new LinearLayout.LayoutParams(-1, 0, 1));
        TextView ok = Ui.button(c, T.t("Pronto"), Ui.SUGGESTED, v -> dismiss(layer));
        LinearLayout.LayoutParams bp = Ui.wide(12);
        bp.setMargins(Ui.dp(16), Ui.dp(10), Ui.dp(16), 0);
        panel.addView(ok, bp);
        // dragged down by the top (handle and title): it follows the finger and closes past a third of its height
        float[] from = {0};
        View.OnTouchListener drag = (v, e) -> {
            switch (e.getActionMasked()) {
                case android.view.MotionEvent.ACTION_DOWN: from[0] = e.getRawY(); return true;
                case android.view.MotionEvent.ACTION_MOVE: panel.setTranslationY(Math.max(0, e.getRawY() - from[0])); return true;
                case android.view.MotionEvent.ACTION_UP:
                case android.view.MotionEvent.ACTION_CANCEL:
                    if (panel.getTranslationY() > panel.getHeight() / 3f) dismiss(layer);
                    else panel.animate().translationY(0).setDuration(150).start();
                    return true;
            }
            return false;
        };
        handle.setOnTouchListener(drag);
        t.setOnTouchListener(drag);
        layer.setTag(done);
        // at most most of the screen: the list scrolls inside it
        int most = (int) (getHeight() * 0.8f);
        LayoutParams p = new LayoutParams(-1, labels.length > 6 && most > 0 ? most : -2, Gravity.BOTTOM);
        if (labels.length <= 6) panel.getChildAt(2).setLayoutParams(new LinearLayout.LayoutParams(-1, -2));
        layer.addView(panel, p);
        panel.setTranslationY(Ui.dp(300));
        panel.animate().translationY(0).setDuration(180).start();
    }

    /** Small menu that opens right below the button that called it (the ⋮ of a bar); a tap outside closes it. */
    public void popup(View anchor, String[] labels, Runnable[] actions) {
        Context c = getContext();
        FrameLayout layer = overlay(0x00000000);
        LinearLayout card = Ui.column(c);
        card.setBackground(Ui.round(Theme.popover(), 12));
        card.setElevation(Ui.dp(8));
        card.setClickable(true);
        card.setPadding(0, Ui.dp(6), 0, Ui.dp(6));
        card.setMinimumWidth(Ui.dp(180));
        for (int i = 0; i < labels.length; i++) {
            Runnable a = actions[i];
            TextView t = Ui.text(c, labels[i], 15, Theme.fg());
            t.setGravity(Gravity.CENTER_VERTICAL);
            t.setMinHeight(Ui.dp(44));
            t.setPadding(Ui.dp(16), 0, Ui.dp(24), 0);
            t.setSingleLine(true);
            t.setBackground(Ui.press(null, 0, Theme.fg()));
            t.setOnClickListener(v -> {
                dismiss(layer);
                a.run();
            });
            card.addView(t, new LinearLayout.LayoutParams(-1, -2));
        }
        int[] at = new int[2], me = new int[2];
        anchor.getLocationInWindow(at);
        getLocationInWindow(me);
        LayoutParams p = new LayoutParams(-2, -2, Gravity.TOP | Gravity.END);
        p.topMargin = Math.max(0, at[1] - me[1] + anchor.getHeight() - Ui.dp(6));
        p.rightMargin = Math.max(Ui.dp(8), getWidth() - (at[0] - me[0] + anchor.getWidth()));
        layer.addView(card, p);
    }

    public void toast(String s) {
        TextView t = Ui.text(getContext(), s, 15, Color.WHITE);
        t.setBackground(Ui.round(0xF02E2E32, 22));
        t.setGravity(Gravity.CENTER);
        t.setPadding(Ui.dp(20), Ui.dp(12), Ui.dp(20), Ui.dp(12));
        t.setElevation(Ui.dp(10));
        LayoutParams p = new LayoutParams(-2, -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        p.setMargins(Ui.dp(24), 0, Ui.dp(24), Ui.dp(48));
        addView(t, p);
        t.setAlpha(0);
        t.animate().alpha(1).setDuration(150).start();
        t.postDelayed(() -> removeView(t), 3200);
    }

    private boolean opening;

    /** Can the app use this? If Android refused it, says so and opens the phone settings. */
    public boolean permission(String name, String what) {
        if (getContext().checkSelfPermission(name) == android.content.pm.PackageManager.PERMISSION_GRANTED) return true;
        if (!platform.askAgain(name)) refused(what);
        return false;
    }

    public void refused(String what) {
        if (opening || lock != null || boot != null) return;
        opening = true;
        toast(T.t("Permissão recusada: %s. Abrindo as configurações do celular…", what));
        postDelayed(() -> {
            opening = false;
            Context c = getContext();
            c.startActivity(new android.content.Intent(android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                    android.net.Uri.parse("package:" + c.getPackageName())));
        }, 3000);
    }

    public void showKeyboard(View v) {
        v.postDelayed(() -> {
            v.requestFocus();
            InputMethodManager m = (InputMethodManager) getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
            m.showSoftInput(v, 0);
        }, 120);
    }

    public void hideKeyboard() {
        InputMethodManager m = (InputMethodManager) getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
        m.hideSoftInputFromWindow(getWindowToken(), 0);
    }

    // ---------------- administration ----------------

    /** Runs as administrator; asks for the password if the last confirmation expired. */
    public void admin(String why, Session.Callback cb, String... argv) { admin(why, false, "", cb, argv); }

    /** always: asks for the password even if it was confirmed recently. input: input of the command. */
    public void admin(String why, boolean always, String input, Session.Callback cb, String... argv) {
        if (!administrator) {
            dialog(T.t("Só para administradores"), T.t("Entre com uma conta administradora para fazer isso."), null).button(T.t("Fechar"), Ui.FLAT, null);
            cb.done(Session.DENIED);
            return;
        }
        Session.call(ok -> {
            if (ok.ok() && !always) {
                runAdmin("", input, cb, argv);
                return;
            }
            ask(T.t("Confirme sua senha"), why, T.t("Senha"), null, true, T.t("Confirmar"), p -> runAdmin(p, input, r -> {
                if (r.status == Session.EACCES) toast(T.t("Senha incorreta"));
                cb.done(r);
            }, argv), () -> cb.done(Session.DENIED));
        }, "adminok");
    }

    /** Runs spi as the person; the password is only asked when the package touches the system. */
    public void spi(String why, Session.Callback cb, String... args) {
        Object[] a = new Object[args.length + 3];
        a[0] = "run";
        a[1] = "";
        a[2] = "spi";
        System.arraycopy(args, 0, a, 3, args.length);
        Session.call(r -> {
            if (r.status != 3) {
                cb.done(r);
                return;
            }
            String[] v = new String[args.length + 1];
            v[0] = "spi";
            System.arraycopy(args, 0, v, 1, args.length);
            admin(why, cb, v);
        }, a);
    }

    private void runAdmin(String pass, String input, Session.Callback cb, String[] argv) {
        Object[] a = new Object[argv.length + 3];
        a[0] = "admin";
        a[1] = pass;
        a[2] = input;
        System.arraycopy(argv, 0, a, 3, argv.length);
        Session.call(cb, a);
    }

    public void setPrivacy(String key, boolean on, Runnable after) {
        admin(T.t("Para mudar os interruptores de privacidade."), r -> {
            if (!r.ok() && r.status != Session.EACCES) toast(r.error());
            refreshStatus();
            if (active != null && (key.equals("camera") || key.equals("microphone"))) {  // takes effect right away
                active.paused();
                active.resumed();
            }
            after.run();
        }, "privacy", key, on ? "on" : "off");
    }

    public void confirmPower() {
        dialog(T.t("Desligar o Shield OS?"), T.t("O cofre será trancado."), null)
                .button(T.t("Desligar"), Ui.DESTRUCTIVE, () -> platform.power(1))
                .button(T.t("Reiniciar"), Ui.FLAT, () -> platform.power(2))
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    public void confirmReset() {
        if (resetAsked) return;
        dialog(T.t("Apagar tudo?"), T.t("Contas, arquivos, cofre e programas do Shield OS serão perdidos para sempre."), null)
                .button(T.t("Apagar tudo"), Ui.DESTRUCTIVE, () -> {
                    if (!loggedIn) reset();  // the system has not even started: there is no password to check
                    else admin(T.t("Para apagar tudo."), true, "", r -> {
                        if (r.ok()) reset();
                    }, "true");
                })
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    private void reset() {
        resetAsked = true;
        platform.factoryReset();
    }

    /** Ajustes > Sobre > Restaurar: the password, then the system erases what is of the people by itself (factory-reset)
     * and starts again, without downloading the system. A system without the command (older) erases everything. */
    public void restoreSystem() {
        if (resetAsked) return;
        admin(T.t("Para restaurar o sistema."), true, "", r -> {
            if (r.status == Session.EACCES || r.status == Session.DENIED.status) return;
            if (r.status == Session.ENOENT) {  // the command came with a newer system: the old way
                reset();
                return;
            }
            if (!r.ok()) {
                dialog(T.t("Não foi possível restaurar"), r.text().trim(), null).button(T.t("Fechar"), Ui.FLAT, null);
                return;
            }
            resetAsked = true;
            com.shield.app.hal.Biometric.forgetAll(getContext());
            bootProgress(T.t("Restaurando…"), -1);
            postDelayed(() -> platform.power(2), 800);
        }, "/sbin/factory-reset", "-y");
    }

    // ---------------- quick settings ----------------

    static final String[][] PRIVACY = /* translate */ {{"location", "Localização"}, {"camera", "Câmera"}, {"microphone", "Microfone"}, {"sensors", "Sensores"}, {"net", "Rede"}, {"vibrator", "Vibração"}};
    static final int[] PRIVACY_ICONS = {R.drawable.ic_location, R.drawable.ic_camera, R.drawable.ic_mic, R.drawable.ic_sensors, R.drawable.ic_net, R.drawable.ic_vibrator};

    /** Opens the quick settings panel. */
    public void quickSettings() {
        Session.call(r -> {
            if (lock != null || !overlays.isEmpty()) return;
            Context c = getContext();
            FrameLayout layer = overlay(0x40000000);
            closeBanners();  // as on phones: what was at the top is now in the list
            panel = layer;
            layer.setTag((Runnable) () -> {
                if (panel == layer) panel = null;
            });
            int ink = panelInk();
            Ui.Clamp card = new Ui.Clamp(c, 100000);
            card.setBackground(Ui.round(Theme.dark ? 0xFF36363A : 0xFFFFFFFF, 26));
            card.setElevation(Ui.dp(12));
            card.setClickable(true);
            card.setPadding(Ui.dp(16), Ui.dp(14), Ui.dp(16), Ui.dp(16));
            LinearLayout top = new LinearLayout(c);
            top.setGravity(Gravity.CENTER_VERTICAL);
            TextView who = Ui.bold(Ui.text(c, user + (battery.length() > 0 ? "  ·  " + battery.getText() : ""), 15, ink));
            top.addView(who, new LinearLayout.LayoutParams(0, -2, 1));
            top.addView(Ui.iconButton(c, R.drawable.ic_settings, T.t("Abrir configurações"), ink, v -> {
                dismiss(layer);
                launch("settings", null);
            }));
            top.addView(Ui.iconButton(c, R.drawable.ic_lock, T.t("Bloquear"), ink, v -> lock()));
            top.addView(Ui.iconButton(c, R.drawable.ic_power, T.t("Desligar"), ink, v -> {
                dismiss(layer);
                confirmPower();
            }));
            card.addView(top, Ui.wide(0));
            boolean net = r.text().contains("net=on");
            AudioManager audio = (AudioManager) c.getSystemService(Context.AUDIO_SERVICE);
            boolean sound = !audio.isStreamMute(AudioManager.STREAM_MUSIC);
            View[] tiles = {
                quickTile(c, R.drawable.ic_moon, T.t("Tema escuro"), Theme.dark, () -> {
                    dismiss(layer);
                    Theme.dark = !Theme.dark;
                    restyle();
                }),
                quickTile(c, R.drawable.ic_net, T.t("Rede"), net, () -> {
                    dismiss(layer);
                    setPrivacy("net", !net, () -> {});
                }),
                quickTile(c, R.drawable.ic_portrait, T.t("Modo retrato"), Theme.portrait, () -> {
                    dismiss(layer);
                    Theme.portrait = !Theme.portrait;
                    Theme.save();
                    orient();
                }),
                quickTile(c, sound ? R.drawable.ic_sound : R.drawable.ic_mute, T.t("Som"), sound, () -> {
                    dismiss(layer);
                    audio.adjustStreamVolume(AudioManager.STREAM_MUSIC, sound ? AudioManager.ADJUST_MUTE : AudioManager.ADJUST_UNMUTE, 0);
                    toast(sound ? T.t("Sistema mudo") : T.t("Sistema com som"));
                }),
                quickTile(c, R.drawable.ic_screenshot, T.t("Captura de tela"), false, () -> {
                    dismiss(layer);
                    postDelayed(this::screenshot, 300);  // without the panel
                })
            };
            tiles[4].setContentDescription(T.t("Captura de tela"));  // an action: it is never on or off
            LinearLayout line = null;
            for (int i = 0; i < tiles.length; i++) {
                if (i % 2 == 0) {
                    line = new LinearLayout(c);
                    card.addView(line, Ui.wide(10));
                }
                LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(0, Ui.dp(56), 1);
                boolean alone = i == tiles.length - 1 && i % 2 == 0;
                p.setMarginStart(i % 2 == 0 ? 0 : Ui.dp(5));
                p.setMarginEnd(i % 2 == 0 && !alone ? Ui.dp(5) : 0);
                line.addView(tiles[i], p);
            }
            card.addView(brightnessRow(c), Ui.wide(14));
            View center = notify != null && ready ? notify.center(() -> dismiss(layer)) : null;
            if (center != null) card.addView(center, Ui.wide(14));
            ScrollView sc = new ScrollView(c);
            sc.addView(card);
            // almost to the edges; lying on its side, the tiles would get too long
            int wide = getWidth() - getPaddingLeft() - getPaddingRight() - Ui.dp(16);
            LayoutParams p = new LayoutParams(getWidth() > getHeight() ? Math.min(wide, Ui.dp(600)) : wide, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
            p.setMargins(0, barHeight + Ui.dp(4), 0, Ui.dp(10));
            layer.addView(sc, p);
            sc.setTranslationY(-Ui.dp(24));
            sc.animate().translationY(0).setDuration(160).start();
        }, "read", "/sys/kernel/privacy");
    }

    private View brightnessRow(Context c) {
        LinearLayout l = new LinearLayout(c);
        l.setGravity(Gravity.CENTER_VERTICAL);
        int ink = panelInk();
        l.addView(Ui.icon(c, R.drawable.ic_sun, ink, 20));
        SeekBar s = new SeekBar(c);
        s.setContentDescription(T.t("Brilho"));
        s.setMax(100);
        float now = Theme.brightness;
        if (now < 0) now = android.provider.Settings.System.getInt(c.getContentResolver(), android.provider.Settings.System.SCREEN_BRIGHTNESS, 128) / 255f;
        s.setProgress(Math.round(now * 100));
        TextView auto = Ui.bold(Ui.text(c, "A", 15, ink));
        auto.setGravity(Gravity.CENTER);
        Runnable paint = () -> {
            auto.setTextColor(Theme.autoBrightness ? Color.WHITE : ink);
            auto.setBackground(Ui.press(Ui.round(Theme.autoBrightness ? Theme.accent : Theme.button(), 20), 20, ink));
            auto.setContentDescription(T.t("Brilho automático") + (Theme.autoBrightness ? T.t(": ligado") : T.t(": desligado")));
        };
        paint.run();
        auto.setOnClickListener(v -> {
            Theme.autoBrightness = !Theme.autoBrightness;
            Theme.save();
            paint.run();
            sense();
            brighten();
        });
        brightBar = s;
        s.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar b, int v, boolean user) {
                if (!user) return;
                Theme.brightness = Math.max(2, v) / 100f;  // zero would leave the screen black
                if (Theme.autoBrightness) {  // the person chose: the sensor stops deciding
                    Theme.autoBrightness = false;
                    paint.run();
                    sense();
                }
                brighten();
            }

            @Override public void onStartTrackingTouch(SeekBar b) {}
            @Override public void onStopTrackingTouch(SeekBar b) { Theme.save(); }
        });
        l.addView(s, new LinearLayout.LayoutParams(0, Ui.dp(40), 1));
        l.addView(auto, new LinearLayout.LayoutParams(Ui.dp(40), Ui.dp(40)));
        return l;
    }

    // ---------------- automatic brightness ----------------
    private SeekBar brightBar;  // the one of the open panel, moved by the sensor too
    private float sensed = -1;  // brightness chosen by the light sensor, already smoothed
    private boolean sensing;
    private final android.hardware.SensorEventListener light = new android.hardware.SensorEventListener() {
        @Override
        public void onSensorChanged(android.hardware.SensorEvent e) {
            // the eye perceives light on a logarithmic scale: 1 lux is dark, 10000 lux is the sun
            float want = Math.max(0.04f, Math.min(1f, (float) Math.log10(1 + Math.max(0, e.values[0])) / 4f));
            float next = sensed < 0 ? want : sensed + (want - sensed) * 0.25f;  // slowly, so it does not blink
            if (Math.abs(next - sensed) < 0.01f) return;
            sensed = next;
            brighten();
            if (brightBar != null && brightBar.isAttachedToWindow()) brightBar.setProgress(Math.round(sensed * 100));
        }

        @Override public void onAccuracyChanged(android.hardware.Sensor s, int a) {}
    };

    /** The sensor only works while Shield App is on the screen and automatic brightness is on. */
    private void sense() {
        android.hardware.SensorManager m = (android.hardware.SensorManager) getContext().getSystemService(Context.SENSOR_SERVICE);
        android.hardware.Sensor s = m == null ? null : m.getDefaultSensor(android.hardware.Sensor.TYPE_LIGHT);
        boolean want = Theme.autoBrightness && !away && s != null;
        if (want == sensing) return;
        sensing = want;
        if (want) m.registerListener(light, s, android.hardware.SensorManager.SENSOR_DELAY_NORMAL);
        else {
            m.unregisterListener(light);
            sensed = -1;
        }
    }

    /** Only inside Shield App: the brightness of the phone does not change. */
    private void brighten() {
        android.view.Window w = ((Activity) getContext()).getWindow();
        WindowManager.LayoutParams p = w.getAttributes();
        // without a light sensor, automatic follows the phone; until the first reading, the last choice
        p.screenBrightness = !Theme.autoBrightness ? Theme.brightness : !sensing ? -1 : sensed < 0 ? Theme.brightness : sensed;
        w.setAttributes(p);
    }

    /**
     * The system always stands up. Lying down only: a wide video in full screen, or, with portrait
     * mode off, the apps that make use of it (Camera, Video, Gallery), following the phone.
     */
    private void orient() {
        int o = full && wideVideo ? ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                : !Theme.portrait && active != null && active.rotates() ? ActivityInfo.SCREEN_ORIENTATION_SENSOR
                : ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
        ((Activity) getContext()).setRequestedOrientation(o);
    }

    /** Photo of the screen, kept inside Shield OS. Other apps of the phone still cannot take one. */
    private void screenshot() {
        if (lock != null || boot != null || getWidth() == 0) return;
        Bitmap b = Bitmap.createBitmap(getWidth(), getHeight(), Bitmap.Config.ARGB_8888);
        String dir = home() + "/Midia/Capturas";
        String name = "Captura_" + new java.text.SimpleDateFormat("yyyyMMdd_HHmmss", java.util.Locale.ROOT).format(new Date()) + ".png";
        // reads the window itself, so the camera and videos come out too
        PixelCopy.request(((Activity) getContext()).getWindow(), b, ok -> {
            if (ok != PixelCopy.SUCCESS) draw(new Canvas(b));
            shutter();  // only now: the effect does not come out in the picture
            Media.async(() -> {
                Session.now("run", "", "mkdir", "-p", "--", dir);
                String error = null, path = Media.unused(dir, name);
                try (OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(Session.open(path, true))) {
                    b.compress(Bitmap.CompressFormat.PNG, 100, out);
                } catch (IOException e) {
                    error = e.getMessage();
                }
                String err = error;
                Media.ui(() -> {
                    if (err != null) toast(T.t("Não foi possível salvar: %s", err));
                    else {
                        thumbnail(b, path);
                        notify("gallery", T.t("Captura salva na Galeria"), name, null);
                    }
                });
            });
        }, getHandler());
    }

    /** White flash over everything and the camera sound of Android (silent when the phone is). */
    private void shutter() {
        View flash = new View(getContext());
        flash.setBackgroundColor(Color.WHITE);
        flash.setAlpha(0f);
        flash.setClickable(false);
        addView(flash, new LayoutParams(-1, -1));
        flash.animate().alpha(0.85f).setDuration(80).withEndAction(() -> flash.animate().alpha(0f).setDuration(250).withEndAction(() -> removeView(flash))).start();
        try {
            AudioManager am = (AudioManager) getContext().getSystemService(Context.AUDIO_SERVICE);
            if (am == null || am.getRingerMode() == AudioManager.RINGER_MODE_NORMAL) new android.media.MediaActionSound().play(android.media.MediaActionSound.SHUTTER_CLICK);
        } catch (RuntimeException ignored) {
            // no sound on this phone
        }
    }

    private View shotCard;

    /** The capture shrinks into a card in the corner for a few seconds: a tap opens it in the Gallery, a swipe sends it away. */
    private void thumbnail(Bitmap b, String path) {
        if (shotCard != null) removeView(shotCard);
        Context c = getContext();
        int w = Math.max(Ui.dp(96), Math.min(Ui.dp(150), getWidth() / 4)), h = Math.round(w * (float) b.getHeight() / b.getWidth());
        android.widget.ImageView card = new android.widget.ImageView(c);
        card.setImageBitmap(Bitmap.createScaledBitmap(b, w, h, true));
        card.setScaleType(android.widget.ImageView.ScaleType.FIT_XY);
        int pad = Ui.dp(3);
        card.setPadding(pad, pad, pad, pad);
        card.setBackground(Ui.round(Color.WHITE, 10));
        card.setClipToOutline(true);
        card.setElevation(Ui.dp(12));
        card.setContentDescription(T.t("Captura de tela: abrir na Galeria"));
        LayoutParams lp = new LayoutParams(w + 2 * pad, h + 2 * pad, Gravity.BOTTOM | Gravity.START);
        lp.leftMargin = Ui.dp(16);
        lp.bottomMargin = Ui.dp(96);
        addView(card, lp);
        shotCard = card;
        Runnable away = () -> {
            if (shotCard != card) return;
            shotCard = null;
            card.animate().translationX(-card.getWidth() - lp.leftMargin).alpha(0f).setDuration(200).withEndAction(() -> removeView(card)).start();
        };
        // starts covering the screen and goes to the corner
        float from = getWidth() / (float) (w + 2 * pad);
        card.setPivotX(0);
        card.setPivotY(h + 2 * pad);
        card.setScaleX(from);
        card.setScaleY(from);
        card.setTranslationX(-lp.leftMargin);
        card.setTranslationY(lp.bottomMargin);
        card.animate().scaleX(1f).scaleY(1f).translationX(0).translationY(0).setDuration(350).setInterpolator(new android.view.animation.DecelerateInterpolator()).start();
        card.postDelayed(away, 3500);
        float[] down = new float[1];
        card.setOnTouchListener((v, e) -> {
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    down[0] = e.getRawX();
                    v.removeCallbacks(away);
                    return true;
                case MotionEvent.ACTION_MOVE:
                    v.setTranslationX(Math.min(0, e.getRawX() - down[0]) + Math.max(0, e.getRawX() - down[0]) / 3);
                    return true;
                case MotionEvent.ACTION_UP:
                    float dx = e.getRawX() - down[0];
                    if (Math.abs(dx) < Ui.dp(8)) {
                        shotCard = null;
                        removeView(v);
                        launch("gallery", path);
                    } else if (dx < -v.getWidth() / 3f) away.run();
                    else {
                        v.animate().translationX(0).setDuration(150).start();
                        v.postDelayed(away, 2500);
                    }
                    return true;
                case MotionEvent.ACTION_CANCEL:
                    v.animate().translationX(0).setDuration(150).start();
                    v.postDelayed(away, 2500);
                    return true;
                default:
                    return false;
            }
        });
    }

    /** The texts and icons of the panel: white on its dark gray, black on white with the light theme. */
    public static int panelInk() { return Theme.dark ? Color.WHITE : 0xFF000000; }

    private View quickTile(Context c, int icon, String name, boolean on, Runnable tap) {
        LinearLayout l = new LinearLayout(c);
        l.setGravity(Gravity.CENTER_VERTICAL);
        l.setPadding(Ui.dp(16), 0, Ui.dp(10), 0);
        int ink = on ? Color.WHITE : panelInk();
        l.setBackground(Ui.press(Ui.round(on ? Theme.accent : Theme.button(), 28), 28, ink));
        l.addView(Ui.icon(c, icon, ink, 20));
        TextView t = Ui.bold(Ui.text(c, name, 14, ink));
        t.setPadding(Ui.dp(10), 0, 0, 0);
        t.setSingleLine(true);
        l.addView(t);
        l.setContentDescription(name + (on ? T.t(": ligado") : T.t(": desligado")));
        l.setOnClickListener(v -> tap.run());
        return l;
    }
}
