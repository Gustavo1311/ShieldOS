package com.shield.app.ui.apps.mail;

import java.io.ByteArrayOutputStream;
import java.nio.charset.Charset;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Base64;
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Reading and writing emails (RFC 5322 and MIME): headers with encoded words, multipart, base64,
 * quoted-printable and charsets. HTML is turned into text: images and links to outside are never loaded.
 */
final class Mime {
    private Mime() {}

    static final class Attachment {
        String name, type;
        byte[] data;
    }

    static final class Message {
        final Map<String, String> headers = new LinkedHashMap<>();
        String from = "", to = "", cc = "", subject = "", date = "", id = "", references = "", inReplyTo = "";
        String text = "";
        boolean html;
        final List<Attachment> files = new ArrayList<>();

        String header(String name) {
            String v = headers.get(name.toLowerCase(Locale.ROOT));
            return v == null ? "" : v;
        }
    }

    // ---------- reading ----------

    static Message parse(byte[] raw) {
        Message m = new Message();
        int split = headerEnd(raw, 0, raw.length);
        readHeaders(new String(raw, 0, split, StandardCharsets.ISO_8859_1), m.headers);
        m.from = words(m.header("from"));
        m.to = words(m.header("to"));
        m.cc = words(m.header("cc"));
        m.subject = words(m.header("subject"));
        m.date = m.header("date");
        m.id = m.header("message-id");
        m.references = m.header("references");
        m.inReplyTo = m.header("in-reply-to");
        int body = Math.min(raw.length, skipBlank(raw, split));
        Part p = new Part(m.headers, raw, body, raw.length);
        StringBuilder plain = new StringBuilder(), html = new StringBuilder();
        walk(p, plain, html, m.files, 0);
        if (plain.length() > 0) m.text = plain.toString();
        else if (html.length() > 0) {
            m.text = htmlToText(html.toString());
            m.html = true;
        }
        m.text = m.text.replace("\r\n", "\n").replace('\r', '\n').trim();
        return m;
    }

    /** Only the headers (for the list): from, to, subject, date. */
    static Message headers(byte[] raw) {
        Message m = new Message();
        readHeaders(new String(raw, StandardCharsets.ISO_8859_1), m.headers);
        m.from = words(m.header("from"));
        m.to = words(m.header("to"));
        m.cc = words(m.header("cc"));
        m.subject = words(m.header("subject"));
        m.date = m.header("date");
        m.id = m.header("message-id");
        return m;
    }

    private static final class Part {
        final Map<String, String> headers;
        final byte[] raw;
        final int from, to;

        Part(Map<String, String> h, byte[] raw, int from, int to) {
            headers = h;
            this.raw = raw;
            this.from = from;
            this.to = to;
        }

        String h(String n) {
            String v = headers.get(n);
            return v == null ? "" : v;
        }
    }

    private static void walk(Part p, StringBuilder plain, StringBuilder html, List<Attachment> files, int depth) {
        String ct = p.h("content-type");
        String type = ct.isEmpty() ? "text/plain" : ct.split(";")[0].trim().toLowerCase(Locale.ROOT);
        String disp = p.h("content-disposition").toLowerCase(Locale.ROOT);
        String name = param(p.h("content-disposition"), "filename");
        if (name.isEmpty()) name = param(ct, "name");
        name = words(name);
        if (type.startsWith("multipart/") && depth < 12) {
            String boundary = param(ct, "boundary");
            if (boundary.isEmpty()) return;
            boolean alternative = type.equals("multipart/alternative");
            StringBuilder altPlain = new StringBuilder(), altHtml = new StringBuilder();
            for (int[] r : parts(p.raw, p.from, p.to, boundary)) {
                int he = headerEnd(p.raw, r[0], r[1]);
                Map<String, String> h = new LinkedHashMap<>();
                readHeaders(new String(p.raw, r[0], he - r[0], StandardCharsets.ISO_8859_1), h);
                Part child = new Part(h, p.raw, Math.min(r[1], skipBlank(p.raw, he)), r[1]);
                if (alternative) walk(child, altPlain, altHtml, files, depth + 1);
                else walk(child, plain, html, files, depth + 1);
            }
            if (alternative) {
                if (altPlain.length() > 0) plain.append(altPlain);
                else html.append(altHtml);
            }
            return;
        }
        byte[] data = decode(p.raw, p.from, p.to, p.h("content-transfer-encoding"));
        boolean attached = disp.startsWith("attachment") || (!name.isEmpty() && !type.startsWith("text/")) || (!type.startsWith("text/") && !type.startsWith("message/"));
        if (!attached && type.equals("text/plain")) {
            if (plain.length() > 0) plain.append("\n\n");
            plain.append(new String(data, charset(param(ct, "charset"))));
        } else if (!attached && type.equals("text/html")) {
            html.append(new String(data, charset(param(ct, "charset"))));
        } else if (type.equals("message/rfc822") && !disp.startsWith("attachment")) {
            Message inner = parse(data);
            plain.append("\n\n---------- ").append(inner.subject).append(" ----------\n").append(inner.from).append("\n\n").append(inner.text);
        } else {
            Attachment a = new Attachment();
            a.name = name.isEmpty() ? "anexo" + (files.size() + 1) + ext(type) : name.replaceAll("[/\\\\\\x00]", "_");
            a.type = type;
            a.data = data;
            files.add(a);
        }
    }

