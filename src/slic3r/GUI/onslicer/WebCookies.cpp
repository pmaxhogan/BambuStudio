// Windows and Linux. macOS: WebCookies.mm
#include "WebCookies.hpp"

#include <wx/webview.h>

#if defined(__WIN32__) && wxUSE_WEBVIEW_EDGE

#include <WebView2.h>
#include <wrl.h>

#include <boost/nowide/convert.hpp>

#include <utility>

#include "onslicer/process/Guard.hpp"

namespace Slic3r { namespace GUI { namespace Onslicer {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Slic3r::Onslicer::guarded;

static ComPtr<ICoreWebView2CookieManager> cookie_manager(wxWebView *view)
{
    ComPtr<ICoreWebView2CookieManager> manager;
    ComPtr<ICoreWebView2_2>            view_2;
    auto *backend = view == nullptr ? nullptr : static_cast<ICoreWebView2 *>(view->GetNativeBackend());
    if (backend != nullptr && SUCCEEDED(backend->QueryInterface(IID_PPV_ARGS(&view_2))) && view_2)
        view_2->get_CookieManager(&manager);
    return manager;
}

static void for_site(wxWebView *view, const std::string &domain, std::function<void(ICoreWebView2CookieManager *, ICoreWebView2CookieList *)> done, std::function<void()> failed)
{
    ComPtr<ICoreWebView2CookieManager> manager = cookie_manager(view);
    if (!manager || FAILED(manager->GetCookies(boost::nowide::widen("https://cad." + domain + "/").c_str(),
                                               Callback<ICoreWebView2GetCookiesCompletedHandler>([manager, done, failed](HRESULT result, ICoreWebView2CookieList *list) -> HRESULT {
                                                   guarded("the cookie of the check", [&] { done(manager.Get(), SUCCEEDED(result) ? list : nullptr); }, [&](const std::string &) { failed(); });
                                                   return S_OK;
                                               }).Get())))
        done(nullptr, nullptr);
}

static std::string take(LPWSTR text)
{
    const std::string out = text == nullptr ? std::string() : boost::nowide::narrow(text);
    CoTaskMemFree(text);
    return out;
}

// Calls action for each cookie with this name, until it returns false.
static void each(ICoreWebView2CookieList *list, const std::string &name, const std::function<bool(ICoreWebView2Cookie *)> &action)
{
    UINT count = 0;
    if (list != nullptr)
        list->get_Count(&count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<ICoreWebView2Cookie> cookie;
        LPWSTR                      text = nullptr;
        if (SUCCEEDED(list->GetValueAtIndex(i, &cookie)) && cookie && SUCCEEDED(cookie->get_Name(&text)) && take(text) == name && !action(cookie.Get()))
            return;
    }
}

void read_cookie(wxWebView *view, const std::string &name, const std::string &domain, std::function<void(const std::string &)> done, std::function<void()> failed)
{
    for_site(view, domain, [name, done](ICoreWebView2CookieManager *, ICoreWebView2CookieList *list) {
        std::string value;
        each(list, name, [&value](ICoreWebView2Cookie *cookie) {
            LPWSTR text = nullptr;
            if (SUCCEEDED(cookie->get_Value(&text)))
                value = take(text);
            return value.empty();
        });
        done(value);
    }, std::move(failed));
}

void delete_cookie(wxWebView *view, const std::string &name, const std::string &domain, std::function<void()> done)
{
    for_site(view, domain, [name, done](ICoreWebView2CookieManager *manager, ICoreWebView2CookieList *list) {
        guarded("deleting the cookie of the check", [&] {
            each(list, name, [manager](ICoreWebView2Cookie *cookie) {
                manager->DeleteCookie(cookie);
                return true;
            });
        });
        done(); // also when that failed: whoever waits goes on
    }, [] {});
}

}}} // namespace Slic3r::GUI::Onslicer

#else

namespace Slic3r { namespace GUI { namespace Onslicer {

void read_cookie(wxWebView *, const std::string &, const std::string &, std::function<void(const std::string &)> done, std::function<void()>) { done({}); }
void delete_cookie(wxWebView *, const std::string &, const std::string &, std::function<void()> done) { done(); }

}}} // namespace Slic3r::GUI::Onslicer

#endif
