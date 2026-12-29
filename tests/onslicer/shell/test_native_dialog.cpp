#include <catch2/catch.hpp>

#include "onslicer/shell/NativeDialog.hpp"

using namespace Onslicer;

TEST_CASE("Without a window no dialog is open", "[dialog]") { CHECK_FALSE(is_blocked_by_dialog(nullptr)); }

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdlib>
#include <string>

#include <shobjidl.h>

namespace {

// The picker is closed as soon as its owner is blocked. When that does not happen, after this time.
const std::chrono::seconds            LONGEST{ 60 };
std::chrono::steady_clock::time_point s_end;

HWND         s_owner  = nullptr;
IFileDialog *s_picker = nullptr;
bool         s_seen   = false;
bool         s_late   = false; // LONGEST was over before the owner was blocked
bool         s_window = false; // at the end the owner had a window in front of it
int          s_ticks  = 0;

void CALLBACK on_time(HWND, UINT, UINT_PTR, DWORD)
{
    ++s_ticks;
    s_seen |= is_blocked_by_dialog(s_owner);
    if (!s_seen && std::chrono::steady_clock::now() < s_end)
        return;
    s_late   = !s_seen;
    s_window = ::GetLastActivePopup(s_owner) != s_owner;
    s_picker->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED));
}

} // namespace

// Opens a window for a moment. So it only runs on GitHub's computers, never on somebody's desktop.
TEST_CASE("The file picker of Windows blocks its owner while it is open", "[dialog][github]")
{
    const char *github = std::getenv("GITHUB_ACTIONS");
    if (github == nullptr || std::string(github) != "true") {
        WARN("Left out: this is not GitHub.");
        return;
    }
    REQUIRE(SUCCEEDED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
    s_owner = ::CreateWindowW(L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100, nullptr, nullptr, nullptr, nullptr);
    REQUIRE(s_owner != nullptr);
    CHECK_FALSE(is_blocked_by_dialog(s_owner));

    REQUIRE(SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s_picker))));
    s_end = std::chrono::steady_clock::now() + LONGEST;
    const UINT_PTR timer  = ::SetTimer(nullptr, 0, 100, on_time);
    const HRESULT  result = s_picker->Show(s_owner);
    ::KillTimer(nullptr, timer);
    CAPTURE(result, s_ticks, s_late, s_window); // late and no window: the picker may only have been slow to come up
    if (!s_seen && !s_late && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        WARN("Not checked: the file picker did not open here.");
    else
        CHECK(s_seen);
    CHECK_FALSE(is_blocked_by_dialog(s_owner));
    s_picker->Release();
    ::DestroyWindow(s_owner);
    ::CoUninitialize();
}
#endif
