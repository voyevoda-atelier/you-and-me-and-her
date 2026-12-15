#include "script.h"

#include "action.h"
#include "bind.h"
#include "natives.h"

#include <cstdarg>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <algorithm>
#include <chrono>

#include <sqstdaux.h>
#include <sqstdblob.h>
#include <sqstdmath.h>
#include <sqstdstring.h>
#include <sqstdsystem.h>

namespace diesel {

namespace {

constexpr int kScreenWidth = 1024;   // system.npk: setting.ini [Init]
constexpr int kScreenHeight = 576;

void print_fn(HSQUIRRELVM, const SQChar* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stdout, fmt, ap);
    va_end(ap);
    fputc('\n', stdout);
}

void error_fn(HSQUIRRELVM, const SQChar* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

struct MemReader {
    const Bytes* data;
    size_t pos;
};

SQInteger mem_read(SQUserPointer up, SQUserPointer dst, SQInteger size) {
    auto* r = static_cast<MemReader*>(up);
    size_t n = std::min<size_t>(size_t(size), r->data->size() - r->pos);
    memcpy(dst, r->data->data() + r->pos, n);
    r->pos += n;
    return SQInteger(n);
}

std::string arg_string(HSQUIRRELVM v, SQInteger idx) {
    const SQChar* s = nullptr;
    if (SQ_FAILED(sq_getstring(v, idx, &s))) return {};
    return s;
}

void set_root(HSQUIRRELVM v, const char* name, SQFUNCTION f, SQInteger nparams = 0,
              const char* mask = nullptr) {
    sq_pushroottable(v);
    sq_pushstring(v, name, -1);
    sq_newclosure(v, f, 0);
    if (nparams) sq_setparamscheck(v, nparams, mask);
    sq_setnativeclosurename(v, -1, name);
    sq_newslot(v, -3, SQFalse);
    sq_pop(v, 1);
}

// ---- natives -------------------------------------------------------------

SQInteger n_GetScreenWidth(HSQUIRRELVM v) {
    sq_pushinteger(v, kScreenWidth);
    return 1;
}

SQInteger n_GetScreenHeight(HSQUIRRELVM v) {
    sq_pushinteger(v, kScreenHeight);
    return 1;
}

// Import(path): runs a script file once (later calls are ignored).
SQInteger n_Import(HSQUIRRELVM v) {
    ScriptHost* h = host_of(v);
    std::string path = arg_string(v, 2);
    std::string key = normalize_path(path);
    // Imported-once semantics are an assumption; IncludeFile always runs.
    // An absent file is skipped: the boot script imports lang/<language>/<scene>
    // for every scene, and the credits scene (z9999) has no translation file.
    if (!h->script_exists(path)) {
        fprintf(stdout, "[script] Import: %s absent, skipped\n", path.c_str());
        return 0;
    }
    if (!h->run_file(v, path)) return sq_throwerror(v, ("Import failed: " + path).c_str());
    (void)key;
    return 0;
}

SQInteger n_IncludeFile(HSQUIRRELVM v) {
    ScriptHost* h = host_of(v);
    std::string path = arg_string(v, 2);
    if (!h->run_file(v, path)) return sq_throwerror(v, ("IncludeFile failed: " + path).c_str());
    return 0;
}

// Defines an empty class named after a missing native class, in the root
// table, whose missing members are reported as stubs.
SQInteger n_stubctor(HSQUIRRELVM) { return 0; }

// A class the engine has but this port does not implement yet: every member
// becomes a generic method (see bind.cpp) so scripts keep running.
SQInteger n_makestubclass(HSQUIRRELVM v) {
    std::string name = arg_string(v, 2);
    define_class(v, name.c_str(), n_stubctor, {});
    sq_pushroottable(v);
    sq_pushstring(v, name.c_str(), -1);
    if (SQ_FAILED(sq_rawget(v, -2))) return sq_throwerror(v, "stub class missing");
    return 1;
}

SQInteger n_stublog(HSQUIRRELVM v) {
    if (!host_of(v)->note_stub(arg_string(v, 2), arg_string(v, 3)))
        return sq_throwerror(v, "too many stub accesses in one frame (script waits on a stub?)");
    return 0;
}

// Script-side fakes for natives that do not exist yet. Every access is
// reported to the host so the missing engine surface can be listed.
const char* kStubPrelude = R"SQ(
::__tabledefaults <- { len = 1, rawget = 1, rawset = 1, rawdelete = 1, rawin = 1,
                        weakref = 1, tostring = 1, clear = 1 };
::__empty <- {};

class __Stub {
    _p = null;
    constructor(p) { _p = p; }
    function _get(k) { ::__stublog("get", _p + "." + k); return ::__Stub(_p + "." + k); }
    function _call(t, ...) { ::__stublog("call", _p + "()"); return ::__Stub(_p + "()"); }
    function _tostring() { return "<stub " + _p + ">"; }
    function _add(o) { return 0; }
    function _sub(o) { return 0; }
    function _mul(o) { return 0; }
    function _div(o) { return 0; }
    function _cmp(o) { return 0; }
    function _unm() { return 0; }
}
::__Stub <- __Stub;

local deleg = {
    function _get(k) {
        if (k in ::__tabledefaults) return ::__empty[k];
        if (typeof k == "string" && k.len() > 2 && k.slice(0, 2) == "SQ") {
            ::__stublog("class", k);
            return ::__makestubclass(k);
        }
        // Constant-like names (ALL_CAPS) become 0 so arithmetic keeps working.
        local up = typeof k == "string" && k.toupper() == k;
        ::__stublog(up ? "const" : "global", k);
        return up ? 0 : ::__Stub(k);
    }
};
return deleg;
)SQ";

// Small engine classes that are plain data on the script side.
// Vector3D: the framework fills x and y (shake amplitudes...) and passes it to
// the natives, which read the members.
const char* kEnginePrelude = R"SQ(
class Vector3D {
    x = 0.0
    y = 0.0
    z = 0.0
}
::Vector3D <- Vector3D;
)SQ";

}  // namespace

