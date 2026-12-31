#include "PictureJpeg.hpp"

#include <algorithm>
#include <cstring>

#include <wx/image.h>
#include <wx/mstream.h>

namespace Slic3r::Fleet {

namespace {

constexpr int JPEG_QUALITY = 82;

} // namespace

// Through wx, because our FFmpeg comes without a JPEG encoder.
std::string to_jpeg(const Picture& picture, int most_width)
{
    if (picture.empty())
        return {};
    wxImage image(picture.width, picture.height, false);
    std::memcpy(image.GetData(), picture.rgb.data(), picture.rgb.size());
    if (picture.width > most_width)
        image.Rescale(most_width, std::max(1, picture.height * most_width / picture.width), wxIMAGE_QUALITY_BILINEAR);
    image.SetOption(wxIMAGE_OPTION_QUALITY, JPEG_QUALITY);
    wxMemoryOutputStream stream;
    if (!image.SaveFile(stream, wxBITMAP_TYPE_JPEG))
        return {};
    std::string jpeg(stream.GetSize(), '\0');
    stream.CopyTo(jpeg.data(), jpeg.size());
    return jpeg;
}

} // namespace Slic3r::Fleet
