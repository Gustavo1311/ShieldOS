// Shield OS - "edit": editor de texto em tela cheia.
// ^S salvar  ^Q sair  ^F buscar  ^K recortar linha  ^U colar  ^G ir para linha
#include "ulib.h"
#include <cstring>
#include <cstdlib>
#include <algorithm>

namespace {

class Editor {
public:
    std::vector<std::string> lines{""};
    std::string filename, status, clip;
    size_t cx = 0, cy = 0, rowoff = 0, coloff = 0;
    int rows = 24, cols = 80;
    bool dirty = false, quit_armed = false, running = true;

    static bool cont(char c) { return ((unsigned char)c & 0xc0) == 0x80; }

    int load(const std::string &f) {
        filename = f;
        std::string data;
        int r = u::read_file(f, data);
        if (r == -ENOENT) {
            status = "novo arquivo";
            return 0;
        }
        if (r < 0) return r;
        lines = u::split(data, '\n', false);
        if (lines.size() > 1 && lines.back().empty()) lines.pop_back();
        for (auto &l : lines)
            if (!l.empty() && l.back() == '\r') l.pop_back();
        return 0;
    }

    void save() {
        std::string data;
        for (auto &l : lines) data += l + "\n";
        int r = u::write_file(filename, data);
        if (r < 0) status = "ERRO ao salvar: " + u::strerr(r);
        else {
            dirty = false;
            status = u::fmt("salvo: %zu linhas, %zu bytes", lines.size(), data.size());
        }
    }

    // coluna visual (tabs = 4, UTF-8 conta como 1)
    size_t rx_of(const std::string &l, size_t bx) {
        size_t rx = 0;
        for (size_t i = 0; i < bx && i < l.size(); i++) {
            if (l[i] == '\t') rx += 4 - (rx % 4);
            else if (!cont(l[i])) rx++;
        }
        return rx;
    }

    std::string render_line(const std::string &l) {
        std::string out;
        size_t rx = 0;
        for (char c : l) {
            if (c == '\t') {
                size_t n = 4 - (rx % 4);
                out.append(n, ' ');
                rx += n;
            } else {
                out += c;
                if (!cont(c)) rx++;
            }
        }
        return out;
    }

    std::string clip_visual(const std::string &s, size_t from, size_t width) {
        std::string out;
        size_t col = 0;
        for (size_t i = 0; i < s.size(); i++) {
            if (!cont(s[i])) col++;
            if (col <= from) continue;
            if (col > from + width) break;
            out += s[i];
        }
        return out;
    }

    void scroll() {
        int text_rows = rows - 2;
        if (cy < rowoff) rowoff = cy;
        if (cy >= rowoff + (size_t)text_rows) rowoff = cy - (size_t)text_rows + 1;
        size_t rx = rx_of(lines[cy], cx);
        if (rx < coloff) coloff = rx;
        if (rx >= coloff + (size_t)cols) coloff = rx - (size_t)cols + 1;
    }

    void draw() {
        scroll();
        std::string s = "\033[?25l\033[H";
        int text_rows = rows - 2;
        for (int y = 0; y < text_rows; y++) {
            size_t ln = rowoff + (size_t)y;
            if (ln < lines.size()) s += clip_visual(render_line(lines[ln]), coloff, (size_t)cols);
            else s += C_GRAY "~" C_RESET;
            s += "\033[K\r\n";
        }
        std::string left = u::fmt(" edit: %s%s ", filename.c_str(), dirty ? u::tr(" [modificado]") : "");
        std::string right = u::fmt(" lin %zu/%zu col %zu ", cy + 1, lines.size(), rx_of(lines[cy], cx) + 1);
        std::string bar = left;
        if ((int)(left.size() + right.size()) < cols) bar += std::string((size_t)cols - left.size() - right.size(), ' ');
        bar += right;
        s += "\033[7m" + bar.substr(0, (size_t)cols) + "\033[0m\r\n";
        std::string help = status.empty() ? "^S salvar  ^Q sair  ^F buscar  ^K recortar  ^U colar  ^G linha" : status;
        s += help.substr(0, (size_t)cols) + "\033[K";
        size_t rx = rx_of(lines[cy], cx);
        s += u::fmt("\033[%zu;%zuH\033[?25h", cy - rowoff + 1, rx - coloff + 1);
        u::write_str(1, s);
    }

