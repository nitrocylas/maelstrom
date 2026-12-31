#include "NozzleSides.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <nlohmann/json.hpp>

namespace Slic3r::Fleet {

namespace {

constexpr int    SLICER_LEFT = 1, SLICER_RIGHT = 2;
constexpr double SAME_DIAMETER = 0.01;
constexpr double REACH_SLACK = 0.01; // mm, rounding in the project file isn't worth a word

double number_in(const nlohmann::json& list, std::size_t at)
{
    if (!list.is_array() || at >= list.size())
        return 0;
    const nlohmann::json& value = list[at];
    return value.is_string() ? std::strtod(value.get<std::string>().c_str(), nullptr) : value.is_number() ? value.get<double>() : 0;
}

// How far a part has to go along one axis: plus is right or back, minus is left or front, 0 when it is fine.
double way_in(double part_min, double part_max, double reach_min, double reach_max)
{
    if (part_min < reach_min - REACH_SLACK)
        return reach_min - part_min;
    return part_max > reach_max + REACH_SLACK ? reach_max - part_max : 0;
}

// Whole millimetres and always enough: 1.3 becomes 2.
std::string whole_mm(double distance) { return std::to_string(static_cast<int>(std::ceil(std::abs(distance) - REACH_SLACK))) + " mm"; }

} // namespace

int head_from_slicer(int extruder) { return extruder == SLICER_LEFT ? LEFT_HEAD : extruder == SLICER_RIGHT ? RIGHT_HEAD : ANY_HEAD; }
int head_to_slicer(int head) { return head == LEFT_HEAD ? SLICER_LEFT : SLICER_RIGHT; }

std::string head_name(int head) { return head == LEFT_HEAD ? "left" : head == RIGHT_HEAD ? "right" : std::string(); }

bool can_feed(const FilamentSlot& slot, const ProjectFilament& filament)
{
    return slot.head == ANY_HEAD || filament.head == ANY_HEAD || slot.head == filament.head;
}

std::vector<int> pick_heads(const std::vector<ProjectFilament>& filaments, const std::vector<FilamentSlot>& slots, int filament_count,
                            const ColorMemory& agreed)
{
    if (filament_count <= 0 || std::none_of(slots.begin(), slots.end(), [](const FilamentSlot& slot) { return slot.head != ANY_HEAD; }))
        return {};
    std::vector<ProjectFilament> open = filaments;
    for (ProjectFilament& filament : open)
        filament.head = ANY_HEAD;

    std::vector<int> heads(static_cast<std::size_t>(filament_count), head_to_slicer(RIGHT_HEAD));
    for (const SlotAssignment& assignment : match_filaments(open, slots, agreed).assignments)
        if (assignment.filament.index >= 0 && assignment.filament.index < filament_count && assignment.slot.head != ANY_HEAD)
            heads[static_cast<std::size_t>(assignment.filament.index)] = head_to_slicer(assignment.slot.head);
    return heads;
}

void follow_wishes(std::vector<int>& heads, const std::vector<HeadWish>& wishes, int project, const std::vector<ProjectFilament>& filaments,
                   const std::vector<FilamentSlot>& slots)
{
    for (const HeadWish& wish : wishes) {
        const bool still_asked = wish.project == project && std::any_of(filaments.begin(), filaments.end(), [&wish](const ProjectFilament& filament) {
            return filament.index == wish.filament && normalize_color(filament.color) == normalize_color(wish.color);
        });
        const auto slot = std::find_if(slots.begin(), slots.end(), [&wish](const FilamentSlot& s) {
            return s.unit == wish.unit && s.index == wish.index && s.loaded && s.head != ANY_HEAD;
        });
        if (still_asked && slot != slots.end() && wish.filament >= 0 && std::size_t(wish.filament) < heads.size())
            heads[std::size_t(wish.filament)] = head_to_slicer(slot->head);
    }
}

std::string out_of_reach(const std::string& part, const BoundingBoxf3& box, const BoundingBoxf3& reach, int head)
{
    const std::string nozzle = "the " + head_name(head) + " nozzle";
    const Vec3d       size = box.size(), room = reach.size();
    if (box.max.z() > reach.max.z() + REACH_SLACK)
        return part + " is too tall for " + nozzle + ", which has its filament.";
    if (size.x() > room.x() + REACH_SLACK || size.y() > room.y() + REACH_SLACK)
        return part + " is too big for " + nozzle + ", which has its filament. Turn it or load the filament on the other side.";

    const double x = way_in(box.min.x(), box.max.x(), reach.min.x(), reach.max.x());
    const double y = way_in(box.min.y(), box.max.y(), reach.min.y(), reach.max.y());
    std::string  move;
    if (x != 0)
        move = whole_mm(x) + (x > 0 ? " to the right" : " to the left");
    if (y != 0)
        move += (move.empty() ? "" : " and ") + whole_mm(y) + (y > 0 ? " to the back" : " to the front");
    if (move.empty())
        return {};
    return part + " is where " + nozzle + " can't reach, and that one has its filament. Move it at least " + move + ".";
}

void fit_to_hotends(nlohmann::json& machine_preset, const std::vector<Hotend>& hotends)
{
    const auto limits = machine_preset.find("extruder_max_nozzle_count");
    const auto sizes  = machine_preset.find("nozzle_diameter");
    if (hotends.empty() || limits == machine_preset.end() || !limits->is_array() || limits->size() != 2 || sizes == machine_preset.end())
        return;
    for (std::size_t at = 0; at < limits->size(); ++at) {
        const int    head     = head_from_slicer(static_cast<int>(at) + 1);
        const double diameter = number_in(*sizes, at);
        const auto   fitting  = std::count_if(hotends.begin(), hotends.end(), [&](const Hotend& hotend) {
            return hotend.head == head && std::abs(hotend.diameter - diameter) < SAME_DIAMETER;
        });
        // None of that size is for the printer to refuse. Zero would only make the slicer fail in a way nobody understands.
        const auto most = static_cast<decltype(fitting)>(std::max(1., number_in(*limits, at)));
        (*limits)[at]   = std::to_string(std::clamp(fitting, static_cast<decltype(fitting)>(1), most));
    }
}

} // namespace Slic3r::Fleet
