#include "SpoolEdit.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>

namespace Slic3r::Fleet {

namespace {

// What a K2 answers to "reqMaterials", minus the ones nobody here could load.
const std::vector<SpoolType> CREALITY_TYPES = {
    {"Generic PLA", "PLA", "00001", "Generic", 190, 240, 0.04},
    {"Generic PLA-Silk", "PLA", "00002", "Generic", 190, 240, 0.04},
    {"Generic PLA-CF", "PLA-CF", "00006", "Generic", 190, 240, 0.05},
    {"Generic PETG", "PETG", "00003", "Generic", 220, 270, 0.04},
    {"Generic PETG-CF", "PETG-CF", "00014", "Generic", 240, 260, 0.06},
    {"Generic ABS", "ABS", "00004", "Generic", 240, 280, 0.06},
    {"Generic ASA", "ASA", "00007", "Generic", 240, 280, 0.04},
    {"Generic TPU", "TPU", "00005", "Generic", 210, 240, 0.3},
    {"Generic PA", "PA", "00008", "Generic", 240, 260, 0.058},
    {"Hyper PLA", "PLA", "01001", "Creality", 190, 240, 0.04},
    {"Hyper PETG", "PETG", "06002", "Creality", 220, 270, 0.05},
    {"Hyper ABS", "ABS", "03001", "Creality", 240, 280, 0.03},
};

// Ids from resources/printers/bambu_filament_ids.json, temperatures from the BBL profiles.
const std::vector<SpoolType> BAMBU_TYPES = {
    {"Generic PLA", "PLA", "GFL99", "Generic", 190, 240},
    {"Generic PLA Silk", "PLA", "GFL96", "Generic", 190, 240},
    {"Generic PLA High Speed", "PLA", "GFL95", "Generic", 190, 240},
    {"Generic PLA-CF", "PLA-CF", "GFL98", "Generic", 190, 240},
    {"Generic PETG", "PETG", "GFG99", "Generic", 220, 270},
    {"Generic PETG HF", "PETG", "GFG96", "Generic", 220, 270},
    {"Generic PETG-CF", "PETG-CF", "GFG98", "Generic", 240, 270},
    {"Generic PCTG", "PCTG", "GFG97", "Generic", 240, 270},
    {"Generic ABS", "ABS", "GFB99", "Generic", 240, 280},
    {"Generic ASA", "ASA", "GFB98", "Generic", 240, 280},
    {"Generic TPU", "TPU", "GFU99", "Generic", 200, 250},
    {"Generic TPU for AMS", "TPU-AMS", "GFU98", "Generic", 200, 250},
    {"Generic PC", "PC", "GFC99", "Generic", 260, 290},
    {"Generic PA", "PA", "GFN99", "Generic", 240, 280},
    {"Generic PA-CF", "PA-CF", "GFN98", "Generic", 260, 300},
    {"Generic PVA", "PVA", "GFS99", "Generic", 190, 240},
    {"Generic HIPS", "HIPS", "GFS98", "Generic", 220, 270},
    {"Bambu PLA Basic", "PLA", "GFA00", "Bambu Lab", 190, 240},
    {"Bambu PLA Matte", "PLA", "GFA01", "Bambu Lab", 190, 240},
    {"Bambu PLA Silk+", "PLA", "GFA06", "Bambu Lab", 190, 240},
    {"Bambu PETG HF", "PETG", "GFG02", "Bambu Lab", 230, 270},
};

// The list Flash Studio shows for the Creator 5 Pro. A name it doesn't know turns into PLA.
const std::vector<SpoolType> FLASHFORGE_TYPES = {
    {"PLA", "PLA"},         {"SILK", "SILK"},       {"PLA-CF", "PLA-CF"},   {"PETG", "PETG"},     {"PETG-CF", "PETG-CF"}, {"ABS", "ABS"},
    {"ABS-CF", "ABS-CF"},   {"ASA", "ASA"},         {"ASA-CF", "ASA-CF"},   {"TPU", "TPU"},       {"PA", "PA"},           {"PA-CF", "PA-CF"},
    {"PAHT-CF", "PAHT-CF"}, {"PC", "PC"},           {"PC-ABS", "PC-ABS"},   {"PET-CF", "PET-CF"}, {"PPS-CF", "PPS-CF"},
};

// From Flash Studio as well. The Creator answers Success to any other colour and makes the slot white.
const std::vector<std::string> FLASHFORGE_COLORS = {
    "#FFFFFF", "#FFF245", "#DEF578", "#21CC3D", "#167A4B", "#156682", "#24E4A0", "#7BD9F0", "#4CAAF8", "#2E54DD", "#48358C", "#A341F7",
    "#F435F6", "#D584DE", "#FA6173", "#F82D29", "#805003", "#F9903B", "#FCEBD7", "#D5C5A1", "#B17C38", "#8C8C89", "#BEBEBE", "#1B1B1B",
};

const FilamentSlot* find_slot(const PrinterStatus& status, const SpoolEdit& edit)
{
    const auto it = std::find_if(status.slots.begin(), status.slots.end(),
                                 [&edit](const FilamentSlot& slot) { return slot.unit == edit.unit && slot.index == edit.index; });
    return it == status.slots.end() ? nullptr : &*it;
}

} // namespace

const std::vector<SpoolType>& spool_types(LinkKind kind)
{
    static const std::vector<SpoolType> none;
    switch (kind) {
    case LinkKind::Creality: return CREALITY_TYPES;
    case LinkKind::Bambu: return BAMBU_TYPES;
    case LinkKind::Flashforge: return FLASHFORGE_TYPES;
    default: return none;
    }
}

const SpoolType* find_spool_type(LinkKind kind, const std::string& name)
{
    const std::vector<SpoolType>& types = spool_types(kind);
    const auto it = std::find_if(types.begin(), types.end(), [&name](const SpoolType& type) { return type.name == name; });
    return it == types.end() ? nullptr : &*it;
}

const std::vector<std::string>& spool_colors(LinkKind kind)
{
    static const std::vector<std::string> any;
    return kind == LinkKind::Flashforge ? FLASHFORGE_COLORS : any;
}

Result check_spool_edit(LinkKind kind, const PrinterStatus& status, const SpoolEdit& edit)
{
    if (find_spool_type(kind, edit.type) == nullptr)
        return Result::failure("This printer doesn't know that filament type.");
    const std::string color = normalize_color(edit.color);
    if (color.empty())
        return Result::failure("That isn't a colour.");
    const std::vector<std::string>& colors = spool_colors(kind);
    if (!colors.empty() && std::find(colors.begin(), colors.end(), color) == colors.end())
        return Result::failure("This printer only knows its own colours. Pick one of those.");

    const FilamentSlot* slot = find_slot(status, edit);
    if (slot == nullptr)
        return Result::failure("The printer doesn't list that slot right now.");
    if (!slot->editable)
        return Result::failure(slot->loaded ? "The printer read the tag on this spool, so it sets the colour and type itself." :
                                              "There is no filament in that slot. Load it first.");
    // Bambu Studio waits for the end of a print too. Paused is fine, that is when an empty spool gets replaced.
    if (status.state == PrinterState::Printing || status.state == PrinterState::Preparing)
        return Result::failure("The printer is printing. Change this once it is done, or while it is paused for a new spool.");
    return Result::success();
}

bool spool_edit_applied(LinkKind kind, const PrinterStatus& status, const SpoolEdit& edit)
{
    const SpoolType*    type = find_spool_type(kind, edit.type);
    const FilamentSlot* slot = find_slot(status, edit);
    if (type == nullptr || slot == nullptr)
        return false;
    // Silk and plain PLA are both "PLA", only the number tells them apart.
    return slot->material == type->material && slot->filament_id == type->id && slot->color == normalize_color(edit.color);
}

nlohmann::json spool_choices_json()
{
    nlohmann::json choices = nlohmann::json::object();
    for (const LinkKind kind : {LinkKind::Creality, LinkKind::Bambu, LinkKind::Flashforge}) {
        nlohmann::json types = nlohmann::json::array();
        for (const SpoolType& type : spool_types(kind))
            types.push_back({{"id", type.id}, {"name", type.name}, {"material", type.material}});
        choices[to_key(kind)] = {{"types", std::move(types)}, {"colors", spool_colors(kind)}};
    }
    return choices;
}

} // namespace Slic3r::Fleet
