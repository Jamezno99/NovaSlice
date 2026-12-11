#include "MakerWorldBrowser.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "ModelLibraryPanel.hpp"
#include "Widgets/WebView.hpp"
#include "wxExtensions.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r_version.h"

#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/regex.hpp>
#include <nlohmann/json.hpp>

#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/icon.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/weakref.h>
#include <wx/webview.h>

#include <exception>
#include <string>

namespace Slic3r { namespace GUI {

namespace {

const char* HOME_URL = "https://makerworld.com/";

// A link that asks a slicer to open a model: MakerWorld's "Open in Bambu Studio" and the forms the Downloader takes.
bool is_open_in_slicer_link(const wxString& url)
{
    static const boost::regex re(R"(^(bambustudioopen://|(bambustudio|orcaslicer|prusaslicer|cura)://open))", boost::regex::icase);
    return boost::regex_search(into_u8(url), re);
}

class MakerWorldBrowser : public DPIFrame
{
public:
    explicit MakerWorldBrowser(wxWindow* parent);

protected:
    void on_dpi_changed(const wxRect& /*suggested_rect*/) override {}

private:
    void on_navigating(wxWebViewEvent& evt);
    void on_new_window(wxWebViewEvent& evt);
    void on_script_message(wxWebViewEvent& evt);
    void open_in_app(const wxString& url);
    void update_controls();
    void set_status(const wxString& text);

    wxWebView*    m_browser       = nullptr;
    wxButton*     m_back          = nullptr;
    wxButton*     m_forward       = nullptr;
    wxButton*     m_reload        = nullptr;
    wxButton*     m_home          = nullptr;
    wxCheckBox*   m_save_to_library = nullptr;
    wxStaticText* m_status        = nullptr;
};

MakerWorldBrowser::MakerWorldBrowser(wxWindow* parent)
    : DPIFrame(parent, wxID_ANY, _L("MakerWorld") + " - " + SLIC3R_APP_FULL_NAME, wxDefaultPosition, wxDefaultSize,
               wxDEFAULT_FRAME_STYLE)
{
    SetIcon(wxIcon(var("OrcaSlicer_128px.png"), wxBITMAP_TYPE_PNG));
    SetSize(FromDIP(wxSize(1240, 860)));
    SetMinSize(FromDIP(wxSize(640, 480)));

    auto* bar = new wxPanel(this);
    m_back    = new wxButton(bar, wxID_ANY, wxString::FromUTF8("\xE2\x80\xB9 ") + _L("Back"));
    m_forward = new wxButton(bar, wxID_ANY, _L("Forward") + wxString::FromUTF8(" \xE2\x80\xBA"));
    m_reload  = new wxButton(bar, wxID_ANY, _L("Reload"));
    m_home    = new wxButton(bar, wxID_ANY, _L("MakerWorld Home"));

    m_save_to_library = new wxCheckBox(bar, wxID_ANY, _L("Save models to the Model Library"));
    m_status          = new wxStaticText(bar, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);

    const int gap        = FromDIP(6);
    auto*     bar_sizer  = new wxBoxSizer(wxHORIZONTAL);
    for (wxButton* button : {m_back, m_forward, m_reload, m_home})
        bar_sizer->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
    bar_sizer->AddSpacer(FromDIP(12));
    bar_sizer->Add(m_save_to_library, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
    bar_sizer->Add(m_status, 1, wxALIGN_CENTER_VERTICAL);
    auto* bar_outer = new wxBoxSizer(wxVERTICAL);
    bar_outer->Add(bar_sizer, 0, wxEXPAND | wxALL, gap);
    bar->SetSizer(bar_outer);

    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(bar, 0, wxEXPAND);

    m_browser = WebView::CreateWebView(this, wxEmptyString);
    if (m_browser == nullptr) {
        // Windows without the WebView2 runtime.
        auto* missing = new wxStaticText(this, wxID_ANY,
                                         _L("MakerWorld needs the Microsoft Edge WebView2 runtime, which is not installed. You can still use "
                                            "\"Open in Bambu Studio\" on makerworld.com in your browser, once MakerWorld links are "
                                            "associated with this app in Preferences."));
        missing->Wrap(FromDIP(560));
        sizer->Add(missing, 1, wxALL, FromDIP(24));
        for (wxWindow* control : std::initializer_list<wxWindow*>{m_back, m_forward, m_reload, m_home})
            control->Disable();
    } else {
#ifdef _WIN32
        // An ordinary Edge browser, not the slicer agent the other web views send: MakerWorld then behaves as it does
        // in a browser and offers its open-in-slicer links, which are caught below.
        m_browser->SetUserAgent(wxString::Format("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
                                                 "Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0 %s/%s",
                                                 SLIC3R_APP_NAME, SoftFever_VERSION));
#endif
        sizer->Add(m_browser, 1, wxEXPAND);
        m_browser->Bind(wxEVT_WEBVIEW_NAVIGATING, &MakerWorldBrowser::on_navigating, this);
        m_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, &MakerWorldBrowser::on_new_window, this);
        m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &MakerWorldBrowser::on_script_message, this);
        m_browser->Bind(wxEVT_WEBVIEW_LOADED, [this](wxWebViewEvent&) { update_controls(); });
        m_browser->Bind(wxEVT_WEBVIEW_NAVIGATED, [this](wxWebViewEvent&) { update_controls(); });
        m_browser->Bind(wxEVT_WEBVIEW_TITLE_CHANGED, [this](wxWebViewEvent& evt) {
            SetTitle(evt.GetString().IsEmpty() ? _L("MakerWorld") : evt.GetString());
        });
        WebView::LoadUrl(m_browser, HOME_URL);
    }
    SetSizer(sizer);

