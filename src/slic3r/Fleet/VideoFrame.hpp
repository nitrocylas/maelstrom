#pragma once

// What both camera readers need from FFmpeg.

#include "Picture.hpp"

#include <memory>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

namespace Slic3r::Fleet {

struct FreeCodec  { void operator()(AVCodecContext* c) const { avcodec_free_context(&c); } };
struct FreeFrame  { void operator()(AVFrame* f) const { av_frame_free(&f); } };
struct FreePacket { void operator()(AVPacket* p) const { av_packet_free(&p); } };
struct FreeScaler { void operator()(SwsContext* s) const { sws_freeContext(s); } };

using Codec  = std::unique_ptr<AVCodecContext, FreeCodec>;
using Frame  = std::unique_ptr<AVFrame, FreeFrame>;
using Packet = std::unique_ptr<AVPacket, FreePacket>;
using Scaler = std::unique_ptr<SwsContext, FreeScaler>;

// most_width 0 = as big as it is.
bool to_rgb(const AVFrame& frame, Picture& picture, int most_width = 0);

// The decoder smears over what is missing, so a damaged frame looks fine at a glance.
bool is_whole(const AVFrame& frame);

} // namespace Slic3r::Fleet
