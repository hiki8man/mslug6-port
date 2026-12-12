#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace dream::render::ui {

// Keyboard and gamepad commands share one selection. IDs survive inserted rows,
// translated labels and reordering. Only currently usable rows enter the list.
enum class RowKind { Action, Toggle, Choice, Number, Binding, Disabled };

struct RowResult {
    bool selected = false;
    bool activate = false;
    bool clear = false;
    int delta = 0;
    explicit operator bool() const { return activate; }
};

class MenuNavigation {
public:
    void begin(bool blocked, bool changed);
    RowResult row(const char* id, const char* label, float scale, const char* value = nullptr,
                  bool bright = false, RowKind kind = RowKind::Action, bool enabled = true);
    void end();
    void select_on_open(std::size_t index);
    bool selected(const char* id) const;
    bool blocked() const { return blocked_; }

private:
    using Id = std::uint32_t;
    enum class Command { None, Confirm, Clear, Left, Right };
    Id selected_ = 0, pointed_ = 0;
    std::vector<Id> rows_, next_;
    std::size_t initial_ = 0, visible_ = 0;
    Command command_ = Command::None;
    bool blocked_ = false, reveal_ = false, pointer_moved_ = false, repeating_ = false;
    int held_key_ = 0;
    double repeat_at_ = 0;
};

}  // namespace dream::render::ui
