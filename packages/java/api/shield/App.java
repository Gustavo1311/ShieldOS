package shield;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.List;
import java.util.function.Consumer;

/**
 * A program with a window. screen() says what to show and runs again after every tap, so it is
 * enough to change the variables.
 */
public abstract class App {
    private static final class Screen {
        final String title;
        final Runnable draw;

        Screen(String title, Runnable draw) {
            this.title = title;
            this.draw = draw;
        }
    }

    private static final class Timer {
        long every, next;
        Runnable what;
    }

    private static final String[] WAKE = {"", "wake", "", ""};
    private final Deque<Screen> open = new ArrayDeque<>();
    private final Deque<List<Object>> drawn = new ArrayDeque<>();  // a tap may refer to a frame that was just replaced
    private final List<Timer> timers = new ArrayList<>();
    private final List<Runnable> tasks = new ArrayList<>();
    private List<Object> frame, actions;
    private int seq;
    private String ack = "0", notice = "", title = "";
    private boolean paused;
    private Thread ui;

    /** What the window shows. */
    protected abstract void screen();

    /** Runs once, before the window appears. */
    protected void start() {}

    // ---------- elements, only inside a screen ----------

    private void element(String type, Object action, Object text, String extra) {
        if (frame == null || Thread.currentThread() != ui)
            throw new IllegalStateException(Shield.english() ? "elements can only be created inside screen()" : "os elementos só podem ser criados dentro de screen()");
        frame.add(type);
        frame.add(action == null ? -1 : actions.size());
        frame.add(String.valueOf(text));
        frame.add(extra);
        if (action != null) actions.add(action);
    }

    protected final void title(Object text) { element("title", null, text, ""); }

    protected final void text(Object text) { element("text", null, text, ""); }

    protected final void button(Object label, Runnable tapped) { element("button", tapped, label, ""); }

    /** A line of a list. */
    protected final void item(Object text, Runnable tapped) { element("item", tapped, text, ""); }

    protected final void item(Object text) { element("item", null, text, ""); }

    protected final void input(String label, String value, Consumer<String> typed) { element("input", typed, label, value); }

    protected final void toggle(String label, boolean on, Consumer<Boolean> changed) {
        Consumer<String> c = v -> changed.accept(v.equals("1"));
        element("switch", c, label, on ? "1" : "");
    }

    /** From 0 to 100. */
    protected final void progress(double percent) { element("progress", null, percent, ""); }

    protected final void space() { element("space", null, "", ""); }

    /** Side by side. */
    protected final void row(Runnable elements) {
        element("row", null, "", "");
        elements.run();
        element("end", null, "", "");
    }

    // ---------- actions ----------

    /** Short notice at the bottom of the screen. */
    protected final synchronized void message(Object text) {
        notice = String.valueOf(text);
        refresh();
    }

    /** Opens another screen; Back returns to this one. */
    protected final void open(String title, Runnable screen) { open.push(new Screen(title, screen)); }

    protected final void back() { if (open.size() > 1) open.pop(); }

    /** Repeats while the window is visible. */
    protected final void every(double seconds, Runnable what) {
        Timer t = new Timer();
        t.every = Math.max(50, (long) (seconds * 1000));
        t.next = now() + t.every;
        t.what = what;
        synchronized (tasks) {
            tasks.add(() -> timers.add(t));
        }
        refresh();
    }

    /** For slow work, such as the internet: the window keeps answering. Then "done" runs and the screen is updated. */
    protected final void background(Runnable work, Runnable done) {
        Thread t = new Thread(() -> {
            try {
                work.run();
                later(done);
            } catch (Throwable e) {
                later(() -> { throw e instanceof RuntimeException ? (RuntimeException) e : new RuntimeException(e); });
            }
        });
        t.setDaemon(true);
        t.start();
    }

    /** Runs in the thread of the window, from any thread. */
    protected final void later(Runnable what) {
        synchronized (tasks) {
            tasks.add(what);
        }
        refresh();
    }

    /** Shows the screen again. Only needed when another thread changed something. */
    protected final void refresh() { Channel.events.add(WAKE); }

    // ---------- window ----------

    private static long now() { return System.nanoTime() / 1000000; }

    private void draw() {
        Screen s = open.peek();
        frame = new ArrayList<>();
        actions = new ArrayList<>();
        s.draw.run();
        List<Object> f = new ArrayList<>();
        f.add("frame");
        f.add(ack);
        f.add(s.title.isEmpty() ? title : s.title);
        f.add(open.size());
        synchronized (this) {
            f.add(notice);
            notice = "";
        }
        f.addAll(frame);
        frame = null;
        drawn.addFirst(actions);
        if (drawn.size() > 5) drawn.removeLast();
        seq++;
        Channel.ask(f.toArray());
    }

    @SuppressWarnings("unchecked")
    private void event(String[] e) {
        ack = e[0];
        if (e[1].equals("pause")) paused = true;
        else if (e[1].equals("resume")) paused = false;
        else if (e[1].equals("back")) back();
        else if (e[1].equals("tap") || e[1].equals("value")) {  // newer windows send events this version does not know
            if (e[2].indexOf(':') < 0) return;
            int colon = e[2].indexOf(':'), old = seq - Integer.parseInt(e[2].substring(0, colon)), id = Integer.parseInt(e[2].substring(colon + 1));
            if (old < 0 || old >= drawn.size() || id < 0) return;
            List<Object> a = new ArrayList<>(drawn).get(old);
            if (id >= a.size()) return;
            Object x = a.get(id);
            if (e[1].equals("tap") && x instanceof Runnable) ((Runnable) x).run();
            else if (e[1].equals("value") && x instanceof Consumer) ((Consumer<String>) x).accept(e[3]);
        }
    }

    final void loop(String name) throws InterruptedException {
        ui = Thread.currentThread();
        title = name;
        open.push(new Screen("", this::screen));
        start();
        draw();
        for (;;) {
            long wait = 60000;
            if (!paused) for (Timer t : timers) wait = Math.min(wait, Math.max(0, t.next - now()));
            String[] e = Channel.events.poll(wait, java.util.concurrent.TimeUnit.MILLISECONDS);
            boolean dirty = false;
            while (e != null) {
                if (e != WAKE) event(e);
                dirty |= !e[1].equals("pause") && !e[1].equals("resume");
                e = Channel.events.poll();
            }
            List<Runnable> now;
            synchronized (tasks) {
                now = new ArrayList<>(tasks);
                tasks.clear();
            }
            for (Runnable r : now) r.run();
            if (!paused) for (Timer t : new ArrayList<>(timers)) if (t.next <= now()) {
                t.what.run();
                t.next = now() + t.every;
                dirty = true;
            }
            if (dirty) draw();
        }
    }

    /** Last frame: explains why the program stopped. */
    final void failed(String why) { Channel.call("frame", ack, title, 1, "", "error", -1, why, ""); }
}
