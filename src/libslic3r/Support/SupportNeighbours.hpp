// Maelstrom: tree supports that stay off the parts next to them.
//
// Trees are made as if their part was alone on the bed, and lean out as far as they like. On a full bed they end up in the
// next part, or in its trees. Print::process() makes the trees of such parts a second time, each on its own side of a line
// halfway between the two parts. Everything else keeps the supports it always got.
#pragma once

#include "../BoundingBox.hpp"
#include "../ObjectID.hpp"
#include "../Polygon.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace Slic3r {

class Layer;
class PrintObject;

// What two parts have to keep out of, each the half of the bed that belongs to the other one. Both stay `gap` away from
// the line halfway between them, or less where the parts stand closer than that. Nothing when the outlines, which have to
// be convex, touch or overlap: no straight line fits between them.
std::optional<std::pair<Polygon, Polygon>> split_between(const Polygon &outline_a, const Polygon &outline_b, coord_t gap);

// What is left of the bed. An excluded area can cut it in pieces, then it is the largest one.
Polygon own_side_of_bed(const Polygon &bed, const Polygons &keep_out);

// Where the parts stood when the supports of one of them were compared with its neighbours'.
struct SupportArrangement
{
    struct Part
    {
        ObjectID id;
        size_t   supports_made; // timestamp of the support step
        Points   places;
        bool operator==(const Part &rhs) const { return id == rhs.id && supports_made == rhs.supports_made && places == rhs.places; }
    };
    // Around the part and the supports it would get alone, in object coordinates.
    BoundingBox       reach;
    // This one and those it can reach.
    std::vector<Part> parts;
    // A warning about the arrangement hangs on the support step.
    bool              warned{ false };
};

// Works on the finished supports of all objects, while the support step of those that were just made is still open.
class SupportNeighbours
{
public:
    // supports_change is called when supports of an earlier slicing are about to be replaced.
    SupportNeighbours(const std::vector<PrintObject*> &objects, std::function<void()> supports_change);

    // Makes supports again where they run into a neighbour, and warns where that did not help.
    // Returns the objects that had finished their supports in an earlier slicing and got new ones.
    std::set<const PrintObject*> keep_apart();

    // Notes the arrangement on the objects it matters to. To be called when all support steps are done.
    void remember() const;

private:
    // One layer of a part or of its supports.
    struct Slab
    {
        double       bottom, top;
        BoundingBox  box;
        const Layer *layer;
        bool         is_support;
        ExPolygons   area() const;
        // Of a support, without the pieces that got no lines.
        ExPolygons   printed() const;
    };
    struct Stack : std::vector<Slab>
    {
        double tallest{ 0. };
        void   add(const Layer &layer, const BoundingBox &box, bool is_support);
        // Calls visitor(index) for every slab that has something between the two heights.
        template<typename Visitor> void between(double low, double high, Visitor visitor) const;
    };

    // How well a set of supports does its job, to compare two of them.
    struct Hold
    {
        std::vector<ExPolygons> contacts; // what is held of each object layer
        double                  floating{ 0. }; // area of the pieces that start in the air
    };

    // An object with layers of its own, and all the places they get printed at.
    struct Part
    {
        PrintObject  *object;
        Points        places;
        Stack         layers, supports;
        BoundingBox   box;   // with the supports it has now
        BoundingBox   reach; // with the supports it gets alone
        Polygon       outline;
        Polygons      keep_out;
        std::optional<Hold> alone;
        // Nothing around it changed since its supports were compared.
        bool          settled{ false };
        bool          warned{ false };

        bool is_open() const;
        bool can_yield() const;
        void read_supports();
        const Polygon& convex_outline();
    };

    struct Clash
    {
        size_t part_a, place_a, part_b, place_b;
        bool operator<(const Clash &rhs) const
            { return std::tie(part_a, place_a, part_b, place_b) < std::tie(rhs.part_a, rhs.place_a, rhs.part_b, rhs.place_b); }
    };

    std::vector<SupportArrangement::Part> parts_around(const Part &part) const;
    void                reopen(Part &part);
    void                reopen_outdated();
    bool                run_into_each_other(const Part &a, const Part &b, const Point &shift) const;
    std::vector<Clash>  find_clashes() const;
    bool                split(const Clash &clash);
    // Makes the supports fit the clashes in m_apart. Returns the parts that got new ones.
    std::set<size_t>    refit();
    Hold                measure(const Part &part) const;
    bool                holds_as_well(const Part &part) const;
    void                warn(const Clash &clash);

    std::function<void()>        m_supports_change;
    std::vector<Part>            m_parts; // those that are printed at all
    // Clashes solved with a line between the parts, and what the two have to keep out of.
    std::map<Clash, std::pair<Polygon, Polygon>> m_apart;
    std::set<Clash>              m_unsolved;
    std::set<const PrintObject*> m_reopened;
};

} // namespace Slic3r
