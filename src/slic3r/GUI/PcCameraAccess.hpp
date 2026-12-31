#ifndef slic3r_GUI_PcCameraAccess_hpp_
#define slic3r_GUI_PcCameraAccess_hpp_

class wxWebView;

namespace Slic3r { namespace GUI {

// Lets our own pages use a camera that is plugged into this PC, without a question each time. Only the camera, never
// the microphone, and only pages from the app's folder. Without this the browser asks in a bubble nobody expects.
void allow_pc_camera(wxWebView* view);

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_PcCameraAccess_hpp_
