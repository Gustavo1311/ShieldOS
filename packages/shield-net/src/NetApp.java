package com.shield.os.net;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.hal.DeviceInfo;
import com.shield.app.ui.Media;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.net.Inet4Address;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** Settings > Network: connection, the switch of Shield OS, access of each app, data usage and firewall. */
public final class NetApp extends ShellApp {
    private static final String USAGE = "/var/lib/net-usage";
    private Page main;

    public NetApp(Shell s) { super(s); }

    @Override
    protected boolean splits() { return false; }

    @Override
    public void start() {
        main = page(T.t("Rede"));
        push(main);
        fill();
    }

    @Override
    public void resumed() { if (main != null) fill(); }

    @Override
    public void open(Object arg) {
        if ("firewall".equals(arg)) firewall(null);
    }

    // ---------- main page ----------

    private void fill() {
        Session.call(r -> {
            boolean on = r.text().contains("net=on");
            String[] link = connection(c);
            Ui.Group conn = new Ui.Group(c, T.t("Conexão do celular"), null)
                    .add(Ui.row(c, R.drawable.ic_net, link[0], link[1], null, null))
                    .add(Ui.nextRow(c, R.drawable.ic_info, T.t("Detalhes da conexão"), T.t("Endereços, roteador, DNS e operadora"), v -> details()));
            Ui.Group sys = new Ui.Group(c, "Shield OS", T.t("Desligada, nenhum programa do Shield OS acessa a internet."))
                    .add(Ui.switchRow(c, R.drawable.ic_net, T.t("Rede"), on ? T.t("Ligada") : T.t("Desligada"), on, v -> shell.setPrivacy("net", v, this::fill)));
            Ui.Group more = new Ui.Group(c, null, null)
                    .add(Ui.nextRow(c, R.drawable.ic_grid, T.t("Acesso por aplicativo"), T.t("Quais programas podem usar a internet"), v -> access(null)))
                    .add(Ui.nextRow(c, R.drawable.ic_download, T.t("Uso de dados"), T.t("Quanto cada programa baixou"), v -> usage(null)))
                    .add(Ui.nextRow(c, R.drawable.ic_shield, "Firewall", T.t("Sites que o sistema pode acessar"), v -> firewall(null)));
            main.body(Ui.page(c, conn, sys, more));
        }, "read", "/sys/kernel/privacy");
    }

