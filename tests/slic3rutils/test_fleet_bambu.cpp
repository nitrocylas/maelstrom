#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "slic3r/Fleet/BambuFtps.hpp"
#include "slic3r/Fleet/BambuLink.hpp"
#include "slic3r/Fleet/NozzleSides.hpp"
#include "slic3r/Fleet/PrinterSettings.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>
#include <iterator>
#include <fstream>
#include <cmath>
#include <cstdint>

using namespace Slic3r::Fleet;
using Catch::Matchers::WithinAbs;

namespace {

const char* const FULL_REPORT = R"({"print":{"command":"push_status","msg":0,"gcode_state":"RUNNING","mc_percent":42,
    "mc_remaining_time":"15","layer_num":3,"total_layer_num":90,"nozzle_temper":219.5,"nozzle_target_temper":220,
    "bed_temper":60,"bed_target_temper":60,"subtask_name":"Benchy","subtask_id":"77","print_error":0,"hms":[],
    "ams":{"ams_exist_bits":"1","tray_exist_bits":"7","ams":[{"id":"0","tray":[
        {"id":"0","tray_type":"PLA","tray_sub_brands":"PLA Basic","tray_color":"FF0000FF","remain":80},
        {"id":"1","tray_type":"PETG","tray_color":"00FF00FF","remain":-1},
        {"id":"2","tray_type":"PLA","tray_color":"0000FFFF"},
        {"id":"3"}]}]},
    "vt_tray":{"id":"254","tray_type":"TPU","tray_color":"FFFFFFFF"}}})";

std::string update(const std::string& fields) { return R"({"print":{"command":"push_status","msg":1,)" + fields + "}}"; }

BambuReport full_report()
{
    BambuReport report;
    REQUIRE(report.apply(FULL_REPORT) == BambuReport::Kind::Full);
    return report;
}

SlotAssignment pair_up(int filament, int unit, int index, bool external = false)
{
    SlotAssignment assignment;
    assignment.filament.index = filament;
    assignment.slot.unit      = unit;
    assignment.slot.index     = index;
    assignment.slot.external  = external;
    return assignment;
}

std::string camera_frame(const std::string& jpeg)
{
    std::string header(16, '\0');
    header[0] = static_cast<char>(jpeg.size() & 0xFF);
    header[1] = static_cast<char>((jpeg.size() >> 8) & 0xFF);
    header[2] = static_cast<char>((jpeg.size() >> 16) & 0xFF);
    header[8] = 1;
    return header + jpeg;
}

std::string fake_jpeg(std::size_t filling) { return "\xFF\xD8" + std::string(filling, 'j') + "\xFF\xD9"; }

} // namespace

TEST_CASE("A full Bambu report becomes a status", "[FleetBambu]")
{
    const PrinterStatus status = full_report().status();

    CHECK(status.state == PrinterState::Printing);
    CHECK(status.job_name == "Benchy");
    CHECK_THAT(status.progress, WithinAbs(0.42, 1e-9));
    CHECK(status.seconds_left == 15 * 60); // the printer counts in minutes
    CHECK(status.layer == 3);
    CHECK(status.total_layers == 90);
    REQUIRE(status.nozzles.size() == 1);
    CHECK_THAT(status.nozzles[0].current, WithinAbs(219.5, 1e-9));
    CHECK(status.error_code.empty());

    REQUIRE(status.slots.size() == 5);
    CHECK(status.slots[0].label == "A1");
    CHECK(status.slots[0].loaded);
    CHECK(status.slots[0].name == "PLA Basic");
    CHECK(status.slots[0].color == "#FF0000");
    CHECK(status.slots[0].remaining_percent == 80);
    CHECK(status.slots[1].remaining_percent == -1);
    CHECK_FALSE(status.slots[3].loaded);
    CHECK(status.slots[4].external);
    CHECK(status.slots[4].material == "TPU");
}

TEST_CASE("A partial Bambu report only changes what it mentions", "[FleetBambu]")
{
    BambuReport report = full_report();
    const std::string change = update(R"("mc_percent":50,"ams":{"ams":[{"id":0,"tray":[{"id":1,"tray_color":"112233FF"}]}]})");
    REQUIRE(report.apply(change) == BambuReport::Kind::Update);

    const PrinterStatus status = report.status();
    CHECK_THAT(status.progress, WithinAbs(0.5, 1e-9));
    CHECK(status.job_name == "Benchy");
    REQUIRE(status.slots.size() == 5);
    CHECK(status.slots[0].color == "#FF0000");
    CHECK(status.slots[1].color == "#112233");
    CHECK(status.slots[1].material == "PETG");
}

TEST_CASE("A spool taken out of the AMS leaves an empty slot", "[FleetBambu]")
{
    const std::vector<std::string> shapes = {R"("ams":{"ams":[{"id":"0","tray":[{"id":"1","tray_type":"","tray_color":""}]}]})",
                                             R"("ams":{"ams":[{"id":"0","tray":[{"id":"1"}]}]})",
                                             R"("ams":{"ams":[{"id":"0","tray":[{"id":"1","state":9}]}]})",
                                             R"("ams":{"tray_exist_bits":"5"})"};
    const std::string              fields = shapes[GENERATE(0, 1, 2, 3)];
    CAPTURE(fields);
    BambuReport report = full_report();
    report.apply(update(fields));

    const auto slots = report.status().slots;
    REQUIRE(slots.size() == 5);
    CHECK_FALSE(slots[1].loaded);
    CHECK(slots[1].material.empty());
    CHECK(slots[0].loaded);
    CHECK(slots[2].loaded);
}

