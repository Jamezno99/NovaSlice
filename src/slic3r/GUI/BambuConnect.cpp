#include "BambuConnect.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "Plater.hpp"

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <wx/datetime.h>
#include <wx/stdpaths.h>
#include <wx/string.h>
#include <wx/utils.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

#ifdef _WIN32
#include <wx/msw/registry.h>
#endif

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI { namespace BambuConnect {

namespace {

const char* DOWNLOAD_URL = "https://bambulab.com/en/software/bambu-connect";
// Files handed to Bambu Connect are kept this long, then removed by a later send.
constexpr std::time_t KEEP_SECONDS = 7 * 24 * 60 * 60;

// JavaScript's encodeURIComponent, which Bambu Connect's import-file link asks for, over UTF-8 text.
std::string encode_uri_component(const std::string& text)
{
    static const char* kept = "-_.!~*'()";
    std::string        out;
    for (const unsigned char c : text) {
        if (std::isalnum(c) || std::strchr(kept, c) != nullptr)
            out += char(c);
        else {
            char hex[4];
            std::snprintf(hex, sizeof(hex), "%%%02X", unsigned(c));
            out += hex;
        }
    }
    return out;
}

// A file name made from `name`: characters Windows and macOS refuse in names become '_'.
std::string safe_file_name(const std::string& name)
{
    std::string out;
    for (const char c : name)
        out += (std::strchr("<>:\"/\\|?*", c) != nullptr || (unsigned char) c < 32) ? '_' : c;
    return out.empty() ? std::string("Untitled") : out;
}

bool installed()
{
#ifdef _WIN32
    return wxRegKey(wxRegKey::HKCR, "bambu-connect").Exists();
#else
    return true; // macOS reports a missing app when the link is opened.
#endif
}

void offer_download()
{
    MessageDialog dialog(wxGetApp().mainframe,
                         _L("Bambu Connect isn't installed. It's Bambu Lab's free app that sends sliced files to the printer. "
                            "Download it now?"),
                         _L("Send to Bambu Connect"), wxYES_NO | wxICON_INFORMATION);
    dialog.SetButtonLabel(wxID_YES, _L("Download"), true);
    dialog.SetButtonLabel(wxID_NO, _L("Cancel"));
    if (dialog.ShowModal() == wxID_YES)
        wxLaunchDefaultBrowser(DOWNLOAD_URL);
}

void remove_old_files(const fs::path& folder)
{
    boost::system::error_code ec;
    const std::time_t         now = std::time(nullptr);
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        boost::system::error_code file_ec;
        const std::time_t         written = fs::last_write_time(it->path(), file_ec);
        if (!file_ec && now - written > KEEP_SECONDS)
            fs::remove(it->path(), file_ec);
    }
}

} // namespace

bool supported_on_this_computer()
{
#if defined(_WIN32) || defined(__APPLE__)
    return true;
#else
    return false;
#endif
}

void send_current_plate()
{
    if (!installed()) {
        offer_download();
        return;
    }

    Plater*           plater = wxGetApp().plater();
    const std::string name   = into_u8(plater->get_project_name());
    boost::system::error_code ec;
    const fs::path            folder = into_path(wxStandardPaths::Get().GetTempDir()) / "NovaSlice Bambu Connect";
    fs::create_directories(folder, ec);
    remove_old_files(folder);
    // A name of its own each time, so a file Bambu Connect is still reading is never written over.
    const fs::path file = folder / (safe_file_name(name) + "_" + into_u8(wxDateTime::Now().Format("%Y%m%d-%H%M%S")) + ".gcode.3mf");
    if (!plater->export_gcode_3mf(false, file))
        return;

    const std::string url = "bambu-connect://import-file?path=" + encode_uri_component(into_u8(from_path(file))) +
                            "&name=" + encode_uri_component(name) + "&version=1.0.0";
    BOOST_LOG_TRIVIAL(info) << "Sending to Bambu Connect: " << url;
    if (!wxLaunchDefaultBrowser(from_u8(url)))
        offer_download();
}

}}} // namespace Slic3r::GUI::BambuConnect