    m_back->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { if (m_browser && m_browser->CanGoBack()) m_browser->GoBack(); });
    m_forward->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { if (m_browser && m_browser->CanGoForward()) m_browser->GoForward(); });
    m_reload->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { if (m_browser) m_browser->Reload(); });
    m_home->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { if (m_browser) WebView::LoadUrl(m_browser, HOME_URL); });

    const boost::filesystem::path library = ModelLibrary::library_root();
    m_save_to_library->SetValue(ModelLibrary::save_downloads());
    if (library.empty()) {
        m_save_to_library->Disable();
        m_save_to_library->SetToolTip(_L("Choose a folder in the Model Library (View > Model Library) to save MakerWorld models there."));
    } else
        m_save_to_library->SetToolTip(wxString::Format(_L("Models you open from MakerWorld are saved in %s, and appear in the Model Library. "
                                                          "When this is off they go to your download folder."),
                                                       from_path(library / "MakerWorld")));
    m_save_to_library->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { ModelLibrary::set_save_downloads(m_save_to_library->GetValue()); });

    // Closing hides it: the page, and the sign-in, are there next time.
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& evt) {
        if (evt.CanVeto()) {
            evt.Veto();
            Hide();
        } else
            evt.Skip();
    });
    Bind(wxEVT_SHOW, [this](wxShowEvent& evt) {
        if (evt.IsShown())
            wxGetApp().UpdateFrameDarkUI(this);
        evt.Skip();
    });

    update_controls();
    set_status(_L("\"Open in Bambu Studio\" on a model opens it here."));
    CenterOnParent();
}

void MakerWorldBrowser::on_navigating(wxWebViewEvent& evt)
{
    if (is_open_in_slicer_link(evt.GetURL())) {
        evt.Veto();
        open_in_app(evt.GetURL());
    }
}

// A link that opens a new browser window: open-in-slicer links open in the app, anything else in this window.
void MakerWorldBrowser::on_new_window(wxWebViewEvent& evt)
{
    const wxString url = evt.GetURL();
    if (is_open_in_slicer_link(url))
        open_in_app(url);
    else if (!url.IsEmpty())
        m_browser->LoadURL(url);
}

// MakerWorld sends this message where it thinks it is inside a Bambu slicer; handled as the Home tab handles it.
void MakerWorldBrowser::on_script_message(wxWebViewEvent& evt)
{
    try {
        const nlohmann::json message = nlohmann::json::parse(evt.GetString().utf8_string());
        if (message.value("command", "") != "makerworld_model_open")
            return;
        const std::string url = message.at("model").value("url", "");
        if (!url.empty()) {
            set_status(_L("Opening the model..."));
            wxGetApp().request_model_download(from_u8(wxGetApp().url_decode(url)));
        }
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(debug) << "MakerWorld: ignored a script message: " << ex.what();
    }
}

void MakerWorldBrowser::open_in_app(const wxString& url)
{
    set_status(_L("Opening the model..."));
    // Out of the web view's event: the download shows a progress dialog over the main window.
    CallAfter([url] {
        if (MainFrame* frame = wxGetApp().mainframe; frame != nullptr) {
            frame->Raise();
            wxGetApp().start_download(into_u8(url));
        }
    });
}

void MakerWorldBrowser::update_controls()
{
    if (m_browser == nullptr)
        return;
    m_back->Enable(m_browser->CanGoBack());
    m_forward->Enable(m_browser->CanGoForward());
}

void MakerWorldBrowser::set_status(const wxString& text)
{
    m_status->SetLabel(text);
    m_status->SetToolTip(text);
}

wxWeakRef<MakerWorldBrowser> s_browser;

} // namespace

void show_makerworld_browser()
{
    MainFrame* frame = wxGetApp().mainframe;
    if (frame == nullptr)
        return;
    if (!s_browser)
        s_browser = new MakerWorldBrowser(frame);
    s_browser->Show();
    if (s_browser->IsIconized())
        s_browser->Iconize(false);
    s_browser->Raise();
}

}} // namespace Slic3r::GUI
