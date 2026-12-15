#include "touch_mouse.h"

#include <cmath>

#include "input.h"

namespace diesel {

void TouchMouse::down(long long id, float x, float y) {
    ++fingers_;
    if (fingers_ == 1) {
        primary_ = id;
        mode_ = Pending;
        sx_ = x;
        sy_ = y;
        held_ = 0;
        in_.mouse_motion(x, y, 0, 0);
    } else if (mode_ == Pending) {
        mode_ = Consumed;  // two fingers: the menu
        right_click();
    }
}

void TouchMouse::cancel(long long id) {
    if (fingers_ > 0) --fingers_;
    if (id == primary_) {
        if (mode_ == Dragging) in_.mouse_button(true, false);
        primary_ = -1;
        mode_ = fingers_ > 0 ? Consumed : Idle;
    }
    if (fingers_ == 0) mode_ = Idle;
}

void TouchMouse::move(long long id, float x, float y) {
    if (id != primary_ || mode_ == Idle || mode_ == Consumed) return;
    float dx = x - in_.mouse_x, dy = y - in_.mouse_y;
    if (mode_ == Pending && std::hypot(x - sx_, y - sy_) > drag_px) {
        mode_ = Dragging;  // press where the finger went down, then follow it
        if (left_clicks) in_.mouse_button(true, true);
    }
    in_.mouse_motion(x, y, dx, dy);
}

void TouchMouse::up(long long id, float x, float y) {
    if (fingers_ > 0) --fingers_;
    if (id == primary_) {
        if (mode_ == Pending && left_clicks) {
            // Down and up in the same frame still give one Down then one Up state.
            in_.mouse_motion(x, y, 0, 0);
            in_.mouse_button(true, true);
            in_.mouse_button(true, false);
        } else if (mode_ == Dragging && left_clicks) {
            in_.mouse_motion(x, y, 0, 0);
            in_.mouse_button(true, false);
        }
        primary_ = -1;
        mode_ = fingers_ > 0 ? Consumed : Idle;
    }
    if (fingers_ == 0) mode_ = Idle;
}

void TouchMouse::update(float ms) {
    if (mode_ == Pending) {
        held_ += ms;
        if (held_ >= long_press_ms) {
            mode_ = Consumed;
            right_click();
        }
    }
    if (right_up_in_ > 0 && --right_up_in_ == 0) in_.mouse_button(false, false);
}

void TouchMouse::right_click() {
    in_.mouse_button(false, true);
    right_up_in_ = 3;
}

}  // namespace diesel
