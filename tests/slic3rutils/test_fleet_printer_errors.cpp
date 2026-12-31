#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <string>

#include <boost/filesystem/path.hpp>

#include "libslic3r/Utils.hpp"
#include "slic3r/Fleet/BambuLink.hpp"
#include "slic3r/Fleet/CrealityLink.hpp"
#include "slic3r/Fleet/FlashforgeLink.hpp"
#include "slic3r/Fleet/PrinterErrors.hpp"

using namespace Slic3r;
using namespace Slic3r::Fleet;
using Catch::Matchers::ContainsSubstring;

namespace {

// The texts are read from resources_dir(), so it has to be the repo's while a test runs.
struct RepoResources
{
    std::string previous{resources_dir()};
    RepoResources() { set_resources_dir(boost::filesystem::path(PROFILES_DIR).parent_path().string()); }
    ~RepoResources() { set_resources_dir(previous); }
};

PrinterStatus creality(const std::string& message)
{
    CrealityTelemetry telemetry;
    telemetry.merge(message);
    return telemetry.status();
}

} // namespace

TEST_CASE("Running out of filament says so on every brand", "[Fleet][PrinterErrors]")
{
    const RepoResources repo;
    CHECK_THAT(explain_printer_error(LinkKind::Creality, "2839", "1B"), ContainsSubstring("Ran out of filament in slot 1B"));
    CHECK_THAT(explain_printer_error(LinkKind::Creality, "2839"), ContainsSubstring("Ran out of filament in the CFS"));
    CHECK_THAT(explain_printer_error(LinkKind::Flashforge, "E0162"), ContainsSubstring("Ran out of filament"));
    CHECK_THAT(explain_printer_error(LinkKind::Bambu, "03008004"), ContainsSubstring("ilament ran out"));
}

TEST_CASE("A code nobody knows keeps its number", "[Fleet][PrinterErrors]")
{
    const RepoResources repo;
    PrinterStatus       status;
    set_printer_error(status, LinkKind::Flashforge, "E0164");
    CHECK(status.error_text.empty());
    CHECK(describe_printer_error(status) == "The printer reports error E0164. Check its screen.");
    CHECK(explain_printer_error(LinkKind::Creality, "").empty());
    CHECK(explain_printer_error(LinkKind::SendOnly, "116").empty());
}

