#pragma once

#include <boost/filesystem/path.hpp>

class wxString;

namespace Slic3r { namespace GUI { namespace ProjectHistory {

// Project History: a project closed without saving its changes (the person answers No to saving, or chose that
// once for good) is first saved as a copy in this folder, named after the project and the time, so no work is
// thrown away. Nothing here ever deletes a copy; the person does. The folder is "Project History" in the Model
// Library's folder when there is one, so the library browses it, else "NovaSlice Project History" in Documents.

// Keeping copies is on unless the person turned it off ([project_history] keep_unsaved).
bool enabled();
void set_enabled(bool enabled);

// The folder, made if missing when `create`; empty when it cannot be made.
boost::filesystem::path folder(bool create);

// A path in the folder that names no existing file: "<project> <date> <time>.3mf". Empty when the folder cannot be
// made.
boost::filesystem::path new_copy_path(const wxString& project_name);

}}} // namespace Slic3r::GUI::ProjectHistory