TEST_CASE("An unplugged AMS disappears from the slots", "[FleetBambu]")
{
    BambuReport report = full_report();
    report.apply(update(R"("ams":{"ams_exist_bits":"0"})"));

    const auto slots = report.status().slots;
    REQUIRE(slots.size() == 1);
    CHECK(slots[0].external);
}

TEST_CASE("A new full Bambu report replaces the old one", "[FleetBambu]")
{
    BambuReport report = full_report();
    const std::string fresh = R"({"print":{"command":"push_status","msg":0,"gcode_state":"IDLE"}})";
    REQUIRE(report.apply(fresh) == BambuReport::Kind::Full);
    CHECK(report.status().state == PrinterState::Idle);
    CHECK(report.status().slots.empty());
}

TEST_CASE("Broken and foreign messages don't touch the Bambu status", "[FleetBambu]")
{
    BambuReport report = full_report();
    for (const char* payload : {"", "{", "[]", "3", R"({"print":5})", R"({"info":{"command":"get_version"}})"})
        CHECK(report.apply(payload) == BambuReport::Kind::Ignored);
    CHECK(report.status().job_name == "Benchy");
}

TEST_CASE("A cancelled Bambu print leaves the printer free and a failed one doesn't", "[FleetBambu]")
{
    BambuReport report = full_report();
    report.apply(update(R"("gcode_state":"FAILED","print_error":50348044)")); // 0300400C, the task was cancelled
    CHECK(report.status().state == PrinterState::Idle);
    CHECK(report.status().error_code.empty());

    report.apply(update(R"("print_error":50364437)")); // 03008015
    CHECK(report.status().state == PrinterState::Error);
    CHECK(report.status().error_code == "03008015");
    CHECK_FALSE(report.status().message.empty());
}

TEST_CASE("A failed Bambu print is remembered after its error was confirmed on the screen", "[FleetBambu]")
{
    BambuReport report = full_report();
    report.apply(update(R"("gcode_state":"FAILED","print_error":50364437)"));
    CHECK_FALSE(report.status().last_print_failed); // not free yet, the error says it all

    report.apply(update(R"("print_error":0)"));
    CHECK(report.status().state == PrinterState::Idle);
    CHECK(report.status().last_print_failed);
    CHECK(report.status().job_name == "Benchy");

    report.apply(update(R"("gcode_state":"RUNNING")"));
    CHECK_FALSE(report.status().last_print_failed);
}

TEST_CASE("A cancelled Bambu print is not a failed one", "[FleetBambu]")
{
    BambuReport report = full_report();
    report.apply(update(R"("gcode_state":"FAILED","print_error":50348044)"));
    CHECK_FALSE(report.status().last_print_failed);
    report.apply(update(R"("print_error":0)"));
    CHECK_FALSE(report.status().last_print_failed);
}

TEST_CASE("The chamber light is read from the report and switched with ledctrl", "[FleetBambu]")
{
    BambuReport report = full_report();
    CHECK_FALSE(report.status().light.has_value());

    report.apply(update(R"("lights_report":[{"node":"work_light","mode":"off"},{"node":"chamber_light","mode":"on"}])"));
    CHECK(report.status().light == true);
    report.apply(update(R"("mc_percent":50)"));
    CHECK(report.status().light == true);
    report.apply(update(R"("lights_report":[{"node":"chamber_light","mode":"off"}])"));
    CHECK(report.status().light == false);

    const nlohmann::json command = bambu_light_command(true, "20001").at("system");
    CHECK(command.at("command") == "ledctrl");
    CHECK(command.at("led_node") == "chamber_light");
    CHECK(command.at("led_mode") == "on");
    CHECK(command.at("sequence_id") == "20001");
    CHECK(bambu_light_command(false, "1").at("system").at("led_mode") == "off");
}

TEST_CASE("Bambu speed levels and fan steps become percentages", "[FleetBambu]")
{
    BambuReport report = full_report();
    report.apply(update(R"("gcode_state":"RUNNING","spd_lvl":3,"cooling_fan_speed":"15","big_fan1_speed":"0")"));
    const PrinterStatus status   = report.status();
    const auto          value_of = [&status](SettingKind kind) {
        for (const Setting& setting : status.settings)
            if (setting.kind == kind)
                return setting.value;
        return -1.0;
    };
    CHECK(value_of(SettingKind::Speed) == 124);
    CHECK(value_of(SettingKind::PartFan) == 100);
    CHECK(value_of(SettingKind::SideFan) == 0);
}

TEST_CASE("Bambu settings go out as G-code and the speed as a level", "[FleetBambu]")
{
    const nlohmann::json bed = bambu_setting_command(SettingKind::Bed, 65, "7").at("print");
    CHECK(bed.at("command") == "gcode_line");
    CHECK(bed.at("param") == "M140 S65\n");
    CHECK(bed.at("sequence_id") == "7");
    CHECK(bambu_setting_command(SettingKind::ChamberFan, 100, "8").at("print").at("param") == "M106 P3 S255\n");

    const nlohmann::json speed = bambu_setting_command(SettingKind::Speed, 124, "9").at("print");
    CHECK(speed.at("command") == "print_speed");
    CHECK(speed.at("param") == "3");
}

TEST_CASE("Bambu slots count as known once the printer listed them", "[FleetBambu]")
{
    CHECK_FALSE(BambuReport().status().slots_known);
    CHECK(full_report().status().slots_known);
}

