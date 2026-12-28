// The button classes of the app alone, with stand-ins for their icons and fonts. No window is shown.
#define CATCH_CONFIG_RUNNER
#include <catch2/catch.hpp>

#include <cstdlib>
#include <iostream>

#include <wx/app.h>
#include <wx/dcmemory.h>
#include <wx/frame.h>
#include <wx/init.h>
#include <wx/mousestate.h>
#include <wx/panel.h>

#include "slic3r/GUI/TabButton.hpp"
#include "slic3r/GUI/Widgets/AxisCtrlButton.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/ImageSwitchButton.hpp"
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/SideButton.hpp"
#include "onslicer/ThemeColors.hpp"

#include <ApplicationServices/ApplicationServices.h>

ScalableBitmap::ScalableBitmap(wxWindow *parent, const std::string &, const int, const bool, const bool, const bool, const std::vector<std::string> &) : m_parent(parent) {}
wxSize ScalableBitmap::GetBmpSize() const { return m_bmp.IsOk() ? m_bmp.GetSize() : wxSize(0, 0); }
void   ScalableBitmap::msw_rescale() {}
int    ScalableBitmap::GetBmpWidth() const { return GetBmpSize().x; }
int    ScalableBitmap::GetBmpHeight() const { return GetBmpSize().y; }
wxFont Label::Body_14, Label::Body_12, Label::Body_10, Label::Head_15, Label::Head_12;
wxSize Label::split_lines(wxDC &, int, const wxString &text, wxString &lines, int) { lines = text; return wxSize(); }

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

enum class Kind { Side, Plain, Tab, Switch, Fan, Axis };

wxWindow *make_button(Kind kind, wxWindow *parent)
{
    ScalableBitmap none;
    switch (kind) {
    case Kind::Plain: return new Button(parent, "Button");
    case Kind::Tab: return new TabButton(parent, "Tab", none);
    case Kind::Switch: return new ImageSwitchButton(parent, none, none);
    case Kind::Fan: return new FanSwitchButton(parent, none, none);
    case Kind::Axis: return new AxisCtrlButton(parent, none);
    default: return new SideButton(parent, "Send", "");
    }
}

struct Fixture
{
    wxFrame  *frame = new wxFrame(nullptr, wxID_ANY, "test");
    wxWindow *button;
    int       fired = 0, last = -1; // what the last click says, for the axis control its direction

