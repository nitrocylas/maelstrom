#include "WorkshopPanel.hpp"

#include "FleetJobs.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "NozzleValues.hpp"
#include "PageFields.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "PrintHistory.hpp"
#include "ProjectPlates.hpp"
#include "Tab.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <exception>
#include <utility>

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI {

using nlohmann::json;

namespace {

constexpr int         REFRESH_MS     = 2000;
constexpr std::size_t MOST_RUNS      = 60;
constexpr std::size_t CLOSE_SPOOLS   = 3;
constexpr std::size_t CLOSE_PRODUCTS = 2;
constexpr const char* CATALOGUE      = "profiles/BBL/filament/filaments_color_codes.json";

// Only plain numbers, and only those where one nozzle that is different has cost him a print or could.
struct NozzleSetting
{
    const char* key;
    const char* label;
    const char* unit;
};
constexpr std::array<NozzleSetting, 8> NOZZLE_SETTINGS = {{{"z_hop", "Z hop", "mm"},
                                                           {"retraction_length", "Retraction", "mm"},
                                                           {"retraction_speed", "Retraction speed", "mm/s"},
                                                           {"deretraction_speed", "Speed back in", "mm/s"},
                                                           {"retract_length_toolchange", "Retraction at a colour change", "mm"},
                                                           {"retraction_minimum_travel", "Retract on moves over", "mm"},
                                                           {"min_layer_height", "Thinnest layer", "mm"},
                                                           {"max_layer_height", "Thickest layer", "mm"}}};

TabPrinter* printer_tab() { return dynamic_cast<TabPrinter*>(wxGetApp().get_tab(Preset::TYPE_PRINTER)); }

int nozzle_count()
{
    const PresetBundle* bundle    = wxGetApp().preset_bundle;
    const auto*         diameters = bundle != nullptr ? bundle->printers.get_edited_preset().config.option<ConfigOptionFloats>("nozzle_diameter") : nullptr;
    return diameters != nullptr ? int(diameters->values.size()) : 0;
}

json nozzles_json()
{
    TabPrinter* tab   = printer_tab();
    const int   count = nozzle_count();
    if (tab == nullptr || count < 2)
        return nullptr;
    const Preset& preset = wxGetApp().preset_bundle->printers.get_edited_preset();
    json          rows   = json::array();
    for (const NozzleSetting& setting : NOZZLE_SETTINGS) {
        const auto* values = dynamic_cast<const ConfigOptionVector<double>*>(preset.config.option(setting.key));
        if (values == nullptr)
            continue;
        json row = json::array();
        for (int nozzle = 0; nozzle < count; ++nozzle)
            if (const int at = tab->extruder_variant_index(nozzle); at >= 0 && at < int(values->values.size()))
                row.push_back(values->values[std::size_t(at)]);
        if (int(row.size()) == count)
            rows.push_back(json{{"key", setting.key}, {"label", setting.label}, {"unit", setting.unit}, {"values", std::move(row)}});
    }
    // What is in them, when one of his printers runs this preset. Such a printer has one slot for each nozzle.
    json loaded = json::array();
    for (const Fleet::PrinterRecord& record : wxGetApp().fleet_service()->printers()) {
        const Fleet::PrinterStatus status = wxGetApp().fleet_service()->status(record.id);
        if (record.printer_preset != preset.name || int(status.slots.size()) != count)
            continue;
        for (const Fleet::FilamentSlot& slot : status.slots)
            loaded.push_back(Fleet::to_json(slot));
        break;
    }
    return json{{"preset", preset.name}, {"changed", preset.is_dirty}, {"count", count}, {"loaded", std::move(loaded)}, {"rows", std::move(rows)}};
}

std::string setting_label(const std::string& key)
{
    if (key == "printer_preset")
        return "Printer preset";
    if (key == "process_preset")
        return "Quality preset";
    const ConfigOptionDef* option = print_config_def.get(key);
    if (option == nullptr)
        return key;
    // Several are only called "Width" or "Speed", their long name says of what.
    return into_u8(_(option->full_label.empty() ? option->label : option->full_label));
}

json run_json(const PrintRun& run)
{
    json filaments = json::array();
    for (const RunFilament& filament : run.filaments)
        filaments.push_back(json{{"material", filament.material}, {"color", filament.color}, {"grams", filament.grams}, {"spool", filament.spool}});
    const fs::path            picture = wxGetApp().fleet_jobs()->pictures().run(run.id);
    boost::system::error_code ignored;
    return json{{"id", run.id},
                {"title", run.title},
                {"printer", run.printer_name},
                {"how", run.bad ? "bad" : to_key(run.end)},
                {"when", run.started},
                {"seconds", run.ended > run.started ? int(run.ended - run.started) : run.seconds},
                {"grams", run.grams},
                {"progress", run.progress},
                {"filaments", std::move(filaments)},
                {"remark", run.remark},
                {"can_open", !run.project.empty() && fs::exists(into_path(from_u8(run.project)), ignored)},
                {"picture", fs::exists(picture, ignored) ? into_u8(file_url_from_path(picture)) : std::string()}};
}

} // namespace

WorkshopPanel::WorkshopPanel(wxWindow* parent)
    : FleetView(parent, "web/workshop/index.html", Fleet::FleetService::Listener::Workshop)
    , m_refresh_timer(this)
    , m_costs_path((fs::path(data_dir()) / "fleet" / "costs.json").string())
{
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { refresh(); }, m_refresh_timer.GetId());
    std::string error;
    if (!m_costs.load(m_costs_path, error))
        BOOST_LOG_TRIVIAL(warning) << "Workshop: the prices can't be read, starting over: " << error;
    if (!m_catalogue.load((fs::path(resources_dir()) / CATALOGUE).string(), error))
        BOOST_LOG_TRIVIAL(warning) << "Workshop: no list of filament colours: " << error;
}

