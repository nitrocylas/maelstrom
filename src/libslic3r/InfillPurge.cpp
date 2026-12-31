// Maelstrom: purging a changed nozzle into infill deep inside the objects, for prints with no prime tower.
// See InfillPurge.hpp, and Print::_plan_infill_purge() below for where it is used.

#include "InfillPurge.hpp"

#include "ClipperUtils.hpp"
#include "ExtrusionEntity.hpp"
#include "GCode/ToolOrdering.hpp"
#include "I18N.hpp"
#include "Layer.hpp"
#include "LocalesUtils.hpp"
#include "Print.hpp"
#include "format.hpp"

#include <algorithm>
#include <numeric>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <typeinfo>

#include <boost/log/trivial.hpp>

namespace Slic3r {

// is_inside_purge_area() lets in pieces this close to the edge: the cut leaves their ends right on it.
static constexpr double PURGE_AREA_TOLERANCE = 0.01; // mm
// A line that only dips into the area for less than this stays on the outside: a nozzle swap for a stub that short
// would be a travel and a retraction around a dot of plastic, not a purge.
static constexpr double MIN_PURGE_PIECE_LENGTH = 1.; // mm

std::vector<ExPolygons> purge_areas(const std::vector<PurgeLayer>& layers, double depth)
{
    std::vector<ExPolygons> areas(layers.size());
    if (layers.empty() || depth < 0.)
        return areas;

    std::vector<ExPolygons> inset(layers.size());
    for (size_t i = 0; i < layers.size(); ++i)
        inset[i] = depth > 0. ? offset_ex(layers[i].slices, -scaled<float>(depth)) : layers[i].slices;

    const double object_bottom = layers.front().bottom_z;
    const double object_top    = layers.back().top_z;
    for (size_t i = 0; i < layers.size(); ++i) {
        const double below = layers[i].bottom_z - depth;
        const double above = layers[i].top_z + depth;
        // The bottom and top faces of the object itself.
        if (below < object_bottom - EPSILON || above > object_top + EPSILON || inset[i].empty())
            continue;
        ExPolygons area = inset[i];
        // Every layer within reach has to cover it too, or a face of an overhang or a ledge is nearer than depth.
        for (size_t j = 0; j < layers.size() && !area.empty(); ++j)
            if (j != i && layers[j].top_z > below + EPSILON && layers[j].bottom_z < above - EPSILON)
                area = intersection_ex(area, inset[j]);
        areas[i] = std::move(area);
    }
    return areas;
}

LayerPurgeArea layer_purge_area(const ExPolygons& deep, const ExPolygons& zones, double zone_inset)
{
    LayerPurgeArea area;
    if (!zones.empty())
        area.solid = offset_ex(union_ex(zones), -scaled<float>(std::max(zone_inset, 0.)));
    area.sparse = area.solid.empty() ? deep : union_ex(deep, area.solid);
    return area;
}

// The flat infill a collection can be cut into, or nothing when it holds anything else.
static bool collect_flat_paths(const ExtrusionEntityCollection& collection, std::vector<const ExtrusionPath*>& paths)
{
    for (const ExtrusionEntity* entity : collection.entities) {
        if (const auto* path = dynamic_cast<const ExtrusionPath*>(entity))
            paths.push_back(path);
        else if (const auto* multi = dynamic_cast<const ExtrusionMultiPath*>(entity))
            for (const ExtrusionPath& piece : multi->paths)
                paths.push_back(&piece);
        else
            return false;
    }
    for (const ExtrusionPath* path : paths)
        for (const Point3& point : path->polyline.points)
            if (point.z() != 0)
                return false;
    return !paths.empty();
}

// Pieces of at most `longest` mm (0 = leave it whole), in order along the line.
Polylines cut_into_lengths(const Polyline& line, double longest)
{
    if (longest <= 0. || line.length() <= scaled<double>(longest))
        return { line };
    const double step = scaled<double>(longest);
    Polylines pieces;
    Polyline  current{ line.points.front() };
    double    room = step;
    for (size_t i = 1; i < line.points.size(); ++i) {
        Vec2d from = line.points[i - 1].cast<double>();
        const Vec2d to = line.points[i].cast<double>();
        double left = (to - from).norm();
        while (left > room) {
            from += (to - from) * (room / left);
            left -= room;
            current.points.emplace_back(from.cast<coord_t>());
            pieces.push_back(std::move(current));
            current = Polyline{ pieces.back().points.back() };
            room = step;
        }
        room -= left;
        current.points.push_back(line.points[i]);
    }
    if (current.size() >= 2)
        pieces.push_back(std::move(current));
    return pieces;
}

static void add_piece(ExtrusionEntityCollection& to, const ExtrusionPath& from, const Polyline& piece)
{
    ExtrusionPath path(from);
    path.polyline = Polyline3(piece);
    to.entities.emplace_back(new ExtrusionPath(std::move(path)));
}

// Splits `inside` into consecutive groups of at least chunk_volume each; a short tail joins the group before it, so
// every group ends up between one and two chunks and cutting it again leaves it as it is.
static std::vector<std::unique_ptr<ExtrusionEntityCollection>> chunk_by_volume(ExtrusionEntityCollection& inside, double chunk_volume)
{
    std::vector<std::unique_ptr<ExtrusionEntityCollection>> chunks;
    double filled = 0.;
    for (ExtrusionEntity* entity : inside.entities) {
        // A piece cut to exactly one chunk comes back a hair under it in floating point.
        if (chunks.empty() || filled >= chunk_volume * 0.999) {
            chunks.push_back(std::make_unique<ExtrusionEntityCollection>());
            chunks.back()->no_sort = inside.no_sort;
            filled = 0.;
        }
        filled += entity->total_volume();
        chunks.back()->entities.push_back(entity);
    }
    inside.entities.clear(); // the chunks own them now
    if (chunks.size() > 1 && filled < chunk_volume) {
        auto& before = chunks[chunks.size() - 2]->entities;
        before.insert(before.end(), chunks.back()->entities.begin(), chunks.back()->entities.end());
        chunks.back()->entities.clear();
        chunks.pop_back();
    }
    return chunks;
}

size_t split_infill_at(ExtrusionEntityCollection& fills, const ExPolygons& area, double chunk_volume, ExtrusionRole role)
{
    if (area.empty())
        return 0;
    const BoundingBox area_box = get_extents(area);
    size_t            cut      = 0;
    ExtrusionEntitiesPtr kept;
    kept.reserve(fills.entities.size());
    for (ExtrusionEntity* entity : fills.entities) {
        auto* collection = dynamic_cast<ExtrusionEntityCollection*>(entity);
        std::vector<const ExtrusionPath*> paths;
        if (collection == nullptr || collection->role() != role || !get_extents(collection->as_polylines()).overlap(area_box)
            || !collect_flat_paths(*collection, paths)) {
            kept.push_back(entity);
            continue;
        }
        auto inside  = std::make_unique<ExtrusionEntityCollection>();
        auto outside = std::make_unique<ExtrusionEntityCollection>();
        inside->no_sort = outside->no_sort = collection->no_sort;
        for (const ExtrusionPath* path : paths) {
            const Polylines line{path->polyline.to_polyline()};
            // Rectilinear infill often joins an island into one long zig-zag; cut it so a chunk can be one purge.
            const double longest = chunk_volume > 0. && path->mm3_per_mm > 0. ? chunk_volume / path->mm3_per_mm : 0.;
            for (const Polyline& piece : intersection_pl(line, area))
                if (piece.size() >= 2) {
                    if (piece.length() < scaled<double>(MIN_PURGE_PIECE_LENGTH))
                        add_piece(*outside, *path, piece);
                    else
                        for (const Polyline& part : cut_into_lengths(piece, longest))
                            add_piece(*inside, *path, part);
                }
            for (const Polyline& piece : diff_pl(line, area))
                if (piece.size() >= 2)
                    add_piece(*outside, *path, piece);
        }
        const bool chunked = chunk_volume > 0. && inside->total_volume() >= chunk_volume * 2.;
        if (inside->entities.empty() || (outside->entities.empty() && !chunked)) {
            kept.push_back(entity); // all on one side already, nothing to cut
            continue;
        }
        if (chunked)
            for (auto& chunk : chunk_by_volume(*inside, chunk_volume))
                kept.push_back(chunk.release());
        else
            kept.push_back(inside.release());
        if (!outside->entities.empty())
            kept.push_back(outside.release());
        delete collection;
        ++cut;
    }
    fills.entities = std::move(kept);
    return cut;
}

// The walls take about this much off each side before the infill starts.
static constexpr double PURGE_BLOCK_WALLS = 1.; // mm
// Room for primes that come out longer than planned, and for chunks that don't fill a swap exactly.
static constexpr double PURGE_BLOCK_HEADROOM = 1.5;
static constexpr double PURGE_BLOCK_MIN_SIDE = 15.; // mm
static constexpr double PURGE_BLOCK_MAX_SIDE = 60.; // mm
// The foot is at least a quarter of the height. The MK tower that fell was about 1 to 7.
static constexpr double PURGE_BLOCK_HEIGHT_PER_SIDE = 4.;
// How far a spot slides along a side of the parts before trying the next side.
static constexpr double PURGE_BLOCK_SEARCH_STEP = 5.; // mm

double purge_block_side(size_t swaps_per_layer, double prime_volume, double layer_height, double height)
{
    double side = PURGE_BLOCK_MIN_SIDE;
    if (swaps_per_layer > 0 && prime_volume > 0. && layer_height > 0.) {
        const double area = double(swaps_per_layer) * prime_volume * PURGE_BLOCK_HEADROOM / (layer_height * PURGE_BLOCK_INFILL_DENSITY);
        side = std::max(side, std::sqrt(area) + 2. * PURGE_BLOCK_WALLS);
    }
    side = std::max(side, height / PURGE_BLOCK_HEIGHT_PER_SIDE);
    return std::min(std::ceil(side), PURGE_BLOCK_MAX_SIDE);
}

// The dense infill starts this far below the first layer that needs it, to get over the wide gaps of the light infill.
static constexpr double PURGE_BLOCK_LEAD_IN = 1.; // mm
// A light stretch shorter than this saves nothing worth the change.
static constexpr double PURGE_BLOCK_MIN_LIGHT = 3.; // mm

std::vector<t_layer_height_range> purge_block_heights(const std::vector<double>& short_layers, double layer_height)
{
    std::vector<t_layer_height_range> heights;
    for (const double print_z : short_layers) {
        const double from = std::max(0., print_z - layer_height - PURGE_BLOCK_LEAD_IN);
        const double to   = print_z + layer_height;
        if (!heights.empty() && from - heights.back().second < PURGE_BLOCK_MIN_LIGHT)
            heights.back().second = std::max(heights.back().second, to);
        else
            heights.emplace_back(from, to);
    }
    if (!heights.empty() && heights.front().first < PURGE_BLOCK_MIN_LIGHT)
        heights.front().first = 0.;
    return heights;
}

t_layer_config_ranges purge_block_ranges(const std::vector<t_layer_height_range>& heights, double layer_height)
{
    t_layer_config_ranges ranges;
    for (const t_layer_height_range& height : heights) {
        ModelConfig& config = ranges[height];
        // A height range has to name its layer height. The same one as everywhere keeps the block's layers level with
        // the parts' layers.
        config.set_key_value("layer_height", new ConfigOptionFloat(layer_height));
        config.set_key_value("sparse_infill_density", new ConfigOptionPercent(PURGE_BLOCK_INFILL_DENSITY * 100.));
    }
    return ranges;
}

// A nozzle that has sat idle takes a moment to flow evenly again. A piece this big still gets most of its plastic, and letting
// many pieces take turns matters more than picking only the biggest.
static constexpr double GOOD_PURGE_START = 5.; // mm3
// Turns a loop's start by this share of its length each visit, which never comes back to the same spot.
static constexpr double GOLDEN_SHARE = 0.61803398875;

std::optional<SupportPurgeStart> support_purge_start(const std::vector<const ExtrusionEntity*>& pieces, size_t turn)
{
    std::vector<std::pair<size_t, double>> body;
    double biggest = 0.;
    for (size_t i = 0; i < pieces.size(); ++i)
        if (pieces[i]->role() == erSupportMaterial) {
            body.emplace_back(i, pieces[i]->total_volume());
            biggest = std::max(biggest, body.back().second);
        }
    // Only thin trunks on this layer: the bigger half of them takes turns.
    const double enough = std::min(GOOD_PURGE_START, biggest / 2.);
    body.erase(std::remove_if(body.begin(), body.end(), [enough](const auto& piece) { return piece.second < enough; }), body.end());
    if (body.empty())
        return std::nullopt;
    return SupportPurgeStart{body[turn % body.size()].first, turn / body.size()};
}

static void collect_support_body(const ExtrusionEntity& entity, std::vector<const ExtrusionEntity*>& lines)
{
    if (const auto* collection = dynamic_cast<const ExtrusionEntityCollection*>(&entity)) {
        for (const ExtrusionEntity* child : collection->entities)
            collect_support_body(*child, lines);
    } else if (entity.role() == erSupportMaterial)
        lines.push_back(&entity);
}

std::vector<const ExtrusionEntity*> support_body_lines(const ExtrusionEntityCollection& entities, size_t turn)
{
    std::vector<const ExtrusionEntity*> lines;
    const size_t count = entities.entities.size();
    for (size_t i = 0; i < count; ++i)
        collect_support_body(*entities.entities[(i + turn) % count], lines);
    return lines;
}

std::vector<SupportPost> support_posts(const std::vector<const ExtrusionEntity*>& lines, double gap)
{
    Polylines ways;
    for (const ExtrusionEntity* line : lines)
        ways.emplace_back(line->as_polyline());
    const ExPolygons         areas = union_ex(offset(ways, scaled<float>(gap / 2.)));
    std::vector<BoundingBox> boxes;
    for (const ExPolygon& area : areas)
        boxes.emplace_back(get_extents(area));

    std::vector<SupportPost> posts(areas.size());
    for (size_t i = 0; i < lines.size(); ++i)
        for (size_t area = 0; area < areas.size(); ++area)
            if (const Point start = ways[i].first_point(); boxes[area].contains(start) && areas[area].contains(start)) {
                posts[area].push_back(lines[i]);
                break;
            }
    return posts;
}

// On the Call of Duty covers fresh nozzles printed whole layers of posts with 6 to 11 mm3 in them, and posts broke. The
// Deadpool cover left its posts to the warm nozzle and they all stood (2026-12-19).
static constexpr double SMALLEST_PURGE_POST = 15.; // mm3 on the layer

static bool is_thick(const SupportPost& post)
{
    return std::accumulate(post.begin(), post.end(), 0., [](double sum, const ExtrusionEntity* line) { return sum + line->total_volume(); })
           >= SMALLEST_PURGE_POST;
}

std::vector<const ExtrusionEntity*> take_support_share(const std::vector<SupportPost>& posts, double wanted)
{
    std::vector<const ExtrusionEntity*> share;
    for (const SupportPost& post : posts) {
        // However little is wanted: this is the first thing the nozzle prints, before any infill it was given.
        if (!is_thick(post))
            continue;
        for (const ExtrusionEntity* line : post) {
            if (wanted <= 0.)
                return share;
            share.push_back(line);
            wanted -= line->total_volume();
        }
    }
    return share;
}

std::vector<SupportPost> support_posts(const PrintObject& object, const SupportLayer& layer)
{
    static constexpr double TREE_POST_GAP = 1.; // mm, a trunk's own lines touch
    const PrintObjectConfig& config = object.config();
    const double gap = is_tree(config.support_type.value) ? TREE_POST_GAP : config.support_base_pattern_spacing.value + TREE_POST_GAP;
    return support_posts(support_body_lines(layer.support_fills, 0), gap);
}

size_t split_support_lines(ExtrusionEntityCollection& support, double piece_volume)
{
    // A hair more than asked for, so that rounding can't leave a piece just short of a prime.
    const double         smallest = std::max(piece_volume, SMALLEST_PURGE_POST) * 1.001;
    size_t               cut      = 0;
    ExtrusionEntitiesPtr lines;
    lines.reserve(support.entities.size());
    for (ExtrusionEntity* entity : support.entities) {
        if (auto* collection = dynamic_cast<ExtrusionEntityCollection*>(entity)) {
            cut += split_support_lines(*collection, piece_volume);
            lines.push_back(entity);
            continue;
        }
        // Lines with arcs fitted to them are left alone, cutting would flatten the arcs.
        const auto*  path   = typeid(*entity) == typeid(ExtrusionPath) ? static_cast<const ExtrusionPath*>(entity) : nullptr;
        const size_t pieces = path != nullptr && path->role() == erSupportMaterial && path->polyline.fitting_result.empty() ?
                                  size_t(path->total_volume() / smallest) : 0;
        if (pieces < 2) {
            lines.push_back(entity);
            continue;
        }
        static constexpr double ROUNDING = 0.001; // mm, keeps a last crumb from being cut off
        const double length = unscaled<double>(path->length()) / double(pieces) + ROUNDING;
        for (const Polyline& piece : cut_into_lengths(path->polyline.to_polyline(), length)) {
            auto* part     = new ExtrusionPath(*path);
            part->polyline = Polyline3(piece);
            lines.push_back(part);
        }
        delete entity;
        ++cut;
    }
    support.entities = std::move(lines);
    return cut;
}

static double visit_share(size_t visit) { return std::fmod(double(visit) * GOLDEN_SHARE, 1.); }

Polyline trunk_purge_start(const Polyline& line, double width, size_t visit)
{
    // tree_supports_generate_paths() makes the anchor 6 lines long.
    const double reach = scaled<double>(width) * 8.;
    if (line.size() < 4 || line.length() < 2. * reach)
        return line;

    // Where the way around begins: the spot near the start of the line that its end comes back to.
    const Point end     = line.last_point();
    size_t      first   = 0;
    double      nearest = std::numeric_limits<double>::max();
    double      gone    = 0.;
    for (size_t i = 0; i + 1 < line.size() && gone <= reach; ++i) {
        if (const double distance = line.points[i].distance_to(end); distance < nearest) {
            nearest = distance;
            first   = i;
        }
        gone += line.points[i].distance_to(line.points[i + 1]);
    }
    if (nearest > scaled<double>(width))
        return line;

    const Points around(line.points.begin() + first, line.points.end());
    double       left = Polyline(around).length() * visit_share(visit);
    for (size_t i = 1; i < around.size(); ++i) {
        const double length = around[i - 1].distance_to(around[i]);
        if (length < left) {
            left -= length;
            continue;
        }
        const Vec2d step  = (around[i] - around[i - 1]).cast<double>() * (length > 0. ? left / length : 0.);
        const Point start = around[i - 1] + Point(step.cast<coord_t>());
        Polyline    moved;
        moved.points.push_back(start);
        moved.points.insert(moved.points.end(), around.begin() + i, around.end());
        moved.points.insert(moved.points.end(), around.begin(), around.begin() + i);
        moved.points.push_back(start);
        moved.remove_duplicate_points();
        return moved;
    }
    return line;
}

Point loop_purge_start(const ExtrusionLoop& loop, size_t visit)
{
    double left = loop.length() * visit_share(visit);
    for (const ExtrusionPath& path : loop.paths) {
        const Points points = path.polyline.to_polyline().points;
        for (size_t i = 1; i < points.size(); ++i) {
            const Vec2d  line   = (points[i] - points[i - 1]).cast<double>();
            const double length = line.norm();
            if (length >= left && length > 0.)
                return points[i - 1] + Point((line * (left / length)).cast<coord_t>());
            left -= length;
        }
    }
    return loop.first_point();
}

DynamicPrintConfig purge_block_settings(int extruder)
{
    DynamicPrintConfig settings;
    const int filament = std::max(extruder, 0) + 1;
    for (const char* key : {"extruder", "outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id",
                            "internal_solid_filament_id", "top_surface_filament_id", "bottom_surface_filament_id"})
        settings.set_key_value(key, new ConfigOptionInt(filament));
    // Nothing on it is seen: purges may go everywhere in it.
    settings.set_key_value("flush_into_infill", new ConfigOptionBool(true));
    settings.set_key_value("flush_into_infill_depth", new ConfigOptionFloat(0.));
    settings.set_key_value("purge_zone", new ConfigOptionBool(true));
    settings.set_key_value("sparse_infill_density", new ConfigOptionPercent(PURGE_BLOCK_LIGHT_DENSITY * 100.));
    // purge_block_side() leaves room for two.
    settings.set_key_value("wall_loops", new ConfigOptionInt(2));
    settings.set_key_value("bottom_shell_layers", new ConfigOptionInt(0));
    settings.set_key_value("top_shell_layers", new ConfigOptionInt(0));
    settings.set_key_value("enable_support", new ConfigOptionBool(false));
    return settings;
}

std::optional<Vec2d> purge_block_spot(const BoundingBoxf& plate, const BoundingBoxf& parts, const std::vector<BoundingBoxf>& taken,
                                      double side, double gap)
{
    const double half = side / 2.;
    auto fits = [&](const Vec2d& centre) {
        const BoundingBoxf block(centre - Vec2d(half, half), centre + Vec2d(half, half));
        if (block.min.x() < plate.min.x() || block.min.y() < plate.min.y() || block.max.x() > plate.max.x() || block.max.y() > plate.max.y())
            return false;
        for (BoundingBoxf other : taken) {
            other.offset(gap - EPSILON);
            if (other.overlap(block))
                return false;
        }
        return true;
    };

    // Right beside the parts keeps the travels short. Each side is tried from its middle outwards.
    const Vec2d  middle  = parts.center();
    const double right   = parts.max.x() + gap + half;
    const double left    = parts.min.x() - gap - half;
    const double back    = parts.max.y() + gap + half;
    const double front   = parts.min.y() - gap - half;
    const double along_x = parts.size().x() / 2. + half;
    const double along_y = parts.size().y() / 2. + half;
    const double reach   = std::max(along_x, along_y);
    for (double slide = 0.; slide <= reach + EPSILON; slide += PURGE_BLOCK_SEARCH_STEP)
        for (const double sign : {1., -1.}) {
            const double shift = sign * slide;
            const Vec2d candidates[] = {{right, middle.y() + shift}, {left, middle.y() + shift}, {middle.x() + shift, back},
                                        {middle.x() + shift, front}};
            for (const Vec2d& candidate : candidates)
                if (fits(candidate))
                    return candidate;
            if (slide == 0.)
                break; // +0 and -0 are the same spot
        }

    // Parts packed against every side: anywhere free, nearest first.
    std::optional<Vec2d> nearest;
    for (double x = plate.min.x() + half; x <= plate.max.x() - half + EPSILON; x += PURGE_BLOCK_SEARCH_STEP)
        for (double y = plate.min.y() + half; y <= plate.max.y() - half + EPSILON; y += PURGE_BLOCK_SEARCH_STEP)
            if (const Vec2d here(x, y); fits(here) && (!nearest || (here - middle).squaredNorm() < (*nearest - middle).squaredNorm()))
                nearest = here;
    return nearest;
}

// Each of the three flush settings works by itself. Only the infill one used to count here, and a Deadpool cover set to
// flush into its support went out with all 3,303 nozzle changes starting on its walls (2026-12-19).
static bool support_takes_purges(const PrintObject& object)
{
    // Support in a filament of its own is never printed by the nozzle that was just changed to.
    return object.config().flush_into_support.value && object.has_support() && object.config().support_filament.value == 0;
}

static bool takes_purges(const PrintObject& object)
{
    return object.config().flush_into_infill.value || object.config().flush_into_objects.value || support_takes_purges(object);
}

// A nozzle that sat idle comes in short of plastic. With several filaments to a nozzle the printer's change code flushes a
// filament it loads, but a head that kept its filament gets nothing.
class IdleNozzles
{
public:
    IdleNozzles(const PrintConfig& config, unsigned int first_filament)
        : m_config(config), m_shared(config.single_extruder_multi_material.value && config.nozzle_diameter.size() > 1)
    {
        m_loaded[head_of(first_filament)] = first_filament;
    }

