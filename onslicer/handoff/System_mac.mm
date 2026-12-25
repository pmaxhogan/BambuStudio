// What is installed on this Mac, and how to start it.
#include "Handoff.hpp"

#include <boost/filesystem/operations.hpp>

#import <AppKit/AppKit.h>
#import <Security/Security.h>

#include <cerrno>
#include <cstring>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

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

bool run(const Command &command, std::string &error)
{
    std::vector<char *> argv{ const_cast<char *>(command.program.c_str()) };
    for (const std::string &argument : command.arguments)
        argv.push_back(const_cast<char *>(argument.c_str()));
    argv.push_back(nullptr);
    pid_t     pid    = 0;
    const int result = posix_spawn(&pid, command.program.c_str(), nullptr, nullptr, argv.data(), environ);
    if (result != 0) {
        error = std::strerror(result);
        return false;
    }
    // `open` returns as soon as the other app has taken the file.
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return true;
    error = "open failed with status " + std::to_string(status);
    return false;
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
