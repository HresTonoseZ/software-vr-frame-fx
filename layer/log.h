#pragma once

namespace fx {
// Appends a line to ~/.local/share/framefx/logs/layer.log (and stderr).
void log_msg(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
}