static ScriptHost* g_host = nullptr;
ScriptHost* host_of(HSQUIRRELVM) { return g_host; }

ScriptHost::ScriptHost(Vfs& vfs, ScriptOptions opt) : vfs_(vfs), opt_(opt) {
    g_host = this;
    vm_ = sq_open(1024);
    sq_setprintfunc(vm_, print_fn);
    sqstd_seterrorhandlers(vm_);
    sq_pushroottable(vm_);
    sqstd_register_mathlib(vm_);
    sqstd_register_stringlib(vm_);
    sqstd_register_bloblib(vm_);
    sqstd_register_systemlib(vm_);
    sq_pop(vm_, 1);
    register_natives();
    if (opt_.stub_missing) install_stubs();
}

ScriptHost::~ScriptHost() {
    if (vm_) {
        clear_save_state();
        if (has_close_cb_) sq_release(vm_, &close_cb_);
        sq_release(vm_, &main_thread_);
        sq_close(vm_);
    }
    g_host = nullptr;
}

void ScriptHost::register_natives() {
    set_root(vm_, "GetScreenWidth", n_GetScreenWidth);
    set_root(vm_, "GetScreenHeight", n_GetScreenHeight);
    set_root(vm_, "Import", n_Import, 2, ".s");
    set_root(vm_, "IncludeFile", n_IncludeFile, 2, ".s");
    set_root(vm_, "__stublog", n_stublog, 3, ".ss");
    set_root(vm_, "__makestubclass", n_makestubclass, 2, ".s");
    register_core_natives(*this, vm_);
    SQInteger top = sq_gettop(vm_);
    if (SQ_FAILED(sq_compilebuffer(vm_, kEnginePrelude, SQInteger(strlen(kEnginePrelude)), "engine-prelude",
                                   SQTrue))) {
        fprintf(stderr, "engine prelude does not compile\n");
    } else {
        register_script_protos(vm_, "::engine-prelude");
        sq_pushroottable(vm_);
        sq_call(vm_, 1, SQFalse, SQTrue);
    }
    sq_settop(vm_, top);
}

void ScriptHost::apply_bound() {
    for (auto& [name, fn] : bound_) set_root(vm_, name.c_str(), fn);
}

void ScriptHost::install_stubs() {
    SQInteger top = sq_gettop(vm_);
    if (SQ_FAILED(sq_compilebuffer(vm_, kStubPrelude, SQInteger(strlen(kStubPrelude)),
                                   "stub-prelude", SQTrue))) {
        fprintf(stderr, "stub prelude does not compile\n");
    } else {
        register_script_protos(vm_, "::stub-prelude");
        sq_pushroottable(vm_);
        if (SQ_SUCCEEDED(sq_call(vm_, 1, SQTrue, SQTrue))) {
            // stack: closure, delegate table -> root.setdelegate(delegate)
            sq_pushroottable(vm_);
            sq_push(vm_, -2);
            if (SQ_FAILED(sq_setdelegate(vm_, -2))) fprintf(stderr, "setdelegate failed\n");
        }
    }
    sq_settop(vm_, top);
}

void ScriptHost::set_close_callback(HSQUIRRELVM v, SQInteger idx) {
    if (has_close_cb_) sq_release(vm_, &close_cb_);
    has_close_cb_ = false;
    SQObjectType t = sq_gettype(v, idx);
    if (t != OT_CLOSURE && t != OT_NATIVECLOSURE) return;
    sq_getstackobj(v, idx, &close_cb_);
    sq_addref(vm_, &close_cb_);
    has_close_cb_ = true;
}

