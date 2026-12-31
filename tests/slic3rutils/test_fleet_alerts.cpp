#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>

#include "slic3r/GUI/FleetAlerts.hpp"

using namespace Slic3r::Fleet;
using namespace Slic3r::GUI;

namespace {

PrinterStatus in_state(PrinterState state, const std::string& error_code = {})
{
    PrinterStatus status;
    status.state      = state;
    status.job_name   = "cover_plate1";
    status.error_code = error_code;
    return status;
}

// A K2 that prints with the jam from before still on its screen.
PrinterStatus with_old_jam(const std::string& slot = "1D")
{
    PrinterStatus status = in_state(PrinterState::Printing, "2849");
    status.error_slot    = slot;
    status.may_miss_jams = true;
    return status;
}

// How often he is told while the printer says the same thing for ten minutes.
int notices(FleetAlertTracker& tracker, const PrinterStatus& status, FleetAlertTracker::Clock::time_point& now, FleetAlert expected)
{
    int told = 0;
    for (int second = 0; second < 600; second += 10, now += std::chrono::seconds(10)) {
        const FleetAlert alert = tracker.next("a", status, now);
        told += alert != FleetAlert::None;
        CHECK((alert == FleetAlert::None || alert == expected));
    }
    return told;
}

PrinterStatus after_failure()
{
    PrinterStatus status     = in_state(PrinterState::Idle);
    status.last_print_failed = true;
    return status;
}

} // namespace

TEST_CASE("The end of a print and a pause are news", "[Fleet][FleetAlerts]")
{
    const PrinterStatus printing = in_state(PrinterState::Printing);
    CHECK(alert_between(printing, in_state(PrinterState::Finished)) == FleetAlert::Finished);
    CHECK(alert_between(printing, in_state(PrinterState::Error)) == FleetAlert::Failed);
    CHECK(alert_between(printing, after_failure()) == FleetAlert::Failed);
    CHECK(alert_between(printing, in_state(PrinterState::Paused)) == FleetAlert::Paused);
    CHECK(alert_between(printing, in_state(PrinterState::Printing, "E0118")) == FleetAlert::NeedsAttention);
}

TEST_CASE("A cancelled print isn't told as a finished one", "[Fleet][FleetAlerts]")
{
    PrinterStatus cancelled     = in_state(PrinterState::Finished); // that is how the Creator puts it
    cancelled.last_print_failed = true;
    CHECK(alert_between(in_state(PrinterState::Printing), cancelled) == FleetAlert::Failed);
    CHECK(alert_between(cancelled, cancelled) == FleetAlert::None);
}

TEST_CASE("What the page doesn't show is told while it is open", "[Fleet][FleetAlerts]")
{
    CHECK(is_told_anyway(FleetAlert::HeatLost));
    CHECK(is_told_anyway(FleetAlert::NoProgress));
    CHECK(is_told_anyway(FleetAlert::LostContact));
    CHECK_FALSE(is_told_anyway(FleetAlert::Paused));
    CHECK_FALSE(is_told_anyway(FleetAlert::Finished));
}

TEST_CASE("Starting, resuming and cancelling are not news", "[Fleet][FleetAlerts]")
{
    const PrinterStatus printing = in_state(PrinterState::Printing), idle = in_state(PrinterState::Idle);
    CHECK(alert_between(idle, printing) == FleetAlert::None);
    CHECK(alert_between(in_state(PrinterState::Paused), printing) == FleetAlert::None);
    CHECK(alert_between(printing, idle) == FleetAlert::None);
    CHECK(alert_between(printing, printing) == FleetAlert::None);
    CHECK(alert_between(in_state(PrinterState::Finished), idle) == FleetAlert::None);
    CHECK(alert_between(after_failure(), after_failure()) == FleetAlert::None);
}

TEST_CASE("The first status of a printer is news only when it waits", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    CHECK(tracker.next("a", in_state(PrinterState::Finished)) == FleetAlert::None);
    CHECK(tracker.next("b", after_failure()) == FleetAlert::None);
    CHECK(tracker.next("d", in_state(PrinterState::Printing)) == FleetAlert::None);
    CHECK(tracker.next("c", in_state(PrinterState::Offline)) == FleetAlert::None);
    CHECK(tracker.next("c", in_state(PrinterState::Paused)) == FleetAlert::StillStopped);
    CHECK(tracker.next("c", in_state(PrinterState::Paused)) == FleetAlert::None); // PrintWatch reminds him from here
}

