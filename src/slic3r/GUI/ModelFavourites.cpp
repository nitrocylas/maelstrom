#include "ModelFavourites.hpp"

#include "libslic3r/Utils.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <exception>
#include <iterator>
#include <string_view>
#include <system_error>
#include <utility>

namespace fs = boost::filesystem;
using nlohmann::json;

namespace Slic3r { namespace GUI {

namespace {

constexpr std::size_t MAX_URL_LENGTH         = 2048; // signed download links are long
constexpr std::size_t MAX_LINK_LENGTH        = 400;
constexpr std::size_t MAX_THUMB_LENGTH       = 1000;
constexpr std::size_t MAX_TITLE_LENGTH       = 200;
constexpr std::size_t MAX_FILE_NAME_LENGTH   = 120;
constexpr std::size_t MAX_PAGE_READ_BYTES    = 1024 * 1024;
constexpr std::size_t MAX_CARDS_PER_READ     = 500;
constexpr std::uintmax_t MAX_FAVOURITES_FILE = 16 * 1024 * 1024;
constexpr int         FAVOURITES_VERSION     = 1;
constexpr std::time_t DOWNLOAD_KEPT_SECONDS  = 7 * 24 * 60 * 60;
constexpr const char* DOWNLOAD_MARKER        = ".downloaded";

// Checked against the live pages on 2026-12-12, except Printables, which only let a real browser in.
const std::vector<ModelSite> SITES = {
    { "makerworld", "MakerWorld", "https://makerworld.com/en", "/models/",
      { "makerworld.com", "makerworld.com.cn" }, { "bblmw.com", "bblmw.cn" } },
    { "creality", "Creality Cloud", "https://www.crealitycloud.com/", "/model-detail/",
      { "crealitycloud.com", "crealitycloud.cn" }, { "creality.com" } },
    { "printables", "Printables", "https://www.printables.com/model", "/model/",
      { "printables.com" }, {} },
    { "thingiverse", "Thingiverse", "https://www.thingiverse.com/", "/thing:",
      { "thingiverse.com" }, {} },
};

// Accounts the sites sign in with. Prusa's is used by Printables, Bambu Lab's by MakerWorld.
const std::vector<std::string> SIGN_IN_HOSTS = {
    "accounts.google.com", "appleid.apple.com", "facebook.com", "bambulab.com", "bambulab.cn",
    "prusa3d.com", "ultimaker.com", "makerbot.com",
};
constexpr std::array<const char*, 5> SIGN_IN_PATHS = { "/login", "/oauth", "/auth", "/signin", "/sign-in" };

constexpr std::array<const char*, 7> SLICER_SCHEMES = {
    "bambustudio://", "bambustudioopen://", "orcaslicer://", "prusaslicer://", "cura://",
    "crealityprintlink://", "crealityprint://",
};
constexpr const char* BAMBU_MAC_SCHEME = "bambustudioopen://"; // the address follows directly, without file=

constexpr std::array<const char*, 5> MODEL_EXTENSIONS = { ".3mf", ".stl", ".step", ".stp", ".zip" };
constexpr const char* SLICED_EXTENSION = ".gcode.3mf";

// No locale here: these are addresses and extensions, and a Turkish "I" must not get in the way.
std::string ascii_lower(std::string text)
{
    for (char& c : text)
        if (c >= 'A' && c <= 'Z')
            c = char(c - 'A' + 'a');
    return text;
}

bool starts_with(std::string_view text, std::string_view start) { return text.substr(0, start.size()) == start; }

bool ends_with(std::string_view text, std::string_view end)
{
    return text.size() >= end.size() && text.substr(text.size() - end.size()) == end;
}

bool host_is_one_of(const std::string& host, const std::vector<std::string>& hosts)
{
    return std::any_of(hosts.begin(), hosts.end(),
                       [&host](const std::string& known) { return host == known || ends_with(host, "." + known); });
}

bool is_site_file_host(const std::string& host, const ModelSite& site)
{
    return host_is_one_of(host, site.hosts) || host_is_one_of(host, site.media_hosts);
}

int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string percent_decode(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            const int high = hex_digit(text[i + 1]);
            const int low  = hex_digit(text[i + 2]);
            if (high >= 0 && low >= 0) {
                out += char(high * 16 + low);
                i += 2;
                continue;
            }
        }
        out += text[i];
    }
    return out;
}

// Cuts without leaving half a UTF-8 character behind, which nlohmann would refuse to write.
void cut_utf8(std::string& text, std::size_t length)
{
    if (text.size() <= length)
        return;
    while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80)
        --length;
    text.resize(length);
}

