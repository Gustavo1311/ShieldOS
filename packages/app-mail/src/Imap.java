package com.shield.app.ui.apps.mail;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.Closeable;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Base64;
import java.util.List;
import java.util.Locale;

import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;

/**
 * A small IMAP4rev1 client (RFC 3501): enough to list folders, read headers and messages, mark, move,
 * search and save. Always over TLS (port 993) or STARTTLS; without it only in tests. Blocks: outside the
 * screen thread.
 */
final class Imap implements Closeable {
    private Socket sock;
    private InputStream in;
    private OutputStream out;
    private int tag;
    final List<String> caps = new ArrayList<>();

    static final class Folder {
        String name, role = "";  // role: inbox, sent, drafts, trash, junk, archive
        boolean selectable = true;
    }

    static final class Header {
        long uid, size, date;
        boolean seen, answered, flagged;
        byte[] head;
    }

    /** Opens the connection. security: ssl, starttls or none (none only for tests). */
    static Imap open(String host, int port, String security) throws IOException {
        Imap m = new Imap();
        m.sock = Tls.connect(host, port, security.equals("ssl"));
        m.streams();
        String hello = m.line();
        if (!hello.startsWith("* OK") && !hello.startsWith("* PREAUTH")) throw new IOException(hello);
        if (security.equals("starttls")) {
            m.command("STARTTLS");
            m.sock = Tls.wrap(m.sock, host, port);
            m.streams();
        }
        return m;
    }

    private void streams() throws IOException {
        in = new BufferedInputStream(sock.getInputStream());
        out = sock.getOutputStream();
    }

    void login(String user, String pass) throws IOException {
        // AUTHENTICATE PLAIN when offered (handles any character); otherwise LOGIN with quoted strings
        List<Object> r = command("CAPABILITY");
        if (caps.isEmpty()) caps.addAll(capsFrom(r));
        if (caps.contains("AUTH=PLAIN")) {
            String t = "A" + (++tag);
            write(t + " AUTHENTICATE PLAIN\r\n");
            String l = line();
            if (!l.startsWith("+")) throw new Auth(l);
            write(Base64.getEncoder().encodeToString(("\0" + user + "\0" + pass).getBytes(StandardCharsets.UTF_8)) + "\r\n");
            finish(t, new ArrayList<>());
        } else {
            try {
                command("LOGIN " + quote(user) + " " + quote(pass));
            } catch (IOException e) {
                throw new Auth(e.getMessage());
            }
        }
    }

    /** Login with an access token of the provider (Outlook, Gmail): AUTHENTICATE XOAUTH2. */
    void loginOAuth(String user, String token) throws IOException {
        List<Object> r = command("CAPABILITY");
        if (caps.isEmpty()) caps.addAll(capsFrom(r));
        String b = Base64.getEncoder().encodeToString(OAuth.xoauth2(user, token).getBytes(StandardCharsets.UTF_8));
        String t = "A" + (++tag);
        if (caps.contains("SASL-IR")) write(t + " AUTHENTICATE XOAUTH2 " + b + "\r\n");
        else {
            write(t + " AUTHENTICATE XOAUTH2\r\n");
            String l = line();
            if (!l.startsWith("+")) throw new Auth(l);
            write(b + "\r\n");
        }
        while (true) {
            String l = line();
            if (l.startsWith("+")) {  // refused: the reason comes in a challenge, answered with an empty line
                write("\r\n");
                continue;
            }
            if (!l.startsWith(t + " ")) continue;
            if (!l.substring(t.length() + 1).toUpperCase(Locale.ROOT).startsWith("OK")) throw new Auth(l);
            if (l.contains("[CAPABILITY ")) {
                caps.clear();
                String cs = l.substring(l.indexOf("[CAPABILITY ") + 12);
                cs = cs.substring(0, Math.max(0, cs.indexOf(']')));
                for (String w : cs.split(" ")) caps.add(w.toUpperCase(Locale.ROOT));
            }
            return;
        }
    }

    /** Wrong user or password, apart from network problems. */
    static class Auth extends IOException {
        Auth(String m) { super(m); }
    }

