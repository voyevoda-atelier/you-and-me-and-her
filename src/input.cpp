#include "input.h"

#include <cmath>

namespace diesel {

Input& input() {
    static Input in;
    return in;
}

void Input::key_event(int dik, bool down) {
    if (dik <= 0 || dik >= 256) return;
    Button& b = keys[dik];
    if (down && !b.raw) b.pressed = true;
    b.raw = down;
}

void Input::mouse_button(bool left, bool down) {
    Button& b = left ? mouse_l : mouse_r;
    if (down && !b.raw) b.pressed = true;
    b.raw = down;
}

void Input::mouse_motion(float x, float y, float dx, float dy) {
    mouse_x = x;
    mouse_y = y;
    raw_move_x += dx;
    raw_move_y += dy;
}

void Input::mouse_wheel(float dy) { raw_wheel += dy > 0 ? 1 : (dy < 0 ? -1 : 0); }

void Input::touch_event(long long id, float x, float y, int kind) {
    Touch* t = nullptr;
    for (Touch& c : touches)
        if (c.id == id && (c.raw || c.pressed)) t = &c;
    if (kind == 0) {
        touches.push_back(Touch{});
        t = &touches.back();
        t->id = id;
        t->raw = t->pressed = true;
        t->x = t->start_x = x;
        t->y = t->start_y = y;
        return;
    }
    if (!t) return;
    t->raw_dx += x - t->x;
    t->raw_dy += y - t->y;
    t->x = x;
    t->y = y;
    if (std::hypot(x - t->start_x, y - t->start_y) > 16.f) t->moved = true;
    if (kind == 2) t->raw = false;
}

static void step(Button& b, float ms, int down, int hold, int up, int free) {
    bool was_down = b.state == down || b.state == hold;
    if (b.pressed) {
        b.state = down;
        b.held_ms = 0;
        b.repeat_ms = 0;
    } else if (b.raw) {
        b.state = hold;
        b.held_ms += ms;
    } else {
        b.state = was_down ? up : free;
    }
    b.pressed = false;
}

void Input::begin_frame(float ms) {
    for (Button& k : keys) step(k, ms, KeyDown, KeyHold, KeyUp, KeyFree);
    step(mouse_l, ms, MouseDown, MouseHold, MouseUp, MouseFree);
    step(mouse_r, ms, MouseDown, MouseHold, MouseUp, MouseFree);
    move_x = raw_move_x;
    move_y = raw_move_y;
    raw_move_x = raw_move_y = 0;
    wheel = raw_wheel > 0 ? WheelUp : (raw_wheel < 0 ? WheelDown : WheelStatic);
    raw_wheel = 0;
    // Fingers reported up last frame are gone; the others move on one state.
    for (size_t i = 0; i < touches.size();)
        if (touches[i].state == TouchUp && !touches[i].pressed) touches.erase(touches.begin() + long(i));
        else ++i;
    for (Touch& t : touches) {
        if (t.pressed) {
            t.state = TouchDown;
            t.time_ms = 0;
        } else {
            t.state = t.raw ? TouchHold : TouchUp;
            t.time_ms += ms;
        }
        t.pressed = false;
        t.move_x = t.raw_dx;
        t.move_y = t.raw_dy;
        t.raw_dx = t.raw_dy = 0;
        float k = ms > 0 ? 1000.f / ms : 0.f;
        t.vel_x = t.move_x * k;
        t.vel_y = t.move_y * k;
    }
}

void Input::clear_touch() { touches.clear(); }

void Input::clear_mouse() {
    mouse_l = Button{};
    mouse_r = Button{};
    move_x = move_y = 0;
    wheel = WheelStatic;
}

bool Input::key_repeat(int dik, int repeat) {
    if (dik <= 0 || dik >= 256) return false;
    Button& b = keys[dik];
    if (b.state == KeyDown) return true;
    if (b.state != KeyHold || repeat <= 0) return false;
    if (b.held_ms - b.repeat_ms >= float(repeat)) {
        b.repeat_ms = b.held_ms;
        return true;
    }
    return false;
}

}  // namespace diesel