WorkshopPanel::~WorkshopPanel() { WorkshopPanel::shutdown(); }

void WorkshopPanel::shutdown()
{
    m_refresh_timer.Stop();
    FleetView::shutdown();
}

void WorkshopPanel::on_page_ready()
{
    m_last_state.clear();
    on_page_back();
    if (const std::string error = wxGetApp().fleet_jobs()->take_shelf_error(); !error.empty())
        send_error(error);
}

void WorkshopPanel::on_page_closed() { m_refresh_timer.Stop(); }

void WorkshopPanel::on_page_back()
{
    refresh();
    m_refresh_timer.Start(REFRESH_MS);
}

void WorkshopPanel::refresh()
{
    if (!is_on_screen()) {
        m_refresh_timer.Stop();
        return;
    }
    if (!is_page_ready())
        return;
    const json  state = state_json();
    std::string text  = state.dump(-1, ' ', false, json::error_handler_t::replace);
    if (text == m_last_state)
        return;
    m_last_state = std::move(text);
    post(state);
}

json WorkshopPanel::state_json() const
{
    FleetJobs&                jobs  = *wxGetApp().fleet_jobs();
    const Fleet::SpoolShelf&  shelf = jobs.shelf();
    json spools = json::array(), printers = json::array(), runs = json::array();
    for (const Fleet::Spool& spool : shelf.spools())
        spools.push_back(Fleet::to_json(spool));
    for (const Fleet::PrinterRecord& record : wxGetApp().fleet_service()->printers()) {
        json slots = json::array();
        for (const Fleet::FilamentSlot& slot : wxGetApp().fleet_service()->status(record.id).slots)
            slots.push_back(Fleet::to_json(slot));
        printers.push_back(json{{"id", record.id}, {"name", record.name}, {"slots", std::move(slots)}});
    }
    for (const PrintRun& run : jobs.print_log().latest(MOST_RUNS))
        runs.push_back(run_json(run));
    return json{{"type", "state"},
                {"rows", shelf.size().rows},
                {"columns", shelf.size().columns},
                {"spools", std::move(spools)},
                {"printers", std::move(printers)},
                {"runs", std::move(runs)},
                {"project", project_json()},
                {"nozzles", nozzles_json()},
                {"costs", {{"filament_per_kg", m_costs.filament_per_kg}, {"watts", m_costs.watts}, {"power_per_kwh", m_costs.power_per_kwh},
                           {"packing", m_costs.packing}, {"fee_percent", m_costs.fee_percent}, {"prices", m_costs.prices}}}};
}

