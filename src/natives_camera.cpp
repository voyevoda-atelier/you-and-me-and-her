// SQCamera (CNutCamera): the camera sprites can be drawn through
// (SQSprite.setCamera, natives_sprite.cpp), and the few members of SQScene (the
// 3-D scene: lights, fog, tone mapping) that the 2-D scenes call.
//
// Natives of the original read in totono_Steam.exe (registration around
// 0x4fc5xx): create 0x4fd670 (fov in degrees, aspect, near, far), createOrtho
// 0x4fd6f0, lookAt 0x4fd760, move3D 0x4fd7b0 (an Action3D, tempo >= 61 read as
// 0), rotate 0x4fd900, getMove 0x4fda70, getRotate 0x4fdab0, getFov 0x4fdaf0,
// isMoving 0x4fdb00, isRotating 0x4fdb30, calcScreenSize 0x4fe5c0 (size seen at
// a depth: aspect h by h, h = 2 tan(fov / 2) depth). The projection is in
// sprite.cpp (world_transform). The game's scenes only place the camera
// (create, then move3D to z -1000): rotation, look-at point, shakes, Bezier
// paths and timelines of the camera are not done.
#include <algorithm>
#include <cmath>
#include <string>

#include "bind.h"
#include "natives.h"
#include "script.h"
#include "sprite.h"

