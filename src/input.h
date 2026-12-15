// Keyboard and mouse state as the Diesel scripts read it.
//
// The platform layer reports raw events; begin_frame() turns them into the
// engine's per-frame states (KEY_INPUT_STATE_*, MOUSE_INPUT_STATE_*). Keys use
// DirectInput scan codes (KEY_CODE_* in constantvalue.nut).
#pragma once

#include <vector>

namespace diesel {

enum KeyState { KeyFree = 0, KeyDown = 1, KeyHold = 2, KeyUp = 3 };
enum MouseState { MouseFree = 0, MouseUp = 1, MouseDown = 2, MouseHold = 3 };
enum WheelState { WheelStatic = 4, WheelDown = 5, WheelUp = 6 };

struct Button {
    bool raw = false;      // physically down now
    bool pressed = false;  // went down since the last frame
    int state = 0;         // state reported this frame
    float held_ms = 0;     // time spent down
    float repeat_ms = 0;   // last auto-repeat
};

enum TouchState { TouchFree = 0, TouchDown = 1, TouchHold = 2, TouchUp = 3 };

// One finger as SQApp.getTouch* reports it (game pixels, ms).
struct Touch {
    long long id = 0;
    bool raw = false, pressed = false;
    int state = TouchFree;
    float x = 0, y = 0, start_x = 0, start_y = 0;
    float raw_dx = 0, raw_dy = 0, move_x = 0, move_y = 0;
    float vel_x = 0, vel_y = 0;  // pixels per second
    float time_ms = 0;           // since it went down
    bool moved = false;          // went past the drag threshold
};

struct Input {
    Button keys[256];
    Button mouse_l, mouse_r;
    float mouse_x = 0, mouse_y = 0;  // game pixels (1024x576)
    float move_x = 0, move_y = 0;    // since the last frame
    float raw_move_x = 0, raw_move_y = 0;
    int wheel = WheelStatic, raw_wheel = 0;
    std::vector<Touch> touches;     // in order of arrival, until reported up
    bool report_touch = false;      // SQApp.getTouch* see the fingers (else touch only drives the mouse)
    int cursor = 1;  // SQApp.setCursor: CURSOR_TYPE_ARROW 1, CURSOR_TYPE_HAND 7 (shown by the platform layer)

    void key_event(int dik, bool down);
    void mouse_button(bool left, bool down);
    void mouse_motion(float x, float y, float dx, float dy);
    void mouse_wheel(float dy);
    void touch_event(long long id, float x, float y, int kind);  // kind 0 down, 1 move, 2 up
    void begin_frame(float frame_ms);
    void clear_mouse();
    void clear_touch();
    int touch_count() const { return report_touch ? int(touches.size()) : 0; }
    const Touch* touch(int i) const { return i >= 0 && i < touch_count() ? &touches[size_t(i)] : nullptr; }
    // isKeyDown(code, repeat): true when pressed, then every `repeat` ms while held.
    bool key_repeat(int dik, int repeat_ms);
};

Input& input();

}  // namespace diesel