std::string clean_title(const std::string& title)
{
    std::string out;
    for (char c : title) {
        const bool blank = static_cast<unsigned char>(c) <= ' ' || c == 0x7F;
        if (!blank)
            out += c;
        else if (!out.empty() && out.back() != ' ')
            out += ' ';
    }
    cut_utf8(out, MAX_TITLE_LENGTH);
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

std::string clean_thumb(const std::string& thumb, const ModelSite& site)
{
    if (thumb.size() > MAX_THUMB_LENGTH)
        return {};
    const auto url = parse_https_url(thumb);
    return url && is_site_file_host(url->host, site) ? thumb : std::string();
}

std::string favourite_id(const ModelSite& site, const std::string& path)
{
    const std::size_t found = path.find(site.model_path);
    if (found == std::string::npos)
        return site.id + ":" + path;
    const std::size_t start = found + site.model_path.size();
    std::string key = path.substr(start, path.find('/', start) - start);
    // "1235145-chainsaw-holder" is model 1235145 whatever it is called today. Creality Cloud has only names.
    const std::size_t digits = key.find_first_not_of("0123456789");
    if (digits != std::string::npos && digits > 0 && key[digits] == '-')
        key.resize(digits);
    return site.id + ":" + key;
}

std::string string_field(const json& object, const char* name)
{
    const auto it = object.find(name);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

json read_page_json(const std::string& text)
{
    if (text.size() > MAX_PAGE_READ_BYTES)
        return json(json::value_t::discarded);
    return json::parse(text, nullptr, false);
}

json favourite_to_json(const ModelFavourite& item)
{
    return { { "title", item.title }, { "site", item.site }, { "link", item.link },
             { "thumb", item.thumb }, { "added", item.added } };
}

} // namespace

const std::vector<ModelSite>& model_sites() { return SITES; }

const ModelSite* find_model_site(const std::string& id)
{
    const auto it = std::find_if(SITES.begin(), SITES.end(), [&id](const ModelSite& site) { return site.id == id; });
    return it == SITES.end() ? nullptr : &*it;
}

const ModelSite* model_site_for_url(const std::string& url)
{
    const auto parsed = parse_https_url(url);
    if (!parsed)
        return nullptr;
    const auto it = std::find_if(SITES.begin(), SITES.end(),
                                 [&parsed](const ModelSite& site) { return host_is_one_of(parsed->host, site.hosts); });
    return it == SITES.end() ? nullptr : &*it;
}

bool is_model_site_file(const std::string& url)
{
    const auto parsed = parse_https_url(url);
    return parsed && std::any_of(SITES.begin(), SITES.end(),
                                 [&parsed](const ModelSite& site) { return is_site_file_host(parsed->host, site); });
}

std::optional<HttpsUrl> parse_https_url(const std::string& url)
{
    constexpr std::string_view SCHEME = "https://";
    if (url.size() > MAX_URL_LENGTH || !starts_with(ascii_lower(url.substr(0, SCHEME.size())), SCHEME))
        return std::nullopt;
    for (char c : url)
        if (static_cast<unsigned char>(c) < ' ' || c == 0x7F || std::string_view("\"'<>\\`").find(c) != std::string_view::npos)
            return std::nullopt;

    const std::size_t end = url.find_first_of("/?#", SCHEME.size());
    std::string host = ascii_lower(url.substr(SCHEME.size(), end == std::string::npos ? std::string::npos : end - SCHEME.size()));
    if (ends_with(host, ":443"))
        host.resize(host.size() - 4);
    // This also turns away "makerworld.com@evil.example" and look-alike letters.
    const bool plain = !host.empty() && host.front() != '.' && host.back() != '.' &&
                       host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") == std::string::npos;
    if (!plain)
        return std::nullopt;

    std::string path = end == std::string::npos ? std::string() : url.substr(end);
    if (path.empty() || path.front() != '/')
        path.insert(path.begin(), '/');
    return HttpsUrl{ std::move(host), std::move(path) };
}

bool is_sign_in_url(const std::string& url)
{
    const auto parsed = parse_https_url(url);
    if (!parsed)
        return false;
    if (host_is_one_of(parsed->host, SIGN_IN_HOSTS))
        return true;
    // Not only the site itself: Creality signs in on id.creality.com. Its window went into the site's own view,
    // in place of the page that waits for the answer, and stayed white.
    if (!is_model_site_file(url))
        return false;
    const std::string path = ascii_lower(parsed->path.substr(0, parsed->path.find_first_of("?#")));
    return std::any_of(SIGN_IN_PATHS.begin(), SIGN_IN_PATHS.end(),
                       [&path](const char* part) { return path.find(part) != std::string::npos; });
}

bool is_slicer_link(const std::string& link)
{
    const std::string start = ascii_lower(link.substr(0, 32));
    return std::any_of(SLICER_SCHEMES.begin(), SLICER_SCHEMES.end(),
                       [&start](const char* scheme) { return starts_with(start, scheme); });
}

std::optional<SlicerLink> parse_slicer_link(const std::string& link)
{
    // Percent encoding can triple the length of the address inside.
    if (!is_slicer_link(link) || link.size() > 3 * MAX_URL_LENGTH)
        return std::nullopt;

    const std::size_t after_scheme = link.find("://") + 3;
    std::string address;
    if (const std::size_t file = link.find("file=", after_scheme); file != std::string::npos)
        address = link.substr(file + 5);
    else if (starts_with(ascii_lower(link.substr(0, after_scheme)), BAMBU_MAC_SCHEME))
        address = link.substr(after_scheme);
    address = percent_decode(address);

    // MakerWorld tacks the file name on behind the signed address. It is not part of what was signed.
    SlicerLink out;
    if (const std::size_t name = address.find("&name="); name != std::string::npos) {
        out.file_name = clean_download_name(percent_decode(address.substr(name + 6)));
        address.resize(name);
    }
    if (!is_model_site_file(address))
        return std::nullopt;
    out.url = std::move(address);
    return out;
}

DownloadCheck check_model_download(const std::string& page_url, const std::string& download_url,
                                   const std::string& file_name, std::int64_t total_bytes)
{
    // The page has to be one of the sites. The file itself may sit on a storage host we have never heard of,
    // the sites redirect there, or come from the page's own memory as a blob.
    if (model_site_for_url(page_url) == nullptr)
        return DownloadCheck::NotFromASite;
    constexpr std::string_view BLOB = "blob:";
    const bool from_blob = starts_with(download_url, BLOB) && model_site_for_url(download_url.substr(BLOB.size())) != nullptr;
    // Not parse_https_url(): an address the browser already followed may be longer than we accept elsewhere.
    if (!from_blob && !starts_with(ascii_lower(download_url.substr(0, 8)), "https://"))
        return DownloadCheck::NotFromASite;

    const std::string name = ascii_lower(file_name);
    if (ends_with(name, SLICED_EXTENSION))
        return DownloadCheck::Sliced;
    if (std::none_of(MODEL_EXTENSIONS.begin(), MODEL_EXTENSIONS.end(),
                     [&name](const char* extension) { return ends_with(name, extension); }))
        return DownloadCheck::NotAModel;
    return total_bytes > MAX_MODEL_DOWNLOAD_BYTES ? DownloadCheck::TooBig : DownloadCheck::Ok;
}

std::string clean_download_name(const std::string& name)
{
    std::string out = sanitize_file_basename(name);
    for (char& c : out)
        if (static_cast<unsigned char>(c) < ' ' || c == 0x7F)
            c = '_';
    while (!out.empty() && (out.back() == '.' || out.back() == ' '))
        out.pop_back();
    if (out.empty())
        return out;

    const std::size_t dot = out.rfind('.');
    std::string extension = dot == std::string::npos || out.size() - dot > 8 ? std::string() : out.substr(dot);
    std::string stem      = out.substr(0, out.size() - extension.size());
    cut_utf8(stem, MAX_FILE_NAME_LENGTH - extension.size());

    // Windows still treats CON.stl and friends as devices.
    static const std::vector<std::string> DEVICES = { "con", "prn", "aux", "nul", "com1", "com2", "com3", "com4", "com5", "com6",
                                                      "com7", "com8", "com9", "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6",
                                                      "lpt7", "lpt8", "lpt9" };
    if (std::find(DEVICES.begin(), DEVICES.end(), ascii_lower(stem.substr(0, stem.find('.')))) != DEVICES.end())
        stem.insert(stem.begin(), '_');
    return stem + extension;
}

fs::path make_download_folder(const fs::path& root, std::string& error)
{
    boost::system::error_code ec;
    const fs::path folder = root / fs::unique_path("%%%%-%%%%-%%%%", ec);
    if (!ec)
        fs::create_directories(folder, ec);
    if (ec) {
        error = ec.message();
        return {};
    }
    return folder;
}

void mark_downloaded(const fs::path& file)
{
    boost::system::error_code ec;
    const std::time_t written = fs::last_write_time(file, ec);
    if (ec)
        return;
    if (const std::error_code failed = write_file_atomically((file.parent_path() / DOWNLOAD_MARKER).string(), std::to_string(written)))
        BOOST_LOG_TRIVIAL(warning) << "Models: could not mark a download: " << failed.message();
}

void remove_old_downloads(const fs::path& root, std::time_t now)
{
    boost::system::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        boost::system::error_code folder_ec;
        const fs::path folder = it->path();
        if (!fs::is_directory(fs::symlink_status(folder, folder_ec)) || now - fs::last_write_time(folder, folder_ec) < DOWNLOAD_KEPT_SECONDS || folder_ec)
            continue;

        std::string marked;
        {
            boost::nowide::ifstream marker((folder / DOWNLOAD_MARKER).string());
            std::getline(marker, marked);
        }
        // Opening a 3mf makes the download the project file, so Save writes right here.
        bool changed = false;
        if (!marked.empty())
            for (fs::directory_iterator file(folder, folder_ec), last; !folder_ec && file != last; file.increment(folder_ec))
                if (file->path().filename().string() != DOWNLOAD_MARKER)
                    changed |= std::to_string(fs::last_write_time(file->path(), folder_ec)) != marked;
        if (changed || folder_ec)
            continue;
        fs::remove_all(folder, folder_ec);
        if (folder_ec)
            BOOST_LOG_TRIVIAL(warning) << "Models: could not clear an old download: " << folder_ec.message();
    }
}

