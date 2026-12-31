#ifndef slic3r_GUI_ModelFavourites_hpp_
#define slic3r_GUI_ModelFavourites_hpp_

#include <boost/filesystem/path.hpp>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <vector>

// Everything behind the Models tab that needs no window: which sites it knows, what a site may hand us, and
// the saved favourites. Whatever comes from a site is untrusted and goes through here before it is used.
namespace Slic3r { namespace GUI {

struct ModelSite
{
    std::string id; // "makerworld", also the key in resources/web/models/site-reader.js
    std::string name;
    std::string home;
    std::string model_path;               // what the path of a model page contains, its id follows
    std::vector<std::string> hosts;       // the site itself, subdomains included
    std::vector<std::string> media_hosts; // where its pictures and files live, on top of `hosts`
};

const std::vector<ModelSite>& model_sites();
const ModelSite* find_model_site(const std::string& id);
// The site whose own pages this https address belongs to, null for anything else.
const ModelSite* model_site_for_url(const std::string& url);
// Wider than that: also the hosts the sites keep their files and pictures on.
bool is_model_site_file(const std::string& url);

// Only plain https addresses come through: no user names, odd ports, or characters that could break out of
// a string somewhere later.
struct HttpsUrl
{
    std::string host; // lower case
    std::string path; // starts with '/', carries the query and fragment too
};
std::optional<HttpsUrl> parse_https_url(const std::string& url);

// Sign-in windows need to stay real popups, the page that opened them waits for their answer.
bool is_sign_in_url(const std::string& url);

// "Open in slicer" links: bambustudio://open?file=..., orcaslicer://, crealityprintlink:// and relatives.
struct SlicerLink
{
    std::string url;
    std::string file_name; // may be empty
};
bool is_slicer_link(const std::string& link);
// Nothing when the link holds no file address, or one outside the known sites.
std::optional<SlicerLink> parse_slicer_link(const std::string& link);

// Project files on MakerWorld reach a few hundred MB with many photos. Past this it is no model.
constexpr std::int64_t MAX_MODEL_DOWNLOAD_BYTES = 512ll * 1024 * 1024;

enum class DownloadCheck { Ok, NotFromASite, NotAModel, Sliced, TooBig };
// `total_bytes` is negative while the server has not said.
DownloadCheck check_model_download(const std::string& page_url, const std::string& download_url,
                                   const std::string& file_name, std::int64_t total_bytes);
// A name that is safe to create in our own folder, empty when nothing usable is left.
std::string clean_download_name(const std::string& name);

// Each download has its own folder under `root`. Returns an empty path and sets `error` on failure.
boost::filesystem::path make_download_folder(const boost::filesystem::path& root, std::string& error);
// Remembers how the file looked when it arrived, for remove_old_downloads().
void mark_downloaded(const boost::filesystem::path& file);
// Clears folders older than a week. A project saved back over its download is the user's work and stays.
void remove_old_downloads(const boost::filesystem::path& root, std::time_t now);

struct ModelFavourite
{
    std::string id; // made from the link, the same model in another language is the same favourite
    std::string title;
    std::string site;
    std::string link;
    std::string thumb; // may be empty
    std::int64_t added = 0; // seconds since 1970
};

// Checks and tidies what a page said about a model. Nothing when the link is not on that site.
std::optional<ModelFavourite> make_favourite(const std::string& site, const std::string& link,
                                             const std::string& title, const std::string& thumb, std::int64_t added);

// The model cards site-reader.js found on a page. `skipped` counts those that failed the checks.
bool parse_page_cards(const std::string& json, const std::string& site, std::int64_t added,
                      std::vector<ModelFavourite>& cards, std::size_t& skipped);
// The one model a page is about.
std::optional<ModelFavourite> parse_page_model(const std::string& json, const std::string& site,
                                               const std::string& page_url, std::int64_t added);

// In <data_dir>. The Models tab writes it, Home only reads it.
constexpr const char* FAVOURITES_FILE = "favourites.json";

class ModelFavourites
{
public:
    static constexpr std::size_t MAX_ITEMS = 5000;
    enum class AddResult { Added, AlreadyThere, Full };

    explicit ModelFavourites(std::string path);

    // A missing file is an empty list. A broken one is an error, and is never overwritten.
    bool load(std::string& error);
    bool save(std::string& error) const;

    const std::vector<ModelFavourite>& items() const { return m_items; }
    const ModelFavourite* find(const std::string& id) const;
    // A favourite that is already there keeps its date and takes the newer title and picture.
    AddResult add(ModelFavourite item);
    bool remove(const std::string& id);
    bool undo_remove(); // only the last one
    std::string to_json() const; // the array the page shows

private:
    std::string                   m_path;
    std::vector<ModelFavourite>   m_items;
    std::optional<ModelFavourite> m_removed;
    std::size_t                   m_removed_at = 0;
    bool                          m_load_failed = false;
};

}} // namespace Slic3r::GUI

#endif
