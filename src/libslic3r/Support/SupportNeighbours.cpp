#include "SupportNeighbours.hpp"

#include "../ClipperUtils.hpp"
#include "../Geometry/ConvexHull.hpp"
#include "../I18N.hpp"
#include "../Layer.hpp"
#include "../Print.hpp"
#include "../format.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

#include <boost/log/trivial.hpp>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

// Mark string for localization and translate.
#define L(s) Slic3r::I18N::translate(s)

namespace Slic3r {

namespace {

// The area of a tree is drawn a bit wider than its lines get. Two that share less than half a line at most touch, and
// covers that were always printed like that have to come out the same.
constexpr double TOUCHING     = 0.25; // mm
// The feet of two trees may share about a line on the bed. They fuse there, and lie flat under everything else.
constexpr double FUSED_FEET   = 0.5;  // mm
constexpr double GAP_TO_LINE  = 0.3;  // mm
// How far a keep-out goes on behind the line and to its sides. Larger than any reach of a tree, and small enough for
// Clipper to stay with its fast arithmetic.
constexpr double KEEP_OUT_SIZE = 500.; // mm
// Trees made on one side of a line can run into a third part, which gets a line of its own then.
constexpr int    MAX_ROUNDS   = 4;

// What the supports may lose when they are made again. Tips land a bit different every time, so the area is never the same.
constexpr double KEPT_CONTACT = 0.9;  // share of the area
constexpr double NEARBY       = 1.;   // mm, plastic held this close by still prints fine
constexpr double MAX_BARE     = 1.;   // mm2 that had support and have none nearby any more
constexpr double MAX_FLOATING = 0.5;  // mm2
constexpr double FILLED_FOOT  = 0.5;  // share of the plastic a foot should get
constexpr double STEP_OUT     = 0.2;  // mm a piece of support can lie beside the one below it

BoundingBox moved(const BoundingBox &box, const Point &shift) { return BoundingBox(box.min + shift, box.max + shift); }

bool overlap(const BoundingBox &a, const BoundingBox &b) { return a.defined && b.defined && a.overlap(b); }

double area_mm2(const ExPolygons &area) { return Slic3r::area(area) * SCALING_FACTOR * SCALING_FACTOR; }

} // namespace

std::optional<std::pair<Polygon, Polygon>> split_between(const Polygon &outline_a, const Polygon &outline_b, coord_t gap)
{
    if (outline_a.size() < 3 || outline_b.size() < 3 || ! intersection(Polygons{ outline_a }, Polygons{ outline_b }).empty())
        return {};

    // The closest points of two convex outlines include a corner of at least one of them.
    double nearest = std::numeric_limits<double>::max();
    Point  on_a, on_b;
    auto   try_corners = [&nearest](const Polygon &corners, const Polygon &sides, Point &corner_out, Point &side_out) {
        for (const Line &side : sides.lines())
            for (const Point &corner : corners.points) {
                Point        on_side;
                const double distance = side.distance_to_squared(corner, &on_side);
                if (distance < nearest) {
                    nearest    = distance;
                    corner_out = corner;
                    side_out   = on_side;
                }
            }
    };
    try_corners(outline_a, outline_b, on_a, on_b);
    try_corners(outline_b, outline_a, on_b, on_a);
    const double distance = std::sqrt(nearest);
    if (distance < SCALED_EPSILON)
        return {};

    const Vec2d  middle = 0.5 * (on_a.cast<double>() + on_b.cast<double>());
    const Vec2d  to_b   = (on_b - on_a).cast<double>() / distance;
    const Vec2d  along(-to_b.y(), to_b.x());
    // Never into the part itself, its edges need support too.
    const double from_line = std::min(double(gap), 0.25 * distance);
    const double size      = scaled<double>(KEEP_OUT_SIZE);
    auto half = [&](const Vec2d &away) {
        const Vec2d start = middle - from_line * away;
        Polygon out;
        for (const Vec2d &corner : { Vec2d(start - size * along), Vec2d(start + size * along),
                                     Vec2d(start + size * along + size * away), Vec2d(start - size * along + size * away) })
            out.points.emplace_back(corner.cast<coord_t>());
        out.make_counter_clockwise();
        return out;
    };
    return std::make_pair(half(to_b), half(-to_b));
}

Polygon own_side_of_bed(const Polygon &bed, const Polygons &keep_out)
{
    Polygon largest;
    for (Polygon &piece : diff(Polygons{ bed }, keep_out))
        if (piece.area() > largest.area())
            largest = std::move(piece);
    return largest;
}

ExPolygons SupportNeighbours::Slab::area() const
{
    return is_support ? static_cast<const SupportLayer*>(layer)->covered_area() : layer->lslices;
}

ExPolygons SupportNeighbours::Slab::printed() const
{
    ExPolygons       pieces = this->area();
    const ExPolygons lines  = union_ex(static_cast<const SupportLayer*>(layer)->support_fills.polygons_covered_by_width());
    // Trunks are hollow, but what stands on the bed is filled.
    const double     share  = bottom < EPSILON ? FILLED_FOOT * 0.01 * layer->object()->config().raft_first_layer_density.value : 0.;
    pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [&lines, share](const ExPolygon &piece) {
        return Slic3r::area(intersection_ex(ExPolygons{ piece }, lines)) <= share * piece.area();
    }), pieces.end());
    return pieces;
}

