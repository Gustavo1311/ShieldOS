// Shield OS - requests from the graphical interface to the system.
#pragma once
#include <string>
#include <vector>

// Runs a request on the session thread. Returns 0, the exit code of the command
// or a negative error (-errno). In "out", records use fields ended by '\0'.
int session_call(const std::vector<std::string> &args, std::string &out);

// Package being installed: percentage | seconds left << 8, or -1. Any thread may ask.
int spi_progress();
