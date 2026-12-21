package com.shield.app.ui;

import android.view.MotionEvent;
import android.view.View;

import java.util.List;

/**
 * Parts of the system that come in packages and are updated by spi: the home screen (shield-ui),
 * the lock screen (shield-security), the gestures (shield-touchscreen), the notifications (shield-notify)
 * and the updates (system-update). The kernel only hands over
 * their code if it is signed with the key of the APK. When one is missing or breaks, the Shell uses the
 * simple version kept in the APK (safe mode).
 */
public final class Modules {
    private Modules() {}

    /** What the home screen shows. */
    public static final int HOME = 0, APPS = 1, WINDOWS = 2;

    /** Packages of each part, in the order they are loaded. */
    public static final String SECURITY = "shield-security", TOUCH = "shield-touchscreen", UI = "shield-ui",
            NOTIFY = "shield-notify", UPDATE = "system-update", USB = "shield-usb";
    /** Optional parts that work in the background while the account is open (an app can be removed). */
    public static final String MAIL = "mail";

    /** Home screen, app menu and open windows. Built with new X(Shell). */
    public interface Home {
        View view();
        int mode();
        void show(int mode);
        /** The list of apps or the windows changed. */
        void rebuild();
        /** Once a minute. */
        void tick();
        /** Someone logged in: reads the bar and the home screen of the person. */
        void loggedIn();
    }

    /** Lock screen of one account. */
    public interface Lock {
        View view();
        void tick();
        /** Android Back button. */
        void back();
    }

    /** Creates the lock screens. Built with new X(Shell). Passwords are always checked by the kernel. */
    public interface Security {
        Lock lock(String user);
    }

    /** Touches on the line at the bottom and on the top bar. Built with new X(Shell). */
    public interface Touch {
        boolean handle(View v, MotionEvent e);
        boolean bar(View v, MotionEvent e);
    }

    /**
     * Notifications inside Shield OS: banner, list in the panel and alarms at a time (while Shield App is open;
     * what came due with it closed shows up when it opens). Built with new X(Shell); data of the account.
     */
    public interface Notify {
        /** app: id of the app opened by a tap, with arg. */
        void post(String app, String title, String text, String arg);
        /** repeat: "", "day", "week", "month" or "year". The same id replaces the previous one. */
        void schedule(String id, long when, String title, String text, String app, String arg, String repeat);
        void cancel(String id);
        /** A notification that stays in the panel, one for each app, until title is null. */
        default void pin(String app, String title) {}
        /** The same, with how far it is (0 to 100), or -1. */
        default void pin(String app, String title, int percent) { pin(app, title); }
        /** Once a minute. */
        void tick();
        /** Someone logged in: reads what was saved for the person. */
        void loggedIn();
        /** List for the panel, or null when there is nothing. close: closes the panel. */
        View center(Runnable close);
        int count();
        void clear();
        // settings (shield-notify has its own page in Settings)
        boolean quiet();
        void quiet(boolean on);
        boolean allowed(String app);
        void allow(String app, boolean on);
        /** Apps that have already notified. */
        List<String> apps();
    }

    /** Looks for new versions of the packages and of Shield App. Built with new X(Shell). */
    public interface Update {
        void loggedIn();
        /** Once a minute: looks once a day when automatic. */
        void tick();
        /** Looks now; done runs on the screen thread. */
        void check(Runnable done);
        /** Last search: package, installed version, new version, title, "ok" or why it cannot be installed yet. */
        List<String[]> available();
        /** Newer build of Shield App, or 0. */
        int apk();
        /** Error of the last search, or null. */
        String error();
        /** When it last looked (milliseconds), or 0. */
        long checked();
        boolean auto();
        void auto(boolean on);
        /** Installs the new versions of the packages, or only pkg. */
        void install(String pkg, Runnable done);
        /** Downloads the new Shield App and asks Android to install it. */
        void installApk(Runnable done);
        /** The news of the new Shield App in the language of the system, one item per line ("" when unknown). */
        default String notes() { return ""; }
        /** Shows the message "Update available", with the news. */
        default void showNews() {}
        /** Tests only: pretends a new Shield App with these news. */
        default void pretend(int build, String notes) {}
    }

    /** USB devices: notices when they come and go. Built with new X(Shell). */
    public interface Usb {
        void loggedIn();
        /** A device was plugged in (attached) or taken out: vid:pid, kind, maker, name. */
        void changed(boolean attached, String[] device);
        /** Android mounted (on) or took away a removable drive. */
        void drive(boolean on, String name);
    }

    /** Works in the background while the account is open, like the mail that looks for new messages. */
    public interface Background {
        void loggedIn();
        /** Once a minute. */
        void tick();
    }
}