void SupportNeighbours::Stack::add(const Layer &layer, const BoundingBox &box, bool is_support)
{
    // Trees leave layers they have nothing on, without a height.
    if (! box.defined || layer.height < EPSILON)
        return;
    this->push_back({ layer.bottom_z(), layer.print_z, box, &layer, is_support });
    tallest = std::max(tallest, layer.height);
}

template<typename Visitor> void SupportNeighbours::Stack::between(double low, double high, Visitor visitor) const
{
    // Only the tops are in order, contact layers can start below the layer before them.
    auto it = std::upper_bound(this->begin(), this->end(), low + EPSILON, [](double z, const Slab &slab) { return z < slab.top; });
    for (; it != this->end() && it->top - tallest < high; ++ it)
        if (it->bottom < high - EPSILON)
            visitor(size_t(it - this->begin()));
}

bool SupportNeighbours::Part::is_open() const { return object->is_step_started_unguarded(posSupportMaterial); }

bool SupportNeighbours::Part::can_yield() const
{
    return ! settled && ! supports.empty() && object->config().enable_support.value && is_tree(object->config().support_type.value);
}

void SupportNeighbours::Part::read_supports()
{
    supports = {};
    box      = BoundingBox();
    for (const SupportLayer *layer : object->support_layers())
        supports.add(*layer, layer->covered_box(), true);
    std::stable_sort(supports.begin(), supports.end(), [](const Slab &a, const Slab &b) { return a.top < b.top; });
    for (const Stack *stack : { &layers, &supports })
        for (const Slab &slab : *stack)
            box.merge(slab.box);
    if (keep_out.empty())
        reach = box;
}

const Polygon& SupportNeighbours::Part::convex_outline()
{
    if (outline.empty()) {
        Points corners;
        for (const Slab &slab : layers)
            append(corners, Geometry::convex_hull(slab.layer->lslices).points);
        outline = Geometry::convex_hull(std::move(corners));
    }
    return outline;
}

SupportNeighbours::SupportNeighbours(const std::vector<PrintObject*> &objects, std::function<void()> supports_change)
    : m_supports_change(std::move(supports_change))
{
    const bool any_supports = std::any_of(objects.begin(), objects.end(), [](const PrintObject *object) { return ! object->support_layers().empty(); });
    size_t places = 0;
    for (const PrintObject *object : objects)
        places += object->instances().size();
    if (! any_supports || places < 2)
        return;

    std::map<const PrintObject*, size_t> index;
    for (PrintObject *object : objects)
        if (object->get_shared_object() == nullptr) {
            index[object] = m_parts.size();
            m_parts.emplace_back();
            m_parts.back().object = object;
        }
    // The others take over the layers of one of these, so its trees have to fit where they stand too.
    for (const PrintObject *object : objects) {
        const PrintObject *owner = object->get_shared_object() == nullptr ? object : object->get_shared_object();
        for (const PrintInstance &instance : object->instances())
            m_parts[index.at(owner)].places.emplace_back(instance.shift);
    }
    tbb::parallel_for(size_t(0), m_parts.size(), [this](size_t idx) {
        Part &part = m_parts[idx];
        for (const Layer *layer : part.object->layers())
            part.layers.add(*layer, get_extents(layer->lslices), false);
        part.keep_out = part.object->support_keep_out();
        part.read_supports();
        if (part.object->m_support_arrangement)
            part.reach = part.object->m_support_arrangement->reach;
    });
}

