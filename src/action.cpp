#include "action.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_set>

namespace diesel {

namespace {

float pw(float t, int n) {  // t^(2^n)
    for (int i = 0; i < n; ++i) t *= t;
    return t;
}

std::unordered_set<Action1D*>& registry() {
    static std::unordered_set<Action1D*> r;
    return r;
}

// Tempos 13..60: four families of 12 curves, each family made of three "in"
// curves (strength k = 1..3) and their out / in-out / out-in forms, in the
// same order as tempos 1..12. Formulas and constants read from the original
// executable (they are the usual "back", "elastic", "bounce" and "sine"
// easing curves, with the engine's own exponents).
float bounce_out(float x) {  // the usual bounce, 7.5625 and steps of 1/2.75
    if (x < 1 / 2.75f) return 7.5625f * x * x;
    if (x < 2 / 2.75f) { x -= 1.5f / 2.75f; return 7.5625f * x * x + 0.75f; }
    if (x < 2.5f / 2.75f) { x -= 2.25f / 2.75f; return 7.5625f * x * x + 0.9375f; }
    x -= 2.625f / 2.75f;
    return 7.5625f * x * x + 0.984375f;
}

float family_in(int family, int k, float t) {  // 0 at t = 0, 1 at t = 1
    switch (family) {
    case 0: {  // back: t^k ((s + 1) t - s), overshoots below 0
        static const float s[3] = {0.8633249f, 1.7015402f, 2.5544622f};
        float p = k == 1 ? t : k == 2 ? t * t : t * t * t;
        return p * ((s[k - 1] + 1) * t - s[k - 1]);
    }
    case 1: {  // elastic, on x = t^(2^k) - 1
        float x = pw(t, k) - 1;
        return -std::pow(2.f, 10 * x) * std::sin((x - 0.075f) * 20.943951f);
    }
    case 2:  // bounce, on (1 - t)^(2^(k-1))
        return 1 - bounce_out(pw(1 - t, k - 1));
    default: {  // sine: 1 - cos(pi t / 2), then sin^4 and sin^8
        if (k == 1) return 1 - std::cos(t * 1.5707964f);
        float v = std::sin(t * 1.5707964f);
        return pw(v, k);
    }
    }
}

float extended_tempo(int tempo, float t) {
    int family = (tempo - 13) / 12, r = (tempo - 13) % 12;
    int k = r < 6 ? r / 2 + 1 : (r - 6) / 2 + 1;
    auto in = [&](float x) { return family_in(family, k, x); };
    if (r < 6) return r % 2 == 0 ? in(t) : 1 - in(1 - t);
    if (r % 2 == 0) return t < 0.5f ? in(2 * t) / 2 : 1 - in(2 - 2 * t) / 2;  // in, then out
    return t < 0.5f ? (1 - in(1 - 2 * t)) / 2 : 0.5f + in(2 * t - 1) / 2;    // out, then in
}

}  // namespace

Action1D::Action1D() { registry().insert(this); }
Action1D::~Action1D() { registry().erase(this); }

void update_actions(float ms) {
    for (Action1D* a : registry()) a->update(ms);
}

bool tempo_known(int tempo) { return tempo >= 0 && tempo <= 60; }

float tempo_value(int tempo, float src, float dst, float time, float timer) {
    if (time <= 0) return dst;
    float t = timer / time;
    switch (tempo) {
    case 0: return src + (dst - src) * t;
    case 1: case 3: case 5: {  // Axl1..3
        int n = (tempo + 1) / 2;
        return src + (dst - src) * pw(t, n);
    }
    case 2: case 4: case 6: {  // Dxl1..3
        int n = tempo / 2;
        float u = (time - timer) / time;
        return dst + (src - dst) * pw(u, n);
    }
    case 7: case 9: case 11: {  // AxlDxl1..3: in to the middle, then out
        int n = (tempo - 5) / 2;
        float mid = (src + dst) * 0.5f, half = time * 0.5f;
        if (timer < half) return src + (mid - src) * pw(timer / half, n);
        float u = (time - timer) / half;
        return dst + (mid - dst) * pw(u, n);
    }
    case 8: case 10: case 12: {  // DxlAxl1..3: out to the middle, then in
        int n = (tempo - 6) / 2;
        float mid = (src + dst) * 0.5f, half = time * 0.5f;
        if (timer < half) return mid + (src - mid) * pw((half - timer) / half, n);
        return mid + (dst - mid) * pw((timer - half) / half, n);
    }
    default: {
        if (tempo >= 13 && tempo <= 60) return src + (dst - src) * extended_tempo(tempo, t);
        static bool warned[64];
        if (tempo >= 0 && tempo < 64 && !warned[tempo]) {
            warned[tempo] = true;
            fprintf(stderr, "[action] tempo %d not decoded yet, using Linear\n", tempo);
        }
        return src + (dst - src) * t;
    }
    }
}

void Action1D::recompute() {
    now_np = tempo_value(tempo, src, dst, time, timer);
    now = now_np * power;
}

void Action1D::set(float s, float d, float t, int tp) {
    src = s;
    dst = d;
    time = std::max(t, 0.f);
    tempo = tp;
    timer = 0;
    active = time > 0;
    if (!active) timer = time;
    recompute();
}

void Action1D::set_timer(float t) {
    timer = std::clamp(t, 0.f, time);
    if (time > 0) active = true;
    recompute();
}

void Action1D::update(float dt) {
    if (!active) return;
    timer += dt * time_scale;
    if (timer >= time) {
        timer = time;
        active = false;
    }
    recompute();
}

}  // namespace diesel
