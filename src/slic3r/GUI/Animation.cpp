#include "Animation.hpp"

#include "GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"

#include <wx/bitmap.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/dcscreen.h>
#include <wx/frame.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/weakref.h>

#include <algorithm>
#include <cmath>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#endif

namespace Slic3r { namespace GUI { namespace Animation {

namespace {
const char* SECTION = "novaslice";
}

namespace {
bool suppressed = false;
}

void suppress_for_session() { suppressed = true; }

bool enabled()
{
    if (suppressed)
        return false;
#ifdef _WIN32
    // Settings > Accessibility > Visual effects > Animation effects.
    BOOL client_area_animation = TRUE;
    if (::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &client_area_animation, 0) && !client_area_animation)
        return false;
#endif
    if (!wxTheApp)
        return false;
    AppConfig* config = wxGetApp().app_config;
    return config == nullptr || config->get(SECTION, "animations") != "0";
}

void set_enabled(bool enabled)
{
    if (AppConfig* config = wxGetApp().app_config; config != nullptr)
        config->set(SECTION, "animations", enabled);
}

wxColour mix(const wxColour& a, const wxColour& b, double t)
{
    t           = std::clamp(t, 0., 1.);
    auto lerp   = [t](unsigned char x, unsigned char y) { return (unsigned char) std::lround(x + (double(y) - x) * t); };
    return wxColour(lerp(a.Red(), b.Red()), lerp(a.Green(), b.Green()), lerp(a.Blue(), b.Blue()), lerp(a.Alpha(), b.Alpha()));
}

void Clock::start(int ms)
{
    m_start   = std::chrono::steady_clock::now();
    m_ms      = std::max(1, ms);
    m_running = true;
}

double Clock::progress()
{
    if (!m_running)
        return 1.;
    const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_start).count();
    const double t       = elapsed / m_ms;
    if (t >= 1.) {
        m_running = false;
        return 1.;
    }
    return std::max(0., t);
}

namespace {

std::unordered_set<wxWindow*>& fade_skipped()
{
    static std::unordered_set<wxWindow*> windows;
    return windows;
}

// A 3D view or a web page, which a layered (see-through) window can draw black while it fades.
bool holds_native_view(wxWindow* window)
{
    static wxClassInfo* const gl  = wxClassInfo::FindClass("wxGLCanvas");
    static wxClassInfo* const web = wxClassInfo::FindClass("wxWebView");
    if ((gl != nullptr && window->IsKindOf(gl)) || (web != nullptr && window->IsKindOf(web)))
        return true;
    for (wxWindow* child : window->GetChildren())
        if (holds_native_view(child))
            return true;
    return false;
}

// Steps a window's transparency from one value to another, then deletes itself.
class AlphaRamp : public wxEvtHandler
{
public:
    AlphaRamp(wxTopLevelWindow* window, int from, int to, int ms, std::function<void()> done = {})
        : m_window(window), m_from(from), m_to(to), m_done(std::move(done))
    {
        m_timer.SetOwner(this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { step(); });
        m_clock.start(ms);
        m_timer.Start(15);
    }

private:
    void step()
    {
        if (!m_window) {
            finish();
            return;
        }
        const double t = ease_out_cubic(m_clock.progress());
        m_window->SetTransparent(wxByte(std::lround(m_from + (m_to - m_from) * t)));
        if (!m_clock.running())
            finish();
    }
    void finish()
    {
        m_timer.Stop();
        if (m_done)
            m_done();
        // Not from inside its own timer event.
        wxTheApp->CallAfter([this] { delete this; });
    }

    wxWeakRef<wxTopLevelWindow> m_window;
    int                         m_from;
    int                         m_to;
    std::function<void()>       m_done;
    Clock                       m_clock;
    wxTimer                     m_timer;
};

#ifdef __WXMSW__
// The old picture of an area, laid over it while it fades out.
class CrossfadeOverlay : public wxFrame
{
public:
    CrossfadeOverlay(wxWindow* parent, const wxRect& rect, const wxBitmap& picture)
        : wxFrame(parent, wxID_ANY, wxEmptyString, rect.GetPosition(), rect.GetSize(),
                  wxFRAME_NO_TASKBAR | wxFRAME_FLOAT_ON_PARENT | wxFRAME_TOOL_WINDOW | wxBORDER_NONE)
        , m_picture(picture)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            wxPaintDC dc(this);
            dc.DrawBitmap(m_picture, 0, 0);
        });
        // Clicks go through to the new page; it never takes the focus.
        const HWND hwnd = GetHWND();
        ::SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
        SetTransparent(255);
        ShowWithoutActivating();
        new AlphaRamp(this, 255, 0, TAB_MS, [this] { Destroy(); });
    }

private:
    wxBitmap m_picture;
};
#endif

} // namespace

void fade_in_when_shown(wxTopLevelWindow* window)
{
#ifdef __WXMSW__
    window->Bind(wxEVT_SHOW, [window](wxShowEvent& evt) {
        evt.Skip();
        if (!evt.IsShown() || !enabled() || !window->CanSetTransparent() || fade_skipped().count(window) != 0 ||
            holds_native_view(window))
            return;
        // Before the first paint: the show event comes as the window is about to appear.
        window->SetTransparent(0);
        new AlphaRamp(window, 0, 255, FADE_MS);
    });
    window->Bind(wxEVT_DESTROY, [window](wxWindowDestroyEvent& evt) {
        evt.Skip();
        if (evt.GetEventObject() == window)
            fade_skipped().erase(window);
    });
#else
    (void) window;
#endif
}

void skip_fade_in(wxWindow* window) { fade_skipped().insert(window); }

void crossfade(wxWindow* area, const std::function<void()>& change)
{
#ifdef __WXMSW__
    if (area == nullptr || !enabled() || !area->IsShownOnScreen()) {
        change();
        return;
    }
    const wxRect rect = area->GetScreenRect();
    if (rect.IsEmpty()) {
        change();
        return;
    }
    // The screen, not the window: only the screen has the 3D view's pixels.
    wxBitmap picture(rect.GetSize());
    {
        wxScreenDC screen;
        wxMemoryDC memory(picture);
        memory.Blit(0, 0, rect.width, rect.height, &screen, rect.x, rect.y);
    }
    change();
    new CrossfadeOverlay(wxGetTopLevelParent(area), rect, picture);
#else
    (void) area;
    change();
#endif
}

}}} // namespace Slic3r::GUI::Animation
