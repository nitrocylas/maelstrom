#ifndef slic3r_Project_hpp_
#define slic3r_Project_hpp_

#include "FleetView.hpp"
#include "Lazy.hpp"
#include "PlatePictureStore.hpp"

#include <boost/filesystem/path.hpp>

#include <memory>
#include <string>

#include <wx/timer.h>

namespace Slic3r { namespace GUI {

class AuxiliaryPanel;

// The Project tab: the open project plate by plate, what it takes, where it was printed, and his notes about it.
// The page is resources/web/project. Orca's own editor for pictures and papers that travel with a model is still
// here, behind a button.
class ProjectPanel : public FleetView, public LazyInstance<ProjectPanel>
{
public:
    explicit ProjectPanel(wxWindow* parent);
    ~ProjectPanel() override;

    void shutdown() override;
    void msw_rescale();

protected:
    void on_page_ready() override;
    void on_page_closed() override;
    void on_page_back() override;
    bool handle(const std::string& type, const nlohmann::json& message) override;

private:
    // Posts only when something changed. Slicing and printing go on while he looks at the page.
    void           refresh();
    nlohmann::json state_json();
    // Null until it is drawn. Also has it drawn.
    nlohmann::json picture_json(int plate);
    void           draw(int plate);
    void           save_notes(const std::string& text);
    void           show_files(bool show);

    wxTimer                             m_refresh_timer;
    std::string                         m_last_state;
    boost::filesystem::path             m_files; // what belongs to the project the page shows, saved inside the 3mf
    std::string                         m_drawn_project;
    std::map<int, std::string>          m_drawn; // how a plate looked when its picture was made
    boost::filesystem::path             m_pictures;
    std::unique_ptr<PlatePictureWorker> m_worker;
    AuxiliaryPanel*                     m_editor = nullptr; // made when he asks for it
};

}} // namespace Slic3r::GUI

#endif // slic3r_Project_hpp_
