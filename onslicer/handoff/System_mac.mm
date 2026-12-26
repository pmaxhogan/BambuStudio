// What is installed on this Mac, and how to start it.
#include "Handoff.hpp"
#include "../process/Guard.hpp"
#include "../process/Process.hpp"

#include <boost/filesystem/operations.hpp>

#include <thread>

#import <AppKit/AppKit.h>
#import <Security/Security.h>

namespace Slic3r { namespace Onslicer {

namespace {

NSString *const STUDIO_BUNDLE_ID = @"com.bambulab.bambu-studio";
// The vendor's team, as `codesign -dv` shows it for the released app. A local build has the same bundle id, but
// nobody else can sign with this team.
NSString *const VENDOR_REQUIREMENT = @"anchor apple generic and certificate leaf[subject.OU] = \"T3UBR9Y3B2\" and identifier \"com.bambulab.bambu-studio\"";

// Who signed it, not whether every one of its files is intact: that takes seconds and macOS does it at launch.
bool signed_by_vendor(NSURL *app)
{
    SecStaticCodeRef code        = nullptr;
    SecRequirementRef requirement = nullptr;
    const bool ok = SecStaticCodeCreateWithPath((__bridge CFURLRef) app, kSecCSDefaultFlags, &code) == errSecSuccess &&
                    SecRequirementCreateWithString((__bridge CFStringRef) VENDOR_REQUIREMENT, kSecCSDefaultFlags, &requirement) == errSecSuccess &&
                    SecStaticCodeCheckValidity(code, kSecCSDoNotValidateResources | kSecCSDoNotValidateExecutable, requirement) == errSecSuccess;
    if (requirement) CFRelease(requirement);
    if (code) CFRelease(code);
    return ok;
}

std::vector<StudioCandidate> studio_candidates()
{
    std::vector<StudioCandidate> out;
    @autoreleasepool {
        NSArray<NSURL *> *apps = nil;
        if (@available(macOS 12.0, *)) {
            apps = [[NSWorkspace sharedWorkspace] URLsForApplicationsWithBundleIdentifier:STUDIO_BUNDLE_ID];
        } else if (NSURL *app = [[NSWorkspace sharedWorkspace] URLForApplicationWithBundleIdentifier:STUDIO_BUNDLE_ID]) {
            apps = @[ app, [NSURL fileURLWithPath:@"/Applications/BambuStudio.app"] ];
        }
        for (NSURL *app in apps)
            if (app.path.fileSystemRepresentation != nullptr)
                out.push_back({ app.path.fileSystemRepresentation, signed_by_vendor(app) });
    }
    return out;
}

std::optional<std::string> connect_app()
{
    @autoreleasepool {
        NSURL *app = [[NSWorkspace sharedWorkspace] URLForApplicationToOpenURL:[NSURL URLWithString:@"bambu-connect://import-file"]];
        if (app == nil)
            return std::nullopt;
        return std::string(app.path.fileSystemRepresentation);
    }
}

bool run(const Command &command, const LateFailure &late, std::string &error)
{
    std::vector<std::string> argv{ command.program };
    argv.insert(argv.end(), command.arguments.begin(), command.arguments.end());
    ChildProcess open;
    if (!open.start(argv, error))
        return false;
    // `open` ends when the other app has taken the file. That can take long, for example at the app's first start.
    // It runs already, so what goes wrong from here on is not a failure of the start.
    guarded("waiting for open", [&] {
        std::thread([open = std::move(open), late]() mutable {
            guarded("waiting for open", [&] {
                std::optional<int> code;
                while (!(code = open.wait(60.))) {}
                if (*code != 0 && late) late("open failed with code " + std::to_string(*code));
            });
        }).detach();
    });
    return true;
}

} // namespace

System this_computer()
{
    System system;
    system.platform = Platform::MacOS;
    @autoreleasepool {
        if (const char *path = [NSBundle mainBundle].bundlePath.fileSystemRepresentation)
            system.own_path = path;
    }
    system.studio_candidates = studio_candidates;
    system.connect_app       = connect_app;
    system.exists            = [](const std::string &path) { boost::system::error_code ec; return boost::filesystem::exists(path, ec); };
    system.run               = run;
    return system;
}

}} // namespace Slic3r::Onslicer
