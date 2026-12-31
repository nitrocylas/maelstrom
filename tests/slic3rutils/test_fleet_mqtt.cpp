#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "slic3r/Fleet/MqttCodec.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>

using namespace Slic3r::Fleet;

namespace {

constexpr std::size_t LIMIT = 64 * 1024;

// What a printer sends for a status. Same bytes as our own publish, except that it uses QoS 0.
std::string status_packet(const std::string& topic, const std::string& payload)
{
    std::string body;
    body.push_back(static_cast<char>(topic.size() >> 8));
    body.push_back(static_cast<char>(topic.size() & 0xFF));
    body += topic + payload;
    REQUIRE(body.size() < 128);
    return std::string(1, '\x30') + static_cast<char>(body.size()) + body;
}

} // namespace

TEST_CASE("An MQTT login carries user, password and a clean session", "[FleetMqtt]")
{
    const std::string packet = Mqtt::encode_connect("me", "bblp", "12345678", 60);

    const std::string expected = std::string("\x10\x1E\x00\x04MQTT\x04\xC2\x00\x3C", 12) + std::string("\x00\x02me", 4) +
                                 std::string("\x00\x04", 2) + "bblp" + std::string("\x00\x08", 2) + "12345678";
    CHECK(packet == expected);
}

TEST_CASE("MQTT strings that don't fit the protocol are refused", "[FleetMqtt]")
{
    CHECK_THROWS_AS(Mqtt::encode_subscribe(1, std::string(70000, 'x')), std::length_error);
}

TEST_CASE("A published message survives the trip through the MQTT codec", "[FleetMqtt]")
{
    // Around the sizes where the length field grows by a byte
    const std::size_t payload_size = static_cast<std::size_t>(GENERATE(0, 100, 127, 128, 16383, 16384, 40000));
    CAPTURE(payload_size);
    const std::string payload(payload_size, 'p');
    const std::string bytes = Mqtt::encode_publish(0x1234, "device/X/request", payload);

    Mqtt::PacketReader reader(LIMIT);
    reader.feed(bytes.data(), bytes.size());
    const auto packet = reader.next();
    REQUIRE(packet.has_value());
    const auto message = Mqtt::read_publish(*packet);
    REQUIRE(message.has_value());
    CHECK(message->topic == "device/X/request");
    CHECK(message->qos == 1);
    CHECK(message->packet_id == 0x1234);
    CHECK(message->payload == payload);
    CHECK(reader.buffered() == 0);
}

TEST_CASE("An MQTT packet that arrives byte by byte is put back together", "[FleetMqtt]")
{
    const std::string  bytes = Mqtt::encode_publish(7, "topic", std::string(300, 'a'));
    Mqtt::PacketReader reader(LIMIT);
    for (std::size_t i = 0; i + 1 < bytes.size(); ++i) {
        reader.feed(&bytes[i], 1);
        REQUIRE_FALSE(reader.next().has_value());
    }
    reader.feed(&bytes.back(), 1);

    const auto packet = reader.next();
    REQUIRE(packet.has_value());
    CHECK(packet->type == Mqtt::PacketType::Publish);
    CHECK_FALSE(reader.failed());
}

TEST_CASE("Several MQTT packets in one read come out one by one", "[FleetMqtt]")
{
    const std::string last  = status_packet("t", "two");
    const std::string bytes = status_packet("t", "one") + std::string("\xD0\x00", 2) + last.substr(0, 3);

    Mqtt::PacketReader reader(LIMIT);
    reader.feed(bytes.data(), bytes.size());

    const auto first = reader.next();
    REQUIRE(first.has_value());
    CHECK(Mqtt::read_publish(*first)->payload == "one");
    const auto ping = reader.next();
    REQUIRE(ping.has_value());
    CHECK(ping->type == Mqtt::PacketType::PingResp);
    CHECK_FALSE(reader.next().has_value());

    reader.feed(last.data() + 3, last.size() - 3);
    const auto second = reader.next();
    REQUIRE(second.has_value());
    CHECK(Mqtt::read_publish(*second)->payload == "two");
}

TEST_CASE("An MQTT packet over the size limit is refused before its content arrives", "[FleetMqtt]")
{
    const std::string  bytes = Mqtt::encode_publish(1, "t", std::string(2000, 'x'));
    Mqtt::PacketReader reader(1000);
    reader.feed(bytes.data(), 4);

    CHECK_FALSE(reader.next().has_value());
    CHECK(reader.failed());

    // and nothing piles up afterwards
    reader.feed(bytes.data(), bytes.size());
    CHECK(reader.buffered() == 0);
}

TEST_CASE("An MQTT length that never ends is refused", "[FleetMqtt]")
{
    Mqtt::PacketReader reader(LIMIT);
    reader.feed("\x30\xFF\xFF\xFF\xFF", 5);
    CHECK_FALSE(reader.next().has_value());
    CHECK(reader.failed());

    reader.reset();
    CHECK_FALSE(reader.failed());
}

TEST_CASE("MQTT answers give their return code", "[FleetMqtt]")
{
    Mqtt::Packet packet;
    packet.type = Mqtt::PacketType::ConnAck;
    packet.body = std::string("\x00\x05", 2);
    CHECK(Mqtt::read_connack(packet) == Mqtt::NOT_AUTHORIZED);
    CHECK_FALSE(Mqtt::read_suback(packet).has_value());

    packet.type = Mqtt::PacketType::SubAck;
    packet.body = std::string("\x00\x01\x80", 3);
    CHECK(Mqtt::read_suback(packet) == Mqtt::SUBSCRIBE_REFUSED);
}

TEST_CASE("A cut short MQTT message is ignored", "[FleetMqtt]")
{
    Mqtt::Packet packet;
    packet.type = Mqtt::PacketType::Publish;
    packet.body = std::string("\x00\x09top", 5);
    CHECK_FALSE(Mqtt::read_publish(packet).has_value());

    packet.flags = 0x02; // QoS 1, but the packet id is missing
    packet.body  = std::string("\x00\x03top", 5);
    CHECK_FALSE(Mqtt::read_publish(packet).has_value());
}