void ScriptHost::eval(const std::string& src) {
    SQInteger top = sq_gettop(vm_);
    sq_setcompilererrorhandler(vm_, [](HSQUIRRELVM, const SQChar* desc, const SQChar*, SQInteger line,
                                       SQInteger col) {
        fprintf(stderr, "[eval] line %d col %d: %s\n", int(line), int(col), desc);
    });
    if (SQ_FAILED(sq_compilebuffer(vm_, src.c_str(), SQInteger(src.size()), "eval", SQTrue))) {
        fprintf(stderr, "[eval] does not compile\n");
    } else {
        sq_pushroottable(vm_);
        if (SQ_FAILED(sq_call(vm_, 1, SQFalse, SQTrue))) fprintf(stderr, "[eval] failed\n");
    }
    sq_settop(vm_, top);
}

bool ScriptHost::eval_bool(const std::string& expr) {
    std::string src = "return (" + expr + ");";
    SQInteger top = sq_gettop(vm_);
    bool result = false;
    if (SQ_SUCCEEDED(sq_compilebuffer(vm_, src.c_str(), SQInteger(src.size()), "eval", SQFalse))) {
        sq_pushroottable(vm_);
        SQBool b = SQFalse;
        if (SQ_SUCCEEDED(sq_call(vm_, 1, SQTrue, SQFalse)) && SQ_SUCCEEDED(sq_getbool(vm_, -1, &b))) result = b != 0;
    }
    sq_settop(vm_, top);
    return result;
}

bool ScriptHost::request_close() {
    if (!has_close_cb_) return false;
    SQInteger top = sq_gettop(vm_);
    sq_pushobject(vm_, close_cb_);
    sq_pushroottable(vm_);
    if (SQ_FAILED(sq_call(vm_, 1, SQFalse, SQTrue))) fprintf(stderr, "[app] close callback failed\n");
    sq_settop(vm_, top);
    fprintf(stdout, "[app] close requested, passed to the game\n");
    return true;
}

std::string ScriptHost::eval_string(const std::string& expr) {
    std::string src = "local v = (" + expr + "); return v == null ? \"\" : v.tostring();";
    SQInteger top = sq_gettop(vm_);
    std::string result;
    if (SQ_SUCCEEDED(sq_compilebuffer(vm_, src.c_str(), SQInteger(src.size()), "eval", SQFalse))) {
        sq_pushroottable(vm_);
        const SQChar* str = nullptr;
        if (SQ_SUCCEEDED(sq_call(vm_, 1, SQTrue, SQFalse)) && SQ_SUCCEEDED(sq_getstring(vm_, -1, &str)) && str)
            result = str;
    }
    sq_settop(vm_, top);
    return result;
}

bool ScriptHost::note_stub(const std::string& kind, const std::string& path) {
    int& n = stub_hits_[kind + " " + path];
    if (n++ == 0 || opt_.verbose_stubs) fprintf(stdout, "[stub] %s %s\n", kind.c_str(), path.c_str());
    return ++stubs_this_frame_ < 100000;
}

void ScriptHost::report_stubs() {
    fprintf(stdout, "---- %zu distinct stub accesses ----\n", stub_hits_.size());
    for (auto& [k, n] : stub_hits_) fprintf(stdout, "%6d  %s\n", n, k.c_str());
    if (feature_hits_.empty()) return;
    fprintf(stdout, "---- effects used ----\n");
    for (auto& [k, n] : feature_hits_) fprintf(stdout, "%6d  %s\n", n, k.c_str());
}

bool ScriptHost::load(HSQUIRRELVM v, const std::string& path) {
    Bytes data;
    std::string err;
    // Scripts name files from the archive root ("media/script/...") or from
    // the script folder ("lang/en/z1111.nut").
    bool found = false;
    std::string found_path;
    for (const std::string& p : {path, "media/script/" + path, "media/" + path})
        if (vfs_.exists(p) && vfs_.read(p, data, &err)) {
            found = true;
            found_path = p;
            break;
        }
    if (!found) {
        fprintf(stderr, "[script] not found: %s\n", path.c_str());
        return false;
    }
    // Diesel wraps the standard closure stream in a 16-byte "SCRP" header.
    size_t skip = (data.size() >= 16 && memcmp(data.data(), "SCRP", 4) == 0) ? 16 : 0;
    MemReader r{&data, skip};
    if (SQ_FAILED(sq_readclosure(v, mem_read, &r))) {
        fprintf(stderr, "[script] %s: invalid bytecode\n", path.c_str());
        return false;
    }
    if (!load_constants(v, data, r.pos)) {
        fprintf(stderr, "[script] %s: bad constant table\n", path.c_str());
        return false;
    }
    register_script_protos(v, found_path);
    return true;
}

