#pragma once

#include "McpProtocol.hpp"
#include "slic3r/Fleet/PrinterLink.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r::GUI::Mcp {

// One piece of work handed to the UI thread. The AI is told when it takes too long, and what hasn't begun by then must
// not happen later: he may have another project open.
class UiCall
{
public:
    bool begin(); // on the UI thread. False when nobody waits for it any more
    bool give_up(); // by the one who waits. False when it has begun already, so it may still happen
    bool given_up() const { return m_given_up; }

private:
    std::atomic<bool> m_begun{false};
    std::atomic<bool> m_given_up{false};
};

// What an AI app may do in Maelstrom. Reading and changing the open project happens straight away;
// anything that reaches a printer waits for the user, see the tool descriptions.
class McpTools
{
public:
    std::vector<ToolSpec> specs() const;

    // Called on the server's thread. The work itself runs on the UI thread.
    ToolResult run(const std::string& name, const json& arguments);

    // Ends every wait for the UI, the app is closing.
    void stop() { m_stopping = true; }

private:
    json on_ui(std::function<json()> work, std::chrono::seconds limit, std::shared_ptr<UiCall> call = std::make_shared<UiCall>());
    json slice(const json& arguments);
    json control(const json& arguments);
    json set_slot(const json& arguments);
    // Shows him a question and sends what he said yes to. `ask` runs on the UI thread and gives the question, `send` hands
    // it to the printer. `problem` says why a Yes no longer fits, after he has thought about it for a while.
    struct Question
    {
        std::string                  text;
        std::function<std::string()> problem;
        std::function<bool(std::function<void(const Fleet::Result&)>)> send;
    };
    json ask_and_send(std::function<Question()> ask);

    std::atomic<bool> m_stopping{false};
};

// The pieces that don't need the app, kept apart for the tests.

// A printer by its name, any case, or its id. Throws std::invalid_argument listing the names there are.
const Fleet::PrinterRecord& find_printer(const std::vector<Fleet::PrinterRecord>& printers, const std::string& wanted);

// "1A", "slot 2", "Ext": the slot whose label matches, any case and spacing.
std::optional<Fleet::FilamentSlot> find_slot(const std::vector<Fleet::FilamentSlot>& slots, const std::string& label);

// A setting as the presets write it: strings as they are, true/false as 1/0, numbers without trailing zeros.
std::string setting_text(const json& value);

std::optional<Fleet::JobAction> job_action(const std::string& word);

// Whole seconds as "1d 7h 52m".
std::string duration_text(double seconds);

// Why his Yes doesn't count any more, empty when it does. The question can stand there for minutes, and the printer may
// be on the next print by then, often of the same file. `asked` is the status he was shown.
std::string late_yes_problem(const Fleet::PrinterStatus& asked, const Fleet::PrinterStatus& now, Fleet::JobAction action);

enum class SliceStart {
    Start,
    Wait,       // this plate is being sliced already
    OtherPlate, // another one is, and that would be thrown away
    Loading,    // a project is just being opened
};
SliceStart slice_start(bool is_opening, bool is_slicing, bool same_plate);

// The settings of one preset out of a change that spans several.
struct SettingsGroup
{
    std::string           name;
    std::function<void()> check; // throws when they can't be applied
    std::function<void()> apply;
};
// Applies nothing unless all of them pass their check.
void apply_together(const std::vector<SettingsGroup>& groups);

// A plate number counted from 1, checked against how many there are. Missing means `current`.
int plate_argument(const json& arguments, int plate_count, int current);

} // namespace Slic3r::GUI::Mcp