std::optional<ModelFavourite> make_favourite(const std::string& site_id, const std::string& link,
                                             const std::string& title, const std::string& thumb, std::int64_t added)
{
    const ModelSite* site = find_model_site(site_id);
    const auto       url  = parse_https_url(link);
    if (site == nullptr || !url || !host_is_one_of(url->host, site->hosts))
        return std::nullopt;

    // What follows ? and # only says how the user got there.
    const std::string path = url->path.substr(0, url->path.find_first_of("?#"));
    ModelFavourite    item;
    item.link = "https://" + url->host + path;
    if (path == "/" || item.link.size() > MAX_LINK_LENGTH)
        return std::nullopt;
    item.id    = favourite_id(*site, path);
    item.site  = site->id;
    item.title = clean_title(title);
    if (item.title.empty())
        item.title = site->name + " model";
    item.thumb = clean_thumb(thumb, *site);
    item.added = std::max<std::int64_t>(added, 0);
    return item;
}

bool parse_page_cards(const std::string& text, const std::string& site, std::int64_t added,
                      std::vector<ModelFavourite>& cards, std::size_t& skipped)
{
    cards.clear();
    skipped = 0;
    const json page = read_page_json(text);
    if (!page.is_object())
        return false;
    const auto list = page.find("cards");
    if (list == page.end() || !list->is_array())
        return false;

    for (const json& card : *list) {
        if (cards.size() >= MAX_CARDS_PER_READ)
            break;
        auto item = card.is_object() ? make_favourite(site, string_field(card, "link"), string_field(card, "title"),
                                                      string_field(card, "thumb"), added) :
                                       std::nullopt;
        // A card that links anywhere but to a model is an advert or a profile.
        if (item && item->link.find(find_model_site(site)->model_path) != std::string::npos)
            cards.push_back(std::move(*item));
        else
            ++skipped;
    }
    return true;
}

