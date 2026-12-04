#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>

namespace gms {

enum class DialogKind { Message, Question, Choice, Input, Error };

struct DialogRequest {
    DialogKind kind = DialogKind::Message;
    std::string prompt;
    std::string initial;
    std::array<std::string, 3> buttons{"OK", "", ""};
};

struct DialogReply {
    int button = 0; // Original one-based button slot, or zero on close.
    std::string text;
};

class PendingDialog {
public:
    virtual ~PendingDialog() = default;
    virtual std::optional<DialogReply> poll() = 0;
};

} // namespace gms