    private static String ext(String type) {
        switch (type) {
            case "image/jpeg": return ".jpg";
            case "image/png": return ".png";
            case "application/pdf": return ".pdf";
            case "text/html": return ".html";
            case "text/plain": return ".txt";
            default: return "";
        }
    }

    /** Ranges of the parts of a multipart body. */
    private static List<int[]> parts(byte[] raw, int from, int to, String boundary) {
        List<int[]> out = new ArrayList<>();
        byte[] mark = ("--" + boundary).getBytes(StandardCharsets.ISO_8859_1);
        int start = -1, i = from;
        while (i < to) {
            boolean lineStart = i == from || raw[i - 1] == '\n';
            if (lineStart && matches(raw, i, to, mark)) {
                int end = i;
                if (end > from && raw[end - 1] == '\n') end--;
                if (end > from && raw[end - 1] == '\r') end--;
                if (start >= 0) out.add(new int[] {start, Math.max(start, end)});
                int j = i + mark.length;
                if (j + 1 < to && raw[j] == '-' && raw[j + 1] == '-') return out;  // closing
                while (j < to && raw[j] != '\n') j++;
                start = Math.min(to, j + 1);
                i = start;
                continue;
            }
            i++;
        }
        if (start >= 0 && start < to) out.add(new int[] {start, to});
        return out;
    }

    private static boolean matches(byte[] raw, int at, int to, byte[] m) {
        if (at + m.length > to) return false;
        for (int k = 0; k < m.length; k++) if (raw[at + k] != m[k]) return false;
        return true;
    }

    /** Where the headers end (the blank line), or the end. */
    private static int headerEnd(byte[] raw, int from, int to) {
        for (int i = from; i < to; i++) {
            if (raw[i] == '\n' && (i == from || (i + 1 < to && raw[i + 1] == '\n') || (i + 2 < to && raw[i + 1] == '\r' && raw[i + 2] == '\n'))) {
                if (i == from) return from;
                return i + 1;
            }
        }
        return to;
    }

    private static int skipBlank(byte[] raw, int at) {
        if (at < raw.length && raw[at] == '\r') at++;
        if (at < raw.length && raw[at] == '\n') at++;
        return at;
    }

    private static void readHeaders(String text, Map<String, String> out) {
        String key = null;
        StringBuilder val = new StringBuilder();
        for (String line : text.split("\r?\n")) {
            if (line.isEmpty()) break;
            if ((line.charAt(0) == ' ' || line.charAt(0) == '\t') && key != null) {
                val.append(' ').append(line.trim());
                continue;
            }
            if (key != null && !out.containsKey(key)) out.put(key, val.toString());
            int c = line.indexOf(':');
            if (c <= 0) {
                key = null;
                continue;
            }
            key = line.substring(0, c).trim().toLowerCase(Locale.ROOT);
            val = new StringBuilder(line.substring(c + 1).trim());
        }
        if (key != null && !out.containsKey(key)) out.put(key, val.toString());
    }

