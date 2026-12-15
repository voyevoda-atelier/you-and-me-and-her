// Interpolation curves ("tempo") and the 1-D action of the Diesel engine.
//
// Curves read from the original executable (table of 61 functions):
//   0 Linear, 1/3/5 Axl1-3 = t^2, t^4, t^8 (ease in),
//   2/4/6 Dxl1-3 = mirrored (ease out), 7..12 AxlDxl / DxlAxl 1-3 = the
//   same curves on each half of the time, meeting at the middle value;
//   13..24 back, 25..36 elastic, 37..48 bounce, 49..60 sine, in the same
//   in / out / in-out / out-in order (see action.cpp).
#pragma once

namespace diesel {

// Value at `timer` of a move from `src` to `dst` lasting `time`.
float tempo_value(int tempo, float src, float dst, float time, float timer);
bool tempo_known(int tempo);

struct Action1D {
    float time = 0;      // action time
    float timer = 0;     // elapsed
    float src = 0, dst = 0;
    float now = 0;       // power * value
    float now_np = 0;    // value without power
    int tempo = 0;
    bool active = false;
    float power = 1;
    float time_scale = 1;

    void recompute();
    void set(float s, float d, float t, int tp);
    void set_timer(float t);
    void update(float dt);  // advances by dt (ms) when active

    Action1D();   // registers itself: the engine advances every action each frame
    ~Action1D();
    Action1D(const Action1D&) = delete;
    Action1D& operator=(const Action1D&) = delete;
};

// Advances all live actions by `ms` milliseconds.
void update_actions(float ms);

}  // namespace diesel