TEST_CASE("A Bambu slot that changed since the pairing stops the start", "[FleetBambu]")
{
    BambuReport    report = full_report();
    SlotAssignment picked;
    picked.slot = report.status().slots.at(0);
    REQUIRE(check_bambu_slots({picked}, report.status().slots).ok);

    SECTION("another colour") { report.apply(update(R"("ams":{"ams":[{"id":0,"tray":[{"id":0,"tray_color":"112233FF"}]}]})")); }
    SECTION("another material") { report.apply(update(R"("ams":{"ams":[{"id":0,"tray":[{"id":0,"tray_type":"ABS"}]}]})")); }
    SECTION("taken out") { report.apply(update(R"("ams":{"ams":[{"id":0,"tray":[{"id":0}]}]})")); }
    SECTION("the AMS is gone") { report.apply(update(R"("ams":{"ams_exist_bits":"0"})")); }

    const Result result = check_bambu_slots({picked}, report.status().slots);
    CHECK_FALSE(result.ok);
    CHECK(result.error.find("A1") != std::string::npos);
}

TEST_CASE("A cancelled Bambu send stops before it connects", "[FleetBambu]")
{
    PrinterRecord record;
    record.kind        = LinkKind::Bambu;
    record.host        = "127.0.0.1";
    record.serial      = "01P00A000000001";
    record.access_code = "12345678";
    SendRequest request;
    request.file_path   = "cube.gcode.3mf";
    request.start       = true;
    request.assignments = {pair_up(0, 0, 0)};
    const std::atomic<bool> cancelled{true};

    const Result result = make_link(record)->send(request, {}, cancelled);

    CHECK_FALSE(result.ok);
    CHECK_FALSE(result.start_sent);
    CHECK(result.error.find("Cancelled") != std::string::npos);
}

TEST_CASE("An unknown Bambu state counts as busy", "[FleetBambu]")
{
    BambuReport report = full_report();
    report.apply(update(R"("gcode_state":"DANCING")"));
    CHECK(report.status().state == PrinterState::Busy);
}

TEST_CASE("A Bambu refusal for missing Developer Mode is recognised", "[FleetBambu]")
{
    BambuReport report;
    const std::string unsigned_command = R"({"print":{"command":"project_file","sequence_id":"5","result":"failed",
                                             "reason":"mqtt message verify failed"}})";
    REQUIRE(report.apply(unsigned_command) == BambuReport::Kind::Reply);
    CHECK(report.reply().command == "project_file");
    CHECK(report.reply().sequence_id == "5");
    CHECK(report.reply().refused);
    CHECK(report.reply().needs_developer_mode);

    report.apply(R"({"print":{"command":"project_file","sequence_id":6,"result":"FAIL","reason":"bad file"}})");
    CHECK(report.reply().sequence_id == "6");
    CHECK(report.reply().refused);
    CHECK_FALSE(report.reply().needs_developer_mode);

    report.apply(R"({"print":{"command":"pause","sequence_id":"7","result":"success"}})");
    CHECK_FALSE(report.reply().refused);
}

TEST_CASE("The Developer Mode warning shows until the printer clears it", "[FleetBambu]")
{
    BambuReport report = full_report();
    report.apply(update(R"("hms":[{"attr":83887360,"code":65543}])")); // 0500050000010007
    CHECK(report.developer_mode_warning());
    CHECK(report.status().message.find("Developer Mode") != std::string::npos);

    report.apply(update(R"("hms":[])"));
    CHECK_FALSE(report.developer_mode_warning());
}

TEST_CASE("A Bambu job counts as started only when the printer works on that job", "[FleetBambu]")
{
    BambuReport report = full_report();
    CHECK(report.runs_job(77, "other"));
    CHECK(report.runs_job(1, "Benchy"));
    CHECK_FALSE(report.runs_job(1, "other"));

    report.apply(update(R"("gcode_state":"FINISH")"));
    CHECK_FALSE(report.runs_job(77, "Benchy"));
}

TEST_CASE("The error of a failed start is told from an old one", "[FleetBambu]")
{
    constexpr std::uint32_t NO_HOTEND_TABLE = 0x07018018;
    BambuReport             report          = full_report();
    CHECK_FALSE(report.has_new_error(0));

    report.apply(update(R"("gcode_state":"IDLE","print_error":117538840)")); // 07018018
    CHECK(report.has_new_error(0));
    CHECK_FALSE(report.has_new_error(NO_HOTEND_TABLE)); // still there from the last try
    report.apply(update(R"("gcode_state":"PREPARE")"));
    CHECK_FALSE(report.has_new_error(NO_HOTEND_TABLE));
    report.apply(update(R"("gcode_state":"PAUSE")"));
    CHECK(report.has_new_error(NO_HOTEND_TABLE)); // the same thing again

    report.apply(update(R"("print_error":0)"));
    CHECK_FALSE(report.has_new_error(NO_HOTEND_TABLE)); // paused by hand
}

