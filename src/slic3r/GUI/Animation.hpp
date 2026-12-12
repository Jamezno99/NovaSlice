#pragma once

#include <chrono>
#include <functional>

#include <wx/colour.h>

class wxTopLevelWindow;
class wxWindow;

namespace Slic3r { namespace GUI { namespace Animation {

// NovaSlice's motion: camera glides, button fades, window fade-ins and tab cross-fades. All of it is skipped when
// the person turns animations off (View > Animations) or Windows' "Animation effects" setting is off.
bool enabled();
void set_enabled(bool enabled);
// Turns every animation off for the session, whatever the setting: a run driven by --mcp or --run reads the camera
// and the windows right after each command, which a glide or a fade would leave half done.
void suppress_for_session();

// The lengths, in milliseconds, so the motion feels like one family.
constexpr int CAMERA_MS = 280;
constexpr int HOVER_MS  = 120;
constexpr int TOGGLE_MS = 150;
constexpr int FADE_MS   = 160;
constexpr int TAB_MS    = 180;

// Fast start, gentle stop: the curve for most of the app's motion.
inline double ease_out_cubic(double t)
{
    t = t < 0. ? 0. : t > 1. ? 1. : t;
    const double u = 1. - t;
    return 1. - u * u * u;
}

// `a` at 0, `b` at 1, alpha included.
wxColour mix(const wxColour& a, const wxColour& b, double t);

// The progress of one animation: 0 when started, 1 once `ms` have passed.
class Clock
{
public:
    void   start(int ms);
    void   stop() { m_running = false; }
    bool   running() const { return m_running; }
    // Progress from 0 to 1; reaching 1 stops the clock.
    double progress();

private:
    std::chrono::steady_clock::time_point m_start;
    int                                   m_ms      = 1;
    bool                                  m_running = false;
};

// Fades `window` in each time it is shown. Skipped for a window that holds a 3D view or a web page, which a
// see-through window can draw black, and for one that called skip_fade_in(). Windows only; elsewhere it shows as is.
void fade_in_when_shown(wxTopLevelWindow* window);
// For a window that sets its own transparency.
void skip_fade_in(wxWindow* window);

// Runs `change`, which changes what `area` shows (as switching tabs does), and cross-fades from the old picture to
// the new: the old one is laid over the area and fades out. Clicks go through it. Windows only; elsewhere, and with
// animations off, `change` just runs.
void crossfade(wxWindow* area, const std::function<void()>& change);

}}} // namespace Slic3r::GUI::Animation