    /** Type of connection and a summary: internet and address. */
    static String[] connection(Context c) {
        ConnectivityManager m = (ConnectivityManager) c.getSystemService(Context.CONNECTIVITY_SERVICE);
        Network n = m == null ? null : m.getActiveNetwork();
        NetworkCapabilities k = n == null ? null : m.getNetworkCapabilities(n);
        LinkProperties l = n == null ? null : m.getLinkProperties(n);
        if (k == null) return new String[] {T.t("Sem conexão"), T.t("Ligue o Wi‑Fi ou os dados móveis do celular.")};
        String kind = k.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ? "Wi‑Fi" : k.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) ? T.t("Dados móveis")
                : k.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) ? T.t("Cabo") : T.t("Outra");
        if (k.hasTransport(NetworkCapabilities.TRANSPORT_VPN)) kind += " (VPN)";
        String ip = "";
        if (l != null) for (LinkAddress a : l.getLinkAddresses()) if (a.getAddress() instanceof Inet4Address) ip = a.getAddress().getHostAddress();
        String net = k.hasCapability(NetworkCapabilities.NET_CAPABILITY_VALIDATED) ? T.t("Com acesso à internet") : T.t("Sem acesso à internet");
        return new String[] {kind, net + (ip.isEmpty() ? "" : "  ·  IP " + ip)};
    }

    private void details() {
        Page p = page(T.t("Detalhes da conexão"));
        push(p);
        Media.async(() -> {
            DeviceInfo.Rows rows = new DeviceInfo(c).network();
            Media.ui(() -> {
                List<View> groups = new ArrayList<>();
                Ui.Group g = null;
                for (String[] r : rows.all) {
                    if (g == null || r.length == 1) groups.add(g = new Ui.Group(c, r.length == 1 ? r[0] : null, null));
                    if (r.length == 1) continue;
                    LinearLayout row = Ui.row(c, 0, r[0], r[1], null, null);
                    ((TextView) ((LinearLayout) row.getChildAt(0)).getChildAt(1)).setMaxLines(Integer.MAX_VALUE);
                    g.add(row);
                }
                p.body(Ui.page(c, groups.toArray(new View[0])));
            });
        });
    }

    // ---------- access of each app ----------

    private void access(Page reuse) {
        Page p = reuse != null ? reuse : page(T.t("Acesso por aplicativo"));
        if (reuse == null) push(p);
        Session.call(r -> {
            Ui.Group g = new Ui.Group(c, null, T.t("Só aparecem os programas que pedem a internet. Os que vieram com o sistema baixam pelo Shield OS e seguem o interruptor de rede."));
            int n = 0;
            for (String[] x : r.rows(9)) {
                if (!x[7].equals("installed") || !Arrays.asList(x[4].split("[, ]+")).contains("net")) continue;
                n++;
                boolean has = Arrays.asList(x[6].split(",")).contains("net");
                g.add(Ui.switchRow(c, R.drawable.ic_package, x[5].isEmpty() ? x[0] : x[5], x[0], has, on -> shell.admin(T.t("Para mudar as permissões."), q -> {
                    if (q.ok()) shell.toast(on ? T.t("Internet liberada para %s", x[0]) : T.t("Internet bloqueada para %s", x[0]));
                    else if (q.status != Session.EACCES) shell.toast(q.error());
                    access(p);
                }, "perms", on ? "grant" : "revoke", x[0], "net")));
            }
            p.body(n == 0 ? Ui.status(c, R.drawable.ic_grid, T.t("Nenhum programa pede a internet"), null) : Ui.page(c, g));
        }, "packages");
    }

    // ---------- data usage ----------

    private void usage(Page reuse) {
        Page p = reuse != null ? reuse : page(T.t("Uso de dados"));
        if (reuse == null) push(p);
        Session.call(pk -> Session.call(r -> {
            Map<String, String> titles = new HashMap<>();
            for (String[] x : pk.rows(9)) titles.put(x[0], x[5].isEmpty() ? x[0] : x[5]);
            List<String[]> rows = new ArrayList<>();
            long total = 0;
            if (r.ok()) for (String l : r.text().split("\n")) {
                String[] f = l.trim().split("\\s+");
                if (f.length != 2) continue;
                long b;
                try {
                    b = Long.parseLong(f[1]);
                } catch (NumberFormatException e) {
                    continue;
                }
                total += b;
                rows.add(new String[] {f[0], String.valueOf(b)});
            }
            rows.sort((a, b) -> Long.compare(Long.parseLong(b[1]), Long.parseLong(a[1])));
            Ui.Group g = new Ui.Group(c, T.t("Total: %s", Ui.size(total)), T.t("Contado pelo Shield OS desde o último zerar. O Shield App em si (atualizações do aplicativo) não entra."));
            for (String[] x : rows) {
                String name = x[0].equals("system") ? T.t("Sistema e Terminal") : x[0].equals("updates") ? T.t("Atualizações") : titles.containsKey(x[0]) ? titles.get(x[0]) : x[0];
                g.add(Ui.row(c, x[0].equals("updates") ? R.drawable.ic_update : x[0].equals("system") ? R.drawable.ic_terminal : R.drawable.ic_package, name,
                        Ui.size(Long.parseLong(x[1])), null, null));
            }
            p.body(rows.isEmpty() ? Ui.page(c, Ui.status(c, R.drawable.ic_download, T.t("Nada baixado ainda"), null))
                    : Ui.page(c, g, Ui.button(c, T.t("Zerar contagem"), Ui.FLAT, v -> shell.admin(T.t("Para zerar a contagem."), q -> {
                        if (!q.ok() && q.status != Session.EACCES) shell.toast(q.error());
                        usage(p);
                    }, "rm", "-f", USAGE))));
        }, "read", USAGE), "packages");
    }

    // ---------- firewall ----------

    private void fw(Page p, String... a) {
        String[] argv = new String[a.length + 1];
        argv[0] = "fw";
        System.arraycopy(a, 0, argv, 1, a.length);
        shell.admin(T.t("Para mudar o firewall."), r -> {
            if (!r.ok() && r.status != Session.EACCES) shell.toast(r.error());
            firewall(p);
        }, argv);
    }

    private void firewall(Page reuse) {
        Page p = reuse != null ? reuse : page("Firewall");
        if (reuse == null) {
            p.action(R.drawable.ic_plus, T.t("Liberar site"), v -> shell.ask(T.t("Liberar site"), T.t("Exemplo: exemplo.com ou *.exemplo.com"), T.t("Endereço"), null, false, T.t("Liberar"), h -> fw(p, "allow", h)));
            push(p);
        }
        Session.call(r -> {
            String t = "\n" + r.text();
            Ui.Group g = new Ui.Group(c, T.t("Regras gerais"), null)
                    .add(Ui.switchRow(c, 0, T.t("Bloquear por padrão"), T.t("Só os sites liberados funcionam"), !t.contains("\ndefault allow"), on -> fw(p, "default", on ? "deny" : "allow")))
                    .add(Ui.switchRow(c, 0, T.t("Somente HTTPS"), T.t("Recusa conexões sem criptografia"), !t.contains("\nhttps-only no"), on -> fw(p, "https-only", on ? "on" : "off")));
            Ui.Group hosts = new Ui.Group(c, T.t("Sites"), null);
            int n = 0;
            for (String l : t.split("\n")) {
                String[] w = l.trim().split("\\s+");
                if (w.length < 2 || !(w[0].equals("allow") || w[0].equals("deny"))) continue;
                n++;
                hosts.add(Ui.row(c, 0, w[1], w[0].equals("allow") ? T.t("Liberado") : T.t("Bloqueado"),
                        Ui.iconButton(c, R.drawable.ic_trash, T.t("Remover %s", w[1]), Theme.dim(), v -> fw(p, "remove", w[1])), null));
            }
            if (n == 0) hosts.add(Ui.row(c, 0, T.t("Nenhum site na lista"), T.t("Use + para liberar um."), null, null));
            p.body(Ui.page(c, g, hosts));
        }, "read", "/etc/firewall.rules");
    }
}
