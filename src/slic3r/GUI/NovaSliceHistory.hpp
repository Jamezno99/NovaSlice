#pragma once

#include <boost/filesystem/path.hpp>

#include <functional>
#include <string>
#include <vector>

namespace Slic3r { namespace GUI { namespace NovaSliceHistory {

// NovaSlice keeps two small records in its data folder, under "novaslice": the marks on Model Library files
// (favorite, and when each was last printed) and the print log. Both are JSON. Paths are stored as UTF-8.

// ---- Model Library marks ----

bool        is_favorite(const boost::filesystem::path& file);
void        set_favorite(const boost::filesystem::path& file, bool favorite);
// When `file` was last printed, "YYYY-MM-DD HH:MM" in local time; empty when it hasn't been.
std::string printed_on(const boost::filesystem::path& file);
void        set_printed(const boost::filesystem::path& file, bool printed);
// The marked files that still exist, newest mark first.
std::vector<boost::filesystem::path> favorites();
std::vector<boost::filesystem::path> printed();

// ---- Print log ----

struct PrintEntry
{
    std::string when;         // "YYYY-MM-DD HH:MM", local time
    std::string project;      // the project's name
    std::string project_file; // the project, or a copy of it kept in Project History, to open it again
    std::string plates;       // "Plate 1", "All plates (3)"
    std::string method;       // how it went to the printer, translated
    std::string printer;      // the printer preset
    double      seconds = 0.; // estimated print time
    double      grams   = 0.; // estimated filament
    double      cost    = 0.; // estimated filament cost
};

// Records a print of the current plate, or of every sliced plate, from the slice results, and marks the Model
// Library files it was made from as printed. `method` says how it was sent. A project never saved is kept in
// Project History first, so the log can open it again.
void record_print(const std::string& method, bool all_plates);
// Newest first.
std::vector<PrintEntry> print_log();
void                    clear_print_log();
// The projects printed most recently that still exist, newest first, each once.
std::vector<boost::filesystem::path> recent_projects(size_t count);

// Called on the UI thread after the marks or the log change.
void set_changed_callback(std::function<void()> callback);

// The Print Log window.
void show_print_log();

}}} // namespace Slic3r::GUI::NovaSliceHistory
