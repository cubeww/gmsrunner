#include "platform/sdl_host.h"
#include "core/log.h"

#include <SDL3/SDL.h>
#include <gtk/gtk.h>

namespace gms {
namespace {

class GtkGameDialog final : public PendingDialog {
public:
    bool open(SDL_Window* owner, const DialogRequest& request) {
        if (!gtk_init_check(nullptr, nullptr)) {
            log_error("platform", "GTK could not open the display for a game dialog");
            return false;
        }
        window_ = gtk_message_dialog_new(nullptr, GTK_DIALOG_DESTROY_WITH_PARENT,
            request.kind == DialogKind::Error ? GTK_MESSAGE_ERROR : GTK_MESSAGE_OTHER,
            GTK_BUTTONS_NONE, "%s", request.prompt.c_str());
        gtk_window_set_title(GTK_WINDOW(window_), SDL_GetWindowTitle(owner));
        int first = 0;
        for (int i = 0; i < 3; ++i) {
            if (request.buttons[i].empty()) continue;
            gtk_dialog_add_button(GTK_DIALOG(window_), request.buttons[i].c_str(), i + 1);
            if (!first) first = i + 1;
        }
        gtk_dialog_set_default_response(GTK_DIALOG(window_), first);
        if (request.kind == DialogKind::Input) {
            edit_ = gtk_entry_new();
            gtk_entry_set_text(GTK_ENTRY(edit_), request.initial.c_str());
            gtk_entry_set_activates_default(GTK_ENTRY(edit_), TRUE);
            gtk_box_pack_start(GTK_BOX(gtk_message_dialog_get_message_area(GTK_MESSAGE_DIALOG(window_))),
                               edit_, FALSE, FALSE, 0);
            gtk_widget_grab_focus(edit_);
        }
        g_signal_connect(window_, "response", G_CALLBACK(on_response), this);
        g_signal_connect(window_, "delete-event", G_CALLBACK(on_close), nullptr);
        gtk_widget_show_all(window_);
        return true;
    }

    ~GtkGameDialog() override {
        if (window_) gtk_widget_destroy(window_);
    }

    DialogReply run() {
        gtk_dialog_run(GTK_DIALOG(window_));
        return reply_.value_or(DialogReply{});
    }

    std::optional<DialogReply> poll() override {
        while (!reply_ && g_main_context_iteration(nullptr, FALSE)) {}
        return reply_;
    }

private:
    static gboolean on_close(GtkWidget* window, GdkEvent*, gpointer) {
        gtk_dialog_response(GTK_DIALOG(window), GTK_RESPONSE_CANCEL);
        return TRUE;
    }
    static void on_response(GtkDialog*, int response, gpointer context) {
        auto* self = static_cast<GtkGameDialog*>(context);
        self->reply_ = DialogReply{response > 0 ? response : 0, {}};
        if (self->edit_ && response == 1) self->reply_->text = gtk_entry_get_text(GTK_ENTRY(self->edit_));
    }
    GtkWidget* window_ = nullptr;
    GtkWidget* edit_ = nullptr;
    std::optional<DialogReply> reply_;
};

} // namespace

DialogReply SdlHost::show_dialog(const DialogRequest& request) {
    GtkGameDialog dialog;
    return dialog.open(window_, request) ? dialog.run() : DialogReply{};
}

std::unique_ptr<PendingDialog> SdlHost::begin_dialog(const DialogRequest& request) {
    auto dialog = std::make_unique<GtkGameDialog>();
    if (!dialog->open(window_, request)) return nullptr;
    return dialog;
}

} // namespace gms