    private static List<String> capsFrom(List<Object> lines) {
        List<String> out = new ArrayList<>();
        for (Object o : lines) {
            String s = o instanceof List ? join((List<?>) o) : o.toString();
            if (s.startsWith("* CAPABILITY ")) for (String w : s.substring(13).split(" ")) out.add(w.toUpperCase(Locale.ROOT));
        }
        return out;
    }

    List<Folder> folders() throws IOException {
        List<Folder> out = new ArrayList<>();
        for (Object o : command("LIST \"\" \"*\"")) {
            if (!(o instanceof List)) continue;
            List<?> l = (List<?>) o;
            if (l.size() < 5 || !"LIST".equalsIgnoreCase(String.valueOf(l.get(1)))) continue;
            Folder f = new Folder();
            String flags = String.valueOf(l.get(2)).toLowerCase(Locale.ROOT);
            f.name = Utf7.decode(str(l.get(4)));
            f.selectable = !flags.contains("\\noselect") && !flags.contains("\\nonexistent");
            if (f.name.equalsIgnoreCase("INBOX")) f.role = "inbox";
            else if (flags.contains("\\sent")) f.role = "sent";
            else if (flags.contains("\\drafts")) f.role = "drafts";
            else if (flags.contains("\\trash")) f.role = "trash";
            else if (flags.contains("\\junk")) f.role = "junk";
            else if (flags.contains("\\archive") || flags.contains("\\all")) f.role = "archive";
            else {  // servers without SPECIAL-USE: by the usual names
                String n = f.name.toLowerCase(Locale.ROOT);
                if (n.matches(".*(sent|enviad).*")) f.role = "sent";
                else if (n.matches(".*(draft|rascunho).*")) f.role = "drafts";
                else if (n.matches(".*(trash|lixeira|deleted|excluíd).*")) f.role = "trash";
                else if (n.matches(".*(spam|junk|lixo eletr).*")) f.role = "junk";
            }
            out.add(f);
        }
        return out;
    }

    /** Selects a folder: returns {messages, uidvalidity, uidnext}. */
    long[] select(String folder, boolean readOnly) throws IOException {
        long[] r = {0, 0, 0};
        for (Object o : command((readOnly ? "EXAMINE " : "SELECT ") + quote(Utf7.encode(folder)))) {
            String s = o instanceof List ? join((List<?>) o) : o.toString();
            String[] w = s.split(" ");
            if (w.length >= 3 && w[2].equalsIgnoreCase("EXISTS")) r[0] = num(w[1]);
            int v = s.indexOf("UIDVALIDITY "), n = s.indexOf("UIDNEXT ");
            if (v >= 0) r[1] = num(s.substring(v + 12).split("[ \\]]")[0]);
            if (n >= 0) r[2] = num(s.substring(n + 8).split("[ \\]]")[0]);
        }
        return r;
    }

    /** UIDs that answer a search (for example "UNSEEN", "UID 10:*", TEXT "word"). */
    List<Long> search(String criteria) throws IOException {
        List<Long> out = new ArrayList<>();
        for (Object o : command("UID SEARCH " + criteria)) {
            String s = o instanceof List ? join((List<?>) o) : o.toString();
            if (!s.startsWith("* SEARCH")) continue;
            for (String w : s.substring(8).trim().split(" ")) if (!w.isEmpty()) out.add(num(w));
        }
        return out;
    }

    /** Search for a text in the whole message, with UTF-8 when it has accents. */
    List<Long> searchText(String text) throws IOException {
        boolean ascii = true;
        for (char c : text.toCharArray()) ascii &= c < 128;
        if (ascii) return search("TEXT " + quote(text));
        byte[] b = text.getBytes(StandardCharsets.UTF_8);
        String t = "A" + (++tag);
        write(t + " UID SEARCH CHARSET UTF-8 TEXT {" + b.length + "}\r\n");
        String l = line();
        if (!l.startsWith("+")) throw new IOException(l);
        out.write(b);
        write("\r\n");
        List<Object> lines = new ArrayList<>();
        finish(t, lines);
        List<Long> out = new ArrayList<>();
        for (Object o : lines) {
            String s = o instanceof List ? join((List<?>) o) : o.toString();
            if (s.startsWith("* SEARCH")) for (String w : s.substring(8).trim().split(" ")) if (!w.isEmpty()) out.add(num(w));
        }
        return out;
    }