json WorkshopPanel::project_json() const
{
    Plater*             plater = wxGetApp().plater();
    const PresetBundle* bundle = wxGetApp().preset_bundle;
    if (plater == nullptr || bundle == nullptr || plater->model().objects.empty())
        return nullptr;
    json plates = json::array(), needs = json::array();
    for (int plate = 0; plate < plater->get_partplate_list().get_plate_count(); ++plate)
        plates.push_back(plate_json(*plater, *bundle, plate));
    // One line per colour, whatever plate it is on.
    for (const json& plate : plates)
        for (const json& filament : plate.at("filaments")) {
            const std::string color = filament.at("color"), material = filament.at("type");
            const auto known = std::find_if(needs.begin(), needs.end(), [&](const json& need) { return need["color"] == color && need["material"] == material; });
            if (known != needs.end())
                (*known)["grams"] = known->at("grams").get<double>() + filament.at("grams").get<double>();
            else
                needs.push_back(json{{"color", color}, {"material", material}, {"grams", filament.at("grams")}, {"advice", advice_json(color, material)}});
        }
    const std::string file = into_u8(plater->get_project_filename(".3mf"));
    return json{{"name", into_u8(plater->get_project_name())}, {"file", file}, {"plates", std::move(plates)}, {"needs", std::move(needs)}};
}

json WorkshopPanel::advice_json(const std::string& color, const std::string& material) const
{
    json                    spools = json::array(), buy = json::array();
    Fleet::Closeness        best   = Fleet::Closeness::None;
    for (const Fleet::CloseSpool& match : wxGetApp().fleet_jobs()->shelf().closest(color, material, CLOSE_SPOOLS)) {
        const Fleet::Closeness how = Fleet::closeness(match.distance);
        if (spools.empty())
            best = how;
        spools.push_back(json{{"spool", match.spool}, {"how", Fleet::to_key(how)}});
    }
    if (best == Fleet::Closeness::None)
        for (const Fleet::FilamentProduct& product : m_catalogue.closest(color, material, CLOSE_PRODUCTS))
            buy.push_back(json{{"line", product.line}, {"name", product.name}, {"code", product.code}, {"color", product.color}});
    return json{{"how", Fleet::to_key(best)}, {"spools", std::move(spools)}, {"buy", std::move(buy)}};
}

bool WorkshopPanel::handle(const std::string& type, const json& message)
{
    FleetJobs&  jobs = *wxGetApp().fleet_jobs();
    std::string error;
    if (type == "spool.put") {
        if (const auto fields = message.find("spool"); fields != message.end() && fields->is_object())
            save_spool(*fields);
    } else if (type == "spool.remove") {
        if (!jobs.shelf().remove(text_field(message, "id"), error))
            send_error(error);
    } else if (type == "shelf.resize") {
        if (!jobs.shelf().resize({int_field(message, "rows", 0), int_field(message, "columns", 0)}, error))
            send_error(error);
    } else if (type == "spool.find") {
        const std::string color = Fleet::normalize_color(text_field(message, "color")), material = text_field(message, "material");
        post(json{{"type", "found"}, {"color", color}, {"material", material}, {"advice", advice_json(color, material)}});
        return true;
    } else if (type == "run.show") {
        send_run(text_field(message, "id"));
        return true;
    } else if (type == "run.judge")
        jobs.print_log().judge(text_field(message, "id"), bool_field(message, "bad", false), text_field(message, "remark"));
    else if (type == "run.open") {
        // He may be asked to save what is open first, and that must not happen inside the page's own call.
        const std::optional<PrintRun> run = jobs.print_log().find(text_field(message, "id"));
        if (run && !run->project.empty())
            CallAfter([file = from_u8(run->project)] {
                wxGetApp().mainframe->request_select_tab(TAB_ID_PREPARE);
                wxGetApp().plater()->load_project(file);
            });
    } else if (type == "cost.set")
        set_cost(message);
    else if (type == "nozzle.set" || type == "nozzle.even" || type == "nozzle.save")
        change_nozzles(type, message);
    else
        return false;
    refresh();
    return true;
}

