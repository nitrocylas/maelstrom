#pragma once

#include <chrono>
#include <ctime>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::GUI::Phone {

// A phone that was let in. Its key is only kept as a hash, the phone has the key itself.
struct PairedPhone
{
    std::string id;
    std::string name;
    std::string key_hash;
    std::time_t paired = 0;
};

// Who may control the printers from a phone. A phone gets its key by typing the code Maelstrom shows, which counts for
// a few minutes and a few tries. Used from the server's thread and the UI thread.
class PhoneAccess
{
public:
    using Clock = std::chrono::steady_clock;

    static constexpr std::chrono::minutes CODE_LASTS{10};
    static constexpr int                  MAX_TRIES = 5;

    explicit PhoneAccess(std::string file) : m_file(std::move(file)) {}

    // False when the file is there but can't be read. Nobody is let in then until a phone is paired again.
    bool load(std::string& error);

    // Six digits. The code before it stops counting.
    std::string new_code(Clock::time_point now = Clock::now());
    void        drop_code();

    // The key for this phone, empty with `error` set when the code was wrong or is over.
    std::string pair(const std::string& code, const std::string& name, std::string& error, Clock::time_point now = Clock::now());
    bool        allows(const std::string& key) const;

    std::vector<PairedPhone> phones() const;
    bool                     forget(const std::string& id, std::string& error);

private:
    bool save(const std::vector<PairedPhone>& phones, std::string& error) const;

    std::string              m_file;
    mutable std::mutex       m_mutex;
    std::vector<PairedPhone> m_phones;
    std::string              m_code; // empty when nobody may pair
    Clock::time_point        m_code_until{};
    int                      m_tries = 0;
};

} // namespace Slic3r::GUI::Phone