TEST_CASE("The Bambu start command maps every project filament", "[FleetBambu]")
{
    SendRequest request;
    request.plate                  = 2;
    request.level_bed              = false;
    request.project_filament_count = 4;
    request.assignments            = {pair_up(0, 0, 2), pair_up(2, 1, 3), pair_up(3, 128, 0)};
    REQUIRE(check_bambu_assignments(request).ok);

    const nlohmann::json print = bambu_start_command(request, "Cube.gcode.3mf", 123, "20001").at("print");
    CHECK(print.at("command") == "project_file");
    CHECK(print.at("param") == "Metadata/plate_2.gcode");
    CHECK(print.at("subtask_name") == "Cube");
    CHECK(print.at("subtask_id") == "123");
    CHECK(print.at("bed_leveling") == false);
    CHECK(print.at("use_ams") == true);
    CHECK(print.at("ams_mapping") == nlohmann::json::parse("[2,-1,7,128]"));
    const auto detailed = nlohmann::json::parse(R"([{"ams_id":0,"slot_id":2},{"ams_id":255,"slot_id":255},
                                                    {"ams_id":1,"slot_id":3},{"ams_id":128,"slot_id":0}])");
    CHECK(print.at("ams_mapping2") == detailed);
}

TEST_CASE("The external spool starts without the AMS", "[FleetBambu]")
{
    SendRequest request;
    request.project_filament_count = 1;
    request.assignments            = {pair_up(0, 255, 0, true)};
    REQUIRE(check_bambu_assignments(request).ok);

    const nlohmann::json print = bambu_start_command(request, "Cube.gcode.3mf", 1, "1").at("print");
    CHECK(print.at("use_ams") == false);
    CHECK(print.at("ams_mapping") == nlohmann::json::parse("[-1]"));
    const auto detailed = nlohmann::json::parse(R"([{"ams_id":255,"slot_id":0}])");
    CHECK(print.at("ams_mapping2") == detailed);
}

TEST_CASE("Bambu pairings the printer can't print are refused", "[FleetBambu]")
{
    SendRequest request;
    CHECK_FALSE(check_bambu_assignments(request).ok);

    request.assignments = {pair_up(0, 0, 4)};
    CHECK_FALSE(check_bambu_assignments(request).ok);

    request.assignments = {pair_up(-1, 0, 0)};
    CHECK_FALSE(check_bambu_assignments(request).ok);

    request.assignments = {pair_up(0, 0, 0), pair_up(1, 255, 0, true)};
    CHECK_FALSE(check_bambu_assignments(request).ok);
}

TEST_CASE("Bambu uploads always get a printable file ending", "[FleetBambu]")
{
    CHECK(bambu_file_name("Cube") == "Cube.gcode.3mf");
    CHECK(bambu_file_name("Cube.gcode") == "Cube.gcode.3mf");
    CHECK(bambu_file_name("Cube.3mf") == "Cube.gcode.3mf");
    CHECK(bambu_file_name("Cube.gcode.3mf") == "Cube.gcode.3mf");
}

TEST_CASE("Upload problems name the storage the printer really has", "[FleetBambu][H2C]")
{
    CHECK(bambu_storage("01P00A000000001") == "SD card");
    CHECK(bambu_storage("31B00A000000001") == "USB stick");
    CHECK(bambu_storage("31b00a000000001") == "USB stick");
    CHECK(bambu_storage("09400A000000001") == "USB stick");

    for (const long reply : {452L, 550L, 552L, 553L}) {
        CAPTURE(reply);
        CHECK(ftp_reply_problem(reply, "USB stick").find("USB stick") != std::string::npos);
        CHECK(ftp_reply_problem(reply, "USB stick").find("SD card") == std::string::npos);
        CHECK(ftp_reply_problem(reply, "SD card").find("SD card") != std::string::npos);
    }
    CHECK(ftp_reply_problem(0, "SD card").empty());
}

TEST_CASE("A certificate of another printer is explained with both serials", "[FleetBambu]")
{
    BambuIdentity identity;
    identity.expected_serial = "01P00A000000001";
    CHECK(identity.problem().empty()); // nobody answered yet, that is no certificate problem

    identity.presented_serial = "01P00A000000002";
    CHECK(identity.problem().find("01P00A000000001") != std::string::npos);
    CHECK(identity.problem().find("01P00A000000002") != std::string::npos);

    identity.presented_serial = identity.expected_serial;
    CHECK(identity.problem().empty());
}

TEST_CASE("A Bambu broadcast gives address, serial and model", "[FleetBambu]")
{
    const auto printer = parse_bambu_ssdp("NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nLocation: 192.168.1.50\r\n"
                                          "NT: urn:bambulab-com:device:3dprinter:1\r\nUSN: 01P00A000000001\r\n"
                                          "DevModel.bambu.com: C12\r\nDevName.bambu.com: Shop P1S\r\n\r\n",
                                          "192.168.1.99");
    REQUIRE(printer.has_value());
    CHECK(printer->kind == LinkKind::Bambu);
    CHECK(printer->host == "192.168.1.50");
    CHECK(printer->serial == "01P00A000000001");
    CHECK(printer->model == "P1S");
    CHECK(printer->name == "Shop P1S");
    CHECK(printer->needs_code);
}

TEST_CASE("A Bambu broadcast without a usable address falls back to its sender", "[FleetBambu]")
{
    const auto printer = parse_bambu_ssdp("NT: urn:bambulab-com:device:3dprinter:1\r\nUSN: 01P1\r\nLocation: nowhere/x\r\n", "10.0.0.5");
    REQUIRE(printer.has_value());
    CHECK(printer->host == "10.0.0.5");
    CHECK_FALSE(printer->name.empty());
}

