package com.shield.app.ui.apps.mail;

import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;

import com.shield.app.ui.Session;
import com.shield.app.ui.T;

import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.ArrayList;
import java.util.Base64;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;

/**
 * An email account. The real ones (IMAP) keep the password encrypted with an AES key of the Android
 * Keystore, one per person of Shield OS: the file never has it in plain text. The local account
 * (name@shield) needs no password: the kernel delivers and says who sent.
 */
final class Account {
    static final String LOCAL = "local";

    String id = "", name = "", email = "", login = "";
    String imapHost = "", imapSecurity = "ssl", smtpHost = "", smtpSecurity = "ssl";
    int imapPort = 993, smtpPort = 465;
    String secret = "";  // password, encrypted (base64 of iv + data); with oauth, the refresh token
    String oauth = "";   // "microsoft" or "google": login in the page of the provider, no password
    static String owner = "";  // person of Shield OS: names the key

    boolean local() { return LOCAL.equals(id); }

    String user() { return login.isEmpty() ? email : login; }

    /** "Ana <ana@gmail.com>". */
    String from() { return name.isEmpty() ? email : "\"" + name.replace("\"", "") + "\" <" + email + ">"; }

    String label() { return local() ? T.t("Shield OS (local)") : email; }

    // ---------- providers ----------

    static final class Provider {
        final String name, imap, smtp, help;
        String site = "";  // the page of the provider where an app password is made, opened in Véu
        final int imapPort, smtpPort;
        final String imapSec, smtpSec;

        Provider(String name, String imap, int ip, String is, String smtp, int sp, String ss, String help) {
            this.name = name;
            this.imap = imap;
            imapPort = ip;
            imapSec = is;
            this.smtp = smtp;
            smtpPort = sp;
            smtpSec = ss;
            this.help = help;
        }

        Provider site(String url) {
            site = url;
            return this;
        }
    }

    static Provider[] providers() {
        return new Provider[] {
            new Provider("Gmail", "imap.gmail.com", 993, "ssl", "smtp.gmail.com", 465, "ssl",
                    T.t("O Gmail pede uma senha de app: em myaccount.google.com ative a verificação em duas etapas e crie uma em Segurança > Senhas de app. Use essa senha aqui, não a do Google.")),
            new Provider("Yahoo", "imap.mail.yahoo.com", 993, "ssl", "smtp.mail.yahoo.com", 465, "ssl",
                    T.t("O Yahoo pede uma senha de app: em Segurança da conta, escolha Gerar senha de app.")).site("https://login.yahoo.com/account/security/app-passwords"),
            new Provider("iCloud", "imap.mail.me.com", 993, "ssl", "smtp.mail.me.com", 587, "starttls",
                    T.t("O iCloud pede uma senha de app: em account.apple.com, Entrar e segurança > Senhas de app. O usuário é o seu email do iCloud.")).site("https://account.apple.com/account/manage"),
        };
    }

    // ---------- keeping ----------

    static List<Account> load(String dir) {
        List<Account> out = new ArrayList<>();
        Account a = null;
        for (String l : Session.now("read", dir + "/accounts").text().split("\n")) {
            l = l.trim();
            if (l.startsWith("[") && l.endsWith("]")) {
                a = new Account();
                a.id = l.substring(1, l.length() - 1);
                out.add(a);
                continue;
            }
            int eq = l.indexOf('=');
            if (a == null || eq < 0) continue;
            String k = l.substring(0, eq), v = l.substring(eq + 1);
            switch (k) {
                case "name": a.name = v; break;
                case "email": a.email = v; break;
                case "login": a.login = v; break;
                case "imap": a.imapHost = v; break;
                case "imapport": a.imapPort = (int) Imap.num(v); break;
                case "imapsec": a.imapSecurity = v; break;
                case "smtp": a.smtpHost = v; break;
                case "smtpport": a.smtpPort = (int) Imap.num(v); break;
                case "smtpsec": a.smtpSecurity = v; break;
                case "secret": a.secret = v; break;
                case "oauth": a.oauth = v; break;
                default: break;
            }
        }
        return out;
    }

    static void save(String dir, List<Account> all) {
        StringBuilder b = new StringBuilder("# Email accounts of Shield OS (the passwords are encrypted)\n");
        for (Account a : all) {
            if (a.local()) continue;
            Map<String, String> m = new LinkedHashMap<>();
            m.put("name", a.name);
            m.put("email", a.email);
            m.put("login", a.login);
            m.put("imap", a.imapHost);
            m.put("imapport", String.valueOf(a.imapPort));
            m.put("imapsec", a.imapSecurity);
            m.put("smtp", a.smtpHost);
            m.put("smtpport", String.valueOf(a.smtpPort));
            m.put("smtpsec", a.smtpSecurity);
            m.put("secret", a.secret);
            if (!a.oauth.isEmpty()) m.put("oauth", a.oauth);
            b.append("\n[").append(a.id).append("]\n");
            for (Map.Entry<String, String> e : m.entrySet()) b.append(e.getKey()).append('=').append(e.getValue().replace("\n", " ")).append('\n');
        }
        Session.now("write", dir + "/accounts", b.toString());
        Session.now("run", "", "chmod", "600", dir + "/accounts");
    }

    // ---------- password ----------

    private static SecretKey key() throws Exception {
        String alias = "shield-mail-" + owner;
        KeyStore ks = KeyStore.getInstance("AndroidKeyStore");
        ks.load(null);
        if (ks.containsAlias(alias)) return ((KeyStore.SecretKeyEntry) ks.getEntry(alias, null)).getSecretKey();
        KeyGenerator kg = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore");
        kg.init(new KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT | KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .build());
        return kg.generateKey();
    }

    void password(String plain) {
        try {
            Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
            c.init(Cipher.ENCRYPT_MODE, key());
            byte[] iv = c.getIV(), data = c.doFinal(plain.getBytes(StandardCharsets.UTF_8));
            byte[] all = new byte[iv.length + data.length];
            System.arraycopy(iv, 0, all, 0, iv.length);
            System.arraycopy(data, 0, all, iv.length, data.length);
            secret = Base64.getEncoder().encodeToString(all);
        } catch (Exception e) {
            secret = "";
            throw new IllegalStateException(T.t("Não foi possível guardar a senha com segurança."), e);
        }
    }

    String password() {
        if (secret.isEmpty()) return "";
        try {
            byte[] all = Base64.getDecoder().decode(secret);
            Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
            c.init(Cipher.DECRYPT_MODE, key(), new GCMParameterSpec(128, all, 0, 12));
            return new String(c.doFinal(all, 12, all.length - 12), StandardCharsets.UTF_8);
        } catch (Exception e) {
            return "";  // another phone or reset: asks for the password again
        }
    }

    static void forgetKey() {
        try {
            KeyStore ks = KeyStore.getInstance("AndroidKeyStore");
            ks.load(null);
            ks.deleteEntry("shield-mail-" + owner);
        } catch (Exception ignored) {
            // nothing to forget
        }
    }
}