    // Tells whether the swap needs a prime. Has to be asked for every swap, in print order.
    bool needs_prime(unsigned int from, unsigned int to)
    {
        const auto loaded   = m_loaded.find(head_of(to));
        const bool unloaded = loaded == m_loaded.end() || loaded->second == to;
        const bool idle     = !m_shared || (head_of(from) != head_of(to) && unloaded);
        m_loaded[head_of(to)] = to;
        return idle;
    }

private:
    int head_of(unsigned int filament) const { return m_config.filament_map.values.empty() ? 1 : m_config.filament_map.get_at(filament); }

    const PrintConfig&          m_config;
    bool                        m_shared;
    std::map<int, unsigned int> m_loaded;
};

// Adds up the swaps of a print with no tower, and what a purge block has to hold for the short ones.
class SwapTally
{
public:
    void swap(bool needs_prime, bool is_short)
    {
        ++m_swaps_here;
        m_plan.swaps += needs_prime;
        m_plan.short_swaps += is_short;
        m_short_here |= is_short;
    }

    void end_layer(const LayerTools& layer)
    {
        for (const unsigned int extruder : layer.extruders)
            ++m_layers_printed_by[extruder];
        if (m_short_here) {
            m_short_layers.push_back(layer.print_z);
            m_plan.height                = std::max(m_plan.height, layer.print_z);
            m_plan.most_swaps_on_a_layer = std::max(m_plan.most_swaps_on_a_layer, m_swaps_here);
        }
        m_swaps_here = 0;
        m_short_here = false;
    }

