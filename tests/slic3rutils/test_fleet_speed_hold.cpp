#include <catch2/catch_test_macros.hpp>

#include <string>

#include "slic3r/Fleet/SpeedHold.hpp"

using namespace Slic3r::Fleet;

namespace {

PrinterStatus printing(double speed, const std::string& job = "cover")
{
    PrinterStatus status;
    status.state    = PrinterState::Printing;
    status.job_name = job;
    status.settings = {{SettingKind::Speed, 0, speed, 10, 200, {}}};
    return status;
}

SpeedHold holding(double speed)
{
    SpeedHold hold;
    hold.choose("cover", speed);
    return hold;
}

} // namespace

TEST_CASE("The speed is sent again when the file put it back to normal", "[Fleet][SpeedHold]")
{
    SpeedHold hold = holding(50);
    CHECK_FALSE(hold.put_back(printing(50)));
    CHECK(hold.put_back(printing(100)) == 50);
    CHECK_FALSE(hold.put_back(printing(50)));
    CHECK(hold.put_back(printing(100)) == 50); // right away again, it's another colour change
}

TEST_CASE("Nobody picked a speed, so nothing is sent", "[Fleet][SpeedHold]")
{
    SpeedHold hold;
    CHECK_FALSE(hold.put_back(printing(100)));
    hold = holding(50);
    hold.choose("cover", 100); // back to normal
    CHECK_FALSE(hold.is_holding());
}

TEST_CASE("A speed picked on the printer itself wins", "[Fleet][SpeedHold]")
{
    SpeedHold hold = holding(50);
    CHECK_FALSE(hold.put_back(printing(70)));
    CHECK_FALSE(hold.put_back(printing(100)));
}

TEST_CASE("The next print starts at its own speed", "[Fleet][SpeedHold]")
{
    SECTION("another file")
    {
        SpeedHold hold = holding(50);
        CHECK_FALSE(hold.put_back(printing(100, "grip")));
        CHECK_FALSE(hold.is_holding());
    }
    SECTION("the same file once more")
    {
        SpeedHold     hold = holding(50);
        PrinterStatus done = printing(100);
        done.state         = PrinterState::Finished;
        CHECK_FALSE(hold.put_back(done));
        CHECK_FALSE(hold.put_back(printing(100)));
    }
}

TEST_CASE("The speed survives a printer that is gone for a moment", "[Fleet][SpeedHold]")
{
    SpeedHold     hold = holding(50);
    PrinterStatus gone;
    CHECK_FALSE(hold.put_back(gone));
    PrinterStatus silent = printing(100);
    silent.settings.clear();
    CHECK_FALSE(hold.put_back(silent));
    CHECK(hold.put_back(printing(100)) == 50);
}

TEST_CASE("It stops asking a printer that never takes the speed", "[Fleet][SpeedHold]")
{
    SpeedHold hold = holding(50);
    int       sent = 0, polls = 0;
    for (; polls < 1000 && hold.is_holding(); ++polls)
        if (hold.put_back(printing(100)))
            ++sent;
    CHECK(polls < 1000);
    CHECK(sent > 50);       // a colour change on a K2 takes minutes
    CHECK(sent < polls / 2); // the printer gets a break in between
}
