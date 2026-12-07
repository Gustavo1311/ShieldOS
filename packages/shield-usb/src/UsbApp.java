package com.shield.os.usb;

import com.shield.app.R;
import com.shield.app.hal.Usb;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Ui;

import java.util.List;

/** Settings > USB devices: what is connected, the drives, the notices and the keyboard shortcuts. */
public final class UsbApp extends ShellApp {
    private Page main;

    public UsbApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        main = page(T.t("Dispositivos USB"));
        main.action(R.drawable.ic_restart, T.t("Atualizar"), v -> fill());
        push(main);
        fill();
    }

    @Override
    public void resumed() { if (main != null) fill(); }

    @Override
    public void open(Object arg) {
        if ("atalhos".equals(arg)) shortcuts();
    }

    /** Name of a kind of device, for people. */
    static String kind(String k) {
        switch (k) {
            case "keyboard": return T.t("Teclado");
            case "mouse": return T.t("Mouse");
            case "gamepad": return T.t("Controle");
            case "storage": return T.t("Pen drive");
            case "audio": return T.t("Áudio");
            case "camera": return T.t("Câmera");
            case "hub": return "Hub USB";
            case "printer": return T.t("Impressora");
            case "network": return T.t("Adaptador de rede");
            default: return T.t("Dispositivo USB");
        }
    }

    static int icon(String k) {
        switch (k) {
            case "keyboard": return R.drawable.ic_text;
            case "mouse": return R.drawable.ic_touch;
            case "gamepad": return R.drawable.ic_play;
            case "storage": return R.drawable.ic_folder;
            case "audio": return R.drawable.ic_sound;
            case "camera": return R.drawable.ic_camera;
            case "network": return R.drawable.ic_net;
            default: return R.drawable.ic_usb;
        }
    }

    static String name(String[] d) {
        String n = d[2].isEmpty() ? d[3] : d[3].isEmpty() || d[3].startsWith("/dev/") ? d[2] : d[3].startsWith(d[2]) ? d[3] : d[2] + " " + d[3];
        return n.isEmpty() ? kind(d[1]) : n;
    }

    private void fill() {
        List<String[]> devices = Usb.devices(c);
        Ui.Group list = new Ui.Group(c, T.t("Conectados"), devices.isEmpty() ? null : T.t("Toque para ver os detalhes."));
        if (devices.isEmpty()) list.add(Ui.row(c, R.drawable.ic_usb, T.t("Nenhum dispositivo conectado"), T.t("Ligue com um cabo ou adaptador USB OTG."), null, null));
        for (String[] d : devices)
            list.add(Ui.row(c, icon(d[1]), name(d), kind(d[1]), null, v -> shell.dialog(name(d),
                    T.t("Tipo: %s", kind(d[1])) + "\n" + T.t("Fabricante: %s", d[2].isEmpty() ? "—" : d[2]) + "\n" + T.t("Produto: %s", d[3]) + "\nID: " + d[0], null)
                    .button(T.t("Fechar"), Ui.FLAT, null)));
        List<String[]> drives = shell.platform.usbVolumes();
        Ui.Group storage = new Ui.Group(c, T.t("Pen drives e HDs"), T.t("Para remover com segurança, use a notificação ou as configurações de armazenamento do Android antes de tirar o cabo."));
        if (drives.isEmpty()) storage.add(Ui.row(c, R.drawable.ic_folder, T.t("Nenhum pen drive"), T.t("Conecte um pen drive ou HD externo."), null, null));
        for (String[] v : drives) {
            long total = Long.parseLong(v[2]), free = Long.parseLong(v[3]);
            String sub = total > 0 ? T.t("%s livres de %s", Ui.size(free), Ui.size(total)) : T.t("Pronto para usar");
            storage.add(Ui.nextRow(c, R.drawable.ic_folder, v[1], sub, x -> shell.launch("files", "usb:" + v[0])));
        }
        Ui.Group more = new Ui.Group(c, null, null);
        Session.call(r -> {
            boolean tell = !(r.ok() && r.text().contains("avisar=0"));
            more.add(Ui.switchRow(c, R.drawable.ic_bell, T.t("Avisar ao conectar"), T.t("Notificação quando um dispositivo chega ou sai"), tell, on -> {
                Session.call(null, "write", UsbWatch.settings(shell), "avisar=" + (on ? "1" : "0") + "\n");
                Modules.Usb w = shell.usbWatch();
                if (w != null) w.loggedIn();  // reads the switch again (the calls run in order)
            }));
            more.add(Ui.nextRow(c, R.drawable.ic_text, T.t("Atalhos de teclado e mouse"), T.t("Para usar com teclado e mouse USB ou Bluetooth"), v -> shortcuts()));
            main.body(Ui.page(c, list, storage, more));
        }, "read", UsbWatch.settings(shell));
    }

    private void shortcuts() {
        Page p = page(T.t("Atalhos de teclado e mouse"));
        push(p);
        String[][] keys = {
            {"Ctrl + Tab", T.t("Volta para a janela anterior")},
            {"Ctrl + W  ·  Alt + F4", T.t("Fecha a janela")},
            {T.t("Tecla Super"), T.t("Abre e fecha os aplicativos")},
            {"Ctrl + Alt + T", T.t("Abre o Terminal")},
            {"Ctrl + Alt + L", T.t("Bloqueia a tela")},
        };
        String[][] files = {
            {"Ctrl + C  ·  Ctrl + X  ·  Ctrl + V", T.t("Copia, recorta e cola")},
            {"Ctrl + A", T.t("Seleciona tudo")},
            {"Delete", T.t("Manda para a Lixeira")},
            {"F2", T.t("Renomeia")},
        };
        Ui.Group g = new Ui.Group(c, T.t("Em qualquer lugar"), null);
        for (String[] k : keys) g.add(Ui.row(c, 0, k[0], k[1], null, null));
        Ui.Group f = new Ui.Group(c, T.t("Em Arquivos"), null);
        for (String[] k : files) f.add(Ui.row(c, 0, k[0], k[1], null, null));
        Ui.Group m = new Ui.Group(c, T.t("Mouse"), null)
                .add(Ui.row(c, 0, T.t("Botão direito"), T.t("Abre o menu do item, como tocar e segurar"), null, null))
                .add(Ui.row(c, 0, T.t("Rodinha"), T.t("Rola as listas e as páginas"), null, null));
        p.body(Ui.page(c, g, f, m));
    }
}
