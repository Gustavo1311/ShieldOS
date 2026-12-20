package com.shield.app.ui;

/**
 * Whether a program of Shield OS may reach a server from Java: the network switch of Shield OS, the "deny"
 * rules of the firewall (that accept *.domain) and, for a package that asks for the internet, its permission
 * in Settings > Network > Access by app. Reads files: call it outside the screen thread.
 */
public final class Net {
    private Net() {}

    /** null when allowed; otherwise why not, for people. */
    public static String refused(String host, String pkg) {
        if (!Session.now("read", "/sys/kernel/privacy").text().contains("net=on")) return T.t("A rede do Shield OS está desligada (Configurações > Rede).");
        String h = host == null ? "" : host.toLowerCase(java.util.Locale.ROOT);
        for (String l : Session.now("read", "/etc/firewall.rules").text().split("\n")) {
            String[] w = l.trim().split("\\s+");
            if (w.length != 2 || !w[0].equals("deny")) continue;
            String p = w[1].toLowerCase(java.util.Locale.ROOT);
            if (p.equals("*") || p.equals(h) || (p.startsWith("*.") && (h.endsWith(p.substring(1)) || h.equals(p.substring(2)))))
                return T.t("O firewall bloqueia %s.", host);
        }
        if (pkg != null) {
            for (String[] x : Session.now("packages").rows(9)) {
                if (!x[0].equals(pkg)) continue;
                boolean asks = java.util.Arrays.asList(x[4].split("[, ]+")).contains("net");
                boolean has = java.util.Arrays.asList(x[6].split(",")).contains("net");
                if (asks && !has) return T.t("A internet está bloqueada para este aplicativo (Configurações > Rede > Acesso por aplicativo).");
            }
        }
        return null;
    }

    public static boolean allowed(String host, String pkg) { return refused(host, pkg) == null; }
}
