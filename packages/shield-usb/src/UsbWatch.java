package com.shield.os.usb;

import com.shield.app.ui.Modules;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.T;

/** Notices of Shield OS when a USB device or a drive comes and goes. The switch stays in /data/System/<account>/shield-usb. */
public final class UsbWatch implements Modules.Usb {
    private final Shell shell;
    private boolean tell = true;

    public UsbWatch(Shell s) { shell = s; }

    static String settings(Shell s) { return s.dataDir(Modules.USB) + "/ajustes"; }

    @Override
    public void loggedIn() {
        Session.call(r -> tell = !(r.ok() && r.text().contains("avisar=0")), "read", settings(shell));
    }

    @Override
    public void changed(boolean attached, String[] d) {
        if (!tell || d[1].equals("storage") || d[1].equals("hub")) return;  // drives are told when Android mounts them
        String name = UsbApp.name(d);
        shell.notify(Modules.USB, attached ? T.t("%s conectado", UsbApp.kind(d[1])) : T.t("%s desconectado", UsbApp.kind(d[1])), name, null);
    }

    @Override
    public void drive(boolean on, String name) {
        if (!tell) return;
        if (on) shell.notify("files", T.t("Pen drive conectado"), T.t("%s: toque para abrir em Arquivos", name), "usb:");
        else shell.notify(Modules.USB, T.t("Pen drive removido"), name, null);
    }
}
