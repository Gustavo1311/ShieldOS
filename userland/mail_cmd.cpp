// Shield OS - mail: local email between the accounts of this system.
// The mailbox of each person is /var/mail/<name> (mbox), readable only by its owner; delivery is done by the
// kernel (sys_mail_send), which writes who sent it. The Email app reads the same mailbox.
#include "ulib.h"
#include <cstring>
#include <ctime>

namespace {

struct Msg {
    std::string envelope, from, to, subject, date, body;
    size_t begin = 0, end = 0;  // where it is in the mailbox
    bool read = false;
};

std::string box() { return "/var/mail/" + u::username(sys_getuid()); }

std::string header(const std::string &head, const std::string &name) {
    std::string low = u::lower(name) + ":";
    for (auto &l : u::split(head, '\n')) {
        if (u::lower(l.substr(0, low.size())) == low) return u::trim(l.substr(low.size()));
    }
    return "";
}

std::vector<Msg> parse(const std::string &all) {
    std::vector<Msg> out;
    size_t at = 0;
    while (at < all.size()) {
        if (all.compare(at, 5, "From ") != 0) {  // not a message start: skips the line
            size_t nl = all.find('\n', at);
            if (nl == std::string::npos) break;
            at = nl + 1;
            continue;
        }
        Msg m;
        m.begin = at;
        size_t nl = all.find('\n', at);
        m.envelope = all.substr(at + 5, (nl == std::string::npos ? all.size() : nl) - at - 5);
        size_t next = nl == std::string::npos ? all.size() : nl + 1;
        // the next message starts at "\n\nFrom " (a blank line before)
        size_t stop = all.find("\n\nFrom ", nl == std::string::npos ? all.size() : nl);
        m.end = stop == std::string::npos ? all.size() : stop + 2;
        std::string text = all.substr(next, m.end - next);
        size_t sep = text.find("\n\n");
        std::string head = sep == std::string::npos ? text : text.substr(0, sep);
        std::string body = sep == std::string::npos ? "" : text.substr(sep + 2);
        m.from = header(head, "From");
        m.to = header(head, "To");
        m.subject = header(head, "Subject");
        m.date = header(head, "Date");
        m.read = header(head, "Status").find('R') != std::string::npos;
        // undoes the escape of the kernel (">From " -> "From ")
        std::string clean;
        for (auto &l : u::split(body, '\n', false)) {
            size_t k = 0;
            while (k < l.size() && l[k] == '>') k++;
            if (k > 0 && l.compare(k, 5, "From ") == 0) clean += l.substr(1);
            else clean += l;
            clean += "\n";
        }
        while (!clean.empty() && clean.back() == '\n') clean.pop_back();
        m.body = clean;
        if (m.from.empty()) m.from = u::split_ws(m.envelope).empty() ? "?" : u::split_ws(m.envelope)[0];
        out.push_back(m);
        at = m.end;
    }
    return out;
}

std::string rfc_date() {
    char b[64];
    time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(b, sizeof b, "%a, %d %b %Y %H:%M:%S %z", &tm);
    return b;
}

// "ana", "ana@shield" -> "ana"; anything else is not local
std::string local_name(const std::string &a) {
    std::string s = u::trim(a);
    size_t lt = s.find('<'), gt = s.find('>');
    if (lt != std::string::npos && gt != std::string::npos && gt > lt) s = s.substr(lt + 1, gt - lt - 1);
    size_t at = s.find('@');
    if (at != std::string::npos) {
        if (u::lower(s.substr(at + 1)) != "shield" && u::lower(s.substr(at + 1)) != "localhost") return "";
        s = s.substr(0, at);
    }
    return u::lower(s);
}

}  // namespace