std::vector<SupportArrangement::Part> SupportNeighbours::parts_around(const Part &part) const
{
    std::vector<SupportArrangement::Part> around;
    for (const Part &other : m_parts) {
        const bool near_by = &other == &part || std::any_of(part.places.begin(), part.places.end(), [&](const Point &place) {
            return std::any_of(other.places.begin(), other.places.end(), [&](const Point &other_place) {
                return overlap(moved(part.reach, place), moved(other.reach, other_place));
            });
        });
        if (near_by)
            around.push_back({ other.object->id(), other.object->step_state_with_timestamp(posSupportMaterial).timestamp, other.places });
    }
    return around;
}

void SupportNeighbours::reopen(Part &part)
{
    if (part.is_open())
        return;
    // The supports it has are simplified already, or fit to neighbours that are gone.
    m_reopened.insert(part.object);
    // Right now, slicing can be cancelled before it gets any further.
    m_supports_change();
    part.object->invalidate_steps_from_worker({ posSupportMaterial, posSimplifySupportPath, posDetectOverhangsForLift });
    part.object->generate_support_material(false);
    part.keep_out.clear();
    part.read_supports();
}

void SupportNeighbours::reopen_outdated()
{
    // New supports count as a change for the parts around, so one that moved can take a whole row with it.
    for (bool changed = true; changed;) {
        changed = false;
        for (Part &part : m_parts) {
            const std::shared_ptr<const SupportArrangement> compared = part.object->m_support_arrangement;
            if (! compared || parts_around(part) == compared->parts)
                continue;
            if (compared->warned || ! part.keep_out.empty())
                reopen(part);
            part.object->m_support_arrangement.reset();
            changed = true;
        }
    }
    for (Part &part : m_parts)
        part.settled = part.object->m_support_arrangement != nullptr;
}

bool SupportNeighbours::run_into_each_other(const Part &a, const Part &b, const Point &shift) const
{
    if (! overlap(a.box, moved(b.box, shift)))
        return false;
    auto meet = [this, &shift, &a, &b](const Stack &left, const Stack &right) {
        for (const Slab &slab : left) {
            bool       met = false;
            ExPolygons area;
            right.between(slab.bottom, slab.top, [&](size_t idx) {
                const Slab &other = right[idx];
                if (met || ! overlap(slab.box, moved(other.box, shift)))
                    return;
                if (area.empty())
                    area = slab.area();
                ExPolygons other_area = other.area();
                translate(other_area, shift);
                const ExPolygons common  = intersection_ex(area, other_area);
                const bool       feet    = slab.is_support && other.is_support && std::max(slab.bottom, other.bottom) < EPSILON;
                const double     allowed = feet ? FUSED_FEET : TOUCHING;
                met = ! common.empty() && ! offset_ex(common, -scaled<float>(0.5 * allowed)).empty();
                if (met) {
                    const Vec2d at = unscaled(Point(get_extents(common).center() + a.places.front()));
                    BOOST_LOG_TRIVIAL(info) << "Supports of " << a.object->model_object()->name << " and " << b.object->model_object()->name
                                            << " meet at x " << at.x() << " y " << at.y() << " z " << slab.top << ", " << area_mm2(common) << " mm2";
                }
            });
            if (met)
                return true;
        }
        m_parts.front().object->throw_if_canceled();
        return false;
    };
    return meet(a.supports, b.supports) || meet(a.supports, b.layers) || meet(a.layers, b.supports);
}

std::vector<SupportNeighbours::Clash> SupportNeighbours::find_clashes() const
{
    std::vector<Clash> pairs;
    for (size_t a = 0; a < m_parts.size(); ++ a)
        for (size_t b = a; b < m_parts.size(); ++ b)
            if (! (m_parts[a].settled && m_parts[b].settled))
                for (size_t place_a = 0; place_a < m_parts[a].places.size(); ++ place_a)
                    for (size_t place_b = a == b ? place_a + 1 : 0; place_b < m_parts[b].places.size(); ++ place_b)
                        pairs.push_back({ a, place_a, b, place_b });
    std::vector<char> clash(pairs.size(), 0);
    tbb::parallel_for(size_t(0), pairs.size(), [&](size_t idx) {
        const Clash &pair = pairs[idx];
        const Part  &a = m_parts[pair.part_a], &b = m_parts[pair.part_b];
        clash[idx] = run_into_each_other(a, b, b.places[pair.place_b] - a.places[pair.place_a]);
    });
    std::vector<Clash> clashes;
    for (size_t idx = 0; idx < pairs.size(); ++ idx)
        if (clash[idx])
            clashes.push_back(pairs[idx]);
    return clashes;
}

