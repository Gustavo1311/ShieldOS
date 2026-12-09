package com.shield.os.disks;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Disks: the virtual disks of Shield OS, the pen drives and HDs, and their partitions. Everything is done by the
 * commands disk, parted, mkfs, mount and umount (as administrator), so the Terminal and this app always agree.
 * Pen drives are partitioned by the USB driver of Shield OS itself, after it takes them from Android.
 */
public final class DisksApp extends ShellApp {
    private static final long MiB = 1024L * 1024;
    private static final int[] COLORS = {0xFF3584E4, 0xFF2EC27E, 0xFFE5A50A, 0xFFC061CB, 0xFFFF7800, 0xFF1C71D8, 0xFF26A269, 0xFFE01B24};

    private Page main, shown;
    private String open;  // disk being shown

    public DisksApp(Shell s) { super(s); }

    /** A line of "lsblk -P": KEY="value" pairs. */
    static Map<String, String> pairs(String line) {
        Map<String, String> m = new HashMap<>();
        Matcher x = Pattern.compile("([A-Z]+)=\"([^\"]*)\"").matcher(line);
        while (x.find()) m.put(x.group(1), x.group(2));
        return m;
    }

    static final class Part {
        String dev, fs, label, name, mount, ptype;
        int num;
        long start, size, used = -1;
    }

    static final class Disk {
        String id, dev, table, uuid, model, fs;
        long size;
        boolean real, open;  // a pen drive or HD; taken by Shield OS (partitions known)
        final List<Part> parts = new ArrayList<>();
    }

    private static long num(String s) {
        try {
            return Long.parseLong(s);
        } catch (RuntimeException e) {
            return -1;
        }
    }

    static List<Disk> parse(String text) {
        List<Disk> out = new ArrayList<>();
        Disk cur = null;
        for (String l : text.split("\n")) {
            Map<String, String> m = pairs(l);
            if ("disk".equals(m.get("TYPE"))) {
                cur = new Disk();
                cur.id = m.get("DISK");
                cur.dev = m.get("NAME");
                cur.table = m.get("TABLE");
                cur.uuid = m.get("UUID");
                cur.size = num(m.get("SIZE"));
                cur.real = "usb".equals(m.get("TRAN"));
                cur.open = !cur.real || "1".equals(m.get("OPEN"));
                cur.model = m.get("MODEL");
                cur.fs = m.get("FSTYPE");
                out.add(cur);
            } else if ("part".equals(m.get("TYPE")) && cur != null) {
                Part p = new Part();
                p.dev = m.get("NAME");
                p.num = (int) num(m.get("NUM"));
                p.start = num(m.get("START"));
                p.size = num(m.get("SIZE"));
                p.fs = m.get("FSTYPE");
                p.label = m.get("LABEL");
                p.name = m.get("PARTLABEL");
                p.mount = m.get("MOUNTPOINT");
                p.ptype = m.get("PTYPE");
                String u = m.get("USED");
                p.used = u == null || u.isEmpty() ? -1 : num(u);
                cur.parts.add(p);
            }
        }
        return out;
    }

    static String size(long b) {
        if (b >= 1024 * MiB) return String.format(Locale.ROOT, "%.1f GiB", b / (1024.0 * MiB));
        if (b >= MiB) return String.format(Locale.ROOT, "%d MiB", b / MiB);
        return String.format(Locale.ROOT, "%d KiB", b / 1024);
    }

    private static String fsName(String fs) {
        if (fs == null || fs.isEmpty()) return T.t("Sem formato");
        return fs.equals("vfat") ? "FAT" : fs.equals("ntfs") ? "NTFS" : fs.equals("exfat") ? "exFAT" : fs;
    }

    private static String tableName(String t) {
        if (t == null || t.isEmpty()) return T.t("Sem tabela de partições");
        return t.equals("gpt") ? "GPT" : "MBR (DOS)";
    }

    @Override
    public void start() {
        main = page(T.t("Discos"));
        main.action(R.drawable.ic_plus, T.t("Novo disco"), v -> newDisk());
        main.action(R.drawable.ic_restart, T.t("Atualizar"), v -> fill());
        push(main);
        fill();
    }

    @Override
    public void resumed() { if (main != null) fill(); }

