package com.shield.app.ui.apps;

import android.content.Context;
import android.graphics.Color;
import android.text.InputType;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.text.DateFormat;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Calendar;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * Calendar of Shield OS: month, week and day, events with repetition and reminder, and the national
 * holidays of the country of the device (/usr/share/holidays, every country). The events stay in /data/System/<account>/shield-calendar/eventos.tsv; the reminders
 * are notifications of Shield OS (shield-notify).
 */
public final class CalendarApp extends ShellApp {
    static final int MONTH = 0, WEEK = 1, DAY = 2;
    /** Minutes before the start; -1 is without reminder. */
    static final int[] REMIND = {-1, 0, 5, 15, 60, 1440};
    static final String[] REPEAT = {"", "day", "week", "month", "year"};

    /** An event: start and end in milliseconds; all day starts at midnight. */
    static final class Event {
        String id, title = "", place = "", notes = "", repeat = "";
        long start, end;
        boolean allDay;
        int remind = 15;
    }

    /** One time an event happens (a repetition starts at another day). */
    static final class Occurrence {
        final Event e;
        final long start, end;

        Occurrence(Event e, long start, long end) {
            this.e = e;
            this.start = start;
            this.end = end;
        }
    }

    private final List<Event> events = new ArrayList<>();
    private int mode = MONTH;
    private final Calendar day = Calendar.getInstance();  // the chosen day
    private Page page;
    private boolean loaded;
    private Object pending;

    public CalendarApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    private String dir() { return shell.dataDir("shield-calendar"); }

    private String file() { return dir() + "/eventos.tsv"; }

    @Override
    public void start() {
        page = page(T.t("Calendário"));
        page.action(R.drawable.ic_calendar, T.t("Hoje"), v -> {
            day.setTimeInMillis(System.currentTimeMillis());
            show();
        });
        page.action(R.drawable.ic_search, T.t("Ir para data"), v -> shell.ask(T.t("Ir para data"), T.t("Dia, mês e ano"), T.t("dd/mm/aaaa"), null, false, T.t("Ir"), s -> {
                    long d = parseDate(s);
                    if (d < 0) shell.toast(T.t("Data inválida. Use dd/mm/aaaa"));
                    else {
                        day.setTimeInMillis(d);
                        show();
                    }
                }));
        page.action(R.drawable.ic_language, T.t("Feriados"), v -> holidayMenu());
        page.action(R.drawable.ic_plus, T.t("Novo evento"), v -> edit(null));
        push(page);
        if (loaded) loadHolidays(this::show);
        else load();
    }

    @Override
    public void open(Object arg) {
        if (!loaded) pending = arg;  // a tapped notification: opens the event when it is read
        else openEvent(String.valueOf(arg));
    }

    private void openEvent(String id) {
        for (Event e : events)
            if (e.id.equals(id)) {
                day.setTimeInMillis(System.currentTimeMillis());
                mode = DAY;
                show();
                edit(e);
                return;
            }
    }

    // ---------- file ----------

    private void load() {
        page.body(Ui.status(c, R.drawable.ic_calendar, T.t("Abrindo…"), null));
        Session.call(a -> {
            if (a.ok()) for (String l : a.text().split("\n")) if (l.startsWith("feriados=")) holidayChoice = l.substring(9).trim();
            loadHolidays(this::loadEvents);
        }, "read", dir() + "/ajustes");
    }

    private void loadEvents() {
        Session.call(r -> {
            events.clear();
            if (r.ok()) for (String l : r.text().split("\n")) {
                Event e = parse(l);
                if (e != null) events.add(e);
            }
            loaded = true;
            show();
            if (pending != null) {
                Object p = pending;
                pending = null;
                openEvent(String.valueOf(p));
            }
        }, "read", file());
    }

    private void save() {
        StringBuilder b = new StringBuilder("# Calendário do Shield OS: id, início, fim, dia inteiro, repetição, lembrete, título, local, observações\n");
        for (Event e : events)
            b.append(String.join("\t", e.id, String.valueOf(e.start), String.valueOf(e.end), e.allDay ? "1" : "0", e.repeat,
                    String.valueOf(e.remind), esc(e.title), esc(e.place), esc(e.notes))).append('\n');
        String text = b.toString();
        Session.call(m -> Session.call(r -> {
            if (!r.ok()) shell.toast(T.t("Não foi possível salvar: %s", r.error()));
        }, "write", file(), text), "run", "", "mkdir", "-p", "--", dir());
    }

    static String esc(String s) { return s.replace("\\", "\\\\").replace("\t", "\\t").replace("\n", "\\n"); }

