#include "PhoneCameras.hpp"

#include "slic3r/Fleet/FleetService.hpp"
#include "slic3r/Fleet/PictureJpeg.hpp"
#include "slic3r/Fleet/StillCamera.hpp"

#include <boost/log/trivial.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <thread>
#include <vector>

namespace Slic3r::GUI::Phone {

namespace {

constexpr int         PICTURE_WIDTH = 1280; // a phone held sideways shows no more
constexpr auto        LET_GO_AFTER  = std::chrono::seconds(20);
constexpr std::size_t MAX_WAITING   = 8;

} // namespace

struct PhoneCameras::Camera
{
    std::mutex              mutex;
    std::condition_variable wake;
    std::vector<PictureFn>  waiting;
    std::atomic<bool>       closing{false};
    bool                    done = false; // its thread is over, the next one who asks starts anew
    std::thread             thread;

    void run(const std::shared_ptr<Fleet::PrinterLink>& link)
    {
        const std::unique_ptr<Fleet::StillCamera> camera = Fleet::make_still_camera(link);
        for (;;) {
            std::vector<PictureFn> asked;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait_for(lock, LET_GO_AFTER, [this] { return closing || !waiting.empty(); });
                asked.swap(waiting);
                if (closing || asked.empty()) {
                    done = true;
                    return;
                }
            }
            std::string jpeg, error;
            try {
                Fleet::Picture picture;
                if (camera == nullptr)
                    error = "This printer has no camera.";
                else if (camera->take(picture, error, closing))
                    jpeg = Fleet::to_jpeg(picture, PICTURE_WIDTH);
            } catch (const std::exception& ex) {
                error = ex.what();
            }
            if (jpeg.empty() && error.empty())
                error = "The camera didn't send a picture.";
            for (const PictureFn& tell : asked)
                tell(jpeg, jpeg.empty() ? error : std::string());
        }
    }
};

PhoneCameras::~PhoneCameras()
{
    std::map<std::string, std::shared_ptr<Camera>> cameras;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cameras.swap(m_cameras);
    }
    for (auto& [printer, camera] : cameras) {
        {
            std::lock_guard<std::mutex> lock(camera->mutex);
            camera->closing = true;
        }
        camera->wake.notify_one();
    }
    for (auto& [printer, camera] : cameras)
        camera->thread.join();
}

void PhoneCameras::ask(const std::string& printer, PictureFn done)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (const auto found = m_cameras.find(printer); found != m_cameras.end()) {
        Camera&                      camera = *found->second;
        std::unique_lock<std::mutex> inner(camera.mutex);
        if (!camera.done) {
            if (camera.waiting.size() >= MAX_WAITING) {
                inner.unlock();
                done({}, "The camera is slow to answer. Try again in a moment.");
                return;
            }
            camera.waiting.push_back(std::move(done));
            camera.wake.notify_one();
            return;
        }
        inner.unlock();
        camera.thread.join();
        m_cameras.erase(found);
    }
    const std::shared_ptr<Fleet::PrinterLink> link = m_service.link(printer);
    if (link == nullptr) {
        done({}, "That printer isn't connected any more.");
        return;
    }
    const auto camera = std::make_shared<Camera>();
    camera->waiting.push_back(std::move(done));
    camera->thread     = std::thread([camera = camera.get(), link] { camera->run(link); });
    m_cameras[printer] = camera;
}

} // namespace Slic3r::GUI::Phone
