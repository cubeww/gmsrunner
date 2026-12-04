#include "platform/sdl_host.h"

#include <SDL3/SDL.h>
#import <AppKit/AppKit.h>

namespace gms {
namespace {

class CocoaDialog final : public PendingDialog {
public:
    CocoaDialog(SDL_Window* window, const DialogRequest& request) {
        alert_ = [[NSAlert alloc] init];
        alert_.messageText = [NSString stringWithUTF8String:SDL_GetWindowTitle(window)];
        alert_.informativeText = [NSString stringWithUTF8String:request.prompt.c_str()];
        if (request.kind == DialogKind::Error) alert_.alertStyle = NSAlertStyleCritical;
        for (int i = 0; i < 3; ++i) {
            if (request.buttons[i].empty()) continue;
            slots_[count_++] = i + 1;
            [alert_ addButtonWithTitle:[NSString stringWithUTF8String:request.buttons[i].c_str()]];
        }
        if (request.kind == DialogKind::Input) {
            edit_ = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 300, 24)];
            edit_.stringValue = [NSString stringWithUTF8String:request.initial.c_str()];
            alert_.accessoryView = edit_;
            alert_.window.initialFirstResponder = edit_;
        }
        owner_ = (NSWindow*)SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                   SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    }

    ~CocoaDialog() override {
        if (owner_ && alert_.window.sheetParent) [owner_ endSheet:alert_.window];
        [edit_ release];
        [alert_ release];
    }

    DialogReply run() { return reply([alert_ runModal]); }

    void begin() {
        auto response = response_;
        [alert_ beginSheetModalForWindow:owner_ completionHandler:^(NSModalResponse code) {
            *response = code;
        }];
    }

    std::optional<DialogReply> poll() override {
        if (!*response_) return std::nullopt;
        return reply(**response_);
    }

private:
    DialogReply reply(NSModalResponse code) const {
        const NSInteger index = code - NSAlertFirstButtonReturn;
        if (index < 0 || index >= count_) return {};
        const int button = slots_[static_cast<std::size_t>(index)];
        return {button, button == 1 && edit_ ? edit_.stringValue.UTF8String : ""};
    }
    NSWindow* owner_ = nil;
    NSAlert* alert_ = nil;
    NSTextField* edit_ = nil;
    std::array<int, 3> slots_{};
    int count_ = 0;
    std::shared_ptr<std::optional<NSModalResponse>> response_ = std::make_shared<std::optional<NSModalResponse>>();
};

} // namespace

DialogReply SdlHost::show_dialog(const DialogRequest& request) {
    return CocoaDialog(window_, request).run();
}

std::unique_ptr<PendingDialog> SdlHost::begin_dialog(const DialogRequest& request) {
    auto dialog = std::make_unique<CocoaDialog>(window_, request);
    dialog->begin();
    return dialog;
}

} // namespace gms