void WorkshopPanel::save_spool(const json& fields)
{
    Fleet::SpoolShelf& shelf = wxGetApp().fleet_jobs()->shelf();
    std::string        error;
    try {
        const Fleet::Spool* known = shelf.find(text_field(fields, "id"));
        if (shelf.put(Fleet::spool_from_json(fields, known != nullptr ? *known : Fleet::Spool()), error)) {
            post(json{{"type", "spool.saved"}});
            return;
        }
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(warning) << "Workshop: a spool from the page can't be read: " << ex.what();
        error = "That spool couldn't be saved. Check the numbers.";
    }
    send_error(error);
}

void WorkshopPanel::send_run(const std::string& id)
{
    const PrintLog&               log = wxGetApp().fleet_jobs()->print_log();
    const std::optional<PrintRun> run = log.find(id);
    if (!run)
        return;
    json answer{{"type", "run"}, {"id", id}, {"noted", !run->notes.empty()}, {"other", nullptr}, {"differences", json::array()}};
    if (const std::optional<PrintRun> other = log.counterpart(id)) {
        answer["other"] = run_json(*other);
        for (const Fleet::NoteDifference& difference : Fleet::compare_notes(run->notes, other->notes))
            answer["differences"].push_back(json{{"label", setting_label(difference.key)}, {"this", difference.before}, {"other", difference.after}});
    }
    post(answer);
}

void WorkshopPanel::change_nozzles(const std::string& type, const json& message)
{
    TabPrinter* tab = printer_tab();
    if (tab == nullptr || nozzle_count() < 2)
        return;
    if (type == "nozzle.save") {
        CallAfter([tab] { tab->save_preset(); }); // opens a window
        return;
    }
    const std::string key     = text_field(message, "key");
    const bool        is_ours = std::any_of(NOZZLE_SETTINGS.begin(), NOZZLE_SETTINGS.end(), [&key](const NozzleSetting& setting) { return key == setting.key; });
    const auto        value   = message.find("value");
    const int         nozzle  = int_field(message, "nozzle", 0);
    if (!is_ours || nozzle < 0 || nozzle >= nozzle_count())
        return;
    DynamicPrintConfig config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    const std::size_t  at     = std::size_t(std::max(0, tab->extruder_variant_index(nozzle)));
    if (type == "nozzle.even")
        use_for_every_nozzle(config, key.c_str(), at);
    else if (value == message.end() || !value->is_number() || !set_nozzle_value(config, key.c_str(), at, value->get<double>())) {
        m_last_state.clear(); // so the page gets the old number back
        send_error("That number isn't allowed there.");
        return;
    }
    tab->load_config(config);
}

void WorkshopPanel::set_cost(const json& message)
{
    const std::string key   = text_field(message, "key");
    const auto        value = message.find("value");
    if (value == message.end() || !value->is_number())
        return;
    const double number = value->get<double>();
    if (key == "price") {
        if (const std::string project = text_field(message, "project"); !project.empty() && number >= 0)
            m_costs.prices[project] = number;
    } else if (!m_costs.set(key, number)) {
        m_last_state.clear();
        send_error("That number can't be right.");
        return;
    }
    std::string error;
    if (!m_costs.save(m_costs_path, error)) {
        BOOST_LOG_TRIVIAL(error) << "Workshop: " << error;
        send_error("Your prices couldn't be saved.");
    }
}

}} // namespace Slic3r::GUI
