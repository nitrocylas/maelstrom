#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

// Just enough MQTT 3.1.1 to talk to a Bambu printer. Only turns packets into bytes and back,
// the socket lives in BambuLink, so all of this can be tested without a printer.
namespace Slic3r::Fleet::Mqtt {

enum class PacketType : std::uint8_t {
    Connect    = 1,
    ConnAck    = 2,
    Publish    = 3,
    PubAck     = 4,
    Subscribe  = 8,
    SubAck     = 9,
    PingReq    = 12,
    PingResp   = 13,
    Disconnect = 14
};

struct Packet
{
    PacketType   type  = PacketType::PingResp;
    std::uint8_t flags = 0; // low half of the first byte
    std::string  body;
};

struct Message
{
    std::string   topic;
    std::string   payload;
    int           qos       = 0;
    std::uint16_t packet_id = 0; // only for qos 1 and up
};

// CONNACK return codes that mean the access code is wrong or was refused.
constexpr int BAD_CREDENTIALS = 4;
constexpr int NOT_AUTHORIZED  = 5;

// SUBACK answers with this instead of a QoS when it refuses a topic.
constexpr int SUBSCRIBE_REFUSED = 0x80;

// These throw std::length_error when a string can't be written as MQTT.
std::string encode_connect(const std::string& client_id, const std::string& user, const std::string& password,
                           std::uint16_t keep_alive_seconds);
std::string encode_subscribe(std::uint16_t packet_id, const std::string& topic); // QoS 0
std::string encode_publish(std::uint16_t packet_id, const std::string& topic, const std::string& payload); // QoS 1
std::string encode_puback(std::uint16_t packet_id);
std::string encode_ping();
std::string encode_disconnect();

// Empty when the packet is of another type or cut short.
std::optional<Message>       read_publish(const Packet& packet);
std::optional<int>           read_connack(const Packet& packet); // the return code, 0 = welcome
std::optional<int>           read_suback(const Packet& packet);  // granted QoS or SUBSCRIBE_REFUSED

// Cuts a TCP stream back into packets. A packet can arrive in pieces and several can arrive at once.
class PacketReader
{
public:
    explicit PacketReader(std::size_t max_packet) : m_max_packet(max_packet) {}

    void feed(const char* data, std::size_t size);

    // Empty when the next packet isn't complete yet. After failed() the stream can't be trusted
    // anymore and the connection has to be dropped.
    std::optional<Packet> next();

    bool        failed() const { return m_failed; }
    std::size_t buffered() const { return m_buffer.size() - m_start; }
    void        reset();

private:
    std::size_t m_max_packet;
    std::string m_buffer;
    std::size_t m_start  = 0; // everything before this was already handed out
    bool        m_failed = false;
};

} // namespace Slic3r::Fleet::Mqtt
