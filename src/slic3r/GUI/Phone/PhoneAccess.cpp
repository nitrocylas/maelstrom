#include "PhoneAccess.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <stdexcept>

namespace Slic3r::GUI::Phone {

using nlohmann::json;

namespace {

constexpr std::size_t KEY_BYTES     = 32;
constexpr std::size_t ID_BYTES      = 8;
constexpr std::size_t MAX_NAME      = 60;
constexpr std::uint32_t CODES       = 1'000'000; // six digits

std::string to_hex(const unsigned char* bytes, std::size_t count)
{
    static constexpr char DIGITS[] = "0123456789abcdef";
    std::string           text;
    for (std::size_t i = 0; i < count; ++i) {
        text += DIGITS[bytes[i] >> 4];
        text += DIGITS[bytes[i] & 15];
    }
    return text;
}

template<std::size_t N> std::array<unsigned char, N> random_bytes()
{
    std::array<unsigned char, N> bytes{};
    if (RAND_bytes(bytes.data(), int(N)) != 1)
        throw std::runtime_error("Windows gave no random numbers");
    return bytes;
}

std::string hash_of(const std::string& key)
{
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(key.data()), key.size(), hash);
    return to_hex(hash, sizeof(hash));
}

// Takes as long for a nearly right one as for a wrong one.
bool is_same(const std::string& a, const std::string& b) { return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0; }

} // namespace

bool PhoneAccess::load(std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_phones.clear();
    if (!boost::filesystem::exists(m_file))
        return true;
    try {
        boost::nowide::ifstream in(m_file, std::ios::binary);
        const json              list = json::parse(in); // named, or it is gone before the loop reads it
        for (const json& phone : list.at("phones"))
            m_phones.push_back({phone.at("id").get<std::string>(), phone.at("name").get<std::string>(), phone.at("key_hash").get<std::string>(),
                                phone.at("paired").get<std::time_t>()});
        return true;
    } catch (const std::exception& ex) {
        m_phones.clear();
        error = std::string("The list of phones can't be read, pair yours again: ") + ex.what();
        return false;
    }
}

bool PhoneAccess::save(const std::vector<PairedPhone>& phones, std::string& error) const
{
    json list = json::array();
    for (const PairedPhone& phone : phones)
        list.push_back(json{{"id", phone.id}, {"name", phone.name}, {"key_hash", phone.key_hash}, {"paired", phone.paired}});
    const std::string fresh = m_file + ".new";
    {
        boost::nowide::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << json{{"phones", std::move(list)}}.dump(1);
        out.close();
        if (!out) {
            error = "The list of phones couldn't be saved.";
            return false;
        }
    }
    boost::system::error_code failed;
    boost::filesystem::rename(fresh, m_file, failed);
    if (failed)
        error = "The list of phones couldn't be saved: " + failed.message();
    return !failed;
}

std::string PhoneAccess::new_code(Clock::time_point now)
{
    // Anything above the last full million would make the low codes a little more likely.
    constexpr std::uint32_t FAIR = UINT32_MAX - UINT32_MAX % CODES;
    std::uint32_t           number;
    do {
        const auto bytes = random_bytes<4>();
        number = std::uint32_t(bytes[0]) << 24 | std::uint32_t(bytes[1]) << 16 | std::uint32_t(bytes[2]) << 8 | bytes[3];
    } while (number >= FAIR);
    char text[8];
    std::snprintf(text, sizeof(text), "%06u", unsigned(number % CODES));

    std::lock_guard<std::mutex> lock(m_mutex);
    m_code       = text;
    m_code_until = now + CODE_LASTS;
    m_tries      = 0;
    return m_code;
}

void PhoneAccess::drop_code()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_code.clear();
}

std::string PhoneAccess::pair(const std::string& code, const std::string& name, std::string& error, Clock::time_point now)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_code.empty() || now > m_code_until) {
        m_code.clear();
        error = "That code is over. Open Phone on the Fleet page in Maelstrom for a new one.";
        return {};
    }
    if (!is_same(code, m_code)) {
        if (++m_tries >= MAX_TRIES)
            m_code.clear();
        error = m_code.empty() ? "Too many wrong codes. Open Phone on the Fleet page again for a new one." : "That's not the code Maelstrom shows.";
        return {};
    }
    const auto        key_bytes = random_bytes<KEY_BYTES>();
    const auto        id_bytes  = random_bytes<ID_BYTES>();
    const std::string key       = to_hex(key_bytes.data(), key_bytes.size());

    std::vector<PairedPhone> phones = m_phones;
    phones.push_back({to_hex(id_bytes.data(), id_bytes.size()), name.empty() ? std::string("Phone") : name.substr(0, MAX_NAME), hash_of(key),
                      std::time(nullptr)});
    if (!save(phones, error))
        return {};
    m_phones = std::move(phones);
    m_code.clear(); // one code, one phone
    return key;
}

bool PhoneAccess::allows(const std::string& key) const
{
    if (key.size() != 2 * KEY_BYTES)
        return false;
    const std::string           hash = hash_of(key);
    std::lock_guard<std::mutex> lock(m_mutex);
    return std::any_of(m_phones.begin(), m_phones.end(), [&hash](const PairedPhone& phone) { return is_same(phone.key_hash, hash); });
}

std::vector<PairedPhone> PhoneAccess::phones() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_phones;
}

bool PhoneAccess::forget(const std::string& id, std::string& error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<PairedPhone>    phones = m_phones;
    phones.erase(std::remove_if(phones.begin(), phones.end(), [&id](const PairedPhone& phone) { return phone.id == id; }), phones.end());
    if (!save(phones, error))
        return false;
    m_phones = std::move(phones);
    return true;
}

} // namespace Slic3r::GUI::Phone
