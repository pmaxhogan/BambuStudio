#include "TestPicker.hpp"

#include "onslicer/process/Guard.hpp"

#import <AppKit/AppKit.h>

namespace Slic3r { namespace GUI { namespace Onslicer {

void cancel_file_picker_after(int seconds, std::function<void(bool)> done)
{
    NSTimer *timer = [NSTimer timerWithTimeInterval:seconds repeats:NO block:^(NSTimer *) {
        NSWindow  *window = NSApp.modalWindow;
        const bool picker = [window isKindOfClass:NSSavePanel.class]; // also the class above the panel for opening
        Slic3r::Onslicer::guarded("a line of the test about the file picker", [&] { done(picker); });
        if (picker)
            [static_cast<NSSavePanel *>(window) cancel:nil];
    }];
    [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes]; // it also runs while the picker is open
}

}}} // namespace Slic3r::GUI::Onslicer
