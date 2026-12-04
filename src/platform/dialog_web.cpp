#include "platform/sdl_host.h"

#include <SDL3/SDL.h>
#include <emscripten.h>
#include <cstdlib>

namespace gms {
namespace {

// Native browser prompts can return directly to a synchronous GML call.
EM_JS(char*, prompt_text, (const char* message, const char* initial), {
    const value = window.prompt(UTF8ToString(message), UTF8ToString(initial));
    if (value === null) return 0;
    const size = lengthBytesUTF8(value) + 1;
    const ptr = _malloc(size);
    stringToUTF8(value, ptr, size);
    return ptr;
});

EM_JS(void, open_dialog, (const char* caption, const char* message, const char* initial,
                          int input, const char* first, const char* second, const char* third), {
    const dialog = document.createElement('dialog');
    const title = document.createElement('strong');
    title.textContent = UTF8ToString(caption);
    const prompt = document.createElement('p');
    prompt.style.whiteSpace = 'pre-wrap';
    prompt.textContent = UTF8ToString(message);
    dialog.append(title, prompt);
    const edit = document.createElement('input');
    if (input) {
        edit.value = UTF8ToString(initial);
        dialog.append(edit);
    }
    const buttons = document.createElement('div');
    dialog.append(buttons);
    const state = {dialog, edit, button: -1};
    const finish = (button) => {
        state.button = button;
        dialog.close();
    };
    [first, second, third].forEach((ptr, i) => {
        const label = UTF8ToString(ptr);
        if (!label) return;
        const button = document.createElement('button');
        button.textContent = label;
        button.onclick = () => finish(i + 1);
        buttons.append(button);
    });
    dialog.oncancel = (event) => { event.preventDefault(); finish(0); };
    dialog.onkeydown = (event) => {
        event.stopPropagation();
        if (input && event.key === 'Enter' && !event.isComposing && event.target === edit) {
            event.preventDefault();
            finish(1);
        }
    };
    dialog.onkeyup = (event) => event.stopPropagation();
    Module['gmlDialog'] = state;
    document.body.append(dialog);
    dialog.showModal();
    if (input) { edit.focus(); edit.select(); }
});

class WebDialog final : public PendingDialog {
public:
    ~WebDialog() override {
        EM_ASM({ Module['gmlDialog'].dialog.remove(); delete Module['gmlDialog']; });
    }
    std::optional<DialogReply> poll() override {
        const int button = EM_ASM_INT({ return Module['gmlDialog'].button; });
        if (button < 0) return std::nullopt;
        DialogReply reply{button, {}};
        if (button == 1) {
            char* text = reinterpret_cast<char*>(EM_ASM_PTR({
                const value = Module['gmlDialog'].edit.value;
                const size = lengthBytesUTF8(value) + 1;
                const ptr = _malloc(size);
                stringToUTF8(value, ptr, size);
                return ptr;
            }));
            reply.text = text;
            std::free(text);
        }
        return reply;
    }
};

} // namespace

DialogReply SdlHost::show_dialog(const DialogRequest& request) {
    if (request.kind == DialogKind::Input) {
        char* text = prompt_text(request.prompt.c_str(), request.initial.c_str());
        if (!text) return {};
        DialogReply reply{1, text};
        std::free(text);
        return reply;
    }
    if (request.kind == DialogKind::Question) {
        return {EM_ASM_INT({ return window.confirm(UTF8ToString($0)) ? 1 : 2; }, request.prompt.c_str()), {}};
    }
    if (request.kind == DialogKind::Choice) {
        std::string prompt = request.prompt;
        int first = 0;
        for (int i = 0; i < 3; ++i) {
            if (request.buttons[i].empty()) continue;
            if (!first) first = i + 1;
            prompt += "\n" + std::to_string(i + 1) + ". " + request.buttons[i];
        }
        char* text = prompt_text(prompt.c_str(), std::to_string(first).c_str());
        const int n = text && text[0] >= '1' && text[0] <= '3' && !text[1] ? text[0] - '0' : 0;
        std::free(text);
        return {n && !request.buttons[n - 1].empty() ? n : 0, {}};
    }
    EM_ASM({ window.alert(UTF8ToString($0)); }, request.prompt.c_str());
    return {1, {}};
}

std::unique_ptr<PendingDialog> SdlHost::begin_dialog(const DialogRequest& request) {
    open_dialog(SDL_GetWindowTitle(window_), request.prompt.c_str(), request.initial.c_str(),
                request.kind == DialogKind::Input, request.buttons[0].c_str(),
                request.buttons[1].c_str(), request.buttons[2].c_str());
    return std::make_unique<WebDialog>();
}

} // namespace gms
