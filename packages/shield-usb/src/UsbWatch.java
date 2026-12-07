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

    /** Storage plugged in and not mounted yet: told only if Android does not mount it in a few seconds. */
    private Runnable unmounted;
    private static final long WAIT = 8000;

    @Override
    public void changed(boolean attached, String[] d) {
        if (!tell) return;
        String name = UsbApp.name(d);
        if (d[1].equals("storage")) {
            if (attached) {
                if (unmounted != null) shell.removeCallbacks(unmounted);
                unmounted = () -> {
                    unmounted = null;
                    shell.notify(Modules.USB, T.t("Dispositivo de armazenamento conectado"), T.t("%s: o Android não conseguiu abrir este formato", name), null);
                };
                shell.postDelayed(unmounted, WAIT);
            } else if (unmounted != null) {  // went away before being mounted
                shell.removeCallbacks(unmounted);
                unmounted = null;
                shell.notify(Modules.USB, T.t("Dispositivo de armazenamento removido"), name, null);
            }
            return;  // mounted drives are told by drive()
        }
        shell.notify(Modules.USB, attached ? T.t("%s conectado", UsbApp.kind(d[1])) : T.t("%s removido", UsbApp.kind(d[1])), name, null);
    }

    @Override
    public void drive(boolean on, String name) {
        if (unmounted != null) {
            shell.removeCallbacks(unmounted);
            unmounted = null;
        }
        if (!tell) return;
        if (on) shell.notify("files", T.t("Pen drive conectado"), T.t("%s: toque para abrir em Arquivos", name), "usb:");
        else shell.notify(Modules.USB, T.t("Pen drive removido"), name, null);
    }
}
