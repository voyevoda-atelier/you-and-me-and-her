// Small helpers to expose C++ classes and functions to Squirrel 2.2.
#pragma once

#include <cstdio>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include <squirrel.h>

namespace diesel {

// ---- arguments -----------------------------------------------------------

inline int argc(HSQUIRRELVM v) { return int(sq_gettop(v)) - 1; }  // without `this`

inline float argf(HSQUIRRELVM v, SQInteger i, float def = 0.f) {
    if (sq_gettop(v) < i) return def;
    SQFloat f;
    if (SQ_SUCCEEDED(sq_getfloat(v, i, &f))) return f;
    SQBool b;
    if (SQ_SUCCEEDED(sq_getbool(v, i, &b))) return b ? 1.f : 0.f;
    return def;
}

inline int argi(HSQUIRRELVM v, SQInteger i, int def = 0) {
    if (sq_gettop(v) < i) return def;
    SQInteger n;
    if (SQ_SUCCEEDED(sq_getinteger(v, i, &n))) return int(n);
    SQBool b;
    if (SQ_SUCCEEDED(sq_getbool(v, i, &b))) return b ? 1 : 0;
    return def;
}

inline bool argb(HSQUIRRELVM v, SQInteger i, bool def = false) {
    if (sq_gettop(v) < i) return def;
    SQBool b;
    if (SQ_SUCCEEDED(sq_getbool(v, i, &b))) return b != 0;
    SQInteger n;
    if (SQ_SUCCEEDED(sq_getinteger(v, i, &n))) return n != 0;
    return def;
}

inline std::string args(HSQUIRRELVM v, SQInteger i, const char* def = "") {
    const SQChar* s = nullptr;
    if (sq_gettop(v) >= i && SQ_SUCCEEDED(sq_getstring(v, i, &s))) return s;
    return def;
}

inline bool arg_is_null(HSQUIRRELVM v, SQInteger i) {
    return sq_gettop(v) < i || sq_gettype(v, i) == OT_NULL;
}

// ---- return values -------------------------------------------------------

inline SQInteger ret(HSQUIRRELVM v, int n) { sq_pushinteger(v, n); return 1; }
inline SQInteger ret(HSQUIRRELVM v, float f) { sq_pushfloat(v, f); return 1; }
inline SQInteger ret(HSQUIRRELVM v, double f) { sq_pushfloat(v, SQFloat(f)); return 1; }
// The engine returns Windows BOOLs: integers 0/1, not Squirrel booleans
// (scripts compare them with 0).
inline SQInteger retb(HSQUIRRELVM v, bool b) { sq_pushinteger(v, b ? 1 : 0); return 1; }
// Actions (open, write, createDirectory, create...) return a status like an
// HRESULT: 0 on success, negative on failure (scripts test "== 0" or "< 0").
inline SQInteger ret_ok(HSQUIRRELVM v, bool ok) { sq_pushinteger(v, ok ? 0 : -1); return 1; }
inline SQInteger ret(HSQUIRRELVM v, const std::string& s) {
    sq_pushstring(v, s.c_str(), SQInteger(s.size()));
    return 1;
}
inline SQInteger ret_null(HSQUIRRELVM v) { sq_pushnull(v); return 1; }

// Vector results go to the root globals SQMATH_RET_1..n (no return value).
SQInteger ret_floats(HSQUIRRELVM v, std::initializer_list<float> vals);
SQInteger ret_vec2(HSQUIRRELVM v, float x, float y);
SQInteger ret_vec3(HSQUIRRELVM v, float x, float y, float z);

// ---- instances -----------------------------------------------------------

template <class T>
T* self(HSQUIRRELVM v) {
    SQUserPointer p = nullptr;
    sq_getinstanceup(v, 1, &p, nullptr);
    return static_cast<T*>(p);
}

template <class T>
SQInteger release_hook(SQUserPointer p, SQInteger) {
    delete static_cast<T*>(p);
    return 1;
}

// Native constructor: T(HSQUIRRELVM) reads its own arguments.
template <class T>
SQInteger construct(HSQUIRRELVM v) {
    T* obj = new T(v);
    sq_setinstanceup(v, 1, obj);
    sq_setreleasehook(v, 1, release_hook<T>);
    return 0;
}

struct Method {
    const char* name;
    SQFUNCTION fn;
};

// Defines root.<name> as a class with a native constructor and methods.
// Unknown members are reported (and faked) when stubs are enabled.
void define_class(HSQUIRRELVM v, const char* name, SQFUNCTION ctor,
                  const std::vector<Method>& methods);

template <class T>
void define_class(HSQUIRRELVM v, const char* name, const std::vector<Method>& methods) {
    define_class(v, name, construct<T>, methods);
}

void define_function(HSQUIRRELVM v, const char* name, SQFUNCTION fn);

}  // namespace diesel