// After the closure stream, Diesel stores the file's compile-time constants
// (Squirrel `const`/`enum`): u32 count, then { u16 length (with NUL), name,
// serialized object }. Files compiled later refer to them as globals, so they
// are added to the root table when the file is loaded.
bool ScriptHost::load_constants(HSQUIRRELVM v, const Bytes& d, size_t p) {
    auto u32 = [&](size_t at) {
        return uint32_t(d[at]) | uint32_t(d[at + 1]) << 8 | uint32_t(d[at + 2]) << 16 |
               uint32_t(d[at + 3]) << 24;
    };
    if (p + 4 > d.size()) return false;
    uint32_t n = u32(p);
    p += 4;
    sq_pushroottable(v);
    for (uint32_t i = 0; i < n; ++i) {
        if (p + 2 > d.size()) return sq_pop(v, 1), false;
        size_t len = d[p] | d[p + 1] << 8;
        p += 2;
        if (len == 0 || p + len + 4 > d.size()) return sq_pop(v, 1), false;
        std::string name(reinterpret_cast<const char*>(&d[p]), len - 1);
        p += len;
        uint32_t type = u32(p);
        p += 4;
        sq_pushstring(v, name.c_str(), SQInteger(name.size()));
        switch (type) {
        case 0x05000002:  // OT_INTEGER
            sq_pushinteger(v, SQInteger(int32_t(u32(p))));
            p += 4;
            break;
        case 0x05000004: {  // OT_FLOAT
            uint32_t bits = u32(p);
            float f;
            memcpy(&f, &bits, 4);
            sq_pushfloat(v, f);
            p += 4;
            break;
        }
        case 0x08000010: {  // OT_STRING, length counts the trailing NUL
            uint32_t sl = u32(p);
            p += 4;
            if (p + sl > d.size()) return sq_pop(v, 2), false;
            size_t n2 = sl;
            while (n2 && d[p + n2 - 1] == 0) --n2;
            sq_pushstring(v, reinterpret_cast<const char*>(&d[p]), SQInteger(n2));
            p += sl;
            break;
        }
        case 0x01000001:  // OT_NULL
            sq_pushnull(v);
            break;
        default:
            fprintf(stderr, "[script] constant %s: unknown type %08x\n", name.c_str(), type);
            return sq_pop(v, 2), false;
        }
        sq_rawset(v, -3);
    }
    sq_pop(v, 1);
    return true;
}

bool ScriptHost::script_exists(const std::string& path) {
    for (const std::string& p : {path, "media/script/" + path, "media/" + path})
        if (vfs_.exists(p)) return true;
    return false;
}

bool ScriptHost::run_file(HSQUIRRELVM v, const std::string& path) {
    if (!load(v, path)) return false;
    sq_pushroottable(v);
    bool ok = SQ_SUCCEEDED(sq_call(v, 1, SQFalse, SQTrue));
    sq_pop(v, 1);  // closure
    if (!ok) fprintf(stderr, "[script] error while running %s\n", path.c_str());
    apply_bound();
    return ok;
}

bool ScriptHost::start_main() {
    HSQUIRRELVM th = sq_newthread(vm_, 1024);
    sq_resetobject(&main_thread_);
    sq_getstackobj(vm_, -1, &main_thread_);
    sq_addref(vm_, &main_thread_);
    sq_pop(vm_, 1);
    if (!load(th, "media/script/main.nut")) return false;
    sq_pushroottable(th);
    if (SQ_FAILED(sq_call(th, 1, SQFalse, SQTrue))) {
        finished_ = true;
        return false;
    }
    finished_ = sq_getvmstate(th) != SQ_VMSTATE_SUSPENDED;
    return true;
}

bool ScriptHost::step() {
    if (finished_) return false;
    stubs_this_frame_ = 0;
    clock_ms_ += frame_ms_;
    update_actions(frame_ms_);
    update_texts(frame_ms_);
    update_sounds();
    update_effects(frame_ms_);
    update_movies(frame_ms_);
    HSQUIRRELVM th = main_thread_._unVal.pThread;
    if (sq_getvmstate(th) != SQ_VMSTATE_SUSPENDED) {
        finished_ = true;
        return false;
    }
    if (SQ_FAILED(sq_wakeupvm(th, SQFalse, SQFalse, SQTrue, SQFalse))) {
        finished_ = true;
        return false;
    }
    finished_ = sq_getvmstate(th) != SQ_VMSTATE_SUSPENDED;
    return !finished_;
}

}  // namespace diesel