namespace diesel {

namespace {

constexpr float kDegToRad = 3.14159265358979f / 180.f;

struct CameraObj {
    Camera c;
    explicit CameraObj(HSQUIRRELVM v) : c(args(v, 2)) {}
};

Camera& C(HSQUIRRELVM v) { return self<CameraObj>(v)->c; }

int camera_tempo(HSQUIRRELVM v, SQInteger i) {
    int tp = argi(v, i);
    return tp >= 61 ? 0 : tp;
}

SQInteger cam_create(HSQUIRRELVM v) {
    Camera& c = C(v);
    c.fov = argf(v, 2);
    c.aspect = argf(v, 3, 1);
    c.near_clip = argf(v, 4, 1);
    c.far_clip = argf(v, 5, 100000);
    c.ortho = false;
    c.created = true;
    return ret(v, 0);
}

SQInteger cam_createOrtho(HSQUIRRELVM v) {
    Camera& c = C(v);
    c.ortho_w = argf(v, 2);
    c.ortho_h = argf(v, 3);
    c.near_clip = argf(v, 4, 1);
    c.far_clip = argf(v, 5, 100000);
    c.ortho = true;
    c.created = true;
    host_of(v)->note_feature("camera: orthographic");
    return ret(v, 0);
}

SQInteger cam_move3D(HSQUIRRELVM v) {
    Camera& c = C(v);
    float t = argf(v, 5);
    int tp = camera_tempo(v, 6);
    c.x.set(c.x.now_np, argf(v, 2), t, tp);
    c.y.set(c.y.now_np, argf(v, 3), t, tp);
    c.z.set(c.z.now_np, argf(v, 4), t, tp);
    return 0;
}

SQInteger cam_rotate(HSQUIRRELVM v) {
    Camera& c = C(v);
    float t = argf(v, 5);
    int tp = camera_tempo(v, 6);
    c.rx.set(c.rx.now_np, argf(v, 2), t, tp);
    c.ry.set(c.ry.now_np, argf(v, 3), t, tp);
    c.rz.set(c.rz.now_np, argf(v, 4), t, tp);
    if (argf(v, 2) != 0 || argf(v, 3) != 0 || argf(v, 4) != 0)
        host_of(v)->note_feature("camera: rotation (not drawn)");
    return 0;
}

SQInteger cam_lookAt(HSQUIRRELVM v) {
    Camera& c = C(v);
    c.look_x = argf(v, 2), c.look_y = argf(v, 3), c.look_z = argf(v, 4);
    host_of(v)->note_feature("camera: look-at point (not drawn)");
    return 0;
}

SQInteger cam_setUp(HSQUIRRELVM v) {
    Camera& c = C(v);
    c.up_x = argf(v, 2), c.up_y = argf(v, 3), c.up_z = argf(v, 4);
    return 0;
}

SQInteger cam_setFixedLookAt(HSQUIRRELVM v) { C(v).fixed_look_at = argb(v, 2); return 0; }
SQInteger cam_isFixedLookAt(HSQUIRRELVM v) { return retb(v, C(v).fixed_look_at); }
SQInteger cam_getLookAt(HSQUIRRELVM v) { Camera& c = C(v); return ret_vec3(v, c.look_x, c.look_y, c.look_z); }

SQInteger cam_getMove(HSQUIRRELVM v) { Camera& c = C(v); return ret_vec3(v, c.x.now_np, c.y.now_np, c.z.now_np); }
SQInteger cam_getRotate(HSQUIRRELVM v) { Camera& c = C(v); return ret_vec3(v, c.rx.now_np, c.ry.now_np, c.rz.now_np); }
SQInteger cam_getFov(HSQUIRRELVM v) { return ret(v, C(v).fov); }
SQInteger cam_isMoving(HSQUIRRELVM v) { Camera& c = C(v); return retb(v, c.x.active || c.y.active || c.z.active); }
SQInteger cam_isRotating(HSQUIRRELVM v) { Camera& c = C(v); return retb(v, c.rx.active || c.ry.active || c.rz.active); }

SQInteger cam_calcScreenSize(HSQUIRRELVM v) {
    Camera& c = C(v);
    float h = 2.f * std::tan(c.fov * kDegToRad * 0.5f) * argf(v, 2);
    return ret_vec2(v, c.aspect * h, h);
}

SQInteger cam_setTimeScale(HSQUIRRELVM v) { C(v).set_time_scale(argf(v, 2, 1)); return 0; }

SQInteger cam_getMoveTimer(HSQUIRRELVM v) { return ret(v, std::max({C(v).x.timer, C(v).y.timer, C(v).z.timer})); }
SQInteger cam_setMoveTimer(HSQUIRRELVM v) {
    Camera& c = C(v);
    for (Action1D* a : {&c.x, &c.y, &c.z}) a->set_timer(argf(v, 2));
    return 0;
}
SQInteger cam_getRotateTimer(HSQUIRRELVM v) { return ret(v, std::max({C(v).rx.timer, C(v).ry.timer, C(v).rz.timer})); }
SQInteger cam_setRotateTimer(HSQUIRRELVM v) {
    Camera& c = C(v);
    for (Action1D* a : {&c.rx, &c.ry, &c.rz}) a->set_timer(argf(v, 2));
    return 0;
}

// The camera has no timeline here: resetting it changes nothing.
SQInteger cam_nothing(HSQUIRRELVM) { return 0; }
SQInteger cam_zero(HSQUIRRELVM v) { return ret(v, 0); }
// serialize / deserialize(file_nut_name): the scripts rebuild the camera on load
// (create, then the last move3D), so nothing is written; true for the scripts.
SQInteger cam_true(HSQUIRRELVM v) { return retb(v, true); }

// SQScene: only its action timers (read when a scene is set up) and time
// scales are kept; the 3-D effects themselves are not drawn.
struct SceneObj {
    float effect_scale = 1, light_scale = 1;
    explicit SceneObj(HSQUIRRELVM) {}
};

SQInteger scn_setEffectTimeScale(HSQUIRRELVM v) { self<SceneObj>(v)->effect_scale = argf(v, 2, 1); return 0; }
SQInteger scn_setLightTimeScale(HSQUIRRELVM v) { self<SceneObj>(v)->light_scale = argf(v, 2, 1); return 0; }

}  // namespace

void register_camera_natives(ScriptHost&, HSQUIRRELVM v) {
    define_class<CameraObj>(v, "SQCamera", {
        {"create", cam_create},
        {"createOrtho", cam_createOrtho},
        {"move3D", cam_move3D},
        {"rotate", cam_rotate},
        {"lookAt", cam_lookAt},
        {"setUp", cam_setUp},
        {"setFixedLookAt", cam_setFixedLookAt},
        {"isFixedLookAt", cam_isFixedLookAt},
        {"getLookAt", cam_getLookAt},
        {"getMove", cam_getMove},
        {"getPosition", cam_getMove},
        {"getRotate", cam_getRotate},
        {"getFov", cam_getFov},
        {"isMoving", cam_isMoving},
        {"isRotating", cam_isRotating},
        {"calcScreenSize", cam_calcScreenSize},
        {"setTimeScale", cam_setTimeScale},
        {"getMoveTimer", cam_getMoveTimer},
        {"setMoveTimer", cam_setMoveTimer},
        {"getRotateTimer", cam_getRotateTimer},
        {"setRotateTimer", cam_setRotateTimer},
        {"resetTimeline", cam_nothing},
        {"getTimelineTimer", cam_zero},
        {"getBezierTimer", cam_zero},
        {"getShakeTimer", cam_zero},
        {"serialize", cam_true},
        {"deserialize", cam_true},
    });

    std::vector<Method> scene = {
        {"setEffectTimeScale", scn_setEffectTimeScale},
        {"setLightTimeScale", scn_setLightTimeScale},
    };
    for (const char* t : {"getToneMappingLightClampTimer", "getToneMappingDarkClampTimer", "getToneMappingBiasTimer",
                          "getSoftFocusBlurPowerTimer", "getSoftFocusBlendPowerTimer", "getRotateLightTimer",
                          "getRadialBlurPowerTimer", "getMoveLightLookAtTimer", "getLightColorTimer",
                          "getHDRBrightPowerTimer", "getHDRBrightPassLowLimitTimer", "getHDRBloomTimer",
                          "getFogNearTimer", "getFogFarTimer", "getFogColorTimer", "getDOFMiddleTimer",
                          "getDOFFarTimer"})
        scene.push_back({t, cam_zero});
    define_class<SceneObj>(v, "SQScene", scene);
}

}  // namespace diesel