TEST_CASE("Broadcasts of other devices are ignored", "[FleetBambu]")
{
    CHECK_FALSE(parse_bambu_ssdp("", "10.0.0.5").has_value());
    CHECK_FALSE(parse_bambu_ssdp("NT: upnp:rootdevice\r\nUSN: 01P1\r\n", "10.0.0.5").has_value());
    CHECK_FALSE(parse_bambu_ssdp("NT: urn:bambulab-com:device:3dprinter:1\r\n", "10.0.0.5").has_value());
    // The serial ends up in topics and addresses, so nothing odd may come in through it
    CHECK_FALSE(parse_bambu_ssdp("NT: urn:bambulab-com:device:3dprinter:1\r\nUSN: a/#\r\n", "10.0.0.5").has_value());
}

TEST_CASE("The camera login has user and code at their fixed places", "[FleetBambu]")
{
    const std::string login = camera_login("12345678");
    REQUIRE(login.size() == 80);
    CHECK(login.substr(0, 8) == std::string("\x40\x00\x00\x00\x00\x30\x00\x00", 8));
    CHECK(login.substr(16, 5) == std::string("bblp\0", 5));
    CHECK(login.substr(48, 9) == std::string("12345678\0", 9));
    CHECK(camera_login(std::string(100, 'x')).size() == 80);
}

TEST_CASE("Camera pictures are cut out of the stream however it is split", "[FleetBambu]")
{
    const std::string stream = camera_frame(fake_jpeg(300)) + camera_frame(fake_jpeg(5));
    const std::size_t step   = GENERATE(std::size_t(1), std::size_t(17), std::size_t(10000));
    CAPTURE(step);

    std::vector<std::string> pictures;
    CameraFrameReader        reader(1000);
    for (std::size_t at = 0; at < stream.size(); at += step) {
        const std::string piece = stream.substr(at, step);
        REQUIRE(reader.feed(piece.data(), piece.size(), [&](const std::string& jpeg) { pictures.push_back(jpeg); }));
    }
    REQUIRE(pictures.size() == 2);
    CHECK(pictures[0] == fake_jpeg(300));
    CHECK(pictures[1] == fake_jpeg(5));
}

TEST_CASE("Camera data that is no picture is skipped", "[FleetBambu]")
{
    const std::string stream = camera_frame("not a jpeg") + camera_frame(fake_jpeg(5));
    int               count  = 0;
    CameraFrameReader reader(1000);
    CHECK(reader.feed(stream.data(), stream.size(), [&](const std::string&) { ++count; }));
    CHECK(count == 1);
}

TEST_CASE("A camera frame over the size limit ends the stream", "[FleetBambu]")
{
    const std::string frame = camera_frame(fake_jpeg(2000));
    CameraFrameReader reader(1000);
    CHECK_FALSE(reader.feed(frame.data(), 16, [](const std::string&) {}));

    CameraFrameReader other(1000);
    const std::string zeros(16, '\0');
    CHECK_FALSE(other.feed(zeros.data(), zeros.size(), [](const std::string&) {}));
}

TEST_CASE("Bambu slots go out with Bambu's own filament number", "[FleetBambu][SpoolEdit]")
{
    const SpoolType&     silk = *find_spool_type(LinkKind::Bambu, "Generic PLA Silk");
    const nlohmann::json ams  = bambu_spool_command({0, 2, silk.name, "#1e57c8"}, silk, "7").at("print");
    CHECK(ams.at("command") == "ams_filament_setting");
    CHECK(ams.at("sequence_id") == "7");
    CHECK(ams.at("ams_id") == 0);
    CHECK(ams.at("slot_id") == 2);
    CHECK(ams.at("tray_id") == 2);
    CHECK(ams.at("tray_info_idx") == "GFL96");
    CHECK(ams.at("tray_type") == "PLA");
    CHECK(ams.at("tray_color") == "1E57C8FF");
    CHECK(ams.at("nozzle_temp_min") == 190);
    CHECK(ams.at("nozzle_temp_max") == 240);

    const nlohmann::json external = bambu_spool_command({255, 0, silk.name, "#1E57C8"}, silk, "8").at("print");
    CHECK(external.at("ams_id") == 255);
    CHECK(external.at("slot_id") == 0);
    CHECK(external.at("tray_id") == 254);
}

TEST_CASE("Which Bambu slots can be changed", "[FleetBambu][SpoolEdit]")
{
    BambuReport report = full_report();
    report.apply(update(R"("gcode_state":"IDLE","ams":{"tray_exist_bits":"7","ams":[{"id":"0","tray":[
        {"id":"0","tag_uid":"C1A2B3D400000100"},{"id":"1","tag_uid":"0000000000000000","tray_info_idx":"GFG99"},
        {"id":"2","tray_type":"","tray_color":""}]}]})"));
    const std::vector<FilamentSlot> slots = report.status().slots;
    REQUIRE(slots.size() == 5);
    CHECK_FALSE(slots[0].editable); // Bambu's chip decides
    CHECK(slots[1].editable);
    CHECK(slots[2].editable); // a spool is in there, but nobody said which
    CHECK_FALSE(slots[3].editable);
    CHECK(slots[4].editable);

    const SpoolEdit red{0, 1, "Generic PETG", "#FF0000"};
    CHECK(check_spool_edit(LinkKind::Bambu, report.status(), red).ok);
    CHECK_FALSE(spool_edit_applied(LinkKind::Bambu, report.status(), red));
    report.apply(update(R"("ams":{"ams":[{"id":"0","tray":[{"id":"1","tray_type":"PETG","tray_info_idx":"GFG99","tray_color":"FF0000FF"}]}]})"));
    CHECK(spool_edit_applied(LinkKind::Bambu, report.status(), red));
    CHECK_FALSE(spool_edit_applied(LinkKind::Bambu, report.status(), {0, 1, "Generic PETG HF", "#FF0000"}));
}

