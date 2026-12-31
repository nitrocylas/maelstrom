#pragma once

// Single pictures from a printer's camera, for looking at a print without a page open. A web view that shows the
// live picture costs a few hundred MB, this costs next to nothing: the K2 stays connected but only one picture
// every ten seconds is decoded.

#include "Picture.hpp"

#include <atomic>
#include <memory>
#include <string>

namespace Slic3r::Fleet {

class PrinterLink;

class StillCamera
{
public:
    virtual ~StillCamera() = default;

    // A picture of right now. Blocks for some seconds at most. False with `error` filled in when there was none.
    virtual bool take(Picture& picture, std::string& error, const std::atomic<bool>& cancelled) = 0;
};

// Null for a printer whose camera can't be read this way.
std::unique_ptr<StillCamera> make_still_camera(std::shared_ptr<PrinterLink> link);

// Both are false for a damaged picture too. The decoder would smear over what is missing, often half the bed.
bool decode_jpeg(const std::string& jpeg, Picture& picture);

// Finds the first whole JPEG in what an MJPEG camera has sent so far, empty when it isn't complete yet.
std::string first_jpeg(const std::string& stream);

// Puts a picture that can be decoded by itself together from an H264 stream. A camera may send the settings it
// needs (SPS and PPS) only once, long before.
class KeyframeCollector
{
public:
    // One frame with start codes. True when it was one of those; `keyframe` is then ready to decode.
    bool add(const std::string& frame, std::string& keyframe);

private:
    std::string m_sps, m_pps;
};

bool decode_h264(const std::string& keyframe, Picture& picture);

} // namespace Slic3r::Fleet