    /** Headers of these messages (UIDs as "1:*" or "4,7,9"). */
    List<Header> headers(String uids) throws IOException { return fetch(uids, true); }

    /** Only the flags (read, answered) of messages already known. */
    List<Header> flags(String uids) throws IOException { return fetch(uids, false); }

    private List<Header> fetch(String uids, boolean head) throws IOException {
        List<Header> out = new ArrayList<>();
        String what = head ? "(UID FLAGS RFC822.SIZE INTERNALDATE BODY.PEEK[HEADER.FIELDS (FROM TO CC SUBJECT DATE MESSAGE-ID CONTENT-TYPE)])" : "(UID FLAGS)";
        for (Object o : command("UID FETCH " + uids + " " + what)) {
            if (!(o instanceof List)) continue;
            List<?> l = (List<?>) o;
            if (l.size() < 4 || !"FETCH".equalsIgnoreCase(String.valueOf(l.get(2))) || !(l.get(3) instanceof List)) continue;
            Header h = new Header();
            List<?> f = (List<?>) l.get(3);
            for (int i = 0; i + 1 < f.size(); i += 2) {
                String k = String.valueOf(f.get(i)).toUpperCase(Locale.ROOT);
                Object v = f.get(i + 1);
                if (k.equals("UID")) h.uid = num(str(v));
                else if (k.equals("RFC822.SIZE")) h.size = num(str(v));
                else if (k.equals("FLAGS")) {
                    String fl = String.valueOf(v).toLowerCase(Locale.ROOT);
                    h.seen = fl.contains("\\seen");
                    h.answered = fl.contains("\\answered");
                    h.flagged = fl.contains("\\flagged");
                } else if (k.equals("INTERNALDATE")) h.date = Mime.time(str(v).replaceFirst("^(\\d+)-(\\w+)-(\\d+) ", "$1 $2 $3 "));
                else if (k.startsWith("BODY[")) h.head = v instanceof byte[] ? (byte[]) v : str(v).getBytes(StandardCharsets.ISO_8859_1);
            }
            if (h.uid > 0) out.add(h);
        }
        return out;
    }

    /** The whole message (without marking it read). */
    byte[] message(long uid) throws IOException {
        for (Object o : command("UID FETCH " + uid + " (UID BODY.PEEK[])")) {
            if (!(o instanceof List)) continue;
            List<?> l = (List<?>) o;
            if (l.size() < 4 || !(l.get(3) instanceof List)) continue;
            List<?> f = (List<?>) l.get(3);
            for (int i = 0; i + 1 < f.size(); i += 2)
                if (String.valueOf(f.get(i)).toUpperCase(Locale.ROOT).startsWith("BODY[")) {
                    Object v = f.get(i + 1);
                    return v instanceof byte[] ? (byte[]) v : str(v).getBytes(StandardCharsets.ISO_8859_1);
                }
        }
        throw new IOException("message " + uid + " not found");
    }

    void flag(long uid, String flag, boolean on) throws IOException { command("UID STORE " + uid + (on ? " +FLAGS.SILENT (" : " -FLAGS.SILENT (") + flag + ")"); }

    /** Moves to another folder (MOVE when the server has it; otherwise copies and erases). */
    void move(long uid, String to) throws IOException {
        if (caps.isEmpty()) caps.addAll(capsFrom(command("CAPABILITY")));
        if (caps.contains("MOVE")) {
            command("UID MOVE " + uid + " " + quote(Utf7.encode(to)));
            return;
        }
        command("UID COPY " + uid + " " + quote(Utf7.encode(to)));
        flag(uid, "\\Deleted", true);
        if (caps.contains("UIDPLUS")) command("UID EXPUNGE " + uid);
        else command("EXPUNGE");
    }

    /** Erases for good (in the trash). */
    void delete(long uid) throws IOException {
        flag(uid, "\\Deleted", true);
        if (caps.isEmpty()) caps.addAll(capsFrom(command("CAPABILITY")));
        if (caps.contains("UIDPLUS")) command("UID EXPUNGE " + uid);
        else command("EXPUNGE");
    }