    /** Reads everything again and redraws the list and, if open, the disk. */
    private void fill() {
        Session.call(r -> {
            List<Disk> all = parse(r.ok() ? r.text() : ""), disks = new ArrayList<>(), drives = new ArrayList<>();
            for (Disk d : all) (d.real ? drives : disks).add(d);
            Ui.Group virt = new Ui.Group(c, T.t("Discos virtuais"), T.t("Guardados dentro do Shield OS. As partições guardam arquivos de verdade e podem ser montadas."));
            if (disks.isEmpty()) virt.add(Ui.row(c, R.drawable.ic_disk, T.t("Nenhum disco"), T.t("Toque em + para criar um"), null, v -> newDisk()));
            for (Disk d : disks) {
                String sub = size(d.size) + "  ·  " + tableName(d.table) + "  ·  " + (d.parts.size() == 1 ? T.t("1 partição") : T.t("%s partições", d.parts.size()));
                virt.add(Ui.nextRow(c, R.drawable.ic_disk, d.id + "  (/dev/" + d.dev + ")", sub, v -> show(d.id)));
            }
            Ui.Group pens = new Ui.Group(c, T.t("Pen drives e HDs"), T.t("O Shield OS fala direto com o dispositivo USB para particionar e formatar, sem o Android."));
            if (drives.isEmpty()) pens.add(Ui.row(c, R.drawable.ic_usb, T.t("Nenhum pen drive conectado"), null, null, null));
            for (Disk d : drives) {
                String sub = d.open ? size(d.size) + "  ·  " + tableName(d.table) + "  ·  " + (d.parts.size() == 1 ? T.t("1 partição") : T.t("%s partições", d.parts.size()))
                        : T.t("Com o Android  ·  toque para gerenciar");
                pens.add(Ui.nextRow(c, R.drawable.ic_usb, d.model + "  (/dev/" + d.dev + ")", sub, v -> show(d.id)));
            }
            List<View> groups = new ArrayList<>();
            groups.add(virt);
            groups.add(pens);
            // what Android opened: the files are read in Files (Back comes back here)
            List<String[]> vols = shell.platform.usbVolumes();
            if (!vols.isEmpty()) {
                Ui.Group android = new Ui.Group(c, T.t("Abertos pelo Android"), T.t("Para ver e copiar os arquivos."));
                for (String[] v : vols) {
                    long total = num(v[2]), free = num(v[3]);
                    String sub = total > 0 ? T.t("%s livres de %s", size(free), size(total)) : T.t("Tamanho desconhecido");
                    android.add(Ui.nextRow(c, R.drawable.ic_folder, v[1], sub, x -> shell.launch("files", "usb:" + v[0])));
                }
                groups.add(android);
            }
            main.body(Ui.page(c, groups.toArray(new View[0])));
            if (open != null && shown != null) {
                Disk d = null;
                for (Disk x : all) if (x.id.equals(open)) d = x;
                if (d == null) {
                    open = null;
                    if (stackSize() > 1) pop();
                } else draw(d);
            }
        }, "run", "", "lsblk", "-P");
    }

    private int stackSize() { return shown != null && open != null ? 2 : 1; }

    /** Runs a command as administrator and reads everything again; ok runs after success. */
    private void root(String why, Runnable ok, String... argv) {
        shell.admin(why, r -> {
            if (r.ok()) {
                if (ok != null) ok.run();
            } else if (r.status != Session.EACCES) {
                String t = r.text().trim();
                String[] lines = t.split("\n");
                shell.dialog(T.t("Não foi possível"), lines.length > 0 && !lines[lines.length - 1].isEmpty() ? lines[lines.length - 1] : r.error(), null)
                        .button(T.t("Fechar"), Ui.FLAT, null);
            }
            fill();
        }, argv);
    }

    // ---------- disks ----------

    private void newDisk() {
        shell.ask(T.t("Novo disco virtual"), T.t("Um nome curto, com letras, números, - ou _."), T.t("Nome"), "disco" + (int) (Math.random() * 90 + 10), false, T.t("Continuar"), name -> {
            if (name == null || !name.matches("[A-Za-z0-9_-]{1,32}")) {
                shell.toast(T.t("Nome inválido"));
                return;
            }
            String[] sizes = {"64M", "256M", "1G", "4G"};
            String[] labels = {"64 MiB", "256 MiB", "1 GiB", "4 GiB"};
            Runnable[] acts = new Runnable[sizes.length + 1];
            for (int i = 0; i < sizes.length; i++) {
                String s = sizes[i];
                acts[i] = () -> createDisk(name, s);
            }
            String[] all = new String[sizes.length + 1];
            System.arraycopy(labels, 0, all, 0, labels.length);
            all[labels.length] = T.t("Outro tamanho…");
            acts[sizes.length] = () -> shell.ask(T.t("Tamanho do disco"), T.t("Exemplos: 100M, 2G, 1.5G"), T.t("Tamanho"), "512M", false, T.t("Criar"), s -> createDisk(name, s));
            shell.menu(T.t("Tamanho do disco"), all, null, acts);
        });
    }