bool SupportNeighbours::split(const Clash &clash)
{
    Part &a = m_parts[clash.part_a], &b = m_parts[clash.part_b];
    if (! a.can_yield() && ! b.can_yield())
        return false;
    const Point shift     = b.places[clash.place_b] - a.places[clash.place_a];
    Polygon     outline_b = b.convex_outline();
    outline_b.translate(shift);
    auto sides = split_between(a.convex_outline(), outline_b, scaled<coord_t>(GAP_TO_LINE));
    if (! sides)
        return false;
    sides->second.translate(-shift);
    m_apart.emplace(clash, std::move(*sides));
    return true;
}

std::set<size_t> SupportNeighbours::refit()
{
    std::vector<Polygons> wanted(m_parts.size());
    for (const auto &[clash, sides] : m_apart) {
        wanted[clash.part_a].push_back(sides.first);
        wanted[clash.part_b].push_back(sides.second);
    }
    std::vector<size_t> redo;
    for (size_t idx = 0; idx < m_parts.size(); ++ idx) {
        Part &part = m_parts[idx];
        if (! part.can_yield())
            continue;
        Polygons keep_out = union_(wanted[idx]);
        if (keep_out == part.keep_out)
            continue;
        if (keep_out.empty()) {
            part.object->restore_supports();
            part.keep_out.clear();
            part.read_supports();
        } else {
            reopen(part);
            if (! part.alone)
                part.alone = measure(part);
            part.keep_out = std::move(keep_out);
            redo.push_back(idx);
        }
    }
    tbb::parallel_for(size_t(0), redo.size(), [this, &redo](size_t idx) {
        Part &part = m_parts[redo[idx]];
        part.object->make_supports_beside_neighbours(part.keep_out);
        part.read_supports();
    });
    return std::set<size_t>(redo.begin(), redo.end());
}

SupportNeighbours::Hold SupportNeighbours::measure(const Part &part) const
{
    const Stack       &supports = part.supports, &layers = part.layers;
    const SlicingParameters &slicing = part.object->slicing_parameters();
    std::vector<ExPolygons> areas(supports.size());
    tbb::parallel_for(size_t(0), supports.size(), [&](size_t idx) { areas[idx] = supports[idx].printed(); });

    struct Found
    {
        std::vector<std::pair<size_t, ExPolygons>> contacts;
        double floating{ 0. };
    };
    std::vector<Found> found(supports.size());
    tbb::parallel_for(size_t(0), supports.size(), [&](size_t idx) {
        part.object->throw_if_canceled();
        const Slab &slab = supports[idx];

        ExPolygons over;
        supports.between(slab.top, slab.top + supports.tallest, [&](size_t other) {
            if (supports[other].bottom < slab.top + EPSILON)
                append(over, areas[other]);
        });
        ExPolygons top = over.empty() ? areas[idx] : diff_ex(areas[idx], over);
        layers.between(slab.top, slab.top + slicing.gap_support_object + layers.tallest, [&](size_t layer) {
            // A layer that is about as high as the support stands beside it, not on it.
            if (top.empty() || layers[layer].bottom < slab.top - 0.5 * (layers[layer].top - layers[layer].bottom))
                return;
            ExPolygons contact = intersection_ex(top, layers[layer].layer->lslices);
            if (! contact.empty()) {
                top = diff_ex(top, layers[layer].layer->lslices);
                found[idx].contacts.emplace_back(layer, std::move(contact));
            }
        });

        if (slab.bottom < EPSILON)
            return;
        ExPolygons under;
        supports.between(slab.bottom - supports.tallest, slab.bottom + EPSILON, [&](size_t other) {
            if (other != idx && supports[other].bottom < slab.bottom - EPSILON)
                append(under, areas[other]);
        });
        layers.between(slab.bottom - slicing.gap_object_support - layers.tallest, slab.bottom + EPSILON,
            [&](size_t layer) { append(under, layers[layer].layer->lslices); });
        for (const ExPolygon &piece : areas[idx])
            if (intersection_ex(offset_ex(piece, scaled<float>(STEP_OUT)), under).empty())
                found[idx].floating += area_mm2({ piece });
    });

    Hold hold;
    hold.contacts.resize(layers.size());
    for (Found &one : found) {
        for (auto &[layer, contact] : one.contacts)
            append(hold.contacts[layer], std::move(contact));
        hold.floating += one.floating;
    }
    return hold;
}