namespace {

int packed(int current, int target) { return (target << 16) | current; }

// Put together from what Orca's DeviceCore reads, not recorded from a printer. AMS A is plugged into the left head, B
// into the right one. Hotend 17 sits on the right head and is therefore missing from the rack.
std::string h2c_report()
{
    using json = nlohmann::json;
    const auto tray = [](const char* id, const char* color) { return json{{"id", id}, {"tray_type", "PLA"}, {"tray_color", color}}; };
    json print{{"command", "push_status"}, {"msg", 0}, {"gcode_state", "IDLE"}, {"nozzle_temper", 25}, {"nozzle_target_temper", 0}};
    print["ams"] = {{"ams_exist_bits", "3"}, {"tray_exist_bits", "33"},
                    {"ams", {{{"id", "0"}, {"info", "10000103"}, {"tray", {tray("0", "FF0000FF"), tray("1", "FFFFFFFF")}}},
                             {{"id", "1"}, {"info", "10000003"}, {"tray", {tray("0", "000000FF"), tray("1", "0000FFFF")}}}}}};
    print["vir_slot"] = {{{"id", "255"}, {"tray_type", "PETG"}, {"tray_color", "00FF00FF"}}, {{"id", "254"}, {"tray_type", ""}}};
    print["device"]   = {{"extruder", {{"state", 2}, {"info", {{{"id", 0}, {"temp", packed(219, 220)}}, {{"id", 1}, {"temp", 31}}}}}},
                         {"bed", {{"info", {{"temp", packed(58, 60)}}}}},
                         {"ctc", {{"info", {{"temp", packed(36, 45)}}}}},
                         {"nozzle", {{"info", {{{"id", 0}, {"diameter", 0.4}, {"type", "HS01"}}, {{"id", 1}, {"diameter", 0.4}, {"type", "HS01"}},
                                               {{"id", 16}, {"diameter", 0.4}, {"type", "HS01"}}, {{"id", 18}, {"diameter", 0.2}, {"type", "HS01"}},
                                               {{"id", 19}, {"diameter", 0}, {"type", "N/A"}}}}}}};
    return json{{"print", print}}.dump();
}

BambuReport h2c()
{
    BambuReport report;
    REQUIRE(report.apply(h2c_report()) == BambuReport::Kind::Full);
    return report;
}

} // namespace

TEST_CASE("An H2C reports both heads, the bed and the chamber", "[FleetBambu][H2C]")
{
    const PrinterStatus status = h2c().status();
    REQUIRE(status.nozzles.size() == 2);
    CHECK(status.nozzles[RIGHT_HEAD].current == 219);
    CHECK(status.nozzles[RIGHT_HEAD].target == 220);
    CHECK(status.nozzles[LEFT_HEAD].current == 31);
    CHECK(status.nozzles[LEFT_HEAD].target == 0);
    CHECK(status.bed.current == 58);
    CHECK(status.bed.target == 60);
    REQUIRE(status.chamber);
    CHECK(status.chamber->current == 36);
}

TEST_CASE("An H2C update for one head leaves the other alone", "[FleetBambu][H2C]")
{
    BambuReport report = h2c();
    report.apply(update(R"("device":{"extruder":{"info":[{"id":1,"temp":14418150}]}})")); // 220 * 65536 + 230
    const PrinterStatus status = report.status();
    CHECK(status.nozzles[LEFT_HEAD].current == 230);
    CHECK(status.nozzles[LEFT_HEAD].target == 220);
    CHECK(status.nozzles[RIGHT_HEAD].current == 219);
    CHECK(status.bed.target == 60);
    CHECK(status.hotends.size() == 4);
}

TEST_CASE("H2C slots know which head they feed", "[FleetBambu][H2C]")
{
    const auto slots = h2c().status().slots;
    REQUIRE(slots.size() == 6);
    CHECK(slots[0].label == "A1 (left)");
    CHECK(slots[0].head == LEFT_HEAD);
    CHECK(slots[2].label == "B1 (right)");
    CHECK(slots[2].head == RIGHT_HEAD);
    CHECK(slots[4].external);
    CHECK(slots[4].unit == 255);
    CHECK(slots[4].head == RIGHT_HEAD);
    CHECK(slots[4].material == "PETG");
    CHECK(slots[5].unit == 254);
    CHECK(slots[5].head == LEFT_HEAD);
    CHECK_FALSE(slots[5].loaded);
}

TEST_CASE("An AMS that moved to the other H2C head stops the start", "[FleetBambu][H2C]")
{
    BambuReport    report = h2c();
    SlotAssignment picked;
    picked.slot = report.status().slots.at(0);
    REQUIRE(picked.slot.head == LEFT_HEAD);
    REQUIRE(check_bambu_slots({picked}, report.status().slots).ok);

    SECTION("plugged into the right one") { report.apply(update(R"("ams":{"ams":[{"id":"0","info":"10000003"}]})")); }
    SECTION("not assigned yet") { report.apply(update(R"("ams":{"ams":[{"id":"0","info":"10000E03"}]})")); }
    SECTION("paired before the head was known") { picked.slot.head = ANY_HEAD; }

    const Result result = check_bambu_slots({picked}, report.status().slots);
    CHECK_FALSE(result.ok);
    CHECK(result.error.find("A1") != std::string::npos);
}

