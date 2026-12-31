#pragma once

#include <string>

namespace Slic3r::GUI::Phone {

// Asks the Tailscale program on this PC to pass one port along to his own signed-in devices ("serve"). Its "funnel"
// would open it to the whole internet, so that is never used here. Both take some seconds, not for the UI thread.
bool share_with_own_devices(int port, std::string& address, std::string& error);
bool stop_sharing(int port, std::string& error);

// This PC's name in what `tailscale status --json` said, like "pc.tail1234.ts.net". Empty with `error` when it is signed out.
std::string tailscale_name(const std::string& status_json, std::string& error);

} // namespace Slic3r::GUI::Phone