int cmd_mail(int argc, char **argv) {
    u::Args a(argc, argv, "scd");
    std::string mine = box();
    bool number = a.pos.size() == 1 && !a.pos[0].empty() && a.pos[0].find_first_not_of("0123456789") == std::string::npos;
    if (a.has('R') || a.has('s') || a.has('c') || (!a.pos.empty() && !number)) {
        // sending: -R the message is complete (headers and body) in the input; otherwise the input is the text
        std::vector<std::string> to = a.pos;
        if (a.has('c'))
            for (auto &x : u::split(a.val('c'), ',')) to.push_back(u::trim(x));
        if (to.empty()) {
            u::err("uso: mail [-s assunto] [-c copia] conta...  (o texto vem da entrada)\n");
            return 2;
        }
        std::string text;
        u::read_fd_all(0, text);
        std::string me = u::username(sys_getuid()), msg;
        if (a.has('R')) msg = text;
        else {
            std::string list;
            for (auto &x : a.pos) list += (list.empty() ? "" : ", ") + (x.find('@') == std::string::npos ? x + "@shield" : x);
            uint8_t rnd[8];
            sys_getrandom(rnd, sizeof rnd);
            msg = "From: " + me + "@shield\nTo: " + list + "\n";
            if (a.has('c')) msg += "Cc: " + a.val('c') + "\n";
            msg += "Subject: " + a.val('s') + "\nDate: " + rfc_date() + "\nMessage-ID: <" + u::hex(rnd, sizeof rnd) + "@shield>\n" +
                   "MIME-Version: 1.0\nContent-Type: text/plain; charset=utf-8\nContent-Transfer-Encoding: 8bit\n\n" + text;
        }
        int bad = 0;
        for (auto &x : to) {
            std::string n = local_name(x);
            if (n.empty()) {
                u::err("mail: %s: so contas deste sistema (nome ou nome@shield)\n", x.c_str());
                bad++;
                continue;
            }
            int r = sys_mail_send(n.c_str(), msg.data(), msg.size());
            if (r < 0) {
                if (r == -ENOENT) u::err("mail: %s: conta nao encontrada\n", n.c_str());
                else u::err("mail: %s: %s\n", n.c_str(), u::strerr(r).c_str());
                bad++;
            }
        }
        return bad ? 1 : 0;
    }
    std::string all;
    if (u::read_file(mine, all) < 0 || all.empty()) {
        u::out("Nenhum email.\n");
        return 0;
    }
    auto msgs = parse(all);
    if (a.has('d')) {  // erases one: rewrites the mailbox without it
        int n = atoi(a.val('d').c_str());
        if (n < 1 || n > (int)msgs.size()) {
            u::err("mail: email %d nao existe\n", n);
            return 1;
        }
        auto &m = msgs[n - 1];
        std::string rest = all.substr(0, m.begin) + all.substr(m.end);
        int r = u::write_file(mine, rest, false, 0600);
        if (r < 0) {
            u::err("mail: %s\n", u::strerr(r).c_str());
            return 1;
        }
        u::out("Email %d apagado.\n", n);
        return 0;
    }
    if (number) {
        int n = atoi(a.pos[0].c_str());
        if (n < 1 || n > (int)msgs.size()) {
            u::err("mail: email %d nao existe\n", n);
            return 1;
        }
        auto &m = msgs[n - 1];
        u::out("De: %s\nPara: %s\nAssunto: %s\nData: %s\n\n", m.from.c_str(), m.to.c_str(), m.subject.c_str(), m.date.c_str());
        u::write_str(1, m.body + "\n");
        return 0;
    }
    u::out("%3s  %-24s %-26s %s\n", "N", "De", "Data", "Assunto");
    for (size_t i = 0; i < msgs.size(); i++) {
        std::string from = msgs[i].from.size() > 24 ? msgs[i].from.substr(0, 23) + "~" : msgs[i].from;
        std::string date = msgs[i].date.size() > 26 ? msgs[i].date.substr(0, 26) : msgs[i].date;
        u::out("%3d  %s %s %s\n", (int)(i + 1), u::pad(from, 24).c_str(), u::pad(date, 26).c_str(), msgs[i].subject.c_str());
    }
    u::out("\n'mail N' le um email, 'mail -d N' apaga.\n");
    return 0;
}
