#include <catch2/catch.hpp>

#include "onslicer/shell/NativeDialog.hpp"

using namespace Onslicer;

TEST_CASE("Without a window no dialog is open", "[dialog]") { CHECK_FALSE(is_blocked_by_dialog(nullptr)); }

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdlib>
#include <string>

#include <shobjidl.h>

namespace {

HWND         s_owner  = nullptr;
IFileDialog *s_picker = nullptr;
bool         s_seen   = false;
int          s_ticks  = 0;

void CALLBACK on_time(HWND, UINT, UINT_PTR, DWORD)
{
    s_seen |= is_blocked_by_dialog(s_owner);
    if (s_seen || ++s_ticks > 100)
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
    const UINT_PTR timer  = ::SetTimer(nullptr, 0, 100, on_time);
    const HRESULT  result = s_picker->Show(s_owner);
    ::KillTimer(nullptr, timer);
    CAPTURE(result, s_ticks);
    if (!s_seen && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
        WARN("Not checked: the file picker did not open here.");
    else
        CHECK(s_seen);
    CHECK_FALSE(is_blocked_by_dialog(s_owner));
    s_picker->Release();
    ::DestroyWindow(s_owner);
    ::CoUninitialize();
}
#endif
