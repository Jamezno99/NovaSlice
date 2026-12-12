#pragma once

namespace Slic3r { namespace GUI { namespace BambuConnect {

// Bambu Connect is Bambu Lab's app that sends a sliced file to a printer, through Bambu's cloud or the LAN, on
// firmware that refuses prints from other slicers. It runs on Windows and macOS.
bool supported_on_this_computer();

// Exports the current plate's sliced file (.gcode.3mf) to a temporary folder and opens it in Bambu Connect, which
// sends it to the printer. Offers the download when Bambu Connect isn't installed.
void send_current_plate();
// The same for every sliced plate, each its own file, handed over one after another.
void send_all_plates();

}}} // namespace Slic3r::GUI::BambuConnect
