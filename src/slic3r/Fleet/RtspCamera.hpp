#pragma once

// The camera of the H2 printers: H264 video over encrypted RTSP, on the printer's own port. It only answers while
// LAN Only Liveview is on in the printer's settings.

#include "Picture.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <string>

namespace Slic3r::Fleet {

struct RtspSource
{
    std::string    host;
    unsigned short port = 0;
    std::string    path; // with its leading slash
    std::string    user;
    std::string    password; // must not reach the log
};

// Blocks and hands over a picture at most every `interval`, no wider than `most_width`, until on_picture says false,
// `stop` is set or nothing comes any more. Returns what went wrong, empty when it was us who stopped.
std::string watch_rtsp(const RtspSource& source, int most_width, std::chrono::milliseconds interval, const std::atomic<bool>& stop,
                       const std::function<bool(const Picture&)>& on_picture);

} // namespace Slic3r::Fleet
