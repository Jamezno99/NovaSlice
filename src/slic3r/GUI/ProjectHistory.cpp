#include "ProjectHistory.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "ModelLibraryPanel.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <wx/datetime.h>
#include <wx/stdpaths.h>
#include <wx/string.h>

#include <string>

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI { namespace ProjectHistory {

namespace {
const char* SECTION = "project_history";
}

bool enabled()
{
    AppConfig* config = wxGetApp().app_config;
    return config == nullptr || config->get(SECTION, "keep_unsaved") != "0";
}

void set_enabled(bool enabled)
{
    if (AppConfig* config = wxGetApp().app_config; config != nullptr)
        config->set(SECTION, "keep_unsaved", enabled);
}

fs::path folder(bool create)
{
    const fs::path library = ModelLibrary::library_root();
    const fs::path dir     = !library.empty() ? library / "Project History" :
                                                into_path(wxStandardPaths::Get().GetDocumentsDir()) / "NovaSlice Project History";
    if (create) {
        boost::system::error_code ec;
        fs::create_directories(dir, ec);
        if (ec || !fs::is_directory(dir, ec)) {
            BOOST_LOG_TRIVIAL(error) << "Project History: cannot make " << dir.string() << ": " << ec.message();
            return {};
        }
    }
    return dir;
}

fs::path new_copy_path(const wxString& project_name)
{
    const fs::path dir = folder(true);
    if (dir.empty())
        return {};
    std::string name = sanitize_file_basename(into_u8(project_name.Strip(wxString::both)));
    if (name.empty())
        name = "Untitled";
    const std::string stamp = into_u8(wxDateTime::Now().Format("%Y-%m-%d %H%M%S"));
    boost::system::error_code ec;
    for (int n = 1; n < 1000; ++n) {
        const std::string file = name + " " + stamp + (n == 1 ? std::string() : " (" + std::to_string(n) + ")") + ".3mf";
        const fs::path    path = dir / file; // paths are UTF-8 in this app
        if (!fs::exists(path, ec))
            return path;
    }
    return {};
}

}}} // namespace Slic3r::GUI::ProjectHistory