std::optional<ModelFavourite> parse_page_model(const std::string& text, const std::string& site,
                                               const std::string& page_url, std::int64_t added)
{
    const json page = read_page_json(text);
    if (!page.is_object())
        return std::nullopt;
    // The address comes from the web view, not from the page: a page may say what it likes about itself.
    auto item = make_favourite(site, page_url, string_field(page, "title"), string_field(page, "thumb"), added);
    if (item && item->link.find(find_model_site(site)->model_path) == std::string::npos)
        return std::nullopt;
    return item;
}

ModelFavourites::ModelFavourites(std::string path) : m_path(std::move(path)) {}

bool ModelFavourites::load(std::string& error)
{
    m_items.clear();
    m_removed.reset();
    m_load_failed = false;

    boost::system::error_code ec;
    const fs::file_status status = fs::status(m_path, ec);
    if (status.type() == fs::file_not_found)
        return true;

    m_load_failed = true;
    const std::uintmax_t size = fs::file_size(m_path, ec);
    boost::nowide::ifstream file(m_path);
    if (ec || !file) {
        error = "Your favourites could not be read: " + (ec ? ec.message() : std::string("the file could not be opened"));
        return false;
    }
    const json saved = size <= MAX_FAVOURITES_FILE ? json::parse(file, nullptr, false) : json(json::value_t::discarded);
    const bool known = saved.is_object() && saved.contains("version") && saved["version"].is_number_integer() &&
                       saved["version"].get<int>() == FAVOURITES_VERSION && saved.contains("items") && saved["items"].is_array();
    if (!known) {
        error = "Your favourites file is damaged or from a newer version. It was left as it is: " + m_path;
        return false;
    }
    m_load_failed = false;

    for (const json& entry : saved["items"]) {
        if (!entry.is_object() || m_items.size() >= MAX_ITEMS)
            continue;
        const auto added = entry.find("added");
        // The file is checked like a page would be, anything could have written it.
        auto item = make_favourite(string_field(entry, "site"), string_field(entry, "link"), string_field(entry, "title"),
                                   string_field(entry, "thumb"),
                                   added != entry.end() && added->is_number_integer() ? added->get<std::int64_t>() : 0);
        if (item && find(item->id) == nullptr)
            m_items.push_back(std::move(*item));
    }
    return true;
}

