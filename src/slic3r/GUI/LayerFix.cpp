#include "LayerFix.hpp"

#include "slic3r/Fleet/LayerMap.hpp"

#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace Slic3r { namespace GUI {

namespace {

constexpr double WHOLE_PERCENTS  = 0.01; // the K2 rounds
constexpr int    COUNT_TOLERANCE = 1;    // between our number of layers and the printer's

struct SavedLayers
{
    std::string     stamp;
    std::string     title;
    Fleet::LayerMap layers;
};

// Which part of the file is done, that is what these two mean by progress. The P1S counts its layers itself and
// its percentage is one of the time.
bool goes_by_file(Fleet::LinkKind kind) { return kind == Fleet::LinkKind::Creality || kind == Fleet::LinkKind::Flashforge || kind == Fleet::LinkKind::Moonraker; }

} // namespace

Fleet::FleetService::Corrector layer_fix(PlatePictureStore pictures)
{
    struct Known
    {
        std::mutex                         mutex; // every printer has its own thread
        std::map<std::string, SavedLayers> prints;
    };
    return [pictures = std::move(pictures), known = std::make_shared<Known>()](const Fleet::PrinterRecord& record, Fleet::PrinterStatus& status) {
        const bool running = status.state == Fleet::PrinterState::Printing || status.state == Fleet::PrinterState::Paused;
        if (!running || !goes_by_file(record.kind) || status.progress <= 0 || status.total_layers <= 0)
            return;
        const auto folder = pictures.printer(record.id);
        const auto file   = folder / LAYERS_FILE;

        std::lock_guard<std::mutex> lock(known->mutex);
        SavedLayers&                print = known->prints[record.id];
        if (const std::string stamp = file_stamp(file); stamp != print.stamp) {
            print = {stamp, {}, {}};
            if (const auto set = read_plate_set(folder); set && !stamp.empty()) {
                print.title  = set->title;
                print.layers = Fleet::LayerMap::load(file.string());
            }
        }
        if (print.layers.empty() || !is_same_job(status.job_name, print.title) ||
            std::abs(print.layers.count() - status.total_layers) > COUNT_TOLERANCE)
            return;
        const double step = record.kind == Fleet::LinkKind::Creality ? WHOLE_PERCENTS : 0.;
        status.layer      = print.layers.layer_at(status.progress, step, status.layer);
    };
}

}} // namespace Slic3r::GUI
