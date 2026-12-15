#include "bind.h"

#include "script.h"

#include <map>

namespace diesel {

// Vectors, colours and rectangles come back through root globals
// SQMATH_RET_1..16, read by the framework's SQMATH_GetResult_* helpers.
SQInteger ret_floats(HSQUIRRELVM v, std::initializer_list<float> vals) {
    sq_pushroottable(v);
    int i = 1;
    for (float f : vals) {
        std::string k = "SQMATH_RET_" + std::to_string(i++);
        sq_pushstring(v, k.c_str(), -1);
        sq_pushfloat(v, f);
        sq_rawset(v, -3);
    }
    sq_pop(v, 1);
    return 0;
}

SQInteger ret_vec2(HSQUIRRELVM v, float x, float y) { return ret_floats(v, {x, y}); }
SQInteger ret_vec3(HSQUIRRELVM v, float x, float y, float z) { return ret_floats(v, {x, y, z}); }

// ---- generic members -------------------------------------------------------
//
// A member a native class does not implement yet behaves like a property:
// setFoo(a, b...) remembers its arguments, getFoo() returns the first one (0 if
// never set), isFoo() returns it as a bool (false by default), anything else
// returns null. Every distinct member is reported once.

namespace {

struct Val {
    SQObjectType t = OT_NULL;
    SQInteger i = 0;
    SQFloat f = 0;
    std::string s;
};

std::map<const void*, std::map<std::string, std::vector<Val>>>& props() {
    static std::map<const void*, std::map<std::string, std::vector<Val>>> m;
    return m;
}

Val read_val(HSQUIRRELVM v, SQInteger idx) {
    Val x;
    x.t = sq_gettype(v, idx);
    switch (x.t) {
    case OT_INTEGER: sq_getinteger(v, idx, &x.i); break;
    case OT_FLOAT: sq_getfloat(v, idx, &x.f); break;
    case OT_BOOL: { SQBool b; sq_getbool(v, idx, &b); x.i = b; break; }
    case OT_STRING: { const SQChar* s; sq_getstring(v, idx, &s); x.s = s; break; }
    default: x.t = OT_NULL;  // tables, instances...: not kept
    }
    return x;
}

void push_val(HSQUIRRELVM v, const Val& x) {
    switch (x.t) {
    case OT_INTEGER: sq_pushinteger(v, x.i); break;
    case OT_FLOAT: sq_pushfloat(v, x.f); break;
    case OT_BOOL: sq_pushbool(v, x.i != 0); break;
    case OT_STRING: sq_pushstring(v, x.s.c_str(), SQInteger(x.s.size())); break;
    default: sq_pushnull(v);
    }
}

bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

SQInteger generic_method(HSQUIRRELVM v) {
    // free variables: class name, member name (pushed last)
    std::string cls = args(v, -1), key = args(v, -2);
    SQInteger nargs = sq_gettop(v) - 3;  // without this and the 2 free variables
    ScriptHost* h = host_of(v);
    if (h) h->note_stub("call", cls + "." + key);
    HSQOBJECT self;
    sq_getstackobj(v, 1, &self);
    const void* id = self._unVal.pUserPointer;
    if (starts(key, "set") && key.size() > 3) {
        auto& vals = props()[id][key.substr(3)];
        vals.clear();
        for (SQInteger i = 0; i < nargs; ++i) vals.push_back(read_val(v, 2 + i));
        return 0;
    }
    bool is = starts(key, "is"), get = starts(key, "get");
    if (!is && !get) return 0;
    auto& m = props()[id];
    auto it = m.find(key.substr(is ? 2 : 3));
    if (it == m.end() || it->second.empty()) {
        sq_pushinteger(v, 0);
        return 1;
    }
    const Val& x = it->second[0];
    if (is) sq_pushinteger(v, x.t == OT_STRING ? !x.s.empty() : (x.i != 0 || x.f != 0));
    else push_val(v, x);
    return 1;
}

}  // namespace

// _get(key) on an instance of a native class: the member does not exist.
static SQInteger missing_member(HSQUIRRELVM v) {
    std::string cls = args(v, -1);  // free variable: class name
    std::string key = args(v, 2);
    ScriptHost* h = host_of(v);
    if (!h || !h->stubs_enabled()) return sq_throwerror(v, ("no member " + key + " in " + cls).c_str());
    sq_pushstring(v, cls.c_str(), -1);
    sq_pushstring(v, key.c_str(), -1);
    sq_newclosure(v, generic_method, 2);
    return 1;
}

void define_class(HSQUIRRELVM v, const char* name, SQFUNCTION ctor,
                  const std::vector<Method>& methods) {
    sq_pushroottable(v);
    sq_pushstring(v, name, -1);
    sq_newclass(v, SQFalse);
    auto add = [&](const char* mname, SQFUNCTION fn, bool with_name) {
        sq_pushstring(v, mname, -1);
        if (with_name) {
            sq_pushstring(v, name, -1);
            sq_newclosure(v, fn, 1);
        } else {
            sq_newclosure(v, fn, 0);
        }
        sq_setnativeclosurename(v, -1, mname);
        sq_newslot(v, -3, SQFalse);
    };
    add("constructor", ctor, false);
    for (const Method& m : methods) add(m.name, m.fn, false);
    add("_get", missing_member, true);
    sq_newslot(v, -3, SQFalse);
    sq_pop(v, 1);
}

void define_function(HSQUIRRELVM v, const char* name, SQFUNCTION fn) {
    sq_pushroottable(v);
    sq_pushstring(v, name, -1);
    sq_newclosure(v, fn, 0);
    sq_setnativeclosurename(v, -1, name);
    sq_newslot(v, -3, SQFalse);
    sq_pop(v, 1);
}

void reset_generic_props() { props().clear(); }

}  // namespace diesel
