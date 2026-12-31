#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace Slic3r::Fleet { class FleetService; }

namespace Slic3r::GUI::Phone {

// Single camera pictures for the phone, as fast as it asks for them. A camera is let go a little after the phone stops
// looking, some of them only serve one or two viewers.
class PhoneCameras
{
public:
    // Exactly one of the two is filled in. Called on that camera's thread.
    using PictureFn = std::function<void(std::string jpeg, std::string error)>;

    explicit PhoneCameras(Fleet::FleetService& service) : m_service(service) {}
    ~PhoneCameras(); // waits for a picture that is being taken

    void ask(const std::string& printer, PictureFn done);

private:
    struct Camera;

    Fleet::FleetService&                           m_service;
    std::mutex                                     m_mutex;
    std::map<std::string, std::shared_ptr<Camera>> m_cameras;
};

} // namespace Slic3r::GUI::Phone