    static String unesc(String s) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char ch = s.charAt(i);
            if (ch == '\\' && i + 1 < s.length()) {
                char n = s.charAt(++i);
                b.append(n == 't' ? '\t' : n == 'n' ? '\n' : n);
            } else b.append(ch);
        }
        return b.toString();
    }

    static Event parse(String l) {
        if (l.isEmpty() || l.startsWith("#")) return null;
        String[] f = l.split("\t", -1);
        if (f.length < 9) return null;
        try {
            Event e = new Event();
            e.id = f[0];
            e.start = Long.parseLong(f[1]);
            e.end = Long.parseLong(f[2]);
            e.allDay = f[3].equals("1");
            e.repeat = f[4];
            e.remind = Integer.parseInt(f[5]);
            e.title = unesc(f[6]);
            e.place = unesc(f[7]);
            e.notes = unesc(f[8]);
            return e;
        } catch (NumberFormatException x) {
            return null;
        }
    }

    // ---------- dates ----------

    static Calendar midnight(long t) {
        Calendar k = Calendar.getInstance();
        k.setTimeInMillis(t);
        k.set(Calendar.HOUR_OF_DAY, 0);
        k.set(Calendar.MINUTE, 0);
        k.set(Calendar.SECOND, 0);
        k.set(Calendar.MILLISECOND, 0);
        return k;
    }

    static boolean sameDay(long a, long b) {
        Calendar x = midnight(a), y = midnight(b);
        return x.getTimeInMillis() == y.getTimeInMillis();
    }

    static int field(String repeat) {
        switch (repeat) {
            case "day": return Calendar.DAY_OF_MONTH;
            case "week": return Calendar.WEEK_OF_YEAR;
            case "month": return Calendar.MONTH;
            case "year": return Calendar.YEAR;
            default: return -1;
        }
    }

    /** The times the event happens between from and to (end exclusive). */
    static List<Occurrence> between(List<Event> evs, long from, long to) {
        List<Occurrence> out = new ArrayList<>();
        for (Event e : evs) {
            long len = Math.max(0, e.end - e.start);
            int f = field(e.repeat);
            Calendar k = Calendar.getInstance();
            k.setTimeInMillis(e.start);
            for (int n = 1; n <= 100000; n++) {
                long s = k.getTimeInMillis();
                if (s >= to) break;
                if (s + Math.max(len, 1) > from) out.add(new Occurrence(e, s, s + len));
                if (f < 0) break;
                // the next one, counted from the first so the 31st of a month does not slide to the 28th
                k.setTimeInMillis(e.start);
                k.add(f, n);
            }
        }
        out.sort((a, b) -> a.e.allDay != b.e.allDay ? (a.e.allDay ? -1 : 1) : Long.compare(a.start, b.start));
        return out;
    }

    static List<Occurrence> on(List<Event> evs, long dayStart) {
        Calendar k = midnight(dayStart);
        long a = k.getTimeInMillis();
        k.add(Calendar.DAY_OF_MONTH, 1);
        return between(evs, a, k.getTimeInMillis());
    }

    /** Portuguese-speaking countries: their holidays keep the local name in Portuguese. */
    private static final List<String> PORTUGUESE = java.util.Arrays.asList("BR", "PT", "AO", "MZ", "CV", "GW", "ST", "TL");
    private static final java.util.Map<String, List<String>> HOLIDAYS = new java.util.HashMap<>();
    private static String loadedHolidays;  // country and language of HOLIDAYS
    /** auto (country of "Idioma e região" or of the device), none, or a country (two letters). */
    private String holidayChoice = "auto";

    private String holidayCountry() {
        return holidayChoice.equals("auto") ? T.country() : holidayChoice.equals("none") ? "" : holidayChoice;
    }

    /** Reads the holidays of the country in use (/usr/share/holidays/<CC>.tsv), once per country and language. */
    private void loadHolidays(Runnable then) {
        String cc = holidayCountry(), key = cc + "/" + T.lang();
        if (key.equals(loadedHolidays) || cc.isEmpty()) {
            if (cc.isEmpty()) {
                HOLIDAYS.clear();
                loadedHolidays = key;
            }
            then.run();
            return;
        }
        Session.call(r -> {
            HOLIDAYS.clear();
            loadedHolidays = key;
            boolean local = T.lang().equals("pt") && PORTUGUESE.contains(cc);
            if (r.ok()) for (String l : r.text().split("\n")) {
                String[] f = l.split("\t");
                if (f.length < 3) continue;
                String name = local ? f[1] : f[2];
                List<String> day = HOLIDAYS.get(f[0]);
                if (day == null) HOLIDAYS.put(f[0], day = new ArrayList<>());
                if (!day.contains(name)) day.add(name);
            }
            then.run();
        }, "read", "/usr/share/holidays/" + cc + ".tsv");
    }

    /** National holidays of the chosen country on the day, or an empty list. */
    static List<String> holidays(long t) {
        List<String> day = HOLIDAYS.get(new SimpleDateFormat("yyyy-MM-dd", Locale.ROOT).format(new Date(midnight(t).getTimeInMillis())));
        return day == null ? new ArrayList<>() : day;
    }

    private String holidayLabel() {
        String cc = holidayCountry();
        return cc.isEmpty() ? T.t("Feriado nacional") : T.t("Feriado nacional · %s", T.countryName(cc));
    }

    /** Choice of the country of the holidays, with search. */
    private void holidayMenu() {
        Page p = page(T.t("Feriados"));
        p.action(R.drawable.ic_search, T.t("Buscar país"), v -> shell.ask(T.t("Buscar país"), T.t("Exemplo: Portugal, Japão, Argentina"), T.t("País"), null, false, T.t("Buscar"), q -> holidayList(p, q)));
        push(p);
        holidayList(p, null);
    }

    private static String strip(String s) {
        return java.text.Normalizer.normalize(s, java.text.Normalizer.Form.NFD).replaceAll("\\p{M}", "").toLowerCase(Locale.ROOT);
    }

    private void holidayList(Page p, String filter) {
        Session.call(r -> {
            String f = filter == null ? "" : strip(filter.trim());
            List<String[]> all = new ArrayList<>();
            if (r.ok()) for (String l : r.text().split("\n")) {
                String[] x = l.split("\t");
                if (x.length < 2) continue;
                String name = T.countryName(x[0]);
                if (f.isEmpty() || strip(name + " " + x[1] + " " + x[0]).contains(f)) all.add(new String[] {x[0], name});
            }
            java.text.Collator col = java.text.Collator.getInstance(T.locale());
            java.util.Collections.sort(all, (a, b) -> col.compare(a[1], b[1]));
            Ui.Group top = new Ui.Group(c, null, null);
            String device = T.country();
            top.add(Ui.row(c, 0, T.t("Automático"), device.isEmpty() ? T.t("Região do aparelho desconhecida") : T.countryName(device),
                    holidayChoice.equals("auto") ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> pickHolidays("auto")));
            top.add(Ui.row(c, 0, T.t("Não mostrar feriados"), null, holidayChoice.equals("none") ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> pickHolidays("none")));
            Ui.Group list = new Ui.Group(c, f.isEmpty() ? T.t("Países") : T.t("Resultados para “%s”", filter), null);
            for (String[] x : all)
                list.add(Ui.row(c, 0, x[1], x[0], holidayChoice.equals(x[0]) ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> pickHolidays(x[0])));
            p.body(Ui.page(c, f.isEmpty() ? top : null, all.isEmpty() ? Ui.status(c, R.drawable.ic_search, T.t("Nenhum país encontrado"), null) : list));
        }, "read", "/usr/share/holidays/index.tsv");
    }

    private void pickHolidays(String choice) {
        holidayChoice = choice;
        Session.call(null, "write", dir() + "/ajustes", "feriados=" + choice + "\n");
        pop();
        loadHolidays(() -> {
            String cc = holidayCountry();
            if (!cc.isEmpty() && HOLIDAYS.isEmpty()) shell.toast(T.t("Sem feriados para %s", T.countryName(cc)));
            show();
        });
    }

    private String pattern(String skeleton) { return android.text.format.DateFormat.getBestDateTimePattern(T.locale(), skeleton); }

    private String fmt(String skeleton, long t) { return new SimpleDateFormat(pattern(skeleton), T.locale()).format(new Date(t)); }

    private String time(long t) { return T.time(c).format(new Date(t)); }

    static String date(long t) { return new SimpleDateFormat("dd/MM/yyyy", Locale.ROOT).format(new Date(t)); }

    static String hour(long t) { return new SimpleDateFormat("HH:mm", Locale.ROOT).format(new Date(t)); }

    /** dd/mm/yyyy at midnight, or -1. */
    static long parseDate(String s) {
        String[] p = s.trim().split("[/.\\-]");
        try {
            if (p.length != 3) return -1;
            int d = Integer.parseInt(p[0].trim()), m = Integer.parseInt(p[1].trim()), y = Integer.parseInt(p[2].trim());
            if (y < 100) y += 2000;
            Calendar k = Calendar.getInstance();
            k.clear();
            k.setLenient(false);
            k.set(y, m - 1, d);
            return k.getTimeInMillis();
        } catch (RuntimeException e) {
            return -1;
        }
    }

    /** hh:mm in minutes, or -1. */
    static int parseHour(String s) {
        String[] p = s.trim().replace('h', ':').split(":");
        try {
            int h = Integer.parseInt(p[0].trim()), m = p.length > 1 && !p[1].trim().isEmpty() ? Integer.parseInt(p[1].trim()) : 0;
            return h < 0 || h > 23 || m < 0 || m > 59 ? -1 : h * 60 + m;
        } catch (RuntimeException e) {
            return -1;
        }
    }

    // ---------- screens ----------

    private void move(int d) {
        day.add(mode == MONTH ? Calendar.MONTH : mode == WEEK ? Calendar.WEEK_OF_YEAR : Calendar.DAY_OF_MONTH, d);
        show();
    }

    private void show() {
        if (!loaded) return;
        LinearLayout col = Ui.column(c);
        // title with the arrows
        LinearLayout head = new LinearLayout(c);
        head.setGravity(Gravity.CENTER_VERTICAL);
        head.addView(Ui.iconButton(c, R.drawable.ic_back, T.t("Anterior"), Theme.fg(), v -> move(-1)));
        TextView title = Ui.bold(Ui.text(c, title(), 18, Theme.fg()));
        title.setGravity(Gravity.CENTER);
        head.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
        head.addView(Ui.iconButton(c, R.drawable.ic_next, T.t("Próximo"), Theme.fg(), v -> move(1)));
        col.addView(head, new LinearLayout.LayoutParams(-1, Ui.dp(52)));
        // month, week, day
        LinearLayout tabs = new LinearLayout(c);
        tabs.setPadding(Ui.dp(12), 0, Ui.dp(12), Ui.dp(6));
        String[] names = {T.t("Mês"), T.t("Semana"), T.t("Dia")};
        for (int i = 0; i < 3; i++) {
            int m = i;
            TextView b = Ui.button(c, names[i], i == mode ? Ui.SUGGESTED : Ui.FLAT, v -> {
                mode = m;
                show();
            });
            b.setContentDescription(names[i] + (i == mode ? T.t(": ligado") : ""));
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1);
            lp.setMargins(Ui.dp(3), 0, Ui.dp(3), 0);
            tabs.addView(b, lp);
        }
        col.addView(tabs, Ui.wide(0));
        Swipe body = new Swipe(c);
        body.addView(mode == MONTH ? month() : mode == WEEK ? week() : day(), new FrameLayout.LayoutParams(-1, -1));
        col.addView(body, new LinearLayout.LayoutParams(-1, 0, 1));
        page.body(col);
    }

    private String title() {
        long t = day.getTimeInMillis();
        if (mode == MONTH) return cap(fmt("MMMMyyyy", t));
        if (mode == DAY) return cap(DateFormat.getDateInstance(DateFormat.FULL, T.locale()).format(new Date(t)));
        Calendar a = weekStart();
        long first = a.getTimeInMillis();
        a.add(Calendar.DAY_OF_MONTH, 6);
        return fmt("dMMM", first) + " – " + fmt("dMMMyyyy", a.getTimeInMillis());
    }

    private static String cap(String s) { return s.isEmpty() ? s : s.substring(0, 1).toUpperCase() + s.substring(1); }

    private Calendar weekStart() {
        Calendar k = midnight(day.getTimeInMillis());
        int first = T.firstDayOfWeek();
        while (k.get(Calendar.DAY_OF_WEEK) != first) k.add(Calendar.DAY_OF_MONTH, -1);
        return k;
    }

    /** Swiping sideways goes to the next or the previous month, week or day. */
    private final class Swipe extends FrameLayout {
        private float x0, y0;
        private boolean mine;

        Swipe(Context c) { super(c); }

        @Override
        public boolean onInterceptTouchEvent(MotionEvent e) {
            int slop = ViewConfiguration.get(getContext()).getScaledTouchSlop();
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    x0 = e.getX();
                    y0 = e.getY();
                    mine = false;
                    break;
                case MotionEvent.ACTION_MOVE:
                    float dx = e.getX() - x0, dy = e.getY() - y0;
                    if (Math.abs(dx) > 3 * slop && Math.abs(dx) > 2 * Math.abs(dy)) mine = true;
                    break;
            }
            return mine;
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (e.getActionMasked() == MotionEvent.ACTION_UP) {
                float dx = e.getX() - x0;
                if (mine && Math.abs(dx) > Ui.dp(60)) move(dx < 0 ? 1 : -1);
                mine = false;
            }
            return true;
        }
    }

    /** Grid of the month; the chosen day shows its events below. */
    private View month() {
        LinearLayout col = Ui.column(c);
        col.setPadding(Ui.dp(8), 0, Ui.dp(8), Ui.dp(12));
        Calendar first = midnight(day.getTimeInMillis());
        first.set(Calendar.DAY_OF_MONTH, 1);
        int month = first.get(Calendar.MONTH);
        Calendar k = (Calendar) first.clone();
        int fdow = T.firstDayOfWeek();
        while (k.get(Calendar.DAY_OF_WEEK) != fdow) k.add(Calendar.DAY_OF_MONTH, -1);
        // initials of the days of the week
        LinearLayout names = new LinearLayout(c);
        Calendar n = (Calendar) k.clone();
        for (int i = 0; i < 7; i++) {
            TextView t = Ui.text(c, fmt("EEEEE", n.getTimeInMillis()).toUpperCase(), 13, Theme.dim());
            t.setGravity(Gravity.CENTER);
            names.addView(t, new LinearLayout.LayoutParams(0, Ui.dp(24), 1));
            n.add(Calendar.DAY_OF_MONTH, 1);
        }
        col.addView(names, Ui.wide(0));
        Calendar end = (Calendar) k.clone();
        end.add(Calendar.DAY_OF_MONTH, 42);
        List<Occurrence> all = between(events, k.getTimeInMillis(), end.getTimeInMillis());
        long today = midnight(System.currentTimeMillis()).getTimeInMillis(), chosen = midnight(day.getTimeInMillis()).getTimeInMillis();
        for (int w = 0; w < 6; w++) {
            LinearLayout row = new LinearLayout(c);
            for (int i = 0; i < 7; i++) {
                long t = k.getTimeInMillis();
                Calendar next = (Calendar) k.clone();
                next.add(Calendar.DAY_OF_MONTH, 1);
                int count = 0;
                for (Occurrence o : all) if (o.start < next.getTimeInMillis() && Math.max(o.end, o.start + 1) > t) count++;
                row.addView(cell(t, k.get(Calendar.MONTH) == month, t == today, t == chosen, holidays(t), count), new LinearLayout.LayoutParams(0, Ui.dp(52), 1));
                k.add(Calendar.DAY_OF_MONTH, 1);
            }
            col.addView(row, Ui.wide(0));
        }
        col.addView(agenda(chosen), Ui.wide(12));
        ScrollView sc = new ScrollView(c);
        sc.addView(col);
        return sc;
    }

    private View cell(long t, boolean inMonth, boolean today, boolean chosen, List<String> hol, int count) {
        LinearLayout l = Ui.column(c);
        l.setGravity(Gravity.CENTER);
        Calendar k = midnight(t);
        TextView num = Ui.text(c, String.valueOf(k.get(Calendar.DAY_OF_MONTH)), 15,
                today ? Color.WHITE : !hol.isEmpty() ? Theme.danger() : inMonth ? Theme.fg() : Theme.dim());
        num.setGravity(Gravity.CENTER);
        if (today) num.setBackground(Ui.round(Theme.accent, 15));
        if (!inMonth) num.setAlpha(0.55f);
        l.addView(num, new LinearLayout.LayoutParams(Ui.dp(30), Ui.dp(30)));
        LinearLayout dots = new LinearLayout(c);
        dots.setGravity(Gravity.CENTER);
        for (int i = 0; i < Math.min(3, count); i++) {
            View d = new View(c);
            d.setBackground(Ui.round(Theme.accent, 3));
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(Ui.dp(5), Ui.dp(5));
            lp.setMargins(Ui.dp(1), Ui.dp(2), Ui.dp(1), 0);
            dots.addView(d, lp);
        }
        l.addView(dots, new LinearLayout.LayoutParams(-1, Ui.dp(8)));
        if (chosen) l.setBackground(Ui.round(Theme.button(), 12));
        else l.setBackground(Ui.press(null, 12, Theme.fg()));
        StringBuilder desc = new StringBuilder(DateFormat.getDateInstance(DateFormat.LONG, T.locale()).format(new Date(t)));
        for (String h : hol) desc.append(", ").append(h);
        if (count > 0) desc.append(", ").append(count == 1 ? T.t("1 evento") : T.t("%s eventos", count));
        l.setContentDescription(desc.toString());
        l.setOnClickListener(v -> {
            if (chosen) {  // tapping the chosen day again opens it
                mode = DAY;
            }
            day.setTimeInMillis(t);
            show();
        });
        return l;
    }

    /** Holidays and events of one day, as rows. */
    private View agenda(long dayStart) {
        Ui.Group g = new Ui.Group(c, cap(DateFormat.getDateInstance(DateFormat.FULL, T.locale()).format(new Date(dayStart))), null);
        int n = 0;
        for (String h : holidays(dayStart)) {
            n++;
            LinearLayout r = Ui.row(c, R.drawable.ic_calendar, h, holidayLabel(), null, v -> shell.toast(holidayLabel()));
            ((TextView) ((LinearLayout) r.getChildAt(1)).getChildAt(0)).setTextColor(Theme.danger());
            g.add(r);
        }
        for (Occurrence o : on(events, dayStart)) {
            n++;
            String when = o.e.allDay ? T.t("Dia inteiro") : time(o.start) + " – " + time(o.end);
            if (!o.e.place.isEmpty()) when += "  ·  " + o.e.place;
            LinearLayout r = Ui.row(c, o.e.remind >= 0 ? R.drawable.ic_timer : R.drawable.ic_calendar, o.e.title, when, null, v -> edit(o.e));
            r.setContentDescription(o.e.title);
            g.add(r);
        }
        if (n == 0) g.add(Ui.row(c, 0, T.t("Nada neste dia"), T.t("Toque em + para criar um evento."), null, null));
        return g;
    }

    private View day() {
        ScrollView sc = new ScrollView(c);
        LinearLayout col = Ui.column(c);
        col.setPadding(Ui.dp(8), 0, Ui.dp(8), Ui.dp(12));
        col.addView(agenda(midnight(day.getTimeInMillis()).getTimeInMillis()), Ui.wide(0));
        sc.addView(col);
        return sc;
    }

    /** Seven columns with the hours; all day events and holidays on top. */
    private View week() {
        int hourH = Ui.dp(44), labelW = Ui.dp(44);
        Calendar k = weekStart();
        long start = k.getTimeInMillis(), today = midnight(System.currentTimeMillis()).getTimeInMillis();
        LinearLayout col = Ui.column(c);
        LinearLayout head = new LinearLayout(c);
        head.setPadding(labelW, 0, 0, Ui.dp(4));
        LinearLayout tops = new LinearLayout(c);
        tops.setPadding(labelW, 0, 0, Ui.dp(4));
        boolean anyTop = false;
        for (int i = 0; i < 7; i++) {
            long t = k.getTimeInMillis();
            LinearLayout h = Ui.column(c);
            h.setGravity(Gravity.CENTER);
            h.addView(Ui.text(c, fmt("EEE", t), 12, Theme.dim()));
            TextView num = Ui.bold(Ui.text(c, String.valueOf(k.get(Calendar.DAY_OF_MONTH)), 15, t == today ? Color.WHITE : !holidays(t).isEmpty() ? Theme.danger() : Theme.fg()));
            num.setGravity(Gravity.CENTER);
            if (t == today) num.setBackground(Ui.round(Theme.accent, 14));
            h.addView(num, new LinearLayout.LayoutParams(Ui.dp(28), Ui.dp(28)));
            h.setBackground(Ui.press(null, 10, Theme.fg()));
            h.setContentDescription(DateFormat.getDateInstance(DateFormat.LONG, T.locale()).format(new Date(t)));
            h.setOnClickListener(v -> {
                day.setTimeInMillis(t);
                mode = DAY;
                show();
            });
            head.addView(h, new LinearLayout.LayoutParams(0, -2, 1));
            LinearLayout top = Ui.column(c);
            for (String hol : holidays(t)) {
                top.addView(chip(hol, Theme.danger(), null), Ui.wide(2));
                anyTop = true;
            }
            for (Occurrence o : on(events, t))
                if (o.e.allDay) {
                    top.addView(chip(o.e.title, Theme.accent, v -> edit(o.e)), Ui.wide(2));
                    anyTop = true;
                }
            tops.addView(top, new LinearLayout.LayoutParams(0, -2, 1));
            k.add(Calendar.DAY_OF_MONTH, 1);
        }
        col.addView(head, Ui.wide(0));
        if (anyTop) col.addView(tops, Ui.wide(0));
        // hours
        FrameLayout grid = new FrameLayout(c);
        for (int h = 0; h < 24; h++) {
            TextView t = Ui.text(c, String.format(Locale.ROOT, "%02d:00", h), 11, Theme.dim());
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(labelW, hourH);
            lp.topMargin = h * hourH;
            grid.addView(t, lp);
            View line = new View(c);
            line.setBackgroundColor(Theme.line());
            FrameLayout.LayoutParams ll = new FrameLayout.LayoutParams(-1, Math.max(1, Ui.dp(1)));
            ll.topMargin = h * hourH;
            ll.leftMargin = labelW;
            grid.addView(line, ll);
        }
        LinearLayout days = new LinearLayout(c);
        int firstHour = start <= System.currentTimeMillis() && System.currentTimeMillis() < start + 7 * 86400000L
                ? Calendar.getInstance().get(Calendar.HOUR_OF_DAY) : 8;  // opens at the first event, or now, or the morning
        for (int i = 0; i < 7; i++) {
            Calendar d = midnight(start);
            d.add(Calendar.DAY_OF_MONTH, i);
            FrameLayout dc = new FrameLayout(c);
            long t0 = d.getTimeInMillis();
            for (Occurrence o : on(events, t0)) {
                if (o.e.allDay) continue;
                Calendar h = Calendar.getInstance();
                h.setTimeInMillis(Math.max(o.start, t0));
                firstHour = Math.min(firstHour, h.get(Calendar.HOUR_OF_DAY));
                long a = Math.max(o.start, t0), b = Math.min(Math.max(o.end, o.start + 1800000L), t0 + 86400000L);
                TextView ev = chip(o.e.title, Theme.accent, v -> edit(o.e));
                ev.setGravity(Gravity.TOP | Gravity.START);
                FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(-1, Math.max(Ui.dp(22), (int) ((b - a) * hourH / 3600000L)));
                lp.topMargin = (int) ((a - t0) * hourH / 3600000L);
                lp.setMarginStart(Ui.dp(1));
                lp.setMarginEnd(Ui.dp(1));
                dc.addView(ev, lp);
            }
            days.addView(dc, new LinearLayout.LayoutParams(0, 24 * hourH, 1));
        }
        FrameLayout.LayoutParams dl = new FrameLayout.LayoutParams(-1, 24 * hourH);
        dl.leftMargin = labelW;
        grid.addView(days, dl);
        ScrollView sc = new ScrollView(c);
        sc.addView(grid, new FrameLayout.LayoutParams(-1, 24 * hourH));
        int top = Math.max(0, firstHour - 1) * hourH;
        sc.post(() -> sc.scrollTo(0, top));
        col.addView(sc, new LinearLayout.LayoutParams(-1, 0, 1));
        return col;
    }

    private TextView chip(String s, int color, View.OnClickListener l) {
        TextView t = Ui.text(c, s, 11, Color.WHITE);
        t.setSingleLine(false);
        t.setMaxLines(3);
        t.setEllipsize(android.text.TextUtils.TruncateAt.END);
        t.setPadding(Ui.dp(4), Ui.dp(2), Ui.dp(4), Ui.dp(2));
        t.setBackground(Ui.round(color, 6));
        t.setContentDescription(s);
        if (l != null) t.setOnClickListener(l);
        return t;
    }

    // ---------- editing ----------

    private String remindName(int m) {
        switch (m) {
            case -1: return T.t("Sem lembrete");
            case 0: return T.t("Na hora");
            case 5: return T.t("5 minutos antes");
            case 15: return T.t("15 minutos antes");
            case 60: return T.t("1 hora antes");
            default: return T.t("1 dia antes");
        }
    }

    private String repeatName(String r) {
        switch (r) {
            case "day": return T.t("Todo dia");
            case "week": return T.t("Toda semana");
            case "month": return T.t("Todo mês");
            case "year": return T.t("Todo ano");
            default: return T.t("Não repete");
        }
    }

    private EditText field(Ui.Group g, String label, String value, int type) {
        EditText e = Ui.entry(c, label, false);
        e.setText(value);
        if (type != 0) e.setInputType(type);
        e.setContentDescription(label);
        LinearLayout box = Ui.column(c);
        box.setPadding(Ui.dp(14), Ui.dp(8), Ui.dp(14), Ui.dp(8));
        box.addView(Ui.text(c, label, 13, Theme.dim()));
        box.addView(e, Ui.wide(4));
        g.add(box);
        return e;
    }

    /** New event (e null) or editing one. */
    private void edit(Event old) {
        Event e = new Event();
        if (old != null) {
            e.id = old.id;
            e.title = old.title;
            e.place = old.place;
            e.notes = old.notes;
            e.repeat = old.repeat;
            e.start = old.start;
            e.end = old.end;
            e.allDay = old.allDay;
            e.remind = old.remind;
        } else {  // the chosen day, at the next whole hour
            Calendar k = midnight(day.getTimeInMillis());
            Calendar now = Calendar.getInstance();
            k.set(Calendar.HOUR_OF_DAY, Math.min(23, now.get(Calendar.HOUR_OF_DAY) + 1));
            e.start = k.getTimeInMillis();
            e.end = e.start + 3600000L;
        }
        Page p = page(old == null ? T.t("Novo evento") : T.t("Editar evento"));
        push(p);
        Ui.Group what = new Ui.Group(c, null, null);
        EditText title = field(what, T.t("Título"), e.title, 0);
        EditText place = field(what, T.t("Local"), e.place, 0);
        Ui.Group when = new Ui.Group(c, null, null);
        EditText date = field(when, T.t("Data (dd/mm/aaaa)"), date(e.start), InputType.TYPE_CLASS_DATETIME | InputType.TYPE_DATETIME_VARIATION_DATE);
        boolean[] allDay = {e.allDay};
        EditText from = field(when, T.t("Início (hh:mm)"), hour(e.start), InputType.TYPE_CLASS_DATETIME | InputType.TYPE_DATETIME_VARIATION_TIME);
        EditText to = field(when, T.t("Fim (hh:mm)"), hour(e.end), InputType.TYPE_CLASS_DATETIME | InputType.TYPE_DATETIME_VARIATION_TIME);
        View fromBox = (View) from.getParent(), toBox = (View) to.getParent();
        fromBox.setVisibility(allDay[0] ? View.GONE : View.VISIBLE);
        toBox.setVisibility(allDay[0] ? View.GONE : View.VISIBLE);
        when.add(Ui.switchRow(c, R.drawable.ic_sun, T.t("Dia inteiro"), null, allDay[0], on -> {
            allDay[0] = on;
            fromBox.setVisibility(on ? View.GONE : View.VISIBLE);
            toBox.setVisibility(on ? View.GONE : View.VISIBLE);
        }));
        String[] repeat = {e.repeat};
        int[] remind = {e.remind};
        Ui.Group more = new Ui.Group(c, null, null);
        TextView[] repeatSub = new TextView[1], remindSub = new TextView[1];
        LinearLayout repeatRow = (LinearLayout) Ui.nextRow(c, R.drawable.ic_repeat, T.t("Repetição"), repeatName(repeat[0]), v -> {
            String[] labels = new String[REPEAT.length];
            int[] icons = new int[REPEAT.length];
            Runnable[] acts = new Runnable[REPEAT.length];
            for (int i = 0; i < REPEAT.length; i++) {
                String r = REPEAT[i];
                labels[i] = repeatName(r);
                icons[i] = R.drawable.ic_repeat;
                acts[i] = () -> {
                    repeat[0] = r;
                    repeatSub[0].setText(repeatName(r));
                };
            }
            shell.menu(T.t("Repetição"), labels, icons, acts);
        });
        repeatSub[0] = (TextView) ((LinearLayout) repeatRow.getChildAt(1)).getChildAt(1);
        LinearLayout remindRow = (LinearLayout) Ui.nextRow(c, R.drawable.ic_timer, T.t("Lembrete"), remindName(remind[0]), v -> {
            String[] labels = new String[REMIND.length];
            int[] icons = new int[REMIND.length];
            Runnable[] acts = new Runnable[REMIND.length];
            for (int i = 0; i < REMIND.length; i++) {
                int m = REMIND[i];
                labels[i] = remindName(m);
                icons[i] = R.drawable.ic_timer;
                acts[i] = () -> {
                    remind[0] = m;
                    remindSub[0].setText(remindName(m));
                };
            }
            shell.menu(T.t("Lembrete"), labels, icons, acts);
        });
        remindSub[0] = (TextView) ((LinearLayout) remindRow.getChildAt(1)).getChildAt(1);
        more.add(repeatRow).add(remindRow);
        EditText notes = field(more, T.t("Observações"), e.notes, InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES);
        notes.setSingleLine(false);
        notes.setMaxLines(5);
        LinearLayout buttons = Ui.column(c);
        buttons.setPadding(Ui.dp(4), 0, Ui.dp(4), 0);
        buttons.addView(Ui.button(c, T.t("Salvar"), Ui.SUGGESTED, v -> {
            String t = title.getText().toString().trim();
            long d = parseDate(date.getText().toString());
            int a = allDay[0] ? 0 : parseHour(from.getText().toString()), b = allDay[0] ? 0 : parseHour(to.getText().toString());
            if (t.isEmpty()) {
                shell.toast(T.t("Escreva um título"));
                return;
            }
            if (d < 0) {
                shell.toast(T.t("Data inválida. Use dd/mm/aaaa"));
                return;
            }
            if (a < 0 || b < 0) {
                shell.toast(T.t("Hora inválida. Use hh:mm"));
                return;
            }
            e.title = t;
            e.place = place.getText().toString().trim();
            e.notes = notes.getText().toString().trim();
            e.allDay = allDay[0];
            e.repeat = repeat[0];
            e.remind = remind[0];
            Calendar k = midnight(d);
            if (e.allDay) {
                e.start = k.getTimeInMillis();
                k.add(Calendar.DAY_OF_MONTH, 1);
                e.end = k.getTimeInMillis();
            } else {
                k.add(Calendar.MINUTE, a);
                e.start = k.getTimeInMillis();
                Calendar z = midnight(d);
                z.add(Calendar.MINUTE, b);
                if (b <= a) z.add(Calendar.DAY_OF_MONTH, 1);  // ends after midnight
                e.end = z.getTimeInMillis();
            }
            if (e.id == null) e.id = Long.toString(System.currentTimeMillis(), 36) + Integer.toString((int) (Math.random() * 1296), 36);
            if (old != null) events.remove(old);
            events.add(e);
            save();
            schedule(e);
            day.setTimeInMillis(e.start);
            pop();
            show();
            shell.toast(old == null ? T.t("Evento criado") : T.t("Evento salvo"));
        }), Ui.wide(0));
        if (old != null)
            buttons.addView(Ui.button(c, T.t("Apagar evento"), Ui.DESTRUCTIVE, v -> shell.dialog(T.t("Apagar “%s”?", old.title),
                    old.repeat.isEmpty() ? null : T.t("Todas as repetições são apagadas."), null)
                    .button(T.t("Apagar"), Ui.DESTRUCTIVE, () -> {
                        events.remove(old);
                        save();
                        shell.forget("cal-" + old.id);
                        pop();
                        show();
                        shell.toast(T.t("Evento apagado"));
                    })
                    .button(T.t("Cancelar"), Ui.FLAT, null)), Ui.wide(10));
        p.body(Ui.page(c, what, when, more, buttons));
        if (old == null) shell.showKeyboard(title);
    }

    /** The next warning of the event, as a notification of Shield OS. */
    private void schedule(Event e) {
        String id = "cal-" + e.id;
        if (e.remind < 0) {
            shell.forget(id);
            return;
        }
        long now = System.currentTimeMillis(), before = e.remind * 60000L, base = e.allDay ? 9 * 3600000L : 0;  // all day: at 9 o'clock
        int f = field(e.repeat);
        Calendar k = Calendar.getInstance();
        long when = e.start + base - before;
        for (int n = 1; when < now - 30000 && f >= 0 && n < 100000; n++) {
            k.setTimeInMillis(e.start);
            k.add(f, n);
            when = k.getTimeInMillis() + base - before;
        }
        if (when < now - 30000) {  // already passed and does not repeat
            shell.forget(id);
            return;
        }
        String text = (e.allDay ? T.t("Dia inteiro") : time(when + before - base)) + (e.place.isEmpty() ? "" : "  ·  " + e.place);
        shell.remind(id, when, e.title, text, "shield-calendar", e.id, e.repeat);
    }
}
