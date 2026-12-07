package com.shield.os.notify;

import com.shield.app.R;
import com.shield.app.ui.Modules;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Ui;

import java.util.LinkedHashSet;
import java.util.Set;

/** Settings > Notifications: do not disturb, what each app may show and the history. */
public final class NotifySettings extends ShellApp {
    private Page page;

    public NotifySettings(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        page = page(T.t("Notificações"));
        push(page);
        fill();
    }

    @Override
    public void resumed() { if (page != null) fill(); }

    private void fill() {
        Modules.Notify n = shell.notifier();
        if (n == null) {
            page.body(Ui.page(c, Ui.status(c, R.drawable.ic_bell, T.t("As notificações não abriram"), T.t("Reinstale esta parte do sistema.")),
                    Ui.button(c, T.t("Reinstalar"), Ui.SUGGESTED, v -> shell.repair())));
            return;
        }
        Ui.Group general = new Ui.Group(c, null, null)
                .add(Ui.switchRow(c, R.drawable.ic_moon, T.t("Não perturbe"), T.t("Os avisos não aparecem na tela: ficam só na lista do painel"), n.quiet(), n::quiet));
        // apps that already notified, and the ones that come with the system and use notifications
        Set<String> ids = new LinkedHashSet<>();
        ids.add("shield-calendar");
        ids.add("update-center");
        ids.add("gallery");
        ids.add("files");
        ids.add("shield-usb");
        ids.add("mail");
        ids.addAll(n.apps());
        Ui.Group apps = new Ui.Group(c, T.t("Aplicativos"), T.t("Desligado, o aplicativo não consegue avisar nada."));
        int shown = 0;
        for (String id : ids) {
            Shell.Entry e = shell.entry(id);
            if (e == null) continue;
            shown++;
            apps.add(Ui.switchRow(c, 0, e.name, null, n.allowed(id), on -> n.allow(id, on)));
        }
        int count = n.count();
        Ui.Group history = new Ui.Group(c, T.t("Histórico"), null)
                .add(Ui.row(c, R.drawable.ic_bell, count == 0 ? T.t("Nenhuma notificação") : count == 1 ? T.t("1 notificação no painel") : T.t("%s notificações no painel", count), null, null, null));
        page.body(Ui.page(c, general, shown > 0 ? apps : null, history, count == 0 ? null : Ui.button(c, T.t("Limpar histórico"), Ui.DESTRUCTIVE, v -> {
            n.clear();
            shell.toast(T.t("Histórico apagado"));
            fill();
        })));
    }
}
