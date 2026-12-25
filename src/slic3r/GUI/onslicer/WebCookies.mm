#include "WebCookies.hpp"

#import <WebKit/WebKit.h>

namespace Slic3r { namespace GUI { namespace Onslicer {

static bool matches(NSHTTPCookie *cookie, const std::string &name, const std::string &domain)
{
    const std::string host = "." + std::string(cookie.domain.lowercaseString.UTF8String);
    const std::string tail = "." + domain;
    return name == cookie.name.UTF8String && host.size() >= tail.size() && host.compare(host.size() - tail.size(), tail.size(), tail) == 0;
}

// Every web view of the app uses the default store, so the view itself is not needed here.
void read_cookie(wxWebView *, const std::string &name, const std::string &domain, std::function<void(const std::string &)> done)
{
    const std::string wanted_name = name, wanted_domain = domain; // the block outlives the parameters
    [[WKWebsiteDataStore defaultDataStore].httpCookieStore getAllCookies:^(NSArray<NSHTTPCookie *> *cookies) {
        for (NSHTTPCookie *cookie in cookies)
            if (matches(cookie, wanted_name, wanted_domain)) {
                done(cookie.value.UTF8String);
                return;
            }
        done({});
    }];
}

void delete_cookie(wxWebView *, const std::string &name, const std::string &domain, std::function<void()> done)
{
    const std::string  wanted_name = name, wanted_domain = domain;
    WKHTTPCookieStore *store = [WKWebsiteDataStore defaultDataStore].httpCookieStore;
    [store getAllCookies:^(NSArray<NSHTTPCookie *> *cookies) {
        dispatch_group_t group = dispatch_group_create();
        for (NSHTTPCookie *cookie in cookies)
            if (matches(cookie, wanted_name, wanted_domain)) {
                dispatch_group_enter(group);
                [store deleteCookie:cookie completionHandler:^{ dispatch_group_leave(group); }];
            }
        dispatch_group_notify(group, dispatch_get_main_queue(), ^{ done(); });
        dispatch_release(group); // this file is compiled without ARC, like the other .mm files
    }];
}

}}} // namespace Slic3r::GUI::Onslicer
