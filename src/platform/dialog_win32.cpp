#include "platform/sdl_host.h"
#include "core/log.h"

#include <windows.h>
#include <SDL3/SDL.h>

namespace gms {
namespace {

std::wstring wide(const std::string& text) {
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    if (size) {
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, result.data(), size);
        result.pop_back();
    }
    return result;
}

class WindowsDialog final : public PendingDialog {
public:
    WindowsDialog(SDL_Window* window, const DialogRequest& request)
        : owner_(static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                         SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr))),
          title_(wide(SDL_GetWindowTitle(window))), request_(request) {}

    bool open() {
        if (!CreateDialogParamW(GetModuleHandleW(nullptr), L"GMS_DIALOG", owner_, procedure,
                                reinterpret_cast<LPARAM>(this))) {
            log_error("platform", "Unable to create the dialog window");
            return false;
        }
        SDL_SetWindowsMessageHook(filter_key, this);
        ShowWindow(window_, SW_SHOW);
        return true;
    }

    DialogReply run() {
        modal_ = true;
        if (DialogBoxParamW(GetModuleHandleW(nullptr), L"GMS_DIALOG", owner_, procedure,
                            reinterpret_cast<LPARAM>(this)) == -1) {
            log_error("platform", "Unable to create the modal dialog");
        }
        return std::move(reply_);
    }

    ~WindowsDialog() override {
        if (!modal_) SDL_SetWindowsMessageHook(nullptr, nullptr);
        if (window_) DestroyWindow(window_);
    }

    std::optional<DialogReply> poll() override {
        if (window_) return std::nullopt;
        return std::move(reply_);
    }

private:
    static bool SDLCALL filter_key(void* data, MSG* msg) {
        HWND window = static_cast<WindowsDialog*>(data)->window_;
        return !window || (msg->hwnd != window && !IsChild(window, msg->hwnd)) ||
               msg->message < WM_KEYFIRST || msg->message > WM_KEYLAST ||
               !IsDialogMessageW(window, msg);
    }

    static INT_PTR CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<WindowsDialog*>(GetWindowLongPtrW(window, DWLP_USER));
        if (message == WM_INITDIALOG) {
            self = reinterpret_cast<WindowsDialog*>(lparam);
            SetWindowLongPtrW(window, DWLP_USER, lparam);
            self->window_ = window;
            self->initialize();
            return FALSE; // initialize() chose the focus.
        }
        if (!self) return FALSE;
        if (message == WM_NCDESTROY) self->window_ = nullptr;
        const int command = LOWORD(wparam);
        if (message == WM_CLOSE || (message == WM_COMMAND && command == IDCANCEL)) {
            self->finish(0);
            return TRUE;
        }
        if (message == WM_COMMAND && command >= 110 && command <= 112 && HIWORD(wparam) == BN_CLICKED) {
            self->finish(command - 109);
            return TRUE;
        }
        return FALSE;
    }

    void initialize() {
        SetWindowTextW(window_, title_.c_str());
        std::wstring prompt;
        for (wchar_t ch : wide(request_.prompt)) {
            if (ch == L'\n' && (prompt.empty() || prompt.back() != L'\r')) prompt += L'\r';
            prompt += ch;
        }
        SetDlgItemTextW(window_, 100, prompt.c_str());
        const bool input = request_.kind == DialogKind::Input;
        HWND edit = GetDlgItem(window_, 101);
        ShowWindow(edit, input ? SW_SHOW : SW_HIDE);
        SetWindowTextW(edit, wide(request_.initial).c_str());
        SendMessageW(edit, EM_SETSEL, 0, -1);
        int first = 0;
        for (int i = 0; i < 3; ++i) {
            const int id = 110 + i;
            const auto& label = request_.buttons[i];
            if (label.empty()) ShowWindow(GetDlgItem(window_, id), SW_HIDE);
            else {
                SetDlgItemTextW(window_, id, wide(label).c_str());
                if (!first) first = id;
            }
        }
        SendMessageW(window_, DM_SETDEFID, first, 0);
        SetFocus(input ? edit : GetDlgItem(window_, first));
    }

    void finish(int button) {
        reply_.button = button;
        if (button == 1 && request_.kind == DialogKind::Input) {
            HWND edit = GetDlgItem(window_, 101);
            const int capacity = GetWindowTextLengthW(edit) + 1;
            std::wstring text(static_cast<std::size_t>(capacity), L'\0');
            const int len = GetWindowTextW(edit, text.data(), capacity);
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), len, nullptr, 0, nullptr, nullptr);
            reply_.text.resize(static_cast<std::size_t>(bytes));
            if (bytes) WideCharToMultiByte(CP_UTF8, 0, text.data(), len, reply_.text.data(), bytes, nullptr, nullptr);
        }
        if (modal_) EndDialog(window_, button);
        else DestroyWindow(window_);
    }

    HWND owner_;
    std::wstring title_;
    DialogRequest request_;
    HWND window_ = nullptr;
    bool modal_ = false;
    DialogReply reply_;
};

} // namespace

DialogReply SdlHost::show_dialog(const DialogRequest& request) {
    return WindowsDialog(window_, request).run();
}

std::unique_ptr<PendingDialog> SdlHost::begin_dialog(const DialogRequest& request) {
    auto dialog = std::make_unique<WindowsDialog>(window_, request);
    if (!dialog->open()) return nullptr;
    return dialog;
}

} // namespace gms
