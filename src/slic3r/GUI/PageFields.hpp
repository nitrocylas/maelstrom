#ifndef slic3r_GUI_PageFields_hpp_
#define slic3r_GUI_PageFields_hpp_

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

// Fields of a message from one of our web pages. Anything missing or of the wrong kind counts as not sent.
namespace Slic3r { namespace GUI {

inline std::string text_field(const nlohmann::json& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

inline int int_field(const nlohmann::json& object, const char* key, int fallback)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_number() ? it->get<int>() : fallback;
}

inline bool bool_field(const nlohmann::json& object, const char* key, bool fallback)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

inline std::vector<std::string> list_field(const nlohmann::json& object, const char* key)
{
    std::vector<std::string> values;
    if (const auto it = object.find(key); it != object.end() && it->is_array())
        for (const nlohmann::json& value : *it)
            if (value.is_string())
                values.push_back(value.get<std::string>());
    return values;
}

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PageFields_hpp_