TEST_CASE("A printer that drops off for a moment doesn't repeat its news", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    tracker.next("a", in_state(PrinterState::Printing));
    CHECK(tracker.next("a", in_state(PrinterState::Finished)) == FleetAlert::Finished);
    CHECK(tracker.next("a", in_state(PrinterState::Offline)) == FleetAlert::None);
    CHECK(tracker.next("a", in_state(PrinterState::Finished)) == FleetAlert::None);
}

TEST_CASE("A print that ends while the printer is away or between states is still told", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    tracker.next("a", in_state(PrinterState::Printing));
    tracker.next("a", in_state(PrinterState::Offline));
    CHECK(tracker.next("a", in_state(PrinterState::Finished)) == FleetAlert::Finished);

    tracker.next("b", in_state(PrinterState::Printing));
    tracker.next("b", in_state(PrinterState::Busy));
    CHECK(tracker.next("b", in_state(PrinterState::Paused)) == FleetAlert::Paused);
}

TEST_CASE("One failure is told once", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    tracker.next("a", in_state(PrinterState::Printing));
    CHECK(tracker.next("a", in_state(PrinterState::Error)) == FleetAlert::Failed);
    CHECK(tracker.next("a", after_failure()) == FleetAlert::None);
}

TEST_CASE("A warning that comes and goes during a print is told once", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    tracker.next("a", in_state(PrinterState::Printing));
    CHECK(tracker.next("a", in_state(PrinterState::Printing, "E0118")) == FleetAlert::NeedsAttention);
    CHECK(tracker.next("a", in_state(PrinterState::Printing)) == FleetAlert::None);
    CHECK(tracker.next("a", in_state(PrinterState::Printing, "E0118")) == FleetAlert::None);
    CHECK(tracker.next("a", in_state(PrinterState::Printing, "E0200")) == FleetAlert::NeedsAttention);
}

TEST_CASE("A notification names the printer, the print and the reason", "[Fleet][FleetAlerts]")
{
    const FleetAlertText done = describe_alert(FleetAlert::Finished, "K2 Left", in_state(PrinterState::Finished));
    CHECK(done.title == "K2 Left finished");
    CHECK(done.body == "cover_plate1 is done.");

    PrinterStatus paused = in_state(PrinterState::Paused, "E0118");
    CHECK(describe_alert(FleetAlert::Paused, "P1S", paused).body == "cover_plate1 is waiting. The printer shows E0118.");
    paused.message = "The filament ran out.";
    CHECK(describe_alert(FleetAlert::Paused, "P1S", paused).body == "cover_plate1 is waiting. The filament ran out.");
}

TEST_CASE("Troubles the printer doesn't report have their own words", "[Fleet][FleetAlerts]")
{
    CHECK(alert_for(PrintTrouble::None) == FleetAlert::None);
    const PrinterStatus printing = in_state(PrinterState::Printing, "E0118");
    const auto title = [&printing](FleetAlert alert) { return describe_alert(alert, "K2 Left", printing).title; };
    CHECK(title(alert_for(PrintTrouble::LostContact)) == "K2 Left can't be reached");
    CHECK(title(alert_for(PrintTrouble::NoProgress)) == "K2 Left isn't getting on");
    CHECK(title(alert_for(PrintTrouble::HeatLost)) == "K2 Left went cold");
    CHECK(describe_alert(FleetAlert::Spaghetti, "K2 Left", printing).body == "cover_plate1 looks like spaghetti on the camera.");
}

TEST_CASE("A notification uses the words for an error and not its number", "[Fleet][FleetAlerts]")
{
    PrinterStatus status = in_state(PrinterState::Printing, "526");
    status.error_text    = "The part cooling fan is too slow.";
    CHECK(describe_alert(FleetAlert::NeedsAttention, "K2 1", status).body == "cover_plate1 is still going. The part cooling fan is too slow.");

    status.state = PrinterState::Paused;
    status.message = status.error_text; // told once, not twice
    CHECK(describe_alert(alert_for(PrintTrouble::StillStopped), "K2 1", status).title == "K2 1 is still paused");
    CHECK(describe_alert(FleetAlert::StillStopped, "K2 1", status).body == "cover_plate1 can't go on without you. The part cooling fan is too slow.");
}

