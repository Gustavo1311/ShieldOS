package com.shield.app.ui.apps.mail;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.Base64;
import java.util.List;
import java.util.Locale;

/** Sends emails (RFC 5321) over TLS (465) or STARTTLS (587), with AUTH PLAIN or LOGIN. Blocks. */
final class Smtp {
    private Socket sock;
    private BufferedReader in;
    private OutputStream out;
    private String ehlo = "";
    private int last;  // the code of the last answer

    static void send(Account a, String from, List<String> rcpt, byte[] msg) throws IOException {
        Smtp s = new Smtp();
        try {
            s.sock = Tls.connect(a.smtpHost, a.smtpPort, a.smtpSecurity.equals("ssl"));
            s.streams();
            s.expect(220);
            s.hello();
            if (a.smtpSecurity.equals("starttls")) {
                if (!s.ehlo.contains("STARTTLS")) throw new IOException("the server does not offer STARTTLS");
                s.cmd("STARTTLS", 220);
                s.sock = Tls.wrap(s.sock, a.smtpHost, a.smtpPort);
                s.streams();
                s.hello();
            }
            String user = a.user(), pass = a.oauth.isEmpty() ? a.password() : "";
            if (!a.oauth.isEmpty()) {  // Outlook, Gmail: the access token of the provider
                s.write("AUTH XOAUTH2 " + b64(OAuth.xoauth2(user, OAuth.access(a))) + "\r\n");
                String r = s.read(235, 334);
                if (s.last == 334) {  // refused: the reason comes in a challenge, answered with an empty line
                    s.write("\r\n");
                    try {
                        s.read(235);
                    } catch (IOException ignored) {
                        // the refusal itself
                    }
                    OAuth.drop(a);
                    throw new Imap.Auth(r.trim());
                }
            } else if (!pass.isEmpty()) {
                try {
                    if (s.ehlo.matches("(?s).*AUTH[ =][^\\n]*PLAIN.*")) {
                        s.cmd("AUTH PLAIN " + b64("\0" + user + "\0" + pass), 235);
                    } else {
                        s.cmd("AUTH LOGIN", 334);
                        s.cmd(b64(user), 334);
                        s.cmd(b64(pass), 235);
                    }
                } catch (IOException e) {
                    throw new Imap.Auth(e.getMessage());
                }
            }
            s.cmd("MAIL FROM:<" + Mime.address(from) + ">" + (s.ehlo.contains("8BITMIME") ? " BODY=8BITMIME" : ""), 250);
            for (String r : rcpt) s.cmd("RCPT TO:<" + r + ">", 250, 251);
            s.cmd("DATA", 354);
            s.data(msg);
            s.expect(250);
            s.cmd("QUIT", 221);
        } finally {
            if (s.sock != null) {
                try {
                    s.sock.close();
                } catch (IOException ignored) {
                    // done
                }
            }
        }
    }

    private static String b64(String s) { return Base64.getEncoder().encodeToString(s.getBytes(StandardCharsets.UTF_8)); }

    private void streams() throws IOException {
        in = new BufferedReader(new InputStreamReader(sock.getInputStream(), StandardCharsets.UTF_8));
        out = sock.getOutputStream();
    }

    private void hello() throws IOException {
        write("EHLO shield\r\n");
        ehlo = read(250).toUpperCase(Locale.ROOT);
    }

    private void cmd(String c, int... ok) throws IOException {
        write(c + "\r\n");
        read(ok);
    }

    private void expect(int... ok) throws IOException { read(ok); }

    private void write(String s) throws IOException {
        out.write(s.getBytes(StandardCharsets.UTF_8));
        out.flush();
    }

    /** Lines of the message with "\r\n" and the dots doubled at the start of lines; ends with ".". */
    private void data(byte[] msg) throws IOException {
        java.io.ByteArrayOutputStream b = new java.io.ByteArrayOutputStream(msg.length + 64);
        boolean lineStart = true;
        for (int i = 0; i < msg.length; i++) {
            byte c = msg[i];
            if (c == '\n' && (i == 0 || msg[i - 1] != '\r')) b.write('\r');
            if (lineStart && c == '.') b.write('.');
            b.write(c);
            lineStart = c == '\n';
        }
        if (!lineStart) b.write("\r\n".getBytes(StandardCharsets.US_ASCII), 0, 2);
        b.write(".\r\n".getBytes(StandardCharsets.US_ASCII), 0, 3);
        out.write(b.toByteArray());
        out.flush();
    }

    /** Reads a whole answer (with continuation lines "250-") and checks its code. */
    private String read(int... ok) throws IOException {
        StringBuilder all = new StringBuilder();
        String l;
        int code;
        do {
            l = in.readLine();
            if (l == null) throw new IOException("connection closed");
            all.append(l.length() > 4 ? l.substring(4) : "").append('\n');
            code = l.length() >= 3 ? (int) Imap.num(l.substring(0, 3)) : 0;
        } while (l.length() > 3 && l.charAt(3) == '-');
        last = code;
        for (int o : ok) if (o == code) return all.toString();
        throw new IOException(l);
    }
}
