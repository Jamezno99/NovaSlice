#include "NovaSliceUpdater.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "MsgDialog.hpp"
#include "NovaSliceBuild.hpp"
#include "../Utils/Http.hpp"
#include "libslic3r/AppConfig.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <wx/progdlg.h>
#include <wx/stdpaths.h>
#include <wx/string.h>
#include <wx/utils.h>
#include <wx/weakref.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <regex>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace fs = boost::filesystem;

namespace Slic3r { namespace GUI { namespace NovaSliceUpdater {

namespace {

wxWindow* dialog_parent() { return wxGetApp().mainframe; }

// Updates are published for Windows and macOS only.
#if defined(_WIN32) || defined(__APPLE__)

const char* RELEASES_URL = "https://api.github.com/repos/Jamezno99/NovaSlice/releases?per_page=30";
const char* CONFIG_SECTION = "novaslice";
const char* SKIPPED_KEY    = "skipped_update";
// The release notes shown in the offer are cut to this many characters.
constexpr size_t MAX_NOTES = 600;

struct Release
{
    std::string tag;
    std::string stamp; // YYYYMMDDHHMMSS, UTC
    std::string notes;
    std::string asset_name;
    std::string asset_url;
    size_t      asset_size = 0;
};

// The UTC commit time in a release tag, or empty when `tag` is not a build's.
std::string stamp_of(const std::string& tag)
{
    static const std::regex tag_re("^build-([0-9]{14})-[0-9a-f]{7,40}$");
    std::smatch             match;
    return std::regex_match(tag, match, tag_re) ? match[1].str() : std::string();
}

bool starts_with(const std::string& s, const std::string& prefix) { return s.compare(0, prefix.size(), prefix) == 0; }
bool ends_with(const std::string& s, const std::string& suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool is_installer_for_this_computer(const std::string& name)
{
#if defined(_WIN32)
#if defined(_M_ARM64) || defined(__aarch64__)
    return starts_with(name, "NovaSlice_Windows_Installer") && ends_with(name, "_arm64.exe");
#else
    return starts_with(name, "NovaSlice_Windows_Installer") && ends_with(name, "_x64.exe");
#endif
#elif defined(__APPLE__)
    return starts_with(name, "NovaSlice_Mac_universal") && ends_with(name, ".dmg");
#else
    (void) name;
    return false;
#endif
}

// The newest release with an installer for this computer, from the GitHub releases list.
std::optional<Release> newest_release(const std::string& body)
{
    const nlohmann::json releases = nlohmann::json::parse(body, nullptr, false);
    if (!releases.is_array())
        return std::nullopt;
    std::optional<Release> best;
    for (const nlohmann::json& release : releases) {
        if (!release.is_object() || release.value("draft", false))
            continue;
        Release candidate;
        candidate.tag   = release.value("tag_name", std::string());
        candidate.stamp = stamp_of(candidate.tag);
        if (candidate.stamp.empty() || (best && candidate.stamp <= best->stamp))
            continue;
        const nlohmann::json assets = release.value("assets", nlohmann::json::array());
        for (const nlohmann::json& asset : assets) {
            const std::string name = asset.value("name", std::string());
            if (is_installer_for_this_computer(name)) {
                candidate.asset_name = name;
                candidate.asset_url  = asset.value("browser_download_url", std::string());
                candidate.asset_size = asset.value("size", size_t(0));
                break;
            }
        }
        if (candidate.asset_url.empty())
            continue;
        const nlohmann::json notes = release.value("body", nlohmann::json());
        candidate.notes            = notes.is_string() ? notes.get<std::string>() : std::string();
        best                       = std::move(candidate);
    }
    return best;
}


// "2026-12-12 17:05 UTC" from a YYYYMMDDHHMMSS stamp.
wxString readable(const std::string& stamp)
{
    if (stamp.size() != 14)
        return wxString();
    return wxString::Format("%s-%s-%s %s:%s UTC", stamp.substr(0, 4), stamp.substr(4, 2), stamp.substr(6, 2), stamp.substr(8, 2),
                            stamp.substr(10, 2));
}

void install(const fs::path& file)
{
#if defined(_WIN32)
    // ShellExecute, not CreateProcess, so the installer can ask to run as administrator.
    const HINSTANCE result = ::ShellExecuteW(nullptr, L"open", file.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        show_error(dialog_parent(), _L("The update was downloaded but its installer could not be started."));
        return;
    }
    // The installer replaces this app's files, so NovaSlice closes; unsaved work is asked about first.
    wxGetApp().mainframe->Close(false);
#elif defined(__APPLE__)
    // A script waits for NovaSlice to quit, puts the new app in place of this one and starts it. When this one
    // can't be replaced (it runs from the disk image, or the folder can't be written), it opens the disk image.
    const fs::path executable = into_path(wxStandardPaths::Get().GetExecutablePath());
    const fs::path bundle     = executable.parent_path().parent_path().parent_path();
    const fs::path script     = file.parent_path() / "install_update.sh";
    bool           started    = false;
    if (bundle.extension() == ".app") {
        boost::nowide::ofstream out(script.string(), std::ios::binary | std::ios::trunc);
        out << "#!/bin/sh\n"
               "# NovaSlice update: $1 is the old app's process, $2 the disk image, $3 the app to replace.\n"
               "while kill -0 \"$1\" 2>/dev/null; do sleep 0.5; done\n"
               "mnt=$(mktemp -d /tmp/novaslice_update.XXXXXX) || { open \"$2\"; exit 1; }\n"
               "if hdiutil attach -nobrowse -noautoopen -mountpoint \"$mnt\" \"$2\" >/dev/null; then\n"
               "  src=$(ls -d \"$mnt\"/*.app 2>/dev/null | head -n 1)\n"
               "  if [ -n \"$src\" ] && rm -rf \"$3.old\" && mv \"$3\" \"$3.old\" && ditto \"$src\" \"$3\"; then\n"
               "    rm -rf \"$3.old\"\n"
               "    hdiutil detach \"$mnt\" -quiet\n"
               "    open \"$3\"\n"
               "    exit 0\n"
               "  fi\n"
               "  if [ -d \"$3.old\" ]; then rm -rf \"$3\"; mv \"$3.old\" \"$3\"; fi\n"
               "  hdiutil detach \"$mnt\" -quiet\n"
               "fi\n"
               "open \"$2\"\n";
        out.close();
        if (out) {
            const wxString command = wxString::Format("/bin/sh \"%s\" %lu \"%s\" \"%s\"", from_path(script), wxGetProcessId(),
                                                      from_path(file), from_path(bundle));
            started = wxExecute(command, wxEXEC_ASYNC | wxEXEC_MAKE_GROUP_LEADER) != 0;
        }
    }
    if (!started) {
        wxLaunchDefaultApplication(from_path(file));
        show_info(dialog_parent(), _L("Drag NovaSlice into Applications to replace this copy, then open it again."), _L("NovaSlice update"));
        return;
    }
    show_info(dialog_parent(), _L("NovaSlice closes now and opens again with the update."), _L("NovaSlice update"));
    // When closing is cancelled, the update is put in place when NovaSlice quits.
    wxGetApp().mainframe->Close(false);
#else
    (void) file;
#endif
}

struct Download
{
    wxWeakRef<wxProgressDialog> dialog;
    std::atomic<bool>           cancel{false};
    std::atomic<int>            shown{-1};
};

void download(const Release& release)
{
    boost::system::error_code ec;
    const fs::path            folder = into_path(wxStandardPaths::Get().GetTempDir()) / "NovaSlice update";
    fs::create_directories(folder, ec);
    const fs::path file = folder / release.asset_name;

    auto state    = std::make_shared<Download>();
    state->dialog = new wxProgressDialog(_L("NovaSlice update"),
                                         // TRN %s is the installer's file name.
                                         wxString::Format(_L("Downloading %s"), from_u8(release.asset_name)), 1000, dialog_parent(),
                                         wxPD_APP_MODAL | wxPD_CAN_ABORT | wxPD_ELAPSED_TIME | wxPD_REMAINING_TIME);
    auto close_dialog = [state]() {
        if (state->dialog)
            state->dialog->Destroy();
        state->dialog = nullptr;
    };

    const size_t expected = release.asset_size;
    Http::get(release.asset_url)
        .timeout_connect(10)
        .on_progress([state](Http::Progress progress, bool& cancel) {
            cancel = state->cancel.load();
            if (progress.dltotal == 0)
                return;
            // Less than the end, which would close the dialog before the file is written.
            const int permille = int(std::min<size_t>(999, progress.dlnow * 1000 / progress.dltotal));
            if (state->shown.exchange(permille) == permille)
                return;
            wxGetApp().CallAfter([state, permille]() {
                if (state->dialog && !state->dialog->Update(permille))
                    state->cancel = true;
            });
        })
        .on_error([state, close_dialog](std::string, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << "NovaSlice update download failed: HTTP " << status << ", " << error;
            wxGetApp().CallAfter([state, close_dialog, error, status]() {
                close_dialog();
                if (!state->cancel)
                    show_error(dialog_parent(), wxString::Format(_L("The update could not be downloaded: %s"),
                                                                 error.empty() ? wxString::Format("HTTP %u", status) : from_u8(error)));
            });
        })
        .on_complete([state, close_dialog, file, expected](std::string body, unsigned) {
            bool written = expected == 0 || body.size() == expected;
            if (written) {
                boost::nowide::ofstream out(file.string(), std::ios::binary | std::ios::trunc);
                out.write(body.data(), std::streamsize(body.size()));
                out.close();
                written = bool(out);
            }
            wxGetApp().CallAfter([state, close_dialog, file, written]() {
                close_dialog();
                if (state->cancel)
                    return;
                if (written)
                    install(file);
                else
                    show_error(dialog_parent(), _L("The update could not be saved. Check that the disk has free space, then try again."));
            });
        })
        .perform();
}

void offer(const Release& release, bool by_user)
{
    AppConfig* config = wxGetApp().app_config;
    if (!by_user && config->get(CONFIG_SECTION, SKIPPED_KEY) == release.tag)
        return;

    std::string notes = release.notes;
    if (notes.size() > MAX_NOTES)
        notes = notes.substr(0, MAX_NOTES) + "…";
    wxString message = wxString::Format(_L("A new version of NovaSlice is available, built %s."), readable(release.stamp));
    if (!notes.empty())
        message += "\n\n" + from_u8(notes);
    message += "\n\n" + _L("Install it now? NovaSlice closes while it installs.");

    MessageDialog dialog(dialog_parent(), message, _L("NovaSlice update"), wxYES_NO | wxICON_INFORMATION);
    dialog.SetButtonLabel(wxID_YES, _L("Install Now"), true);
    dialog.SetButtonLabel(wxID_NO, _L("Later"));
    if (!by_user)
        dialog.show_dsa_button(_L("Don't remind me about this version"));
    const int answer = dialog.ShowModal();
    if (answer == wxID_YES) {
        config->set(CONFIG_SECTION, SKIPPED_KEY, "");
        download(release);
    } else if (!by_user && dialog.get_checkbox_state())
        config->set(CONFIG_SECTION, SKIPPED_KEY, release.tag);
}

#endif // defined(_WIN32) || defined(__APPLE__)

} // namespace

std::string build_tag() { return NOVASLICE_BUILD_TAG; }

void check(bool by_user)
{
#if !defined(_WIN32) && !defined(__APPLE__)
    if (by_user)
        show_info(dialog_parent(), _L("NovaSlice's updates are made for Windows and macOS."), _L("NovaSlice update"));
    return;
#else
    if (!by_user && wxGetApp().app_config->get_stealth_mode())
        return;
    Http::get(RELEASES_URL)
        .header("Accept", "application/vnd.github+json")
        .timeout_connect(5)
        .timeout_max(20)
        .on_error([by_user](std::string, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "NovaSlice update check failed: HTTP " << status << ", " << error;
            if (by_user)
                wxGetApp().CallAfter([]() {
                    show_error(dialog_parent(), _L("Couldn't reach GitHub to check for updates. Check the internet connection, then try again."));
                });
        })
        .on_complete([by_user](std::string body, unsigned) {
            const std::optional<Release> newest = newest_release(body);
            const std::string            mine   = stamp_of(build_tag());
            // A build made outside the CI doesn't know its age: it is offered the newest only when the person asks.
            const bool newer = newest && (mine.empty() ? by_user : newest->stamp > mine);
            wxGetApp().CallAfter([by_user, newest, newer, mine]() {
                if (newer)
                    offer(*newest, by_user);
                else if (by_user)
                    show_info(dialog_parent(),
                              mine.empty() ? _L("NovaSlice is up to date.") :
                                             // TRN %s is the date and time this copy of NovaSlice was built.
                                             wxString::Format(_L("NovaSlice is up to date. This copy was built %s."), readable(mine)),
                              _L("NovaSlice update"));
            });
        })
        .perform();
#endif
}

}}} // namespace Slic3r::GUI::NovaSliceUpdater