TEST_CASE("The hotends of an H2C are counted without the empty places", "[FleetBambu][H2C]")
{
    BambuReport report = h2c();
    CHECK(report.has_hotend_rack());
    const auto hotends = report.status().hotends;
    REQUIRE(hotends.size() == 4);
    CHECK(std::count_if(hotends.begin(), hotends.end(), [](const Hotend& h) { return h.head == RIGHT_HEAD && h.diameter > 0.3; }) == 2);
}

TEST_CASE("A printer with one head stays as it was, whatever new fields it sends", "[FleetBambu][H2C]")
{
    BambuReport report = full_report();
    report.apply(update(R"("device":{"extruder":{"info":[{"id":0,"temp":100}]},"bed_temp":70},
        "vir_slot":[{"id":"255","tray_type":"PLA"}],"ams":{"ams":[{"id":"0","info":"103","tray":[]}]})"));
    const PrinterStatus status = report.status();
    REQUIRE(status.nozzles.size() == 1);
    CHECK_THAT(status.nozzles[0].current, WithinAbs(219.5, 1e-9));
    CHECK(status.bed.current == 60);
    CHECK_FALSE(status.chamber);
    CHECK_FALSE(report.has_hotend_rack());
    CHECK(status.hotends.empty());
    REQUIRE(status.slots.size() == 5);
    CHECK(status.slots[0].label == "A1");
    CHECK(status.slots[0].head == ANY_HEAD);
    CHECK(status.slots[4].material == "TPU");
}

TEST_CASE("H2C heaters are set by head and go hotter than a P1S", "[FleetBambu][H2C]")
{
    const PrinterStatus status = h2c().status();
    CHECK(check_setting(status, SettingKind::Nozzle, LEFT_HEAD, 340).ok);
    CHECK_FALSE(check_setting(status, SettingKind::Nozzle, LEFT_HEAD, 351).ok);
    CHECK(check_setting(status, SettingKind::Bed, 0, 120).ok);
    CHECK_FALSE(check_setting(full_report().status(), SettingKind::Bed, 0, 120).ok);

    const auto command = bambu_setting_command(SettingKind::Nozzle, 250, "7", LEFT_HEAD)["print"];
    CHECK(command["command"] == "set_nozzle_temp");
    CHECK(command["extruder_index"] == 1);
    CHECK(command["target_temp"] == 250);
}

TEST_CASE("The H2C is asked for its hotends and its answer is read", "[FleetBambu][H2C]")
{
    const auto asked = bambu_nozzle_request({{0, 1, "0.4", "Standard"}, {1, 2, "0.4", "TPU High Flow"}}, "9")["print"];
    CHECK(asked["command"] == "get_auto_nozzle_mapping");
    CHECK(asked["version"] == 1);
    REQUIRE(asked["group_info"].size() == 2);
    CHECK(asked["group_info"][0]["ext"] == 1);
    CHECK_THAT(asked["group_info"][0]["dia"].get<double>(), WithinAbs(0.4, 1e-9));
    CHECK(asked["group_info"][1]["vol"] == "TPU Flow");

    BambuReport report = h2c();
    REQUIRE(report.apply(R"({"print":{"command":"get_auto_nozzle_mapping","sequence_id":"9","result":"success","mapping":[1,17,-1]}})") ==
            BambuReport::Kind::Reply);
    CHECK_FALSE(report.reply().refused);
    CHECK(report.reply().nozzle_mapping == std::vector<int>{1, 17, -1});
}

// The printer answers per group. Handed back like that, a black plate whose black was colour 2 stopped with "Failed to get
// filament-hotend mapping table".
TEST_CASE("The H2C gets its hotends per colour, not per group", "[FleetBambu][H2C]")
{
    const auto colour = [](int index, int group) {
        ProjectFilament filament;
        filament.index        = index;
        filament.nozzle_group = group;
        return filament;
    };
    const std::vector<int> answer{1, 17, 20, -1};

    SECTION("only the left hotend: the list is left out")
    {
        const auto nozzles = nozzles_by_filament({colour(1, 0)}, {1, -1, -1});
        REQUIRE(nozzles);
        CHECK(nozzles->empty());
        CHECK_FALSE(bambu_start_command(SendRequest(), "a.gcode.3mf", 5, "10", *nozzles)["print"].contains("nozzle_mapping"));
    }
    SECTION("both heads: one entry per colour, 32 in all")
    {
        const auto nozzles = nozzles_by_filament({colour(0, 2), colour(1, 0), colour(3, 1), colour(4, 2)}, answer);
        REQUIRE(nozzles);
        std::vector<int> expected(32, -1);
        expected[0] = 20, expected[1] = 1, expected[3] = 17, expected[4] = 20;
        CHECK(*nozzles == expected);
        CHECK(bambu_start_command(SendRequest(), "a.gcode.3mf", 5, "10", *nozzles)["print"]["nozzle_mapping"] == nlohmann::json(expected));
    }
    SECTION("only the right one, from the rack")
    {
        const auto nozzles = nozzles_by_filament({colour(1, 0)}, {17});
        REQUIRE(nozzles);
        REQUIRE(nozzles->size() == 32);
        CHECK((*nozzles)[0] == -1);
        CHECK((*nozzles)[1] == 17);
    }
    SECTION("a colour without a hotend stops it")
    {
        CHECK_FALSE(nozzles_by_filament({colour(0, 0), colour(1, 3)}, answer)); // the printer had none
        CHECK_FALSE(nozzles_by_filament({colour(0, 4)}, answer));
        CHECK_FALSE(nozzles_by_filament({colour(0, -1)}, answer));
        CHECK_FALSE(nozzles_by_filament({colour(32, 0)}, answer));
        CHECK_FALSE(nozzles_by_filament({}, answer));
    }
}

TEST_CASE("The H2C start command can mix both spool holders with the AMS", "[FleetBambu][H2C]")
{
    SendRequest request;
    request.assignments = {pair_up(0, 1, 2), pair_up(1, 255, 0, true), pair_up(2, 254, 0, true)};
    request.assignments[0].slot.head = RIGHT_HEAD;
    request.assignments[1].slot.head = RIGHT_HEAD;
    request.assignments[2].slot.head = LEFT_HEAD;
    CHECK(check_bambu_assignments(request).ok);

    const auto print = bambu_start_command(request, "a.gcode.3mf", 5, "10")["print"];
    CHECK(print["url"] == "ftp://a.gcode.3mf");
    CHECK(print["use_ams"] == true);
    CHECK(print["ams_mapping"] == nlohmann::json({6, -1, -1}));
    CHECK(print["ams_mapping2"][1]["ams_id"] == 255);
    CHECK(print["ams_mapping2"][2]["ams_id"] == 254);
    CHECK(print["ams_mapping2"][2]["slot_id"] == 0);
    CHECK(print["extrude_cali_manual_mode"] == 0);
    CHECK_FALSE(print.contains("nozzle_mapping"));
}

TEST_CASE("The P1S start command has nothing of the H2C in it", "[FleetBambu][H2C]")
{
    SendRequest request;
    request.assignments = {pair_up(0, 0, 1)};
    const auto print    = bambu_start_command(request, "a.gcode.3mf", 5, "10")["print"];
    CHECK(print["url"] == "file:///sdcard/a.gcode.3mf");
    CHECK(print["extrude_cali_flag"] == 0);
    CHECK_FALSE(print.contains("nozzle_mapping"));
    CHECK_FALSE(print.contains("nozzle_offset_cali"));
    CHECK_FALSE(print.contains("extrude_cali_manual_mode"));
}

TEST_CASE("A colour sliced for the other H2C head isn't sent", "[FleetBambu][H2C]")
{
    SendRequest request;
    request.assignments = {pair_up(0, 0, 0)};
    request.assignments[0].slot.head     = LEFT_HEAD;
    request.assignments[0].filament.head = RIGHT_HEAD;
    CHECK_FALSE(check_bambu_assignments(request).ok);
}

TEST_CASE("Both numbers of the H2C are recognised", "[FleetBambu][H2C]")
{
    const std::string code   = GENERATE("O1C", "O1C2");
    const auto        found  = parse_bambu_ssdp("NOTIFY * HTTP/1.1\r\nNT: urn:bambulab-com:device:3dprinter:1\r\nUSN: 31B0000000000\r\n"
                                                "Location: 192.168.1.50\r\nDevModel.bambu.com: " + code + "\r\n\r\n", "192.168.1.50");
    REQUIRE(found);
    CHECK(found->model == "H2C");
}

// Recorded from an idle H2C on firmware 01.03.00.00, with the serials taken out.
TEST_CASE("The report of a real H2C is read right", "[FleetBambu][H2C]")
{
    std::ifstream file(std::string(TEST_DATA_DIR) + "/fleet/h2c_status.json");
    REQUIRE(file);
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    BambuReport       report;
    REQUIRE(report.apply(text) == BambuReport::Kind::Full);
    const PrinterStatus status = report.status();

    CHECK(status.state == PrinterState::Idle);
    CHECK(status.bed_type == "Textured PEI Plate");
    // A plate we can't name must not raise a warning about the wrong one.
    REQUIRE(report.apply(R"({"print":{"command":"push_status","msg":1,"device":{"plate":{"cur_id":"P9999"}}}})") != BambuReport::Kind::Ignored);
    CHECK(report.status().bed_type.empty());
    REQUIRE(status.nozzles.size() == 2);
    CHECK(status.nozzles[RIGHT_HEAD].current == 29);
    CHECK(status.nozzles[LEFT_HEAD].current == 25);
    CHECK(status.bed.current == 26);
    REQUIRE(status.chamber);
    CHECK(status.chamber->current == 24);

    REQUIRE(status.slots.size() == 10);
    CHECK(status.slots[0].label == "A1 (left)");
    CHECK_FALSE(status.slots[0].loaded);
    CHECK(status.slots[1].color == "#FFFFFF");
    CHECK(status.slots[1].head == LEFT_HEAD);
    CHECK_FALSE(status.slots[3].loaded); // a spool nobody has named yet
    CHECK(status.slots[3].editable);
    CHECK(status.slots[4].label == "B1 (right)");
    CHECK(status.slots[4].color == "#F98C36");
    CHECK(status.slots[7].head == RIGHT_HEAD);
    CHECK(status.slots[8].external);
    CHECK(status.slots[9].external);

    // The right head holds a 0.4, and three more of those are in the rack with a 0.2 and a 0.6.
    const auto right = [&status](double diameter) {
        return std::count_if(status.hotends.begin(), status.hotends.end(), [diameter](const Hotend& hotend) {
            return hotend.head == RIGHT_HEAD && std::abs(hotend.diameter - diameter) < 0.01;
        });
    };
    CHECK(report.has_hotend_rack());
    CHECK(status.hotends.size() == 7);
    CHECK(right(0.2) == 1);
    CHECK(right(0.4) == 4);
    CHECK(right(0.6) == 1);
}
