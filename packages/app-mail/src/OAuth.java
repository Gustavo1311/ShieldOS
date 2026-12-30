package com.shield.app.ui.apps.mail;

import com.shield.app.ui.Net;
import com.shield.app.ui.Session;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.URL;
import java.net.URLDecoder;
import java.net.URLEncoder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.security.SecureRandom;
import java.util.Base64;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.function.Consumer;

import javax.net.ssl.HttpsURLConnection;

/**
 * Login in the page of the provider, without an app password (OAuth 2 with PKCE): Outlook (Microsoft) and Gmail
 * (Google). The IDs of the apps registered with each one come in this package (/usr/share/app-mail/oauth.conf:
 * microsoft.id, google.id, google.secret; the "secret" of an app for computers goes in every copy of it, so it is not
 * a secret, and the build puts it there). An administrator may change any of them in /etc/shield/email-oauth.conf:
 * a key there wins, and an empty one turns that login off.
 * The refresh token is kept like a password (Account.password); the access tokens only in memory.
 */
final class OAuth {
    static final String MICROSOFT = "microsoft", GOOGLE = "google";
    static final String CONF = "/etc/shield/email-oauth.conf", BUILT_IN = "/usr/share/app-mail/oauth.conf";
    /** Where the page of Microsoft goes back to, caught inside Email (the page never opens). */
    static final String MS_BACK = "https://login.microsoftonline.com/common/oauth2/nativeclient";
    private static final String MS_SCOPE = "https://outlook.office.com/IMAP.AccessAsUser.All https://outlook.office.com/SMTP.Send offline_access openid email";
    private static final String GOOGLE_SCOPE = "https://mail.google.com/ openid email";
    private static final SecureRandom RANDOM = new SecureRandom();

    /** The refresh token refused (taken back, expired) or the login not configured: the person enters again. */
    static final class Expired extends Imap.Auth {
        Expired(String m) { super(m); }
    }

    /** Saves the accounts when the provider gives a new refresh token (Store sets it). */
    static Consumer<Account> saver;

    final String kind, id, secret;
    private final String verifier = random(48), state = random(16);
    private String back = "";

    private OAuth(String kind, String id, String secret) {
        this.kind = kind;
        this.id = id;
        this.secret = secret;
    }

    /** The login of a provider, or null when it has no ID (or Google no secret): the one of the package, or of
     * /etc/shield/email-oauth.conf over it. */
    static OAuth of(String kind) {
        Map<String, String> c = new HashMap<>();
        for (String file : new String[] {BUILT_IN, CONF}) {
            for (String l : Session.now("read", file).text().split("\n")) {
                l = l.trim();
                int eq = l.indexOf('=');
                if (l.startsWith("#") || eq <= 0) continue;
                String v = l.substring(eq + 1).trim();
                if (v.startsWith("@") && v.endsWith("@")) v = "";  // not filled by the build
                if (v.startsWith("hex:")) v = unhex(v.substring(4));  // as the build writes it
                c.put(l.substring(0, eq).trim(), v);
            }
        }
        String id = c.getOrDefault(kind + ".id", ""), secret = c.getOrDefault(kind + ".secret", "");
        if (id.isEmpty() || !(kind.equals(MICROSOFT) || kind.equals(GOOGLE))) return null;
        if (kind.equals(GOOGLE) && secret.isEmpty()) return null;  // Google does not give the tokens without it
        return new OAuth(kind, id, secret);
    }

    private static String unhex(String h) {
        if (h.length() % 2 != 0) return "";
        byte[] b = new byte[h.length() / 2];
        for (int i = 0; i < b.length; i++) {
            int hi = Character.digit(h.charAt(2 * i), 16), lo = Character.digit(h.charAt(2 * i + 1), 16);
            if (hi < 0 || lo < 0) return "";
            b[i] = (byte) (hi * 16 + lo);
        }
        return new String(b, java.nio.charset.StandardCharsets.UTF_8);
    }

    /** The servers of the provider. */
    static void servers(Account a) {
        if (a.oauth.equals(MICROSOFT)) {
            a.imapHost = "outlook.office365.com";
            a.imapPort = 993;
            a.imapSecurity = "ssl";
            a.smtpHost = "smtp-mail.outlook.com";
            a.smtpPort = 587;
            a.smtpSecurity = "starttls";
        } else {
            a.imapHost = "imap.gmail.com";
            a.imapPort = 993;
            a.imapSecurity = "ssl";
            a.smtpHost = "smtp.gmail.com";
            a.smtpPort = 465;
            a.smtpSecurity = "ssl";
        }
    }