    std::string prompt(const std::string &p) {
        std::string in;
        for (;;) {
            status = u::tr(p.c_str()) + in;
            draw();
            char c;
            if (sys_read(0, &c, 1) <= 0) return "";
            if (c == '\r' || c == '\n') break;
            if (c == 0x1b || c == 0x03 || c == 0x11) {
                in.clear();
                break;
            }
            if ((c == 0x7f || c == 0x08) && !in.empty()) {
                do in.pop_back();
                while (!in.empty() && cont(in.back()));
            } else if ((unsigned char)c >= 0x20) {
                in += c;
            }
        }
        status.clear();
        return in;
    }

    void insert_char(char c) {
        lines[cy].insert(cx, 1, c);
        cx++;
        dirty = true;
    }

    void newline() {
        std::string rest = lines[cy].substr(cx);
        lines[cy].erase(cx);
        // mantem a indentacao
        size_t ind = 0;
        while (ind < lines[cy].size() && (lines[cy][ind] == ' ' || lines[cy][ind] == '\t')) ind++;
        std::string pre = lines[cy].substr(0, ind);
        lines.insert(lines.begin() + (long)cy + 1, pre + rest);
        cy++;
        cx = pre.size();
        dirty = true;
    }

    void backspace() {
        if (cx > 0) {
            size_t s = cx - 1;
            while (s > 0 && cont(lines[cy][s])) s--;
            lines[cy].erase(s, cx - s);
            cx = s;
            dirty = true;
        } else if (cy > 0) {
            cx = lines[cy - 1].size();
            lines[cy - 1] += lines[cy];
            lines.erase(lines.begin() + (long)cy);
            cy--;
            dirty = true;
        }
    }

    void del() {
        if (cx < lines[cy].size()) {
            size_t e = cx + 1;
            while (e < lines[cy].size() && cont(lines[cy][e])) e++;
            lines[cy].erase(cx, e - cx);
            dirty = true;
        } else if (cy + 1 < lines.size()) {
            lines[cy] += lines[cy + 1];
            lines.erase(lines.begin() + (long)cy + 1);
            dirty = true;
        }
    }

    void move(char k) {
        switch (k) {
        case 'A': if (cy > 0) cy--; break;
        case 'B': if (cy + 1 < lines.size()) cy++; break;
        case 'C':
            if (cx < lines[cy].size()) {
                cx++;
                while (cx < lines[cy].size() && cont(lines[cy][cx])) cx++;
            } else if (cy + 1 < lines.size()) {
                cy++;
                cx = 0;
            }
            break;
        case 'D':
            if (cx > 0) {
                cx--;
                while (cx > 0 && cont(lines[cy][cx])) cx--;
            } else if (cy > 0) {
                cy--;
                cx = lines[cy].size();
            }
            break;
        }
        if (cx > lines[cy].size()) cx = lines[cy].size();
        while (cx > 0 && cx < lines[cy].size() && cont(lines[cy][cx])) cx--;
    }

    void find() {
        std::string q = prompt("buscar: ");
        if (q.empty()) return;
        for (size_t i = 0; i < lines.size(); i++) {
            size_t ln = (cy + 1 + i) % lines.size();
            size_t pos = lines[ln].find(q);
            if (pos != std::string::npos) {
                cy = ln;
                cx = pos;
                status = "encontrado na linha " + std::to_string(ln + 1);
                return;
            }
        }
        status = "nao encontrado: " + q;
    }