// K2 1, 2026-12-16 04:30: key849 in its own log, 2849 on the network.
TEST_CASE("A K2 that can't pull the filament back names the slot", "[Fleet][PrinterErrors]")
{
    const RepoResources repo;
    for (const char* value : {R"([1,"B"])", R"("[1,\"B\"]")"}) {
        CAPTURE(value);
        const PrinterStatus status = creality(R"({"state":5,"err":{"errcode":2849,"key":2849,"value":)" + std::string(value) + "}}");
        CHECK(status.state == PrinterState::Paused);
        CHECK(status.error_code == "2849");
        CHECK_THAT(status.message, ContainsSubstring("slot 1B couldn't get back into the CFS"));
    }
}

TEST_CASE("Odd values with a Creality error are not taken for a slot", "[Fleet][PrinterErrors]")
{
    const RepoResources repo;
    for (const char* value : {R"("")", "null", "7", R"("[")", R"(["85","100"])", "[[],{}]"}) {
        CAPTURE(value);
        const PrinterStatus status = creality(R"({"state":5,"err":{"errcode":2839,"key":2839,"value":)" + std::string(value) + "}}");
        CHECK_THAT(status.message, ContainsSubstring("in the CFS"));
    }
}

TEST_CASE("The slot of an old Creality error doesn't stick to the next one", "[Fleet][PrinterErrors]")
{
    const RepoResources repo;
    CrealityTelemetry   telemetry;
    telemetry.merge(R"({"state":5,"err":{"errcode":2849,"key":2849,"value":"[1,\"B\"]"}})");
    telemetry.merge(R"({"err":{"errcode":0,"key":0,"value":""}})");
    CHECK(telemetry.status().error_code.empty());
    telemetry.merge(R"({"err":{"errcode":2839,"key":2839,"value":""}})");
    CHECK_THAT(telemetry.status().message, ContainsSubstring("in the CFS"));
}

TEST_CASE("A K2 paused by an empty spool holder says it ran out", "[Fleet][PrinterErrors]")
{
    const RepoResources repo;
    CHECK_THAT(creality(R"({"state":5,"materialStatus":1})").message, ContainsSubstring("Ran out of filament"));
    CHECK(creality(R"({"state":5,"materialStatus":0})").error_code.empty());
    // No filament in a free printer must not stop a job for the CFS.
    CHECK(creality(R"({"state":0,"materialStatus":1})").state == PrinterState::Idle);
    CHECK(creality(R"({"state":1,"materialStatus":1})").error_code.empty());
}

TEST_CASE("Flashforge and Bambu pauses come in words", "[Fleet][PrinterErrors]")
{
    const RepoResources    repo;
    const FlashforgeDetail clogged = parse_flashforge_detail(
        R"({"code":0,"message":"Success","detail":{"status":"pause","errorCode":"E0163","printFileName":"cover.3mf"}})");
    CHECK(clogged.status.state == PrinterState::Paused);
    CHECK_THAT(clogged.status.message, ContainsSubstring("nozzle is clogged"));

    BambuReport report;
    report.apply(R"({"print":{"command":"push_status","msg":0,"gcode_state":"PAUSE","print_error":50364420}})"); // 03008004
    CHECK(report.status().error_code == "03008004");
    CHECK_THAT(report.status().message, ContainsSubstring("ilament ran out"));
}

TEST_CASE("An old K2 error doesn't hide that a spool ran out", "[Fleet][PrinterErrors]")
{
    const RepoResources repo;
    CrealityTelemetry   telemetry;
    telemetry.merge(R"({"state":0,"err":{"errcode":2849,"key":2849,"value":"[1,\"D\"]"}})");
    telemetry.merge(R"({"state":1})"); // started with the error still set
    SECTION("it ran out")
    {
        telemetry.merge(R"({"state":5,"materialStatus":1})");
        const std::string message = telemetry.status().message;
        CHECK(message.find("Ran out of filament") == 0);
        CHECK_THAT(message, ContainsSubstring("older error"));
        CHECK_THAT(message, ContainsSubstring("slot 1D"));
    }
    SECTION("he paused it")
    {
        telemetry.merge(R"({"state":5})");
        CHECK_THAT(telemetry.status().message, ContainsSubstring("older error"));
    }
    SECTION("another slot jams")
    {
        telemetry.merge(R"({"state":5,"err":{"errcode":2849,"key":2849,"value":"[1,\"B\"]"}})");
        CHECK(telemetry.status().message.find("The filament from slot 1B") == 0);
    }
}

TEST_CASE("A Bambu error about an AMS names which one", "[Fleet][PrinterErrors]")
{
    const RepoResources repo;
    CHECK_THAT(explain_printer_error(LinkKind::Bambu, "07008011"), ContainsSubstring("AMS A"));
    CHECK_THAT(explain_printer_error(LinkKind::Bambu, "07018011"), ContainsSubstring("AMS B"));
    CHECK_THAT(explain_printer_error(LinkKind::Bambu, "07038004"), ContainsSubstring("AMS D"));
    // Its own text already says so.
    CHECK(explain_printer_error(LinkKind::Bambu, "07018017").find("AMS B") == 0);
    // Nobody knows which one these mean.
    for (const char* code : {"18008011", "07FF8011", "07018037"}) { // the last one is about a hotend in the rack
        CAPTURE(code);
        const std::string text = explain_printer_error(LinkKind::Bambu, code);
        REQUIRE(text.size() > 6);
        CHECK(text.find("AMS B:") == std::string::npos);
        CHECK(text[5] != ':');
    }
}
