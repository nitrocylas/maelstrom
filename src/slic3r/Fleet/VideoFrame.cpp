#include "VideoFrame.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace Slic3r::Fleet {

namespace {

constexpr int MAX_SIDE = 8192;

} // namespace

bool to_rgb(const AVFrame& frame, Picture& picture, int most_width)
{
    if (frame.width <= 0 || frame.height <= 0 || frame.width > MAX_SIDE || frame.height > MAX_SIDE)
        return false;
    const int    width  = most_width > 0 ? std::min(most_width, frame.width) : frame.width;
    const int    height = std::max(1, frame.height * width / frame.width);
    const Scaler scaler(sws_getContext(frame.width, frame.height, AVPixelFormat(frame.format), width, height, AV_PIX_FMT_RGB24, SWS_BILINEAR,
                                       nullptr, nullptr, nullptr));
    if (scaler == nullptr)
        return false;
    picture.width  = width;
    picture.height = height;
    picture.rgb.resize(std::size_t(width) * height * 3);
    uint8_t* const rows[]   = {picture.rgb.data()};
    const int      stride[] = {width * 3};
    return sws_scale(scaler.get(), frame.data, frame.linesize, 0, frame.height, rows, stride) == height;
}

bool is_whole(const AVFrame& frame) { return frame.decode_error_flags == 0 && (frame.flags & AV_FRAME_FLAG_CORRUPT) == 0; }

} // namespace Slic3r::Fleet
