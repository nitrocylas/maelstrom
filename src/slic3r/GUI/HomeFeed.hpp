#ifndef slic3r_GUI_HomeFeed_hpp_
#define slic3r_GUI_HomeFeed_hpp_

#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <memory>
#include <string>

namespace Slic3r { namespace GUI {

// Everything the Home page shows that changes: the printers with what is on their beds, the last projects
// and the favourites. The page is resources/web/home. It only looks, whatever starts a print is in Fleet.
class HomeFeed
{
public:
    using Post = std::function<void(const std::string& json)>;

    explicit HomeFeed(Post post);
    ~HomeFeed();

    HomeFeed(const HomeFeed&)            = delete;
    HomeFeed& operator=(const HomeFeed&) = delete;

    void page_ready();
    void set_visible(bool visible);
    void send_projects();

private:
    void send_printers();
    void draw_missing_pictures();
    void send_favourites();
    void listen(bool on);

    Post                       m_post;
    bool                       m_ready   = false;
    bool                       m_visible = false;
    std::string                m_last_printers; // printers report every second, mostly the same
    std::shared_ptr<HomeFeed*> m_self;
};

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_HomeFeed_hpp_