bool SupportNeighbours::holds_as_well(const Part &part) const
{
    const Hold now = measure(part);
    const std::vector<ExPolygons> &before = part.alone->contacts, &after = now.contacts;
    double before_area = 0., after_area = 0., bare_area = 0.;
    for (size_t layer = 0; layer < before.size(); ++ layer) {
        before_area += area_mm2(union_ex(before[layer]));
        after_area  += area_mm2(union_ex(after[layer]));
        if (before[layer].empty())
            continue;
        // Supports have layers of their own, so a tip can end up a layer higher or lower.
        ExPolygons nearby;
        for (size_t other = layer == 0 ? 0 : layer - 1; other < std::min(layer + 2, after.size()); ++ other)
            append(nearby, after[other]);
        bare_area += area_mm2(diff_ex(before[layer], offset_ex(nearby, scaled<float>(NEARBY))));
    }
    const bool holds = after_area >= KEPT_CONTACT * before_area && bare_area <= MAX_BARE && now.floating <= part.alone->floating + MAX_FLOATING;
    BOOST_LOG_TRIVIAL(info) << "Supports of " << part.object->model_object()->name << " beside their neighbours " << (holds ? "hold" : "do not hold")
                            << ": contact " << before_area << " -> " << after_area << " mm2, bare " << bare_area
                            << " mm2, floating " << part.alone->floating << " -> " << now.floating << " mm2";
    return holds;
}

void SupportNeighbours::warn(const Clash &clash)
{
    Part &a = m_parts[clash.part_a], &b = m_parts[clash.part_b];
    // A warning needs the support step it belongs to open.
    Part &holder = a.settled || (b.is_open() && ! a.is_open()) ? b : a;
    reopen(holder);
    holder.warned = true;
    holder.object->active_step_add_warning(PrintStateBase::WarningLevel::NON_CRITICAL,
        Slic3r::format(L("%1% and %2% stand so close together that the supports of one run into the other part or its supports. "
                         "Move them further apart."), a.object->model_object()->name, b.object->model_object()->name));
}

std::set<const PrintObject*> SupportNeighbours::keep_apart()
{
    if (m_parts.empty())
        return {};
    reopen_outdated();

    std::vector<Clash> clashes;
    for (int round = 0;; ++ round) {
        clashes = find_clashes();
        bool any_new = false;
        for (const Clash &clash : clashes)
            if (m_unsolved.count(clash) == 0) {
                any_new = true;
                if (m_apart.erase(clash) != 0 || round >= MAX_ROUNDS || ! split(clash))
                    m_unsolved.insert(clash);
            }
        if (! any_new)
            break;
        // Whoever loses support gets its first supports back, and so does the neighbour if it made room for nobody else.
        for (bool lost = true; lost;) {
            lost = false;
            for (size_t idx : refit())
                if (! holds_as_well(m_parts[idx])) {
                    lost = true;
                    for (auto it = m_apart.begin(); it != m_apart.end();)
                        if (it->first.part_a == idx || it->first.part_b == idx) {
                            m_unsolved.insert(it->first);
                            it = m_apart.erase(it);
                        } else
                            ++ it;
                }
        }
    }
    for (const Clash &clash : clashes)
        warn(clash);
    return m_reopened;
}

void SupportNeighbours::remember() const
{
    std::set<size_t> compared;
    auto add = [&compared](const Clash &clash) { compared.insert(clash.part_a); compared.insert(clash.part_b); };
    for (const auto &[clash, sides] : m_apart)
        add(clash);
    for (const Clash &clash : m_unsolved)
        add(clash);
    for (size_t idx : compared) {
        const Part &part = m_parts[idx];
        if (! part.settled)
            part.object->m_support_arrangement = std::make_shared<const SupportArrangement>(SupportArrangement{ part.reach, parts_around(part), part.warned });
    }
}

} // namespace Slic3r