    private void createDisk(String name, String size) {
        root(T.t("Para criar um disco."), () -> {
            open = name;
            show(name);
        }, "disk", "create", name, size, "-t", "gpt");
    }

    private void show(String id) {
        open = id;
        shown = page(id);
        Page p = shown;
        p.action(R.drawable.ic_plus, T.t("Nova partição"), v -> newPart(null));
        p.action(R.drawable.ic_more, T.t("Opções do disco"), v -> diskMenu());
        p.onBack = () -> {
            open = null;
            return false;
        };
        detail(p);
        fill();
    }

    private Disk current;

    private void diskMenu() {
        Disk d = current;
        if (d == null) return;
        if (d.real) {
            if (!d.open) {
                attach(d);
                return;
            }
            shell.menu(d.model, new String[] {T.t("Nova tabela GPT"), T.t("Nova tabela MBR (DOS)"), T.t("Ejetar")},
                    new int[] {R.drawable.ic_grid, R.drawable.ic_grid, R.drawable.ic_close},
                    new Runnable[] {() -> newTable(d, "gpt"), () -> newTable(d, "msdos"), () -> eject(d)});
            return;
        }
        shell.menu(d.id, new String[] {T.t("Nova tabela GPT"), T.t("Nova tabela MBR (DOS)"), T.t("Mudar o tamanho do disco"), T.t("Apagar o disco")},
                new int[] {R.drawable.ic_grid, R.drawable.ic_grid, R.drawable.ic_edit, R.drawable.ic_trash},
                new Runnable[] {() -> newTable(d, "gpt"), () -> newTable(d, "msdos"),
                        () -> shell.ask(T.t("Tamanho do disco"), T.t("Agora: %s. Para diminuir, as partições precisam caber.", size(d.size)), T.t("Tamanho"), (d.size / MiB) + "M", false, T.t("Mudar"),
                                s -> root(T.t("Para mudar o tamanho do disco."), null, "disk", "resize", d.id, s)),
                        () -> shell.dialog(T.t("Apagar %s?", d.id), T.t("O disco e todos os arquivos das partições serão apagados para sempre."), null)
                                .button(T.t("Apagar"), Ui.DESTRUCTIVE, () -> root(T.t("Para apagar o disco."), () -> {
                                    open = null;
                                    pop();
                                }, "disk", "remove", d.id, "-y"))
                                .button(T.t("Cancelar"), Ui.FLAT, null)});
    }