bool ModelFavourites::save(std::string& error) const
{
    if (m_load_failed) {
        error = "Your favourites file could not be read, so it was not changed: " + m_path;
        return false;
    }
    json saved = { { "version", FAVOURITES_VERSION }, { "items", json::array() } };
    for (const ModelFavourite& item : m_items)
        saved["items"].push_back(favourite_to_json(item));
    if (const std::error_code ec = write_file_atomically(m_path, saved.dump(1, ' ', false, json::error_handler_t::replace))) {
        error = "Your favourites could not be saved: " + ec.message();
        return false;
    }
    return true;
}

const ModelFavourite* ModelFavourites::find(const std::string& id) const
{
    const auto it = std::find_if(m_items.begin(), m_items.end(), [&id](const ModelFavourite& item) { return item.id == id; });
    return it == m_items.end() ? nullptr : &*it;
}

ModelFavourites::AddResult ModelFavourites::add(ModelFavourite item)
{
    const auto it = std::find_if(m_items.begin(), m_items.end(), [&item](const ModelFavourite& old) { return old.id == item.id; });
    if (it != m_items.end()) {
        it->title = std::move(item.title);
        // Pictures load as the user scrolls, so a card may come without one.
        if (!item.thumb.empty())
            it->thumb = std::move(item.thumb);
        return AddResult::AlreadyThere;
    }
    if (m_items.size() >= MAX_ITEMS)
        return AddResult::Full;
    m_items.push_back(std::move(item));
    return AddResult::Added;
}

bool ModelFavourites::remove(const std::string& id)
{
    const auto it = std::find_if(m_items.begin(), m_items.end(), [&id](const ModelFavourite& item) { return item.id == id; });
    if (it == m_items.end())
        return false;
    m_removed_at = std::size_t(std::distance(m_items.begin(), it));
    m_removed    = std::move(*it);
    m_items.erase(it);
    return true;
}

bool ModelFavourites::undo_remove()
{
    if (!m_removed || find(m_removed->id) != nullptr)
        return false;
    const std::size_t at = std::min(m_removed_at, m_items.size());
    m_items.insert(m_items.begin() + std::ptrdiff_t(at), std::move(*m_removed));
    m_removed.reset();
    return true;
}

std::string ModelFavourites::to_json() const
{
    json list = json::array();
    for (const ModelFavourite& item : m_items) {
        list.push_back(favourite_to_json(item));
        list.back()["id"] = item.id;
    }
    return list.dump(-1, ' ', false, json::error_handler_t::replace);
}

}} // namespace Slic3r::GUI
