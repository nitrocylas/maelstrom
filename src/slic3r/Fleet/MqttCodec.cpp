#include "MqttCodec.hpp"

#include <stdexcept>

namespace Slic3r::Fleet::Mqtt {

namespace {

constexpr std::size_t MAX_STRING           = 0xFFFF;
constexpr std::size_t MAX_REMAINING_LENGTH = 268435455; // what four length bytes can hold
constexpr int         MAX_LENGTH_BYTES     = 4;

constexpr char          PROTOCOL_NAME[]   = "MQTT";
constexpr unsigned char PROTOCOL_LEVEL    = 4;    // 3.1.1
constexpr unsigned char CONNECT_FLAGS     = 0xC2; // user name, password, clean session
constexpr unsigned char PUBLISH_QOS1      = 0x02;
constexpr unsigned char SUBSCRIBE_FLAGS   = 0x02; // fixed by the standard

void put_u16(std::string& out, std::size_t value)
{
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
    out.push_back(static_cast<char>(value & 0xFF));
}

void put_string(std::string& out, const std::string& text)
{
    if (text.size() > MAX_STRING)
        throw std::length_error("MQTT string is too long");
    put_u16(out, text.size());
    out += text;
}

std::uint16_t get_u16(const std::string& data, std::size_t at)
{
    return static_cast<std::uint16_t>((static_cast<unsigned char>(data[at]) << 8) | static_cast<unsigned char>(data[at + 1]));
}

std::string frame(PacketType type, unsigned char flags, const std::string& body)
{
    if (body.size() > MAX_REMAINING_LENGTH)
        throw std::length_error("MQTT packet is too long");

    std::string out;
    out.reserve(body.size() + 1 + MAX_LENGTH_BYTES);
    out.push_back(static_cast<char>((static_cast<unsigned char>(type) << 4) | flags));
    std::size_t left = body.size();
    do {
        unsigned char digit = left & 0x7F;
        left >>= 7;
        if (left > 0)
            digit |= 0x80;
        out.push_back(static_cast<char>(digit));
    } while (left > 0);
    out += body;
    return out;
}

} // namespace

std::string encode_connect(const std::string& client_id, const std::string& user, const std::string& password,
                           std::uint16_t keep_alive_seconds)
{
    std::string body;
    put_string(body, PROTOCOL_NAME);
    body.push_back(static_cast<char>(PROTOCOL_LEVEL));
    body.push_back(static_cast<char>(CONNECT_FLAGS));
    put_u16(body, keep_alive_seconds);
    put_string(body, client_id);
    put_string(body, user);
    put_string(body, password);
    return frame(PacketType::Connect, 0, body);
}

std::string encode_subscribe(std::uint16_t packet_id, const std::string& topic)
{
    std::string body;
    put_u16(body, packet_id);
    put_string(body, topic);
    body.push_back(0); // QoS 0: status comes every second or so, a lost one doesn't matter
    return frame(PacketType::Subscribe, SUBSCRIBE_FLAGS, body);
}

std::string encode_publish(std::uint16_t packet_id, const std::string& topic, const std::string& payload)
{
    std::string body;
    put_string(body, topic);
    put_u16(body, packet_id);
    body += payload;
    return frame(PacketType::Publish, PUBLISH_QOS1, body);
}

std::string encode_puback(std::uint16_t packet_id)
{
    std::string body;
    put_u16(body, packet_id);
    return frame(PacketType::PubAck, 0, body);
}

std::string encode_ping() { return frame(PacketType::PingReq, 0, {}); }

std::string encode_disconnect() { return frame(PacketType::Disconnect, 0, {}); }

std::optional<Message> read_publish(const Packet& packet)
{
    if (packet.type != PacketType::Publish || packet.body.size() < 2)
        return std::nullopt;

    Message           message;
    const std::size_t topic_size = get_u16(packet.body, 0);
    std::size_t       at         = 2 + topic_size;
    if (packet.body.size() < at)
        return std::nullopt;
    message.topic = packet.body.substr(2, topic_size);
    message.qos   = (packet.flags >> 1) & 0x03;
    if (message.qos > 0) {
        if (packet.body.size() < at + 2)
            return std::nullopt;
        message.packet_id = get_u16(packet.body, at);
        at += 2;
    }
    message.payload = packet.body.substr(at);
    return message;
}

std::optional<int> read_connack(const Packet& packet)
{
    if (packet.type != PacketType::ConnAck || packet.body.size() < 2)
        return std::nullopt;
    return static_cast<unsigned char>(packet.body[1]);
}

std::optional<int> read_suback(const Packet& packet)
{
    if (packet.type != PacketType::SubAck || packet.body.size() < 3)
        return std::nullopt;
    return static_cast<unsigned char>(packet.body[2]); // we only ever ask for one topic at a time
}

void PacketReader::feed(const char* data, std::size_t size)
{
    if (m_failed)
        return;
    if (m_start > 0) {
        m_buffer.erase(0, m_start);
        m_start = 0;
    }
    m_buffer.append(data, size);
}

std::optional<Packet> PacketReader::next()
{
    const std::size_t available = buffered();
    if (m_failed || available < 2)
        return std::nullopt;

    std::size_t length       = 0;
    std::size_t header       = 1;
    bool        length_known = false;
    for (int i = 0; i < MAX_LENGTH_BYTES && header < available; ++i) {
        const auto digit = static_cast<unsigned char>(m_buffer[m_start + header]);
        ++header;
        length |= static_cast<std::size_t>(digit & 0x7F) << (7 * i);
        if ((digit & 0x80) == 0) {
            length_known = true;
            break;
        }
    }
    const bool length_too_long = !length_known && header == 1 + MAX_LENGTH_BYTES;
    if (length_too_long || (length_known && length > m_max_packet)) {
        reset();
        m_failed = true;
        return std::nullopt;
    }
    if (!length_known || available < header + length)
        return std::nullopt;

    const auto first = static_cast<unsigned char>(m_buffer[m_start]);
    Packet     packet;
    packet.type  = static_cast<PacketType>(first >> 4);
    packet.flags = first & 0x0F;
    packet.body  = m_buffer.substr(m_start + header, length);
    m_start += header + length;
    return packet;
}

void PacketReader::reset()
{
    // Assigning a fresh string gives the memory back, clear() would keep it.
    m_buffer = std::string();
    m_start  = 0;
    m_failed = false;
}

} // namespace Slic3r::Fleet::Mqtt