    /** The page of login; back is where it returns with the code. */
    String url(String back) {
        this.back = back;
        boolean ms = kind.equals(MICROSOFT);
        String base = ms ? "https://login.microsoftonline.com/common/oauth2/v2.0/authorize" : "https://accounts.google.com/o/oauth2/v2/auth";
        return base + "?client_id=" + enc(id) + "&response_type=code&redirect_uri=" + enc(back) + "&scope=" + enc(ms ? MS_SCOPE : GOOGLE_SCOPE)
                + "&code_challenge=" + b64url(sha256(verifier)) + "&code_challenge_method=S256&state=" + state
                + (ms ? "&prompt=select_account" : "&access_type=offline&prompt=consent");
    }

    static final class Tokens {
        String access = "", refresh = "", email = "";
        long expires;
    }

    /** The address the page went back to: its code becomes the tokens. Blocks (network). */
    Tokens finish(String returned) throws IOException {
        Map<String, String> q = query(returned);
        if (q.containsKey("error")) throw new IOException(q.getOrDefault("error_description", q.get("error")));
        if (!state.equals(q.get("state")) || q.get("code") == null) throw new IOException("the answer of the login does not match");
        Map<String, String> form = new LinkedHashMap<>();
        form.put("client_id", id);
        form.put("grant_type", "authorization_code");
        form.put("code", q.get("code"));
        form.put("redirect_uri", back);
        form.put("code_verifier", verifier);
        if (kind.equals(MICROSOFT)) form.put("scope", MS_SCOPE);
        if (!secret.isEmpty()) form.put("client_secret", secret);
        Tokens t = tokens(post(tokenUrl(kind), form));
        if (t.refresh.isEmpty()) throw new IOException("the provider gave no refresh token");
        return t;
    }

    // ---------------- access tokens ----------------

    private static final Map<String, String[]> CACHE = new HashMap<>();  // account id: token, expiry (ms)

    static void keep(Account a, Tokens t) {
        synchronized (CACHE) {
            CACHE.put(a.id, new String[] {t.access, String.valueOf(t.expires)});
        }
    }

    static void drop(Account a) {
        synchronized (CACHE) {
            CACHE.remove(a.id);
        }
    }

    /** A valid access token of the account: the one in memory, or a new one from the refresh token. Blocks. */
    static String access(Account a) throws IOException {
        synchronized (CACHE) {
            String[] c = CACHE.get(a.id);
            if (c != null && Long.parseLong(c[1]) > System.currentTimeMillis() + 60_000) return c[0];
        }
        OAuth o = of(a.oauth);
        String refresh = a.password();
        if (o == null || refresh.isEmpty()) throw new Expired("login not configured or not kept");
        Map<String, String> form = new LinkedHashMap<>();
        form.put("client_id", o.id);
        form.put("grant_type", "refresh_token");
        form.put("refresh_token", refresh);
        if (o.kind.equals(MICROSOFT)) form.put("scope", MS_SCOPE);
        if (!o.secret.isEmpty()) form.put("client_secret", o.secret);
        Tokens t;
        try {
            t = tokens(post(tokenUrl(o.kind), form));
        } catch (Refused e) {
            throw new Expired(e.getMessage());
        }
        keep(a, t);
        if (!t.refresh.isEmpty() && !t.refresh.equals(refresh)) {  // Microsoft gives a new one each time
            a.password(t.refresh);
            if (saver != null) saver.accept(a);
        }
        return t.access;
    }

    /** "user=...^Aauth=Bearer ...^A^A", the SASL XOAUTH2 of IMAP and SMTP (before base64). */
    static String xoauth2(String user, String token) { return "user=" + user + "\u0001auth=Bearer " + token + "\u0001\u0001"; }

    // ---------------- network ----------------

    /** The provider answered 400 or 401: the code or the refresh token is not valid. */
    private static final class Refused extends IOException {
        Refused(String m) { super(m); }
    }

