// Shield OS - mailbox between a program and its window.
#include "appwin.h"
#include "ulib.h"
#include <shield/window.h>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <algorithm>
#include <vector>

namespace {

struct Win {
    std::deque<std::string> events;
    std::string frame;
    int seq = 0, owner = 0;  // owner: process attached to it
    bool attached = false, ended = false, closed = false;
    std::string program, variant, title;  // program file, "anon" for an anonymous tab, last title
    int64_t order = 0;
};
int64_t opened = 0;

std::mutex lock;
std::condition_variable changed;
std::map<int64_t, std::shared_ptr<Win>> wins;

std::shared_ptr<Win> find(int64_t id) {
    auto it = wins.find(id);
    return it == wins.end() ? nullptr : it->second;
}

}  // namespace

namespace appwin {

int64_t create() {
    int64_t id = 0;
    sys_getrandom(&id, sizeof id);  // cannot be guessed by other programs
    id &= INT64_MAX;
    std::lock_guard<std::mutex> g(lock);
    wins[id] = std::make_shared<Win>();
    wins[id]->order = ++opened;
    return id;
}

void close(int64_t id) {
    std::lock_guard<std::mutex> g(lock);
    if (auto w = find(id)) w->closed = true;
    wins.erase(id);
    changed.notify_all();
}

bool wait_frame(int64_t id, int seen, int ms, std::string &out) {
    std::unique_lock<std::mutex> g(lock);
    auto w = find(id);
    out.clear();
    if (!w) return false;
    changed.wait_for(g, std::chrono::milliseconds(ms), [&] { return w->seq > seen || w->ended || w->closed; });
    if (w->closed) return false;
    if (w->seq > seen) {
        out = std::to_string(w->seq) + '\0' + w->frame;
        return true;
    }
    return !w->ended;
}

void send(int64_t id, const std::string &event) {
    std::lock_guard<std::mutex> g(lock);
    auto w = find(id);
    if (!w || w->events.size() > 1000) return;
    w->events.push_back(event);
    changed.notify_all();
}

void describe(int64_t id, const std::string &program, const std::string &variant) {
    std::lock_guard<std::mutex> g(lock);
    if (auto w = find(id)) {
        w->program = program;
        w->variant = variant;
    }
}

bool attach(int64_t id) {
    std::lock_guard<std::mutex> g(lock);
    auto w = find(id);
    if (!w || w->attached) return false;
    w->owner = sys_getpid();
    return w->attached = true;
}

std::string list(int64_t id) {
    std::lock_guard<std::mutex> g(lock);
    auto me = find(id);
    if (!me || !me->attached || me->owner != sys_getpid() || me->program.empty()) return "";
    std::vector<std::pair<int64_t, int64_t>> all;
    for (auto &kv : wins)
        if (kv.second->program == me->program && !kv.second->closed && !kv.second->ended) all.push_back({kv.second->order, kv.first});
    std::sort(all.begin(), all.end());
    std::string out;
    for (auto &o : all) {
        auto &w = wins[o.second];
        std::string t = w->title;
        for (auto &c : t)
            if (c == '\t' || c == '\n') c = ' ';
        out += std::to_string(o.second) + "\t" + w->variant + "\t" + t + "\n";
    }
    return out;
}

void post(int64_t id, const std::string &frame) {
    std::lock_guard<std::mutex> g(lock);
    auto w = find(id);
    if (!w) return;
    w->frame = frame;
    size_t a = frame.find('\0'), b = a == std::string::npos ? a : frame.find('\0', a + 1);  // ack, title, ...
    w->title = b == std::string::npos ? "" : frame.substr(a + 1, b - a - 1);
    w->seq++;
    changed.notify_all();
}

int next(int64_t id, int ms, std::string &event) {
    std::unique_lock<std::mutex> g(lock);
    auto w = find(id);
    if (!w) return -1;
    changed.wait_for(g, std::chrono::milliseconds(ms), [&] { return !w->events.empty() || w->closed; });
    if (w->closed) return -1;
    if (w->events.empty()) return 0;
    event = w->events.front();
    w->events.pop_front();
    return 1;
}

void finish(int64_t id) {
    std::lock_guard<std::mutex> g(lock);
    if (auto w = find(id)) w->ended = true;
    changed.notify_all();
}

}  // namespace appwin

// ----- the same, for programs delivered in packages (window.h, through abi.h) -----

extern "C" int shield_win_attach(int64_t id) { return appwin::attach(id) ? 1 : 0; }
extern "C" void shield_win_post(int64_t id, const char *frame, size_t n) { appwin::post(id, std::string(frame, n)); }
extern "C" void shield_win_finish(int64_t id) { appwin::finish(id); }

static int give(const std::string &s, char **out, size_t *n) {
    *out = (char *)malloc(s.size() + 1);
    if (!*out) return -ENOMEM;
    memcpy(*out, s.data(), s.size());
    (*out)[s.size()] = 0;
    *n = s.size();
    return 0;
}

extern "C" int shield_win_next(int64_t id, int ms, char **event, size_t *n) {
    std::string e;
    int r = appwin::next(id, ms, e);
    if (r == 1 && give(e, event, n) < 0) return 0;
    return r;
}

extern "C" int shield_win_list(int64_t id, char **out, size_t *n) { return give(appwin::list(id), out, n); }
