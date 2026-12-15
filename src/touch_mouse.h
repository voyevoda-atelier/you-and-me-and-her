// Touch screen -> mouse, until the scripts' own touch handling is checked:
// a tap is a left click (sent when the finger lifts), a drag holds the left
// button, a long press or a second finger is a right click (the game's menu).
#pragma once

namespace diesel {

struct Input;

class TouchMouse {
public:
    explicit TouchMouse(Input& in) : in_(in) {}
    void down(long long id, float x, float y);
    void move(long long id, float x, float y);
    void up(long long id, float x, float y);
    void update(float ms);  // once per frame, before Input::begin_frame
    void cancel(long long id);  // the system took the finger: no click
    void right_click();     // also the Back key

    bool left_clicks = true;  // false: taps are left to SQApp.getTouch*
    float long_press_ms = 600;
    float drag_px = 16;  // game pixels

private:
    Input& in_;
    int fingers_ = 0;
    long long primary_ = -1;
    enum { Idle, Pending, Dragging, Consumed } mode_ = Idle;
    float sx_ = 0, sy_ = 0, held_ = 0;
    int right_up_in_ = -1;  // frames before releasing a synthetic right click
};

}  // namespace diesel