    private static String tokenUrl(String kind) {
        return kind.equals(MICROSOFT) ? "https://login.microsoftonline.com/common/oauth2/v2.0/token" : "https://oauth2.googleapis.com/token";
    }

    private static JSONObject post(String url, Map<String, String> form) throws IOException {
        URL u = new URL(url);
        String why = Net.refused(u.getHost(), Store.PKG);
        if (why != null) throw new Store.Refused(why);
        StringBuilder body = new StringBuilder();
        for (Map.Entry<String, String> e : form.entrySet()) {
            if (body.length() > 0) body.append('&');
            body.append(enc(e.getKey())).append('=').append(enc(e.getValue()));
        }
        HttpsURLConnection c = (HttpsURLConnection) u.openConnection();
        try {
            c.setConnectTimeout(20000);
            c.setReadTimeout(60000);
            c.setRequestMethod("POST");
            c.setDoOutput(true);
            c.setRequestProperty("Content-Type", "application/x-www-form-urlencoded");
            c.setRequestProperty("Accept", "application/json");
            try (OutputStream out = c.getOutputStream()) {
                out.write(body.toString().getBytes(StandardCharsets.UTF_8));
            }
            int code = c.getResponseCode();
            InputStream in = code >= 400 ? c.getErrorStream() : c.getInputStream();
            String text = in == null ? "" : read(in);
            JSONObject j;
            try {
                j = new JSONObject(text.isEmpty() ? "{}" : text);
            } catch (JSONException e) {
                throw new IOException("the provider answered " + code);
            }
            if (code == 400 || code == 401) throw new Refused(j.optString("error_description", j.optString("error", "refused")));
            if (code >= 300) throw new IOException("the provider answered " + code);
            return j;
        } finally {
            c.disconnect();
        }
    }

    private static Tokens tokens(JSONObject j) throws IOException {
        Tokens t = new Tokens();
        t.access = j.optString("access_token", "");
        t.refresh = j.optString("refresh_token", "");
        t.expires = System.currentTimeMillis() + Math.max(60, j.optLong("expires_in", 3600)) * 1000;
        if (t.access.isEmpty()) throw new IOException("the provider gave no access token");
        String idToken = j.optString("id_token", "");
        String[] parts = idToken.split("\\.");
        if (parts.length >= 2) {  // came straight from the provider over TLS: only read, not checked again
            try {
                JSONObject claims = new JSONObject(new String(Base64.getUrlDecoder().decode(parts[1]), StandardCharsets.UTF_8));
                t.email = claims.optString("email", claims.optString("preferred_username", ""));
            } catch (JSONException | IllegalArgumentException ignored) {
                // without the address the person types it
            }
        }
        return t;
    }

    private static String read(InputStream in) throws IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        int n;
        while ((n = in.read(buf)) > 0 && b.size() < (1 << 20)) b.write(buf, 0, n);
        return new String(b.toByteArray(), StandardCharsets.UTF_8);
    }

    // ---------------- small helpers ----------------

    static Map<String, String> query(String url) {
        Map<String, String> out = new HashMap<>();
        int q = url.indexOf('?');
        if (q < 0) return out;
        String s = url.substring(q + 1);
        int hash = s.indexOf('#');
        if (hash >= 0) s = s.substring(0, hash);
        for (String kv : s.split("&")) {
            int eq = kv.indexOf('=');
            if (eq <= 0) continue;
            try {
                out.put(URLDecoder.decode(kv.substring(0, eq), "UTF-8"), URLDecoder.decode(kv.substring(eq + 1), "UTF-8"));
            } catch (java.io.UnsupportedEncodingException | IllegalArgumentException ignored) {
                // a broken pair is left out
            }
        }
        return out;
    }

    private static String enc(String s) {
        try {
            return URLEncoder.encode(s, "UTF-8");
        } catch (java.io.UnsupportedEncodingException e) {
            throw new IllegalStateException(e);
        }
    }

    private static String random(int bytes) {
        byte[] b = new byte[bytes];
        RANDOM.nextBytes(b);
        return b64url(b);
    }

    private static String b64url(byte[] b) { return Base64.getUrlEncoder().withoutPadding().encodeToString(b); }

    private static byte[] sha256(String s) {
        try {
            return MessageDigest.getInstance("SHA-256").digest(s.getBytes(StandardCharsets.US_ASCII));
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }
}
