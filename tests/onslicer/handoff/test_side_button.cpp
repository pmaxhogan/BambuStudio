// The button class of "Send" and "Slice plate" alone, with stand-ins for its icon and font. No window is shown.
#define CATCH_CONFIG_RUNNER
#include <catch2/catch.hpp>

#include <cstdlib>

#include <wx/app.h>
#include <wx/dcmemory.h>
#include <wx/frame.h>
#include <wx/init.h>
#include <wx/mousestate.h>

#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/SideButton.hpp"
#include "onslicer/ThemeColors.hpp"

ScalableBitmap::ScalableBitmap(wxWindow *parent, const std::string &, const int, const bool, const bool, const bool, const std::vector<std::string> &) : m_parent(parent) {}
wxSize ScalableBitmap::GetBmpSize() const { return m_bmp.IsOk() ? m_bmp.GetSize() : wxSize(0, 0); }
void   ScalableBitmap::msw_rescale() {}
wxFont Label::Body_14;

// What the button gets when it asks for the state of the mouse, see CMakeLists.txt.
static bool  left_is_down = false;
wxMouseState test_mouse_state()
{
    wxMouseState state;
    state.SetLeftDown(left_is_down);
    return state;
}

// SideButton::dorender is private. The names in an explicit instantiation are not checked for access.
void draw(SideButton &button, wxDC &dc);
template<void (SideButton::*Method)(wxDC &, wxDC &)> struct Draw
{
    friend void draw(SideButton &button, wxDC &dc) { (button.*Method)(dc, dc); }
};
template struct Draw<&SideButton::dorender>;

namespace {

class TestApp : public wxApp
{
public:
    bool OnInit() override { return true; }
#ifdef __WXOSX__
    bool OSXIsGUIApplication() override { return false; } // no icon in the Dock
#endif
};

struct Fixture
{
    wxFrame    *frame  = new wxFrame(nullptr, wxID_ANY, "test");
    SideButton *button = new SideButton(frame, "Send", "");
    int         fired  = 0;

    Fixture()
    {
        left_is_down = false;
        button->SetSize(100, 30);
        button->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { ++fired; });
    }
    ~Fixture()
    {
        while (button->HasCapture()) button->ReleaseMouse();
        delete frame;
    }
    void send(wxEventType type, const wxPoint &at)
    {
        wxMouseEvent event(type);
        event.SetEventObject(button);
        event.SetPosition(at);
        button->GetEventHandler()->ProcessEvent(event);
    }
    void down(const wxPoint &at = wxPoint(5, 5)) { send(wxEVT_LEFT_DOWN, at); }
    void up(const wxPoint &at = wxPoint(5, 5)) { send(wxEVT_LEFT_UP, at); }
};

} // namespace

TEST_CASE_METHOD(Fixture, "The button has the mouse from the press to the release", "[handoff][mouse]")
{
    left_is_down = true;
    down();
    CHECK(wxWindow::GetCapture() == button);
    left_is_down = false;
    up();
    CHECK(wxWindow::GetCapture() == nullptr);
    CHECK(fired == 1);

    left_is_down = true;
    down();
    left_is_down = false;
    up(wxPoint(400, 300)); // let go beside the button
    CHECK(wxWindow::GetCapture() == nullptr);
    CHECK(fired == 1);
}

// A click that closes the menu is sent on to the button below. Its mouse-down can come after its mouse-up.
TEST_CASE_METHOD(Fixture, "The button does not take the mouse when the mouse-down comes late", "[handoff][mouse]")
{
    up();
    down();
    CHECK(wxWindow::GetCapture() == nullptr);
    CHECK(fired == 0);

    left_is_down = true;
    down();
    left_is_down = false;
    up();
    CHECK(wxWindow::GetCapture() == nullptr);
    CHECK(fired == 1);
}

TEST_CASE_METHOD(Fixture, "The button takes the mouse once", "[handoff][mouse]")
{
    left_is_down = true;
    down();
    down();
    left_is_down = false;
    up();
    CHECK(wxWindow::GetCapture() == nullptr);
    CHECK(fired == 1);
}

TEST_CASE_METHOD(Fixture, "A fast click fires the button once", "[handoff][mouse]")
{
    // The left button is up again before the mouse-down is handled.
    for (int clicks = 1; clicks <= 3; ++clicks) {
        down();
        up();
        CHECK(fired == clicks);
        CHECK(wxWindow::GetCapture() == nullptr);
    }
}

TEST_CASE_METHOD(Fixture, "A disabled button takes no mouse and does not fire", "[handoff][mouse]")
{
    button->Enable(false);
    left_is_down = true;
    down();
    up();
    CHECK(wxWindow::GetCapture() == nullptr);
    CHECK(fired == 0);
}

// White text on the lighter blue of the dark theme has a contrast of 3.2 to 1, on the main color 4.5.
TEST_CASE_METHOD(Fixture, "The button has the main color in both themes", "[handoff][theme]")
{
    const wxColour main(ONSLICER_00AE42);
    const bool     dark = GENERATE(false, true);
    StateColor::SetDarkMode(dark);
    button->SetBackgroundColor(StateColor(std::make_pair(main, int(StateColor::Normal))));
    button->SetBorderColor(StateColor(std::make_pair(main, int(StateColor::Normal))));
    wxBitmap   picture(100, 30, 24);
    wxMemoryDC dc(picture);
    draw(*button, dc);
    dc.SelectObject(wxNullBitmap);
    StateColor::SetDarkMode(false);

    const wxImage image = picture.ConvertToImage();
    for (int x : { 0, 5 }) { // the border, and the ground beside the text
        INFO("dark " << dark << ", x " << x);
        // The system converts colors a little.
        CHECK(std::abs(int(image.GetRed(x, 15)) - int(main.Red())) < 20);
        CHECK(std::abs(int(image.GetGreen(x, 15)) - int(main.Green())) < 20);
        CHECK(std::abs(int(image.GetBlue(x, 15)) - int(main.Blue())) < 20);
    }
}

int main(int argc, char *argv[])
{
    wxApp::SetInstance(new TestApp);
    int            no_arguments = 0;
    wxInitializer  wx(no_arguments, static_cast<char **>(nullptr));
    if (!wx.IsOk() || !wxTheApp->CallOnInit())
        return 1;
    return Catch::Session().run(argc, argv);
}
