// Shield OS - windows of programs built with Shield Tools.
// The program posts frames (what to draw) and receives events (taps and typing).
#pragma once
#include <cstdint>
#include <string>

namespace appwin {

// ----- graphical interface -----
int64_t create();
void close(int64_t id);
// Frame newer than "seen". Empty on timeout; false once the program ended and everything was shown.
bool wait_frame(int64_t id, int seen, int ms, std::string &out);
void send(int64_t id, const std::string &event);

// ----- program -----
bool attach(int64_t id);  // only the first program gets the window
void post(int64_t id, const std::string &frame);
int next(int64_t id, int ms, std::string &event);  // 1 event, 0 timeout, -1 window closed
void finish(int64_t id);

}  // namespace appwin