    /** Saves a message in a folder (sent, drafts). */
    void append(String folder, String flags, byte[] msg) throws IOException {
        String t = "A" + (++tag);
        write(t + " APPEND " + quote(Utf7.encode(folder)) + " (" + flags + ") {" + msg.length + "}\r\n");
        String l = line();
        if (!l.startsWith("+")) throw new IOException(l);
        out.write(msg);
        write("\r\n");
        finish(t, new ArrayList<>());
    }

    @Override
    public void close() {
        try {
            if (out != null) write("A" + (++tag) + " LOGOUT\r\n");
        } catch (IOException ignored) {
            // closing anyway
        }
        try {
            if (sock != null) sock.close();
        } catch (IOException ignored) {
            // already closed
        }
    }

    // ---------- protocol ----------

    private void write(String s) throws IOException {
        out.write(s.getBytes(StandardCharsets.UTF_8));
        out.flush();
    }

    private List<Object> command(String c) throws IOException {
        String t = "A" + (++tag);
        write(t + " " + c + "\r\n");
        List<Object> lines = new ArrayList<>();
        finish(t, lines);
        return lines;
    }

    /** Reads the answers up to the tagged one; untagged answers go to lines (parsed as lists). */
    private void finish(String t, List<Object> lines) throws IOException {
        while (true) {
            List<Object> l = response();
            String first = l.isEmpty() ? "" : String.valueOf(l.get(0));
            if (first.equals(t)) {
                String status = l.size() > 1 ? String.valueOf(l.get(1)).toUpperCase(Locale.ROOT) : "";
                if (!status.equals("OK")) throw new IOException(join(l.subList(Math.min(2, l.size()), l.size())));
                String all = join(l);
                if (all.contains("[CAPABILITY ")) {
                    caps.clear();
                    String cs = all.substring(all.indexOf("[CAPABILITY ") + 12);
                    cs = cs.substring(0, Math.max(0, cs.indexOf(']')));
                    for (String w : cs.split(" ")) caps.add(w.toUpperCase(Locale.ROOT));
                }
                return;
            }
            if (first.equals("+")) continue;
            if (l.size() > 1 && String.valueOf(l.get(1)).equalsIgnoreCase("CAPABILITY")) {
                caps.clear();
                for (int i = 2; i < l.size(); i++) caps.add(String.valueOf(l.get(i)).toUpperCase(Locale.ROOT));
            }
            lines.add(l);
        }
    }

    /** One answer as a list of atoms (String), literals (byte[]) and lists. */
    private List<Object> response() throws IOException {
        List<Object> top = new ArrayList<>();
        List<List<Object>> stack = new ArrayList<>();
        stack.add(top);
        StringBuilder atom = new StringBuilder();
        while (true) {
            int c = in.read();
            if (c < 0) throw new IOException("connection closed");
            List<Object> cur = stack.get(stack.size() - 1);
            if (c == '\r') continue;
            if (c == '\n') {
                if (atom.length() > 0) cur.add(atom.toString());
                // a line inside an open list is not possible here: closes what is open
                return top;
            }
            if (c == ' ') {
                if (atom.length() > 0) cur.add(atom.toString());
                atom.setLength(0);
            } else if (c == '"' && atom.length() == 0) {
                ByteArrayOutputStream q = new ByteArrayOutputStream();
                while (true) {
                    int d = in.read();
                    if (d < 0) throw new IOException("connection closed");
                    if (d == '\\') d = in.read();
                    else if (d == '"') break;
                    q.write(d);
                }
                cur.add(new String(q.toByteArray(), StandardCharsets.UTF_8));
            } else if ((c == '(' || c == '[') && atom.length() == 0 && c == '(') {
                List<Object> l = new ArrayList<>();
                cur.add(l);
                stack.add(l);
            } else if (c == ')' && stack.size() > 1) {
                if (atom.length() > 0) cur.add(atom.toString());
                atom.setLength(0);
                stack.remove(stack.size() - 1);
            } else if (c == '{' && atom.length() == 0) {
                StringBuilder n = new StringBuilder();
                int d;
                while ((d = in.read()) != '}' && d >= 0) n.append((char) d);
                in.read();  // \r
                in.read();  // \n
                int len = (int) Math.min(64L * 1024 * 1024, num(n.toString().replace("+", "")));
                byte[] b = new byte[len];
                int got = 0;
                while (got < len) {
                    int r = in.read(b, got, len - got);
                    if (r < 0) throw new IOException("connection closed");
                    got += r;
                }
                cur.add(b);
            } else if (c == '[' ) {
                // section like BODY[HEADER.FIELDS (FROM TO)]: kept as one atom
                atom.append('[');
                int depth = 1;
                while (depth > 0) {
                    int d = in.read();
                    if (d < 0) throw new IOException("connection closed");
                    if (d == '[') depth++;
                    else if (d == ']') depth--;
                    atom.append((char) d);
                }
            } else atom.append((char) c);
        }
    }

