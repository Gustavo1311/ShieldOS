package com.shield.os.locales;

import com.shield.app.R;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.Calendar;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.TimeZone;

/** Settings > Language and region: language, time zone, format of the hours and first day of the week. */
public final class LocalesApp extends ShellApp {
    /** Brazil first, from east to west. */
    private static final String[] BRAZIL = {"America/Noronha", "America/Sao_Paulo", "America/Bahia", "America/Fortaleza", "America/Recife", "America/Maceio",
            "America/Belem", "America/Araguaina", "America/Santarem", "America/Cuiaba", "America/Campo_Grande", "America/Manaus", "America/Porto_Velho",
            "America/Boa_Vista", "America/Rio_Branco", "America/Eirunepe"};
    private Page main;

    public LocalesApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        main = page(T.t("Idioma e região"));
        push(main);
        fill();
    }

    private void fill() {
        Ui.Group lang = new Ui.Group(c, T.t("Idioma"), T.t("Vale para a interface, o Terminal e os manuais."));
        for (String[] l : new String[][] {{"pt", "Português"}, {"en", "English"}})
            lang.add(Ui.row(c, 0, l[1], null, T.lang().equals(l[0]) ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v ->
                    shell.admin(T.t("Para mudar o idioma do sistema."), r -> {
                        if (!r.ok()) {
                            if (r.status != Session.EACCES) shell.toast(r.error());
                            return;
                        }
                        T.set(l[0]);
                        shell.restyle();
                        main.title(T.t("Idioma e região"), null);
                        fill();
                    }, "locale", l[0])));
        String zone = T.zone();
        String[] hours = {T.t("Automático"), T.t("24 horas"), T.t("12 horas (AM/PM)")}, hourKeys = {"", "24", "12"};
        String[] days = {T.t("Automático"), T.t("Domingo"), T.t("Segunda-feira")};
        int[] dayKeys = {0, Calendar.SUNDAY, Calendar.MONDAY};
        Ui.Group region = new Ui.Group(c, T.t("Região"), T.t("Valem para o aparelho todo, até na tela de bloqueio."))
                .add(Ui.nextRow(c, R.drawable.ic_language, T.t("País"), T.region().isEmpty()
                        ? (T.deviceCountry().isEmpty() ? T.t("Automático") : T.t("Automático: %s", T.countryName(T.deviceCountry()))) : T.countryName(T.region()), v -> countries(null, null)))
                .add(Ui.nextRow(c, R.drawable.ic_timer, T.t("Fuso horário"), zone.isEmpty() ? T.t("Automático (do celular): %s", name(TimeZone.getDefault().getID())) : name(zone) + "  ·  " + offset(zone), v -> zones()))
                .add(Ui.nextRow(c, R.drawable.ic_timer, T.t("Formato da hora"), hours[index(hourKeys, T.hours())] + "  ·  " + T.time(c).format(new Date()), v ->
                        shell.menu(T.t("Formato da hora"), hours, new int[] {R.drawable.ic_timer, R.drawable.ic_timer, R.drawable.ic_timer}, new Runnable[] {
                            () -> hours(""), () -> hours("24"), () -> hours("12")})))
                .add(Ui.nextRow(c, R.drawable.ic_calendar, T.t("Primeiro dia da semana"), (T.firstDay() == 0 ? T.t("Automático: %s", days[T.firstDayOfWeek() == Calendar.MONDAY ? 2 : 1]) : days[pos(dayKeys, T.firstDay())]), v ->
                        shell.menu(T.t("Primeiro dia da semana"), days, new int[] {R.drawable.ic_calendar, R.drawable.ic_calendar, R.drawable.ic_calendar}, new Runnable[] {
                            () -> day(0), () -> day(Calendar.SUNDAY), () -> day(Calendar.MONDAY)})));
        main.body(Ui.page(c, lang, region));
    }

    private static int index(String[] a, String v) {
        for (int i = 0; i < a.length; i++) if (a[i].equals(v)) return i;
        return 0;
    }

    private static int pos(int[] a, int v) {
        for (int i = 0; i < a.length; i++) if (a[i] == v) return i;
        return 0;
    }

    private void hours(String h) {
        T.hours(h);
        shell.clockChanged();
        fill();
    }

    private void day(int d) {
        T.firstDay(d);
        fill();
    }

    // ---------- country ----------

    /** Country of the region: the holidays of the Calendar follow it. */
    private void countries(Page reuse, String filter) {
        Page p = reuse != null ? reuse : page(T.t("País"));
        if (reuse == null) {
            p.action(R.drawable.ic_search, T.t("Buscar país"), v -> shell.ask(T.t("Buscar país"), T.t("Exemplo: Portugal, Japão, Argentina"), T.t("País"), null, false, T.t("Buscar"), q -> countries(p, q)));
            push(p);
        }
        String f = filter == null ? "" : strip(filter.trim()), now = T.region(), device = T.deviceCountry();
        List<String[]> all = new ArrayList<>();
        for (String cc : Locale.getISOCountries()) {
            String n = T.countryName(cc);
            if (f.isEmpty() || strip(n + " " + new Locale("", cc).getDisplayCountry(Locale.ENGLISH) + " " + cc).contains(f)) all.add(new String[] {cc, n});
        }
        java.text.Collator col = java.text.Collator.getInstance(T.locale());
        java.util.Collections.sort(all, (a, b) -> col.compare(a[1], b[1]));
        Ui.Group auto = new Ui.Group(c, null, T.t("Os feriados do Calendário seguem o país."))
                .add(Ui.row(c, 0, T.t("Automático (do celular)"), device.isEmpty() ? null : T.countryName(device), now.isEmpty() ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> country("")));
        Ui.Group list = new Ui.Group(c, f.isEmpty() ? T.t("Países") : T.t("Resultados para “%s”", filter), null);
        for (String[] x : all) list.add(Ui.row(c, 0, x[1], x[0], x[0].equals(now) ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> country(x[0])));
        p.body(Ui.page(c, f.isEmpty() ? auto : null, all.isEmpty() ? Ui.status(c, R.drawable.ic_search, T.t("Nenhum país encontrado"), null) : list));
    }

    private void country(String cc) {
        T.region(cc);
        pop();
        fill();
    }

    // ---------- time zones ----------

    /** "São Paulo" style name of a zone. */
    static String name(String id) {
        String city = id.substring(id.lastIndexOf('/') + 1).replace('_', ' ');
        return city.equals("Sao Paulo") ? "São Paulo" : city.equals("Belem") ? "Belém" : city.equals("Maceio") ? "Maceió" : city.equals("Cuiaba") ? "Cuiabá"
                : city.equals("Araguaina") ? "Araguaína" : city.equals("Santarem") ? "Santarém" : city.equals("Eirunepe") ? "Eirunepé" : city;
    }

    static String offset(String id) {
        int m = TimeZone.getTimeZone(id).getOffset(System.currentTimeMillis()) / 60000;
        return String.format(Locale.ROOT, "GMT%s%02d:%02d", m < 0 ? "-" : "+", Math.abs(m) / 60, Math.abs(m) % 60);
    }

    private void zones() { zones(null, null); }

    private void zones(Page reuse, String filter) {
        Page p = reuse != null ? reuse : page(T.t("Fuso horário"));
        if (reuse == null) {
            p.action(R.drawable.ic_search, T.t("Buscar cidade"), v -> shell.ask(T.t("Buscar cidade"), T.t("Exemplo: Lisboa, Tokyo, New York"), T.t("Cidade"), null, false, T.t("Buscar"), q -> zones(p, q)));
            push(p);
        }
        String now = T.zone(), f = filter == null ? "" : strip(filter);
        Ui.Group auto = new Ui.Group(c, null, null)
                .add(Ui.row(c, 0, T.t("Automático (do celular)"), null, now.isEmpty() ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> pick("")));
        Ui.Group br = new Ui.Group(c, T.t("Brasil"), null), other = new Ui.Group(c, f.isEmpty() ? T.t("Outros lugares") : T.t("Resultados para “%s”", filter), null);
        int nb = 0, no = 0;
        List<String> ids = new ArrayList<>(Arrays.asList(TimeZone.getAvailableIDs()));
        java.util.Collections.sort(ids);
        for (String id : BRAZIL) if (f.isEmpty() || strip(name(id) + " " + id).contains(f)) {
            br.add(zoneRow(id, now));
            nb++;
        }
        for (String id : ids) {
            if (!id.matches("(Africa|America|Antarctica|Asia|Atlantic|Australia|Europe|Indian|Pacific)/[A-Za-z_]+(/[A-Za-z_]+)?") || Arrays.asList(BRAZIL).contains(id)) continue;
            if (!f.isEmpty() && !strip(name(id) + " " + id).contains(f)) continue;
            if (f.isEmpty() && no >= 400) break;
            other.add(zoneRow(id, now));
            no++;
        }
        p.body(Ui.page(c, f.isEmpty() ? auto : null, nb > 0 ? br : null, no > 0 ? other : null,
                nb + no == 0 ? Ui.status(c, R.drawable.ic_search, T.t("Nenhuma cidade encontrada"), null) : null));
    }

    private static String strip(String s) {
        return java.text.Normalizer.normalize(s, java.text.Normalizer.Form.NFD).replaceAll("\\p{M}", "").toLowerCase(Locale.ROOT).replace('_', ' ');
    }

    private android.view.View zoneRow(String id, String now) {
        String region = id.substring(0, id.indexOf('/')).replace('_', ' ');
        return Ui.row(c, 0, name(id), region + "  ·  " + offset(id), id.equals(now) ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> pick(id));
    }

    private void pick(String id) {
        T.zone(id);
        shell.clockChanged();
        shell.toast(id.isEmpty() ? T.t("Fuso automático") : T.t("Fuso: %s", name(id)));
        pop();
        fill();
    }
}
