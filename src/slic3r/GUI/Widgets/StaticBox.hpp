#ifndef slic3r_GUI_StaticBox_hpp_
#define slic3r_GUI_StaticBox_hpp_

#include "../wxExtensions.hpp"
#include "StateHandler.hpp"

#include <wx/anybutton.h>
#include <wx/checklst.h>
#include <wx/gdicmn.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <wx/colour.h>
#include <wx/peninfobase.h>
#include <wx/event.h>
#include <wx/window.h>
#include <wx/timer.h>

#include "../Animation.hpp"

class StaticBox : public wxWindow
{
public:
    // Corner radius, in DIP, of the boxed input widgets (TextInput, ComboBox, SpinInput, TempInput)
    static constexpr int InputCornerRadius = 6;

    StaticBox();

    StaticBox(wxWindow* parent,
             wxWindowID      id        = wxID_ANY,
             const wxPoint & pos       = wxDefaultPosition,
             const wxSize &  size      = wxDefaultSize,
             long style = 0);

    bool Create(wxWindow* parent,
        wxWindowID      id        = wxID_ANY,
        const wxPoint & pos       = wxDefaultPosition,
        const wxSize &  size      = wxDefaultSize,
        long style = 0);

    void SetCornerRadius(double radius);

    void SetBorderWidth(int width);

    void SetTopMargin(int margin); // ORCA

    void SetBorderColor(StateColor const & color);

    void SetBorderColorNormal(wxColor const &color);

    void SetBorderStyle(wxPenStyle style);

    void SetBackgroundColor(StateColor const &color);

    void SetBackgroundColorNormal(wxColor const &color);

    void SetBackgroundColor2(StateColor const &color);

    static wxColor GetParentBackgroundColor(wxWindow * parent);

    void ShowBadge(bool show);

protected:
    void eraseEvent(wxEraseEvent& evt);

    void sizeEvent(wxSizeEvent& evt);

    void paintEvent(wxPaintEvent& evt);

    void render(wxDC& dc);

    virtual void doRender(wxDC& dc);

    // While input_corner_radius is set, sets the radius to InputCornerRadius at the current DPI. Input widgets
    // set the flag in their constructor and call this from Create() and Rescale(); SetCornerRadius() clears it.
    void apply_input_corner_radius();

    // NovaSlice: the colour to paint for `target` now. When the target changes, as the pointer enters, a press
    // starts or the box is enabled, the colour fades from the one shown to it over Animation::HOVER_MS, the box
    // repainting itself meanwhile. `which` keeps each fading colour apart: FadeBackground, FadeBorder.
    enum { FadeBackground = 0, FadeBorder = 1, FadeCount = 2 };
    wxColour faded_colour(int which, const wxColour& target);

protected:
    double radius;
    bool   input_corner_radius = false;
    int border_width = 1;
    int top_margin = 0;
    wxPenStyle border_style = wxPENSTYLE_SOLID;
    StateHandler state_handler;
    StateColor   border_color;
    StateColor   background_color;
    StateColor   background_color2;
    ScalableBitmap badge;

private:
    struct Fade
    {
        wxColour from;
        wxColour to;
        wxColour shown;
        bool     started = false;
    };
    Fade                          m_fades[FadeCount];
    Slic3r::GUI::Animation::Clock m_fade_clock;
    // Ticks while a fade runs. Owned by its own handler, so a subclass's timer handler never sees its events.
    wxEvtHandler                  m_fade_ticks;
    wxTimer                       m_fade_timer;

    DECLARE_EVENT_TABLE()
};

#endif // !slic3r_GUI_StaticBox_hpp_
