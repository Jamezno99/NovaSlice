#pragma once

namespace Slic3r { namespace GUI {

// Opens the MakerWorld window, building it on first use, and brings it to the front. It shows makerworld.com in a
// web view that presents itself as an ordinary Edge browser, so the site behaves as it does in a browser and the
// person signs in to their own MakerWorld account there. MakerWorld's "Open in Bambu Studio" links (and the
// orcaslicer://, bambustudio://, prusaslicer:// and cura:// open links) are caught and opened in this app, as the
// same links from the system browser are; downloads go to the Model Library's MakerWorld folder when that is on.
// Closing the window hides it, keeping its page and sign-in; the main window owns it. UI thread.
void show_makerworld_browser();

}} // namespace Slic3r::GUI