TEST_CASE("The same jam after a pause is told again", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    tracker.next("a", in_state(PrinterState::Printing));
    CHECK(tracker.next("a", in_state(PrinterState::Paused, "2849")) == FleetAlert::Paused);
    CHECK(tracker.next("a", in_state(PrinterState::Printing)) == FleetAlert::None);
    CHECK(tracker.next("a", in_state(PrinterState::Printing, "2849")) == FleetAlert::NeedsAttention);
}

TEST_CASE("A reason that comes after the pause doesn't say the print goes on", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    tracker.next("a", in_state(PrinterState::Printing));
    CHECK(tracker.next("a", in_state(PrinterState::Paused)) == FleetAlert::Paused);
    PrinterStatus paused = in_state(PrinterState::Paused, "2849");
    CHECK(tracker.next("a", paused) == FleetAlert::NeedsAttention);
    const FleetAlertText text = describe_alert(FleetAlert::NeedsAttention, "K2 1", paused);
    CHECK(text.title == "K2 1 paused");
    CHECK(text.body == "cover_plate1 is waiting. The printer shows 2849.");
}

TEST_CASE("Printing with an error nobody cleared is told once", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    auto              now = FleetAlertTracker::Clock::time_point{} + std::chrono::hours(1);
    SECTION("the error was there before the print")
    {
        tracker.next("a", in_state(PrinterState::Error, "2849"), now);
        CHECK(notices(tracker, with_old_jam(), now, FleetAlert::UnclearedError) == 1);
        // The next print is told again.
        tracker.next("a", in_state(PrinterState::Finished, "2849"), now);
        CHECK(notices(tracker, with_old_jam(), now, FleetAlert::UnclearedError) == 1);
    }
    SECTION("the app was opened in the middle of the print")
    {
        CHECK(notices(tracker, with_old_jam(), now, FleetAlert::UnclearedError) == 1);
    }
    SECTION("he resumed without clearing it")
    {
        tracker.next("a", in_state(PrinterState::Printing), now);
        PrinterStatus paused = with_old_jam();
        paused.state         = PrinterState::Paused;
        paused.may_miss_jams = false;
        CHECK(tracker.next("a", paused, now) == FleetAlert::Paused);
        CHECK(notices(tracker, with_old_jam(), now, FleetAlert::UnclearedError) == 1);
    }
    SECTION("it came up during the print, which is news by itself")
    {
        tracker.next("a", in_state(PrinterState::Printing), now);
        CHECK(notices(tracker, with_old_jam(), now, FleetAlert::NeedsAttention) == 1);
    }
    SECTION("it goes away a moment after Retry")
    {
        tracker.next("a", in_state(PrinterState::Paused, "2849"), now);
        tracker.next("a", with_old_jam(), now);
        CHECK(notices(tracker, in_state(PrinterState::Printing), now, FleetAlert::None) == 0);
        // So the next one is a new jam.
        CHECK(tracker.next("a", with_old_jam(), now) == FleetAlert::NeedsAttention);
    }
    SECTION("no error")
    {
        CHECK(notices(tracker, in_state(PrinterState::Printing), now, FleetAlert::None) == 0);
    }
    CHECK(is_told_anyway(FleetAlert::UnclearedError));
}

TEST_CASE("The same error for another slot is news", "[Fleet][FleetAlerts]")
{
    FleetAlertTracker tracker;
    tracker.next("a", in_state(PrinterState::Printing));
    CHECK(tracker.next("a", with_old_jam("1D")) == FleetAlert::NeedsAttention);
    CHECK(tracker.next("a", with_old_jam("")) == FleetAlert::None); // it only left the slot out
    CHECK(tracker.next("a", with_old_jam("1D")) == FleetAlert::None);
    CHECK(tracker.next("a", with_old_jam("1B")) == FleetAlert::NeedsAttention);
}

TEST_CASE("The notice about an old error says why it matters", "[Fleet][FleetAlerts]")
{
    PrinterStatus status = with_old_jam();
    status.message       = "The printer may not report a new jam until this error (slot 1D) is cleared on its screen.";
    status.error_text    = "The filament from slot 1D couldn't get back into the CFS.";
    const FleetAlertText text = describe_alert(FleetAlert::UnclearedError, "K2 1", status);
    CHECK(text.title == "K2 1 has an old error");
    CHECK(text.body == "cover_plate1 is still going. " + status.message + " " + status.error_text);
}
