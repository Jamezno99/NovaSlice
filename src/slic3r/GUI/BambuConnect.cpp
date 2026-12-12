#include "BambuConnect.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "NovaSliceHistory.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "format.hpp"

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>

#include <wx/datetime.h>
#include <wx/stdpaths.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/utils.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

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

// Bambu Connect is given one file at a time, this far apart.
constexpr int BETWEEN_FILES_MS = 2500;

fs::path send_folder()
{
    boost::system::error_code ec;
    const fs::path            folder = into_path(wxStandardPaths::Get().GetTempDir()) / "NovaSlice Bambu Connect";
    fs::create_directories(folder, ec);
    return folder;
}

// A name of its own each time, so a file Bambu Connect is still reading is never written over.
fs::path send_file(const fs::path& folder, const std::string& name)
{
    return folder / (safe_file_name(name) + "_" + into_u8(wxDateTime::Now().Format("%Y%m%d-%H%M%S")) + ".gcode.3mf");
}

std::string import_link(const fs::path& file, const std::string& name)
{
    return "bambu-connect://import-file?path=" + encode_uri_component(into_u8(from_path(file))) + "&name=" + encode_uri_component(name) +
           "&version=1.0.0";
}

// Opens the links one after another; the timer deletes itself after the last.
class LinkSequence : public wxTimer
{
public:
    explicit LinkSequence(std::vector<std::string> links) : m_links(std::move(links)) {}
    void Notify() override
    {
        if (m_next < m_links.size()) {
            BOOST_LOG_TRIVIAL(info) << "Sending to Bambu Connect: " << m_links[m_next];
            wxLaunchDefaultBrowser(from_u8(m_links[m_next]));
            ++m_next;
        }
        if (m_next >= m_links.size()) {
            Stop();
            wxTheApp->CallAfter([this]() { delete this; });
        }
    }

private:
    std::vector<std::string> m_links;
    size_t                   m_next = 0;
};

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
    const fs::path    folder = send_folder();
    remove_old_files(folder);
    const fs::path file = send_file(folder, name);
    if (!plater->export_gcode_3mf(false, file))
        return;

    const std::string url = import_link(file, name);
    BOOST_LOG_TRIVIAL(info) << "Sending to Bambu Connect: " << url;
    if (!wxLaunchDefaultBrowser(from_u8(url))) {
        offer_download();
        return;
    }
    NovaSliceHistory::record_print(_u8L("Bambu Connect"), false);
}

void send_all_plates()
{
    if (!installed()) {
        offer_download();
        return;
    }
    Plater*        plater = wxGetApp().plater();
    PartPlateList& list   = plater->get_partplate_list();
    if (!list.is_all_slice_result_ready_for_export()) {
        show_info(wxGetApp().mainframe, _L("Slice all plates first, then send them."), _L("Send all to Bambu Connect"));
        return;
    }
    const std::string project = into_u8(plater->get_project_name());
    const fs::path    folder  = send_folder();
    remove_old_files(folder);

    std::vector<std::string> links;
    for (int i = 0; i < list.get_plate_count(); ++i) {
        PartPlate* plate = list.get_plate(i);
        if (plate == nullptr || !plate->is_slice_result_valid() || plate->get_objects_on_this_plate().empty())
            continue;
        // TRN The name a plate's file has in Bambu Connect. %1% is the project, %2% the plate's number.
        const std::string name = format(_u8L("%1% - Plate %2%"), project, i + 1);
        const fs::path    file = send_file(folder, name);
        SaveStrategy strategy  = SaveStrategy::Silence | SaveStrategy::SplitModel | SaveStrategy::WithGcode | SaveStrategy::SkipModel;
        if (wxGetApp().app_config->get_bool("export_statistics"))
            strategy = strategy | SaveStrategy::WithStatistics;
        if (plater->export_3mf(file, strategy, i) < 0) {
            // TRN %1% is a plate's number.
            show_error(wxGetApp().mainframe, format_wxstr(_L("Plate %1% could not be saved for Bambu Connect."), i + 1));
            return;
        }
        links.push_back(import_link(file, name));
    }
    if (links.empty())
        return;

    // The first opens now, to find out whether Bambu Connect is there; the rest follow, a few seconds apart.
    BOOST_LOG_TRIVIAL(info) << "Sending to Bambu Connect: " << links.front();
    if (!wxLaunchDefaultBrowser(from_u8(links.front()))) {
        offer_download();
        return;
    }
    if (links.size() > 1) {
        auto* sequence = new LinkSequence(std::vector<std::string>(links.begin() + 1, links.end()));
        sequence->Start(BETWEEN_FILES_MS);
    }
    NovaSliceHistory::record_print(_u8L("Bambu Connect"), true);
}

}}} // namespace Slic3r::GUI::BambuConnect