    double first_short_z() const { return m_short_layers.empty() ? -1. : m_short_layers.front(); }

    PurgeBlockPlan plan(double layer_height) const
    {
        PurgeBlockPlan plan = m_plan;
        if (plan.short_swaps > 0) {
            // One layer on top, so the last of those swaps lands inside the block rather than on its top face.
            plan.height += layer_height;
            plan.short_heights = purge_block_heights(m_short_layers, layer_height);
            const auto busiest = std::max_element(m_layers_printed_by.begin(), m_layers_printed_by.end(),
                                                  [](const auto& a, const auto& b) { return a.second < b.second; });
            plan.busiest_extruder = busiest == m_layers_printed_by.end() ? -1 : int(busiest->first);
        }
        return plan;
    }

private:
    PurgeBlockPlan                 m_plan;
    size_t                         m_swaps_here{0};
    bool                           m_short_here{false};
    std::vector<double>            m_short_layers;
    std::map<unsigned int, size_t> m_layers_printed_by;
};

// The layer has support to prime in, but only posts that are too thin for it.
static bool support_is_too_thin(const Print& print, const LayerTools& layer_tools)
{
    bool found = false;
    for (const PrintObject* object : print.objects()) {
        const SupportLayer* layer = support_takes_purges(*object) ? object->get_support_layer_at_printz(layer_tools.print_z, EPSILON) : nullptr;
        if (layer == nullptr)
            continue;
        const std::vector<SupportPost> posts = support_posts(*object, *layer);
        if (std::any_of(posts.begin(), posts.end(), is_thick))
            return false;
        found |= !posts.empty();
    }
    return found;
}

// A nozzle that prints support of its own primes in that, support comes before the part. Only sure when each part on the
// layer has some, whichever the nozzle goes to first, and none of it is thin.
static bool starts_on_its_own_support(const Print& print, const LayerTools& layer_tools, unsigned int extruder, double wanted)
{
    bool found = false;
    for (const PrintObject* object : print.objects()) {
        const SupportLayer* support = object->get_support_layer_at_printz(layer_tools.print_z, EPSILON);
        if (support == nullptr && object->get_layer_at_printz(layer_tools.print_z, EPSILON) == nullptr)
            continue;
        if (support == nullptr || object->config().support_filament.value != int(extruder) + 1)
            return false;
        const std::vector<SupportPost> posts = support_posts(*object, *support);
        double volume = 0.;
        for (const SupportPost& post : posts)
            for (const ExtrusionEntity* line : post)
                volume += line->total_volume();
        if (volume < wanted || !std::all_of(posts.begin(), posts.end(), is_thick))
            return false;
        found = true;
    }
    return found;
}

bool Print::has_infill_purge() const
{
    if (m_config.belt_printer.value || m_config.enable_prime_tower.value || m_config.spiral_mode.value
        || m_config.print_sequence == PrintSequence::ByObject || m_config.filament_diameter.values.size() < 2)
        return false;
    // With a nozzle per filament every change needs a prime. Planned even with nowhere to put it, for the warning.
    if (!m_config.single_extruder_multi_material.value)
        return true;
    return std::any_of(m_objects.begin(), m_objects.end(), [](const PrintObject* object) { return takes_purges(*object); });
}

void Print::_forget_purge_areas()
{
    for (PrintObject* object : m_objects)
        for (Layer* layer : object->layers()) {
            layer->purge_area.clear();
            layer->purge_zone_area.clear();
            layer->has_purge_area = false;
        }
}

void Print::_plan_infill_purge()
{
    m_wipe_tower_data.clear();

    for (PrintObject* object : m_objects) {
        if (!object->config().flush_into_infill.value || object->layers().empty())
            continue;
        std::vector<PurgeLayer> depth_layers;
        depth_layers.reserve(object->layers().size());
        for (const Layer* layer : object->layers())
            depth_layers.push_back({layer->bottom_z(), layer->print_z, layer->lslices});
        const std::vector<ExPolygons> areas = purge_areas(depth_layers, object->config().flush_into_infill_depth.value);
        for (size_t i = 0; i < object->layers().size(); ++i) {
            Layer* layer = object->layers()[i];
            ExPolygons zones;
            double     zone_inset = 0.;
            for (const LayerRegion* region : layer->regions())
                if (region->region().config().purge_zone.value) {
                    append(zones, to_expolygons(region->slices.surfaces));
                    zone_inset = std::max(zone_inset, region->flow(frSolidInfill).width() / 2.);
                }
            const LayerPurgeArea area = layer_purge_area(areas[i], zones, zone_inset);
            for (LayerRegion* region : layer->regions()) {
                if (split_infill_at(region->fills, area.sparse, m_config.prime_volume.value) > 0)
                    m_infill_cut_for_purge = true;
                if (split_infill_at(region->fills, area.solid, m_config.prime_volume.value, erSolidInfill) > 0)
                    m_infill_cut_for_purge = true;
            }
            layer->purge_area      = offset_ex(area.sparse, scaled<float>(PURGE_AREA_TOLERANCE));
            layer->purge_zone_area = offset_ex(area.solid, scaled<float>(PURGE_AREA_TOLERANCE));
            layer->has_purge_area  = true;
        }
        this->throw_if_canceled();
    }

    // No priming lines at the start: there is no tower to put them on.
    m_tool_ordering = ToolOrdering(*this, (unsigned int) -1, false);
    m_tool_ordering.sort_and_build_data(*this, (unsigned int) -1, false);
    if (m_tool_ordering.empty() || m_tool_ordering.last_extruder() == unsigned(-1))
        throw Slic3r::SlicingError(_u8L("The print is empty. The model is not printable with current print settings."));

    const float  prime_volume     = float(m_config.prime_volume.value);
    unsigned int current_extruder = m_tool_ordering.first_extruder();
    IdleNozzles  nozzles(m_config, current_extruder);
    SwapTally    tally;
    size_t       short_beside_thin_support = 0;
    for (LayerTools& layer_tools : m_tool_ordering.layer_tools()) {
        if (std::any_of(layer_tools.extruders.begin(), layer_tools.extruders.end(), [&](unsigned int extruder) { return extruder != current_extruder; }))
            this->_cut_support_for_purge(layer_tools.print_z);
        WipingExtrusions& wiping = layer_tools.wiping_extrusions();
        // Only the nozzle that goes on without a change is warm. In another order it comes back as cold as the rest.
        wiping.set_warm_extruder(!layer_tools.extruders.empty() && layer_tools.extruders.front() == current_extruder ? int(current_extruder) : -1);
        std::optional<bool> thin_support;
        for (const unsigned int extruder : layer_tools.extruders) {
            if (extruder == current_extruder)
                continue;
            const float left        = wiping.mark_wiping_extrusions(*this, current_extruder, extruder, prime_volume);
            const bool  needs_prime = nozzles.needs_prime(current_extruder, extruder);
            // Half of it short is a nozzle that starts on the part still unprimed.
            const bool is_short = needs_prime && left > prime_volume / 2.f && !starts_on_its_own_support(*this, layer_tools, extruder, prime_volume / 2.);
            tally.swap(needs_prime, is_short);
            if (is_short) {
                if (!thin_support)
                    thin_support = support_is_too_thin(*this, layer_tools);
                short_beside_thin_support += *thin_support;
            }
            current_extruder = extruder;
        }
        tally.end_layer(layer_tools);
        wiping.ensure_perimeters_infills_order(*this);
        this->throw_if_canceled();
    }
    m_purge_block_plan = tally.plan(m_default_object_config.layer_height.value);

    BOOST_LOG_TRIVIAL(info) << "Infill purge: " << m_purge_block_plan.swaps << " nozzle swaps, " << m_purge_block_plan.short_swaps
                            << " without enough room to prime";
    this->_warn_unprimed_swaps(tally.first_short_z(), short_beside_thin_support * 2 > m_purge_block_plan.short_swaps);
}

void Print::_cut_support_for_purge(double print_z)
{
    for (PrintObject* object : m_objects)
        if (support_takes_purges(*object))
            if (SupportLayer* layer = object->get_support_layer_at_printz(print_z, EPSILON))
                if (split_support_lines(layer->support_fills, m_config.prime_volume.value) > 0)
                    m_support_cut_for_purge = true;
}

void Print::_warn_unprimed_swaps(double first_short_z, bool support_too_thin)
{
    if (m_purge_block_plan.short_swaps == 0)
        return;
    const bool        honeycomb_walls = m_default_object_config.support_base_pattern.value == smpHoneycombWalls && !is_tree(m_default_object_config.support_type.value);
    const std::string advice = support_too_thin && honeycomb_walls ?
        _u8L("The supports are too thin to prime in. Add a purge block, or turn the prime tower on.") : support_too_thin ?
        _u8L("The supports are too thin to prime in. Use normal supports with Honeycomb walls, add a purge block, or turn the prime tower on.") :
        _u8L("Flush into the support or the infill, add a purge block for them, or turn the prime tower on.");
    this->active_step_add_warning(
        PrintStateBase::WarningLevel::NON_CRITICAL,
        Slic3r::format(_u8L("%1% of %2% nozzle changes have too little room to prime, the first at height %3%. Those "
                            "nozzles start on the part unprimed."),
                       m_purge_block_plan.short_swaps, m_purge_block_plan.swaps, Slic3r::float_to_string_decimal_point(first_short_z, 2)) + " " + advice,
        PrintStateBase::SlicingPurgeHasNoRoom);
}

// False with a tower, and where the printer's change code fills every filament it brings in.
static bool may_swap_unprimed(const PrintConfig& config)
{
    return !config.belt_printer.value && !config.enable_prime_tower.value && !config.spiral_mode.value && config.filament_diameter.size() > 1
           && (!config.single_extruder_multi_material.value || config.nozzle_diameter.size() > 1);
}

void Print::_count_unprimed_swaps()
{
    if (!may_swap_unprimed(m_config))
        return;
    unsigned int current_extruder = m_tool_ordering.first_extruder();
    IdleNozzles  nozzles(m_config, current_extruder);
    SwapTally    tally;
    for (const LayerTools& layer_tools : m_tool_ordering.layer_tools()) {
        for (const unsigned int extruder : layer_tools.extruders)
            if (extruder != current_extruder) {
                const bool needs_prime = nozzles.needs_prime(current_extruder, extruder);
                tally.swap(needs_prime, needs_prime && !starts_on_its_own_support(*this, layer_tools, extruder, m_config.prime_volume.value / 2.));
                current_extruder = extruder;
            }
        tally.end_layer(layer_tools);
    }
    m_purge_block_plan = tally.plan(m_default_object_config.layer_height.value);
    this->_warn_unprimed_swaps(tally.first_short_z(), false);
}

void Print::_count_unprimed_swaps_by_object(const std::vector<const PrintInstance*>& instances)
{
    m_purge_block_plan = PurgeBlockPlan();
    if (!may_swap_unprimed(m_config))
        return;
    // In the order and with the tool orders that GCode::_do_export() prints them.
    const PrintObject*         planned = nullptr;
    ToolOrdering               ordering;
    unsigned int               last_extruder = (unsigned int) -1;
    std::optional<IdleNozzles> nozzles;
    size_t                     swaps = 0;
    for (const PrintInstance* instance : instances) {
        const PrintObject* object = instance->print_object;
        if (object != planned || ordering.first_extruder() != last_extruder) {
            if (const auto dynamic = m_sequential_dynamic_orderings.find(object); dynamic != m_sequential_dynamic_orderings.end())
                ordering = dynamic->second;
            else {
                ordering = ToolOrdering(*object, last_extruder);
                ordering.sort_and_build_data(*object, last_extruder);
            }
            planned = object;
        }
        if (ordering.first_extruder() == (unsigned int) -1)
            continue;
        if (!nozzles) {
            last_extruder = ordering.first_extruder();
            nozzles.emplace(m_config, last_extruder);
        }
        for (const LayerTools& layer_tools : ordering.layer_tools())
            for (const unsigned int extruder : layer_tools.extruders)
                if (extruder != last_extruder) {
                    swaps += nozzles->needs_prime(last_extruder, extruder);
                    last_extruder = extruder;
                }
        this->throw_if_canceled();
    }
    if (swaps == 0)
        return;
    // No height and no layers: a purge block can't help here.
    m_purge_block_plan.short_swaps = m_purge_block_plan.swaps = swaps;
    this->active_step_add_warning(
        PrintStateBase::WarningLevel::NON_CRITICAL,
        Slic3r::format(_u8L("%1% nozzle changes have too little room to prime, because the parts are printed one after the other. "
                            "Those nozzles start on the part unprimed. Print by layer to give them room."), swaps));
}

} // namespace Slic3r