    /** A parameter of a header: charset, boundary, name, filename (with the RFC 2231 form too). */
    static String param(String header, String name) {
        Matcher star = Pattern.compile("(?i)(?:^|;)\\s*" + name + "\\*(?:0\\*)?=\\s*([^;]*)").matcher(header);
        if (star.find()) {
            String v = star.group(1).trim().replace("\"", "");
            int q = v.indexOf('\'');
            int q2 = q < 0 ? -1 : v.indexOf('\'', q + 1);
            String cs = q > 0 ? v.substring(0, q) : "UTF-8";
            String enc = q2 >= 0 ? v.substring(q2 + 1) : v;
            try {
                return new String(percent(enc), charset(cs));
            } catch (RuntimeException e) {
                return enc;
            }
        }
        Matcher m = Pattern.compile("(?i)(?:^|;)\\s*" + name + "\\s*=\\s*(\"([^\"]*)\"|[^;\\s]*)").matcher(header);
        if (!m.find()) return "";
        return m.group(2) != null ? m.group(2) : m.group(1);
    }

    private static byte[] percent(String s) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '%' && i + 2 < s.length()) {
                try {
                    o.write(Integer.parseInt(s.substring(i + 1, i + 3), 16));
                    i += 2;
                    continue;
                } catch (NumberFormatException ignored) {
                    // a plain %
                }
            }
            o.write((byte) c);
        }
        return o.toByteArray();
    }

    static Charset charset(String name) {
        try {
            return name == null || name.isEmpty() ? StandardCharsets.UTF_8 : Charset.forName(name.trim());
        } catch (RuntimeException e) {
            return StandardCharsets.UTF_8;
        }
    }

    private static byte[] decode(byte[] raw, int from, int to, String enc) {
        String e = enc.trim().toLowerCase(Locale.ROOT);
        if (e.equals("base64")) {
            StringBuilder b = new StringBuilder(to - from);
            for (int i = from; i < to; i++) {
                char c = (char) (raw[i] & 0xFF);
                if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/') b.append(c);
            }
            while (b.length() % 4 != 0) b.append('=');
            try {
                return Base64.getDecoder().decode(b.toString());
            } catch (IllegalArgumentException ex) {
                return new byte[0];
            }
        }
        if (e.equals("quoted-printable")) return qp(raw, from, to, false);
        byte[] out = new byte[Math.max(0, to - from)];
        System.arraycopy(raw, from, out, 0, out.length);
        return out;
    }

    private static byte[] qp(byte[] raw, int from, int to, boolean header) {
        ByteArrayOutputStream o = new ByteArrayOutputStream(to - from);
        for (int i = from; i < to; i++) {
            int c = raw[i] & 0xFF;
            if (header && c == '_') o.write(' ');
            else if (c == '=') {
                if (i + 1 < to && (raw[i + 1] == '\n' || raw[i + 1] == '\r')) {  // soft line break
                    i++;
                    if (i + 1 < to && raw[i] == '\r' && raw[i + 1] == '\n') i++;
                } else if (i + 2 < to) {
                    int h = Character.digit(raw[i + 1], 16), l = Character.digit(raw[i + 2], 16);
                    if (h >= 0 && l >= 0) {
                        o.write(h * 16 + l);
                        i += 2;
                    } else o.write(c);
                } else o.write(c);
            } else o.write(c);
        }
        return o.toByteArray();
    }

    private static final Pattern WORD = Pattern.compile("=\\?([^?]+)\\?([bBqQ])\\?([^?]*)\\?=");

    /** Decodes the encoded words of a header (=?utf-8?B?...?=); the rest is taken as UTF-8. */
    static String words(String s) {
        if (s == null || s.isEmpty()) return "";
        String in = s;
        // raw 8-bit headers: usually UTF-8
        byte[] latin = in.getBytes(StandardCharsets.ISO_8859_1);
        boolean high = false;
        for (byte b : latin) high |= b < 0;
        if (high) in = new String(latin, StandardCharsets.UTF_8);
        StringBuilder out = new StringBuilder();
        Matcher m = WORD.matcher(in);
        int at = 0;
        boolean lastWord = false;
        while (m.find()) {
            String gap = in.substring(at, m.start());
            if (!(lastWord && gap.trim().isEmpty())) out.append(gap);
            byte[] data;
            byte[] text = m.group(3).getBytes(StandardCharsets.ISO_8859_1);
            if (m.group(2).equalsIgnoreCase("b")) {
                try {
                    data = Base64.getDecoder().decode(m.group(3).replaceAll("[^A-Za-z0-9+/=]", ""));
                } catch (IllegalArgumentException e) {
                    data = text;
                }
            } else data = qp(text, 0, text.length, true);
            String cs = m.group(1);
            int star = cs.indexOf('*');
            if (star > 0) cs = cs.substring(0, star);
            out.append(new String(data, charset(cs)));
            at = m.end();
            lastWord = true;
        }
        out.append(in.substring(at));
        return out.toString().trim();
    }

    /** HTML as readable text: paragraphs and lines, links as "text (address)", no scripts, styles or images. */
    static String htmlToText(String h) {
        String s = h.replaceAll("(?is)<(script|style|head)[^>]*>.*?</\\1>", " ");
        s = s.replaceAll("(?is)<a\\s[^>]*href=\"(https?://[^\"]+)\"[^>]*>(.*?)</a>", "$2 ($1)");
        s = s.replaceAll("(?i)<br\\s*/?>", "\n");
        s = s.replaceAll("(?i)</(p|div|tr|h[1-6]|li|table|blockquote)>", "\n");
        s = s.replaceAll("(?i)<li[^>]*>", "• ");
        s = s.replaceAll("(?s)<[^>]+>", "");
        s = s.replace("&nbsp;", " ").replace("&amp;", "&").replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&#39;", "'");
        Matcher m = Pattern.compile("&#(\\d+);").matcher(s);
        StringBuilder b = new StringBuilder();
        while (m.find()) {
            int cp;
            try {
                cp = Integer.parseInt(m.group(1));
            } catch (NumberFormatException e) {
                cp = '?';
            }
            m.appendReplacement(b, Matcher.quoteReplacement(new String(Character.toChars(Character.isValidCodePoint(cp) ? cp : '?'))));
        }
        m.appendTail(b);
        return b.toString().replaceAll("[ \\t]+", " ").replaceAll(" *\n *", "\n").replaceAll("\n{3,}", "\n\n").trim();
    }

    /** "Ana <ana@x.com>" -> "Ana"; "ana@x.com" -> "ana@x.com". */
    static String person(String from) {
        String f = from.trim();
        int lt = f.indexOf('<');
        if (lt > 0) {
            String n = f.substring(0, lt).trim().replace("\"", "");
            if (!n.isEmpty()) return n;
        }
        return address(f);
    }

    /** The bare address of "Ana <ana@x.com>". */
    static String address(String s) {
        int lt = s.indexOf('<'), gt = s.indexOf('>');
        if (lt >= 0 && gt > lt) return s.substring(lt + 1, gt).trim();
        return s.trim().replace("\"", "");
    }

    /** The addresses of a list "a@x, Ana <b@y>". */
    static List<String> addresses(String list) {
        List<String> out = new ArrayList<>();
        StringBuilder cur = new StringBuilder();
        boolean quote = false;
        for (char c : list.toCharArray()) {
            if (c == '"') quote = !quote;
            if ((c == ',' || c == ';') && !quote) {
                String a = address(cur.toString());
                if (a.contains("@") || !a.isEmpty()) out.add(a);
                cur.setLength(0);
            } else cur.append(c);
        }
        String a = address(cur.toString());
        if (!a.isEmpty()) out.add(a);
        return out;
    }

    static long time(String date) {
        String d = date.replaceAll("\\s*\\(.*\\)\\s*$", "").trim();
        for (String f : new String[] {"EEE, d MMM yyyy HH:mm:ss Z", "d MMM yyyy HH:mm:ss Z", "EEE, d MMM yyyy HH:mm Z", "EEE, d MMM yyyy HH:mm:ss z"}) {
            try {
                Date t = new SimpleDateFormat(f, Locale.ENGLISH).parse(d);
                if (t != null) return t.getTime();
            } catch (java.text.ParseException | RuntimeException ignored) {
                // next format
            }
        }
        return 0;
    }

    // ---------- writing ----------

    static String encodeWord(String s) {
        for (char c : s.toCharArray())
            if (c > 126 || c < 32) return "=?UTF-8?B?" + Base64.getEncoder().encodeToString(s.getBytes(StandardCharsets.UTF_8)) + "?=";
        return s;
    }

    private static String rfcDate(long t) { return new SimpleDateFormat("EEE, dd MMM yyyy HH:mm:ss Z", Locale.ENGLISH).format(new Date(t)); }

    static String newId(String from) {
        String dom = address(from);
        dom = dom.contains("@") ? dom.substring(dom.indexOf('@') + 1) : "shield";
        return "<" + Long.toString(System.currentTimeMillis(), 36) + "." + Long.toString((long) (Math.random() * Long.MAX_VALUE), 36) + "@" + dom + ">";
    }

    /** A whole email ready to send, with attachments in base64. */
    static byte[] build(String from, String to, String cc, String subject, String text, List<Attachment> files, String inReplyTo, String references, String id) {
        StringBuilder h = new StringBuilder();
        h.append("From: ").append(from).append("\r\n");
        h.append("To: ").append(to).append("\r\n");
        if (cc != null && !cc.trim().isEmpty()) h.append("Cc: ").append(cc).append("\r\n");
        h.append("Subject: ").append(encodeWord(subject)).append("\r\n");
        h.append("Date: ").append(rfcDate(System.currentTimeMillis())).append("\r\n");
        h.append("Message-ID: ").append(id).append("\r\n");
        if (inReplyTo != null && !inReplyTo.isEmpty()) h.append("In-Reply-To: ").append(inReplyTo).append("\r\n");
        if (references != null && !references.isEmpty()) h.append("References: ").append(references).append("\r\n");
        h.append("MIME-Version: 1.0\r\nUser-Agent: Shield OS Email\r\n");
        String body = base64Lines(text.replace("\r\n", "\n").replace("\n", "\r\n").getBytes(StandardCharsets.UTF_8));
        if (files == null || files.isEmpty()) {
            h.append("Content-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: base64\r\n\r\n").append(body);
            return h.toString().getBytes(StandardCharsets.UTF_8);
        }
        String b = "=_shield_" + Long.toString(System.nanoTime(), 36);
        h.append("Content-Type: multipart/mixed; boundary=\"").append(b).append("\"\r\n\r\n");
        h.append("--").append(b).append("\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: base64\r\n\r\n").append(body);
        for (Attachment a : files) {
            String n = encodeWord(a.name).replace("\"", "");
            h.append("--").append(b).append("\r\nContent-Type: ").append(a.type == null ? "application/octet-stream" : a.type).append("; name=\"").append(n).append("\"\r\n");
            h.append("Content-Disposition: attachment; filename=\"").append(n).append("\"\r\nContent-Transfer-Encoding: base64\r\n\r\n");
            h.append(base64Lines(a.data));
        }
        h.append("--").append(b).append("--\r\n");
        return h.toString().getBytes(StandardCharsets.UTF_8);
    }

    private static String base64Lines(byte[] data) {
        String all = Base64.getEncoder().encodeToString(data);
        StringBuilder b = new StringBuilder(all.length() + all.length() / 76 * 2 + 2);
        for (int i = 0; i < all.length(); i += 76) b.append(all, i, Math.min(all.length(), i + 76)).append("\r\n");
        return b.toString();
    }

    static String typeOf(String name) {
        String n = name.toLowerCase(Locale.ROOT);
        if (n.endsWith(".jpg") || n.endsWith(".jpeg")) return "image/jpeg";
        if (n.endsWith(".png")) return "image/png";
        if (n.endsWith(".gif")) return "image/gif";
        if (n.endsWith(".pdf")) return "application/pdf";
        if (n.endsWith(".txt") || n.endsWith(".md")) return "text/plain";
        if (n.endsWith(".html") || n.endsWith(".htm")) return "text/html";
        if (n.endsWith(".zip")) return "application/zip";
        if (n.endsWith(".mp3")) return "audio/mpeg";
        if (n.endsWith(".mp4")) return "video/mp4";
        return "application/octet-stream";
    }
}