    private String line() throws IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        int c;
        while ((c = in.read()) >= 0 && c != '\n') if (c != '\r') b.write(c);
        if (c < 0 && b.size() == 0) throw new IOException("connection closed");
        return new String(b.toByteArray(), StandardCharsets.UTF_8);
    }

    static String quote(String s) { return "\"" + s.replace("\\", "\\\\").replace("\"", "\\\"") + "\""; }

    private static String str(Object o) { return o instanceof byte[] ? new String((byte[]) o, StandardCharsets.UTF_8) : String.valueOf(o); }

    private static String join(List<?> l) {
        StringBuilder b = new StringBuilder();
        for (Object o : l) {
            if (b.length() > 0) b.append(' ');
            if (o instanceof List) b.append('(').append(join((List<?>) o)).append(')');
            else b.append(str(o));
        }
        return b.toString();
    }

    static long num(String s) {
        try {
            return Long.parseLong(s.trim());
        } catch (RuntimeException e) {
            return 0;
        }
    }
}

/** Sockets with TLS that check the certificate and the name of the server. */
final class Tls {
    private Tls() {}

    static Socket connect(String host, int port, boolean tls) throws IOException {
        Socket s = new Socket();
        s.connect(new InetSocketAddress(host, port), 20000);
        s.setSoTimeout(60000);
        return tls ? wrap(s, host, port) : s;
    }

    static Socket wrap(Socket plain, String host, int port) throws IOException {
        SSLSocket s = (SSLSocket) ((SSLSocketFactory) SSLSocketFactory.getDefault()).createSocket(plain, host, port, true);
        s.setUseClientMode(true);
        s.startHandshake();
        HostnameVerifier v = HttpsURLConnection.getDefaultHostnameVerifier();
        if (!v.verify(host, s.getSession())) {
            s.close();
            throw new IOException("certificate does not match " + host);
        }
        s.setSoTimeout(60000);
        return s;
    }
}

/** Modified UTF-7 of the folder names of IMAP (RFC 3501, 5.1.3). */
final class Utf7 {
    private Utf7() {}

    static String decode(String s) {
        StringBuilder out = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c != '&') {
                out.append(c);
                continue;
            }
            int end = s.indexOf('-', i);
            if (end < 0) {
                out.append(s.substring(i));
                break;
            }
            if (end == i + 1) out.append('&');
            else {
                String b = s.substring(i + 1, end).replace(',', '/');
                while (b.length() % 4 != 0) b += "=";
                try {
                    out.append(new String(Base64.getDecoder().decode(b), StandardCharsets.UTF_16BE));
                } catch (IllegalArgumentException e) {
                    out.append(s, i, end + 1);
                }
            }
            i = end;
        }
        return out.toString();
    }

    static String encode(String s) {
        StringBuilder out = new StringBuilder();
        StringBuilder wide = new StringBuilder();
        for (int i = 0; i <= s.length(); i++) {
            char c = i < s.length() ? s.charAt(i) : 0;
            boolean plain = i < s.length() && c >= 0x20 && c <= 0x7e;
            if ((plain || i == s.length()) && wide.length() > 0) {
                String b = Base64.getEncoder().encodeToString(wide.toString().getBytes(StandardCharsets.UTF_16BE)).replace('/', ',').replace("=", "");
                out.append('&').append(b).append('-');
                wide.setLength(0);
            }
            if (i == s.length()) break;
            if (plain) out.append(c == '&' ? "&-" : String.valueOf(c));
            else wide.append(c);
        }
        return out.toString();
    }
}
