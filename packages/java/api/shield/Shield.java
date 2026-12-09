package shield;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.util.Properties;

/**
 * What a program can do in Shield OS. The permissions (files, commands, net, location, sensors and
 * vibrator) are found by Shield Compiler and can be turned off in Settings > Apps.
 */
public final class Shield {
    static String[] info = {"", "", "", "pt"};  // user, home, data folder, language
    private static Properties saved;

    private Shield() {}

    static boolean english() { return info[3].equals("en"); }

    public static String user() { return info[0]; }

    /** Personal folder, such as /home/ana. */
    public static String home() { return info[1]; }

    /** Folder of this program. Using it needs no permission. */
    public static String data() { return info[2]; }

    /** "pt" or "en". */
    public static String language() { return info[3]; }

    // ---------- files (permission "files" outside data()) ----------

    private static String path(String p) { return p.startsWith("/") ? p : data() + "/" + p; }

    /** A name without / at the start is inside data(). */
    public static byte[] readBytes(String path) { return Channel.ask("read", path(path)); }

    public static String read(String path) { return Channel.text(readBytes(path)); }

    public static void write(String path, byte[] content) { Channel.ask("write", path(path), "", content); }

    public static void write(String path, String content) { write(path, Channel.bytes(content)); }

    public static void append(String path, String content) { Channel.ask("write", path(path), "a", Channel.bytes(content)); }

    /** Names inside a folder; the ones of folders end with /. */
    public static String[] list(String path) {
        String s = Channel.text(Channel.ask("list", path(path)));
        return s.isEmpty() ? new String[0] : s.split("\n");
    }

    public static boolean exists(String path) { return Channel.text(Channel.call("stat", path(path))[0]).equals("0"); }

    public static void makeFolder(String path) { Channel.ask("mkdir", path(path)); }

    /** A folder has to be empty. */
    public static void delete(String path) { Channel.ask("delete", path(path)); }

    public static void move(String from, String to) { Channel.ask("move", path(from), path(to)); }

    // ---------- values kept after closing ----------

    private static synchronized Properties saved() {
        if (saved != null) return saved;
        Properties p = new Properties();
        if (exists("saved")) {
            try {
                p.load(new ByteArrayInputStream(readBytes("saved")));
            } catch (IOException | IllegalArgumentException e) {
                // starts again
            }
        }
        return saved = p;
    }

    public static synchronized void save(String name, Object value) {
        saved().setProperty(name, String.valueOf(value));
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        try {
            saved.store(o, null);
        } catch (IOException e) {
            throw new IllegalStateException(e);
        }
        write("saved", o.toByteArray());
    }

    public static String load(String name, String otherwise) { return saved().getProperty(name, otherwise); }

    public static int load(String name, int otherwise) {
        try {
            return Integer.parseInt(load(name, ""));
        } catch (NumberFormatException e) {
            return otherwise;
        }
    }

    public static double load(String name, double otherwise) {
        try {
            return Double.parseDouble(load(name, ""));
        } catch (NumberFormatException e) {
            return otherwise;
        }
    }

    public static boolean load(String name, boolean otherwise) { return Boolean.parseBoolean(load(name, String.valueOf(otherwise))); }

    // ---------- system ----------

    /** Runs a command of the Terminal (permission "commands") and answers what it showed. */
    public static String run(String command) { return Channel.text(Channel.ask("run", "", command)); }

    /** Content of an address (permission "net" and the firewall). */
    public static String fetch(String url) { return Channel.text(fetchBytes(url)); }

    public static byte[] fetchBytes(String url) { return Channel.ask("fetch", url); }

    private static double[] numbers(String device) {
        String[] f = Channel.text(Channel.ask("read", "/dev/" + device)).trim().split("\\s+");
        double[] v = new double[f.length];
        int n = 0;
        for (String s : f) {
            try {
                v[n] = Double.parseDouble(s);
                n++;
            } catch (NumberFormatException e) {
                // a unit or a name
            }
        }
        return java.util.Arrays.copyOf(v, n);
    }

    /** Latitude and longitude. */
    public static double[] location() { return numbers("location"); }

    /** accel, gyro, light or magnetic. */
    public static double[] sensor(String name) { return numbers("sensors/" + name); }

    public static void vibrate(int milliseconds) { Channel.ask("write", "/dev/vibrator", "", Channel.bytes(String.valueOf(Math.max(1, Math.min(5000, milliseconds))))); }

    /** From 0 to 100. */
    public static int battery() { return Integer.parseInt(Channel.text(Channel.ask("read", "/sys/class/power_supply/battery/capacity")).trim()); }

    /** Ends the program. The number is seen by who started it in the Terminal. */
    public static void exit(int status) {
        System.out.flush();
        System.err.flush();
        Channel.call("exit", status);
        Runtime.getRuntime().halt(status);
    }
}