    void key(const std::string &seq) {
        if (seq.empty()) return;
        unsigned char c = (unsigned char)seq[0];
        if (c != 0x11) quit_armed = false;
        if (c == 0x1b && seq.size() >= 3 && (seq[1] == '[' || seq[1] == 'O')) {
            char f = seq.back();
            std::string mid = seq.substr(2, seq.size() - 3);
            if (strchr("ABCD", f)) move(f);
            else if (f == 'H' || (f == '~' && (mid == "1" || mid == "7"))) cx = 0;
            else if (f == 'F' || (f == '~' && (mid == "4" || mid == "8"))) cx = lines[cy].size();
            else if (f == '~' && mid == "3") del();
            else if (f == '~' && (mid == "5" || mid == "6")) {
                for (int i = 0; i < rows - 2; i++) move(mid == "5" ? 'A' : 'B');
            }
            return;
        }
        switch (c) {
        case 0x13: save(); return;
        case 0x11:
            if (dirty && !quit_armed) {
                status = "arquivo modificado! ^Q de novo para sair sem salvar, ^S para salvar";
                quit_armed = true;
                return;
            }
            running = false;
            return;
        case 0x06: find(); return;
        case 0x0b:
            clip = lines[cy];
            if (lines.size() > 1) lines.erase(lines.begin() + (long)cy);
            else lines[0].clear();
            if (cy >= lines.size()) cy = lines.size() - 1;
            cx = 0;
            dirty = true;
            return;
        case 0x15:
            lines.insert(lines.begin() + (long)cy, clip);
            dirty = true;
            return;
        case 0x07: {
            long n = atol(prompt("ir para a linha: ").c_str());
            if (n >= 1) cy = std::min((size_t)n - 1, lines.size() - 1), cx = 0;
            return;
        }
        case '\r':
        case '\n': newline(); return;
        case 0x7f:
        case 0x08: backspace(); return;
        case '\t': insert_char('\t'); return;
        }
        if (c >= 0x20)
            for (char ch : seq) insert_char(ch);
        status.clear();
    }

    void loop() {
        std::string pending;
        while (running) {
            int wsz[2] = {80, 24};
            sys_ioctl(1, K_IOC_WINSZ, wsz);
            cols = wsz[0] > 10 ? wsz[0] : 80;
            rows = wsz[1] > 4 ? wsz[1] : 24;
            draw();
            char buf[64];
            ssize_t n = sys_read(0, buf, sizeof buf);
            if (n <= 0) break;
            pending.append(buf, (size_t)n);
            // separa as teclas: sequencias ESC, caracteres UTF-8 e bytes simples
            size_t i = 0;
            while (i < pending.size()) {
                unsigned char c = (unsigned char)pending[i];
                size_t len = 1;
                if (c == 0x1b) {
                    if (i + 1 >= pending.size()) break;
                    if (pending[i + 1] == '[' || pending[i + 1] == 'O') {
                        size_t j = i + 2;
                        while (j < pending.size() && ((pending[j] >= '0' && pending[j] <= '9') || pending[j] == ';')) j++;
                        if (j >= pending.size()) break;
                        len = j - i + 1;
                    } else {
                        len = 1;
                    }
                } else if (c >= 0xc0) {
                    len = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
                    if (i + len > pending.size()) break;
                }
                key(pending.substr(i, len));
                i += len;
                if (!running) break;
            }
            pending.erase(0, i);
        }
    }
};

}  // namespace

int cmd_edit(int argc, char **argv) {
    if (argc < 2) {
        u::err("uso: edit arquivo\n");
        return 2;
    }
    Editor ed;
    int r = ed.load(argv[1]);
    if (r < 0) {
        u::err("edit: %s: %s\n", argv[1], u::strerr(r).c_str());
        return 1;
    }
    int on = 1, off = 0;
    sys_ioctl(0, K_IOC_RAW, &on);
    sys_ioctl(0, K_IOC_ECHO, &off);
    sys_signal_ignore(K_SIGINT, 1);
    ed.loop();
    sys_ioctl(0, K_IOC_RAW, &off);
    sys_ioctl(0, K_IOC_ECHO, &on);
    u::write_str(1, "\033[2J\033[H");
    return 0;
}