    /** Takes the drive from Android, so that Shield OS reads and writes it directly. */
    private void attach(Disk d) {
        shell.dialog(T.t("Gerenciar %s?", d.model), T.t("O Shield OS vai usar o dispositivo direto pelo USB. Enquanto isso o Android deixa de mostrar os arquivos dele; ao terminar, toque em Ejetar e conecte de novo."), null)
                .button(T.t("Gerenciar"), Ui.SUGGESTED, () -> root(T.t("Para usar o pen drive."), null, "disk", "attach", d.dev))
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    private void eject(Disk d) {
        Runnable go = () -> root(T.t("Para ejetar o pen drive."), () -> shell.dialog(T.t("%s ejetado", d.model), T.t("Pode remover o dispositivo. Para o Android abrir os arquivos, desconecte e conecte de novo."), null)
                .button(T.t("Fechar"), Ui.FLAT, null), "disk", "eject", "-f", d.dev);
        boolean mounted = false;
        for (Part q : d.parts) mounted |= q.mount != null && !q.mount.isEmpty();
        if (!mounted) go.run();
        else shell.dialog(T.t("Desmontar e ejetar?"), T.t("Feche os arquivos abertos do pen drive antes. As partições montadas serão desmontadas."), null)
                .button(T.t("Ejetar"), Ui.SUGGESTED, go)
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    private void newTable(Disk d, String kind) {
        Runnable go = () -> root(T.t("Para criar a tabela de partições."), null, "parted", "-s", "/dev/" + d.dev, "mklabel", kind);
        if (d.parts.isEmpty() && (d.fs == null || d.fs.isEmpty())) {
            go.run();
            return;
        }
        shell.dialog(T.t("Criar uma tabela nova?"), T.t("Todas as partições de %s e os arquivos delas serão apagados.", d.real ? d.model : d.id), null)
                .button(T.t("Apagar e criar"), Ui.DESTRUCTIVE, go)
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    /** The page of a disk: the bar with the partitions and the list. */
    private void draw(Disk d) {
        current = d;
        Page p = shown;
        if (d.real && !d.open) {
            p.title(d.model, "/dev/" + d.dev + "  ·  USB");
            List<View> items = new ArrayList<>();
            items.add(Ui.status(c, R.drawable.ic_usb, T.t("Com o Android"), T.t("Para particionar ou formatar, o Shield OS usa o dispositivo direto pelo USB. Enquanto isso o Android deixa de mostrar os arquivos dele.")));
            items.add(Ui.button(c, T.t("Gerenciar partições"), Ui.SUGGESTED, v -> attach(d)));
            if (!shell.platform.usbVolumes().isEmpty()) items.add(Ui.button(c, T.t("Abrir em Arquivos"), Ui.FLAT, v -> shell.launch("files", "usb:")));
            p.body(Ui.page(c, items.toArray(new View[0])));
            return;
        }
        p.title(d.real ? d.model : d.id, "/dev/" + d.dev + "  ·  " + size(d.size) + "  ·  " + tableName(d.table));
        if (d.table == null || d.table.isEmpty()) {
            String why = d.fs != null && !d.fs.isEmpty() ? T.t("O dispositivo inteiro está formatado em %s, sem partições. Uma tabela nova apaga tudo.", fsName(d.fs))
                    : T.t("Crie uma tabela para poder fazer partições. GPT serve para quase tudo.");
            p.body(Ui.page(c, Ui.status(c, R.drawable.ic_disk, T.t("Sem tabela de partições"), why),
                    Ui.button(c, T.t("Criar tabela GPT"), Ui.SUGGESTED, v -> newTable(d, "gpt")),
                    Ui.button(c, T.t("Criar tabela MBR (DOS)"), Ui.FLAT, v -> newTable(d, "msdos"))));
            return;
        }
        // the pieces of the disk in order: partitions and free gaps (of 1 MiB or more)
        List<Object> pieces = new ArrayList<>();
        long at = MiB, last = "gpt".equals(d.table) ? d.size - MiB : d.size;
        for (Part q : d.parts) {
            if (q.start - at >= MiB) pieces.add(new long[] {at, q.start});
            pieces.add(q);
            at = Math.max(at, q.start + q.size);
        }
        if (last - at >= MiB) pieces.add(new long[] {at, last});
        Bar bar = new Bar(c, d.size);
        Ui.Group list = new Ui.Group(c, T.t("Partições"), d.real ? T.t("Toque numa partição para formatar, renomear ou apagar.") : T.t("Toque numa partição para montar, formatar, mudar o tamanho ou apagar."));
        int i = 0;
        for (Object o : pieces) {
            if (o instanceof Part) {
                Part q = (Part) o;
                int color = COLORS[i++ % COLORS.length];
                bar.add(q.start, q.size, color, q.label != null && !q.label.isEmpty() ? q.label : q.dev);
                String name = "/dev/" + q.dev + (q.label != null && !q.label.isEmpty() ? "  ·  " + q.label : q.name != null && !q.name.isEmpty() ? "  ·  " + q.name : "");
                String sub = fsName(q.fs) + "  ·  " + size(q.size);
                if (q.mount != null && !q.mount.isEmpty()) sub += "  ·  " + T.t("montada em %s", q.mount) + (q.used >= 0 ? "  ·  " + T.t("%s usados", size(q.used)) : "");
                View dot = new View(c);
                dot.setBackground(Ui.round(color, 6));
                dot.setLayoutParams(new LinearLayout.LayoutParams(Ui.dp(12), Ui.dp(12)));
                LinearLayout row = Ui.row(c, 0, name, sub, dot, v -> partMenu(d, q));
                row.setContentDescription(T.t("Partição %s", q.dev) + ", " + sub);
                list.add(row);
            } else {
                long[] g = (long[]) o;
                bar.add(g[0], g[1] - g[0], 0, null);
                list.add(Ui.row(c, R.drawable.ic_plus, T.t("Espaço livre"), size(g[1] - g[0]) + "  ·  " + T.t("toque para criar uma partição"), null, v -> newPart(g)));
            }
        }
        if (pieces.isEmpty()) list.add(Ui.row(c, 0, T.t("Disco cheio"), null, null, null));
        View legend = Ui.text(c, T.t("Tabela %s  ·  %s", tableName(d.table), d.uuid), 12, Theme.dim());
        Ui.Group top = new Ui.Group(c, null, null);
        LinearLayout box = Ui.column(c);
        box.setPadding(Ui.dp(16), Ui.dp(16), Ui.dp(16), Ui.dp(14));
        box.addView(bar, new LinearLayout.LayoutParams(-1, Ui.dp(44)));
        box.addView(legend, Ui.wide(10));
        top.add(box);
        if (d.real) {
            Ui.Group done = new Ui.Group(c, null, T.t("Monte uma partição FAT para abrir os arquivos no Shield OS. Ao terminar, ejete antes de remover.")).add(Ui.row(c, R.drawable.ic_close, T.t("Ejetar"), null, null, v -> eject(d)));
            p.body(Ui.page(c, top, list, done));
        } else p.body(Ui.page(c, top, list));
    }

    /** The disk drawn as a bar: each partition with its color, free space striped in gray. */
    static final class Bar extends View {
        private final long total;
        private final List<long[]> parts = new ArrayList<>();
        private final List<String> names = new ArrayList<>();
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG), t = new Paint(Paint.ANTI_ALIAS_FLAG);

        Bar(Context c, long total) {
            super(c);
            this.total = Math.max(1, total);
            t.setColor(Color.WHITE);
            t.setTextSize(Ui.dp(12));
            t.setFakeBoldText(true);
        }

        void add(long start, long size, int color, String name) {
            parts.add(new long[] {start, size, color});
            names.add(name);
            StringBuilder b = new StringBuilder();
            for (String n : names) if (n != null) b.append(n).append(", ");
            setContentDescription(T.t("Mapa do disco") + ": " + b);
        }

        @Override
        protected void onDraw(Canvas cv) {
            float w = getWidth(), h = getHeight(), r = Ui.dp(10);
            p.setColor(Theme.button());
            cv.drawRoundRect(new RectF(0, 0, w, h), r, r, p);
            for (int i = 0; i < parts.size(); i++) {
                long[] q = parts.get(i);
                float x0 = w * q[0] / total, x1 = Math.max(x0 + Ui.dp(3), w * (q[0] + q[1]) / total);
                RectF box = new RectF(x0 + 1, 2, x1 - 1, h - 2);
                if (q[2] == 0) {
                    p.setColor(Theme.dark ? 0x33FFFFFF : 0x22000000);
                    cv.drawRoundRect(box, r * 0.6f, r * 0.6f, p);
                    continue;
                }
                p.setColor((int) q[2]);
                cv.drawRoundRect(box, r * 0.6f, r * 0.6f, p);
                String n = names.get(i);
                if (n != null && t.measureText(n) < box.width() - Ui.dp(10)) cv.drawText(n, box.centerX() - t.measureText(n) / 2, h / 2 + Ui.dp(4), t);
            }
        }
    }

    // ---------- partitions ----------

    private void partMenu(Disk d, Part q) {
        boolean mounted = q.mount != null && !q.mount.isEmpty();
        List<String> labels = new ArrayList<>();
        List<Integer> icons = new ArrayList<>();
        List<Runnable> acts = new ArrayList<>();
        String dev = "/dev/" + q.dev;
        if (mounted) {
            labels.add(T.t("Abrir em Arquivos"));
            icons.add(R.drawable.ic_folder);
            acts.add(() -> shell.launch("files", q.mount));
            labels.add(T.t("Desmontar"));
            icons.add(R.drawable.ic_close);
            acts.add(() -> root(T.t("Para desmontar a partição."), () -> shell.toast(T.t("%s desmontada", dev)), "umount", dev));
        } else if (q.fs != null && !q.fs.isEmpty() && (!d.real || "vfat".equals(q.fs))) {  // pen drives: FAT, read by Shield OS itself
            labels.add(T.t("Montar"));
            icons.add(R.drawable.ic_folder);
            acts.add(() -> mount(q, d.real));
        }
        if (d.real && !mounted) {
            labels.add(T.t("Formatar em FAT32"));
            icons.add(R.drawable.ic_disk);
            acts.add(() -> askLabel(q, "vfat", null));
        } else if (!mounted) {
            labels.add(T.t("Formatar"));
            icons.add(R.drawable.ic_disk);
            acts.add(() -> format(q, null));
            labels.add(T.t("Mudar o tamanho"));
            icons.add(R.drawable.ic_edit);
            acts.add(() -> resize(d, q));
        }
        if ("gpt".equals(d.table) && !(d.real && mounted)) {
            labels.add(T.t("Renomear"));
            icons.add(R.drawable.ic_edit);
            acts.add(() -> shell.ask(T.t("Nome da partição"), null, T.t("Nome"), q.name, false, T.t("Renomear"),
                    n -> root(T.t("Para renomear a partição."), null, "parted", "-s", "/dev/" + d.dev, "name", String.valueOf(q.num), n)));
        }
        labels.add(T.t("Informações"));
        icons.add(R.drawable.ic_info);
        acts.add(() -> shell.dialog(dev, T.t("Formato: %s", fsName(q.fs)) + "\n" + T.t("Tamanho: %s", size(q.size)) + "\n" + T.t("Começa em: %s", size(q.start))
                + (q.label != null && !q.label.isEmpty() ? "\n" + T.t("Rótulo: %s", q.label) : "") + (mounted ? "\n" + T.t("Montada em: %s", q.mount) : ""), null).button(T.t("Fechar"), Ui.FLAT, null));
        if (!mounted) {
            labels.add(T.t("Apagar"));
            icons.add(R.drawable.ic_trash);
            acts.add(() -> shell.dialog(T.t("Apagar %s?", dev), T.t("A partição e todos os arquivos dela serão apagados para sempre."), null)
                    .button(T.t("Apagar"), Ui.DESTRUCTIVE, () -> root(T.t("Para apagar a partição."), null, "parted", "-s", "/dev/" + d.dev, "rm", String.valueOf(q.num)))
                    .button(T.t("Cancelar"), Ui.FLAT, null));
        }
        int[] ic = new int[icons.size()];
        for (int i = 0; i < ic.length; i++) ic[i] = icons.get(i);
        shell.menu(dev, labels.toArray(new String[0]), ic, acts.toArray(new Runnable[0]));
    }

    private void mount(Part q, boolean real) {
        String base = q.label != null && !q.label.isEmpty() ? q.label.toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9_-]", "") : q.dev;
        shell.ask(T.t("Montar /dev/%s", q.dev), T.t("A pasta onde os arquivos da partição vão aparecer."), T.t("Pasta"), "/mnt/" + (base.isEmpty() ? q.dev : base), false, T.t("Montar"), mp ->
                root(T.t("Para montar a partição."), () -> {
                    // a new ext4 partition is of root: gives it to who mounted it here, so they can write
                    if ("ext4".equals(q.fs)) Session.call(ls -> {
                        String[] f = ls.text().trim().split("\\s+");
                        if (f.length > 2 && f[1].equals("root")) shell.admin(T.t("Para você poder gravar na partição."), r -> fill(), "chown", shell.user(), mp);
                    }, "run", "", "ls", "-ld", mp);
                    shell.toast(T.t("/dev/%s montada em %s", q.dev, mp));
                }, real ? new String[] {"mount", "-o", "uid=" + shell.user(), "/dev/" + q.dev, mp} : new String[] {"mount", "/dev/" + q.dev, mp}));
    }

    /** Formats: then, when asked, mounts. */
    private void format(Part q, Runnable after) {
        String[] fs = {"ext4", "vfat"};
        shell.menu(T.t("Formatar /dev/%s", q.dev), new String[] {T.t("ext4 (Linux, com permissões)"), T.t("FAT32 (pen drives, sem permissões)")}, null,
                new Runnable[] {() -> askLabel(q, fs[0], after), () -> askLabel(q, fs[1], after)});
    }

    private void askLabel(Part q, String fs, Runnable after) {
        shell.ask(T.t("Rótulo"), fs.equals("vfat") ? T.t("Até 11 letras, sem acentos.") : T.t("Até 16 letras, sem acentos."), T.t("Rótulo"), q.label, false, T.t("Formatar"), label -> {
            Runnable go = () -> root(T.t("Para formatar a partição."), () -> {
                shell.toast(T.t("/dev/%s formatada", q.dev));
                if (after != null) after.run();
            }, "mkfs", "-t", fs, "-F", "-L", label == null ? "" : label.trim(), "/dev/" + q.dev);
            if (q.fs == null || q.fs.isEmpty()) go.run();
            else shell.dialog(T.t("Formatar /dev/%s?", q.dev), T.t("Todos os arquivos da partição serão apagados."), null)
                    .button(T.t("Formatar"), Ui.DESTRUCTIVE, go)
                    .button(T.t("Cancelar"), Ui.FLAT, null);
        });
    }

    /** The largest end a partition may reach: up to the next partition or the end of the disk. */
    private static long limit(Disk d, Part q) {
        long end = "gpt".equals(d.table) ? d.size - MiB : d.size;
        for (Part o : d.parts) if (o != q && o.start > q.start) end = Math.min(end, o.start);
        return end;
    }

    private void resize(Disk d, Part q) {
        long max = limit(d, q) - q.start;
        sizePage(T.t("Mudar o tamanho de /dev/%s", q.dev), T.t("Para diminuir, os arquivos precisam caber."), MiB, max, q.size, T.t("Mudar"), (bytes, fs, label) -> {
            long end = q.start + bytes;
            root(T.t("Para mudar o tamanho da partição."), null, "parted", "-s", "/dev/" + d.dev, "resizepart", String.valueOf(q.num), (end / MiB) + "MiB");
        }, false);
    }

    private void newPart(long[] gap) {
        Disk d = current;
        if (d == null) return;
        if (d.real && !d.open) {
            attach(d);
            return;
        }
        if (d.table == null || d.table.isEmpty()) {
            newTable(d, "gpt");
            return;
        }
        if (gap == null) {  // the largest free space
            long at = MiB, last = "gpt".equals(d.table) ? d.size - MiB : d.size;
            for (Part q : d.parts) {
                if (q.start - at >= MiB && (gap == null || q.start - at > gap[1] - gap[0])) gap = new long[] {at, q.start};
                at = Math.max(at, q.start + q.size);
            }
            if (last - at >= MiB && (gap == null || last - at > gap[1] - gap[0])) gap = new long[] {at, last};
        }
        if (gap == null) {
            shell.toast(T.t("Não há espaço livre no disco"));
            return;
        }
        if ("msdos".equals(d.table) && d.parts.size() >= 4) {
            shell.toast(T.t("A tabela MBR aceita no máximo 4 partições"));
            return;
        }
        long[] g = gap;
        sizeReal = d.real;
        sizePage(T.t("Nova partição"), T.t("Espaço livre: %s", size(g[1] - g[0])), MiB, g[1] - g[0], g[1] - g[0], T.t("Criar"), (bytes, fs, label) -> {
            long start = g[0], end = start + bytes;
            List<String> argv = new ArrayList<>();
            argv.add("parted");
            argv.add("-s");
            argv.add("/dev/" + d.dev);
            argv.add("mkpart");
            argv.add(label.isEmpty() ? (fs.isEmpty() ? "linux" : fs) : label);
            argv.add(fs.isEmpty() ? (d.real ? "fat32" : "ext4") : fs);
            argv.add((start / MiB) + "MiB");
            argv.add((end / MiB) + "MiB");
            int before = d.parts.size();
            root(T.t("Para criar a partição."), () -> {
                if (fs.isEmpty()) return;
                // the new partition is the one that was not there: formats it
                Session.call(r -> {
                    for (Disk x : parse(r.text()))
                        if (x.id.equals(d.id) && x.parts.size() > before)
                            for (Part p : x.parts)
                                if (p.start == start)
                                    root(T.t("Para formatar a partição."), () -> shell.toast(T.t("Partição /dev/%s criada", p.dev)), "mkfs", "-t", fs, "-F", "-L", label, "/dev/" + p.dev);
                }, "run", "", "lsblk", "-P");
            }, argv.toArray(new String[0]));
        }, true);
    }

    interface Chosen { void done(long bytes, String fs, String label); }

    private boolean sizeReal;  // the next size page is for a pen drive: FAT32 or nothing

    /** Page to choose a size (slider and field) and, for new partitions, the format and the label. */
    private void sizePage(String title, String hint, long min, long max, long start, String action, Chosen cb, boolean withFormat) {
        Page p = page(title);
        long[] chosen = {Math.max(min, Math.min(max, start))};
        boolean real = sizeReal;
        sizeReal = false;
        String[] fs = {real ? "vfat" : "ext4"};
        TextView value = Ui.bold(Ui.text(c, size(chosen[0]), 22, Theme.fg()));
        value.setGravity(Gravity.CENTER);
        SeekBar seek = new SeekBar(c);
        int steps = (int) Math.max(1, (max - min) / MiB);
        seek.setMax(steps);
        seek.setProgress((int) ((chosen[0] - min) / MiB));
        seek.setContentDescription(T.t("Tamanho"));
        android.widget.EditText field = Ui.entry(c, T.t("Tamanho em MiB"), false);
        field.setInputType(android.text.InputType.TYPE_CLASS_NUMBER);
        field.setText(String.valueOf(chosen[0] / MiB));
        boolean[] busy = {false};
        seek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar s, int v, boolean user) {
                chosen[0] = min + v * MiB;
                value.setText(size(chosen[0]));
                if (user && !busy[0]) {
                    busy[0] = true;
                    field.setText(String.valueOf(chosen[0] / MiB));
                    busy[0] = false;
                }
            }

            @Override public void onStartTrackingTouch(SeekBar s) {}

            @Override public void onStopTrackingTouch(SeekBar s) {}
        });
        field.addTextChangedListener(new android.text.TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int n) {}

            @Override public void onTextChanged(CharSequence s, int a, int b, int n) {}

            @Override
            public void afterTextChanged(android.text.Editable e) {
                if (busy[0]) return;
                long m = num(e.toString().trim());
                if (m <= 0) return;
                long b = Math.max(min, Math.min(max, m * MiB));
                chosen[0] = b;
                value.setText(size(b));
                busy[0] = true;
                seek.setProgress((int) ((b - min) / MiB));
                busy[0] = false;
            }
        });
        LinearLayout box = Ui.column(c);
        box.setPadding(Ui.dp(16), Ui.dp(14), Ui.dp(16), Ui.dp(14));
        box.addView(value, Ui.wide(0));
        box.addView(seek, Ui.wide(10));
        box.addView(field, Ui.wide(10));
        Ui.Group sizes = new Ui.Group(c, T.t("Tamanho"), hint).add(box);
        List<View> items = new ArrayList<>();
        items.add(sizes);
        android.widget.EditText label = Ui.entry(c, T.t("Rótulo"), false);
        if (withFormat) {
            Ui.Group format = new Ui.Group(c, T.t("Formato"), null);
            String[] keys = real ? new String[] {"vfat", ""} : new String[] {"ext4", "vfat", ""};
            String[] names = real ? new String[] {T.t("FAT32 (lido por todos os sistemas)"), T.t("Sem formatar")}
                    : new String[] {T.t("ext4 (Linux, com permissões)"), T.t("FAT32 (pen drives, sem permissões)"), T.t("Sem formatar")};
            List<LinearLayout> rows = new ArrayList<>();
            for (int i = 0; i < keys.length; i++) {
                String k = keys[i];
                LinearLayout r = Ui.row(c, 0, names[i], null, Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20), null);
                rows.add(r);
                format.add(r);
            }
            for (int i = 0; i < keys.length; i++) {
                String k = keys[i];
                rows.get(i).setOnClickListener(v -> {
                    fs[0] = k;
                    for (int j = 0; j < keys.length; j++) rows.get(j).getChildAt(rows.get(j).getChildCount() - 1).setVisibility(keys[j].equals(k) ? View.VISIBLE : View.INVISIBLE);
                });
                rows.get(i).getChildAt(rows.get(i).getChildCount() - 1).setVisibility(i == 0 ? View.VISIBLE : View.INVISIBLE);
            }
            items.add(format);
            LinearLayout lb = Ui.column(c);
            lb.setPadding(Ui.dp(16), Ui.dp(8), Ui.dp(16), Ui.dp(12));
            lb.addView(label, Ui.wide(0));
            items.add(new Ui.Group(c, T.t("Rótulo"), T.t("Opcional. Aparece em Arquivos e no lsblk.")).add(lb));
        }
        items.add(Ui.button(c, action, Ui.SUGGESTED, v -> {
            shell.hideKeyboard();
            String l = label.getText().toString().trim().replaceAll("[^A-Za-z0-9_-]", "");
            pop();
            cb.done(chosen[0], fs[0], l);
        }));
        android.widget.ScrollView sv = Ui.page(c, items.toArray(new View[0]));
        // the keyboard opens only when the size field is touched: it would cover the button
        sv.setFocusableInTouchMode(true);
        sv.setDescendantFocusability(android.view.ViewGroup.FOCUS_BEFORE_DESCENDANTS);
        p.body(sv);
        push(p);
        sv.requestFocus();
        shell.hideKeyboard();  // still open from the password or the name asked before
    }
}
