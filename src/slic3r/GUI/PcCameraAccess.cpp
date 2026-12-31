#include "PcCameraAccess.hpp"

#include <wx/string.h>
#include <wx/webview.h>

#ifdef _WIN32
#include <WebView2.h>
#include <combaseapi.h>
#include <wrl/event.h>
#endif

#include <boost/log/trivial.hpp>

namespace Slic3r { namespace GUI {

#ifdef _WIN32

void allow_pc_camera(wxWebView* view)
{
    ICoreWebView2* core = view == nullptr ? nullptr : static_cast<ICoreWebView2*>(view->GetNativeBackend());
    if (core == nullptr)
        return;
    const auto answer = [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
        COREWEBVIEW2_PERMISSION_KIND kind = COREWEBVIEW2_PERMISSION_KIND_UNKNOWN_PERMISSION;
        LPWSTR                       uri  = nullptr;
        if (FAILED(args->get_PermissionKind(&kind)) || FAILED(args->get_Uri(&uri)))
            return S_OK;
        const bool ours = wxString(uri).StartsWith("file:");
        CoTaskMemFree(uri);
        if (kind == COREWEBVIEW2_PERMISSION_KIND_CAMERA && ours)
            args->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
        return S_OK;
    };
    EventRegistrationToken token{};
    if (FAILED(core->add_PermissionRequested(Microsoft::WRL::Callback<ICoreWebView2PermissionRequestedEventHandler>(answer).Get(), &token)))
        BOOST_LOG_TRIVIAL(warning) << "Fleet: a camera on this PC will have to be allowed by hand";
}

#else

void allow_pc_camera(wxWebView*) {}

#endif

}} // namespace Slic3r::GUI