    explicit Fixture(Kind kind = Kind::Side) : button(make_button(kind, frame))
    {
        left_is_down = false;
        button->SetSize(100, 30);
        button->Bind(wxEVT_BUTTON, [this](wxCommandEvent &event) { ++fired; last = event.GetInt(); });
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
        event.SetLeftDown(type == wxEVT_LEFT_DOWN || (type == wxEVT_MOTION && left_is_down));
        button->GetEventHandler()->ProcessEvent(event);
    }
    void down(const wxPoint &at = wxPoint(5, 5)) { send(wxEVT_LEFT_DOWN, at); }
    void up(const wxPoint &at = wxPoint(5, 5)) { send(wxEVT_LEFT_UP, at); }
    void move(const wxPoint &at) { send(wxEVT_MOTION, at); }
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
    auto *side = dynamic_cast<SideButton *>(button);
    REQUIRE(side);
    const wxColour main(ONSLICER_00AE42);
    const bool     dark = GENERATE(false, true);
    StateColor::SetDarkMode(dark);
    side->SetBackgroundColor(StateColor(std::make_pair(main, int(StateColor::Normal))));
    side->SetBorderColor(StateColor(std::make_pair(main, int(StateColor::Normal))));
    wxBitmap   picture(100, 30, 24);
    wxMemoryDC dc(picture);
    draw(*side, dc);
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

TEST_CASE("No button class keeps the mouse", "[handoff][mouse]")
{
    const Kind kind = GENERATE(Kind::Side, Kind::Plain, Kind::Tab, Kind::Switch, Kind::Fan, Kind::Axis);
    CAPTURE(int(kind));
    Fixture test(kind);
    SECTION("from the press to the release it has it")
    {
        left_is_down = true;
        test.down();
        CHECK(wxWindow::GetCapture() == test.button);
        left_is_down = false;
        test.up();
    }
    SECTION("the mouse-down comes after the mouse-up")
    {
        test.up();
        test.down();
        CHECK(wxWindow::GetCapture() == nullptr);
        CHECK(test.fired == 0);
        left_is_down = true;
        test.down();
        left_is_down = false;
        test.up();
    }
    SECTION("two presses and one release")
    {
        left_is_down = true;
        test.down();
        test.down();
        left_is_down = false;
        test.up();
    }
    SECTION("the left button is up again before the mouse-down is handled")
    {
        test.down();
        test.up();
    }
    CHECK(wxWindow::GetCapture() == nullptr);
    CHECK(test.fired == 1);
}

// It moves the axes of a printer. The numbers are those of StatusPanel::on_axis_ctrl_xy(): up is 0, right is 3.
TEST_CASE("The axis control sends the direction where it was pressed", "[handoff][mouse]")
{
    Fixture test(Kind::Axis);
    test.button->SetSize(228, 228);
    test.button->SetMinSize(wxSize(228, 228));
    const int     ring = test.button->FromDIP(80); // from the middle to the outer ring
    const wxPoint up(114, 114 - ring), right(114 + ring, 114), outside(900, 900);
    // One whole click says that the two places are what they are called.
    test.move(up);
    left_is_down = true;
    test.down(up);
    left_is_down = false;
    test.up(up);
    REQUIRE(test.fired == 1);
    REQUIRE(test.last == 0);
    // A press that comes late: the button was let go somewhere else before.
    test.down(up);
    REQUIRE(test.fired == 1);
    SECTION("the next click is somewhere else")
    {
        const bool moved = GENERATE(true, false);
        CAPTURE(moved);
        if (moved) test.move(right);
        left_is_down = true;
        test.down(right);
        left_is_down = false;
        test.up(right);
        CHECK(test.fired == 2);
        CHECK(test.last == 3);
    }
    SECTION("something is dragged from outside and let go over it")
    {
        test.move(outside);
        left_is_down = true;
        test.move(right);
        left_is_down = false;
        test.up(right);
        CHECK(test.fired == 1);
    }
    SECTION("the release of a fast click comes after a movement with the button down")
    {
        left_is_down = true;
        test.move(right);
        left_is_down = false;
        test.up(up);
        CHECK(test.fired == 2);
        CHECK(test.last == 0);
    }
}

// Three places from the middle, straight up: home, the thin ring around it, the inner ring with its own up (4).
TEST_CASE("The axis control sends no direction from the ring around home", "[handoff][mouse]")
{
    Fixture test(Kind::Axis);
    test.button->SetSize(228, 228);
    test.button->SetMinSize(wxSize(228, 228));
    const int     none = 9, thin = test.button->FromDIP(24);
    const wxPoint middle(114, 114), right(114 + test.button->FromDIP(80), 114);
    const auto    click = [&](const wxPoint &at) {
        test.move(right); // the direction that was seen last
        left_is_down = true;
        test.down(at);
        left_is_down = false;
        test.up(at);
        return test.last;
    };
    CHECK(click(middle) == 8);
    CHECK(click(middle - wxPoint(0, thin)) == none);
    CHECK(click(middle - wxPoint(0, thin + 1)) == 4);
    CHECK(test.fired == 3);
}

TEST_CASE("The axis control ignores a press while it is greyed out", "[handoff][mouse]")
{
    Fixture test(Kind::Axis);
    auto   *panel = new wxPanel(test.frame);
    test.button->Reparent(panel);
    test.button->SetSize(228, 228);
    test.button->SetMinSize(wxSize(228, 228));
    const wxPoint right(114 + test.button->FromDIP(80), 114);
    wxWindow     *grey = GENERATE(true, false) ? test.button : static_cast<wxWindow *>(panel); // itself, or what it is in
    CAPTURE(grey == panel);
    const bool late = GENERATE(true, false); // a press from before that had no release
    CAPTURE(late);
    if (late) test.down(right);
    grey->Enable(false);
    left_is_down = true;
    test.down(right);
    CHECK(wxWindow::GetCapture() == nullptr);
    left_is_down = false;
    test.up(right);
    CHECK(test.fired == 0);

    grey->Enable(true);
    left_is_down = true;
    test.down(right);
    left_is_down = false;
    test.up(right);
    CHECK(test.fired == 1);
    CHECK(test.last == 3);
    CHECK(wxWindow::GetCapture() == nullptr);
}

TEST_CASE("The axis control sends nothing when it is greyed out at the release", "[handoff][mouse]")
{
    Fixture test(Kind::Axis);
    auto   *panel = new wxPanel(test.frame);
    test.button->Reparent(panel);
    test.button->SetSize(228, 228);
    test.button->SetMinSize(wxSize(228, 228));
    const int     ring = test.button->FromDIP(80);
    const wxPoint right(114 + ring, 114), up(114, 114 - ring);
    wxWindow     *grey = GENERATE(true, false) ? test.button : static_cast<wxWindow *>(panel); // itself, or what it is in
    CAPTURE(grey == panel);
    left_is_down = true;
    test.down(right);
    REQUIRE(wxWindow::GetCapture() == test.button);
    grey->Enable(false);
    left_is_down = false;
    test.up(right);
    CHECK(test.fired == 0);
    CHECK(wxWindow::GetCapture() == nullptr);

    // The press is over: a release without one sends nothing, and the next click sends its own direction.
    grey->Enable(true);
    test.up(right);
    CHECK(test.fired == 0);
    left_is_down = true;
    test.down(up);
    left_is_down = false;
    test.up(up);
    CHECK(test.fired == 1);
    CHECK(test.last == 0);
}

int main(int argc, char *argv[])
{
    if (CFDictionaryRef session = CGSessionCopyCurrentDictionary())
        CFRelease(session);
    else {
        std::cerr << "skipped: this login has no window service" << std::endl;
        return 77;
    }
    wxApp::SetInstance(new TestApp);
    int            no_arguments = 0;
    wxInitializer  wx(no_arguments, static_cast<char **>(nullptr));
    if (!wx.IsOk() || !wxTheApp->CallOnInit())
        return 1;
    return Catch::Session().run(argc, argv);
}
