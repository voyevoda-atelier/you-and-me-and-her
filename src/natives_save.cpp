// Saving and restoring the whole script state (engine natives CreateReferenceTable,
// SerializeRootTable, DeserializeRootTable, ClearReferenceTable).
//
// The game saves by serializing its Squirrel VM: everything reachable from the
// root table, including the suspended threads of its script processes. Scripts
// help through two callbacks per class instance (framework/command/
// savenutfunction.nut and loadnutfunction.nut): the "recreate" callback writes
// what kind of object it is so that the loader can rebuild it through its
// constructor, the "reset" callback writes the state of engine objects (sprites,
// texts, timers) that the generic serializer cannot see. Both write into the
// same file as the serializer.
//
// This port writes its own stream layout; it also reads the original engine's one
// (marked "ROOT", see WinLoader below and docs/original-engine.md), so that saves made
// on Windows load here. Layout, after the script header table written by the scripts:
//   "DPSV" u32 version, save folder of the run that wrote it (string)
//   u32 n, then n object descriptions (id order; id 0 is the root table)
//   class contents       (classes the loader may have to rebuild)
//   recreate phase       (instances in creation order, callback data inline)
//   weak reference targets
//   contents             (tables, arrays, closures, instance fields, threads)
//   reset phase          (same order as the recreate phase, callback data inline)
//   "END!"
// The reset callbacks of sprites end with an engine block (node_serialize):
// "NSER", u32 size, payload. Version 3 puts there the pixels of screen copies
// (createScreen), which the scripts cannot redo on load:
//   "SCRN" u32 id, u32 w, u32 h, u32 n, zstd frame of n bytes: the w*h RGBA
//          pixels (rows top first) as four planes of prediction residuals
//          (see shot_encode)
//   "SREF" u32 id   (same picture as an earlier "SCRN" of this save)
// Versions 1 and 2 have an empty payload: their screen copies are taken again.
// Function prototypes are not stored: a closure names its prototype by script
// file and position in that file, and the loader takes it from the same file.
// Classes and native functions found in the root table are matched by name.
// Instances of engine classes (sprites, sounds...) are not stored either: the
// object that owns one rebuilds it in its constructor and its reset callback
// restores its state.
// Objects in the "ignore" list of CreateReferenceTable (the game puts there its
// persistent tables: read marks, backlog, tips, extras...) are not stored: a
// reference to one names its slot in the root table, and the loader takes the
// live object from that slot, so a load does not bring back old read marks.

#include "natives.h"
#include "nodes.h"
#include "script.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <zstd.h>

// Squirrel internals (third_party/squirrel/squirrel).
#include <sqpcheader.h>
#include <sqvm.h>
#include <sqstring.h>
#include <sqtable.h>
#include <sqarray.h>
#include <sqfuncproto.h>
#include <sqclosure.h>
#include <sqclass.h>

namespace diesel {

namespace {

constexpr uint32_t kVersion = 3;  // 2: V_LIVE, save folder after the version; 3: screen copies

// ---- pixels of screen copies -------------------------------------------------

// Pictures written (or read) by the save (or load) in progress, by id; a copy
// shared by two sprites (suf://) or identical to another one is written once.
struct ShotTable {
    std::vector<std::shared_ptr<Texture>> list;
    size_t stored = 0;  // bytes of pixel data in the save
    double ms = 0;      // time spent compressing or decompressing
    void clear() { *this = ShotTable(); }
};

ShotTable& shots() {
    static ShotTable t;
    return t;
}

void report_shots(const char* what) {
    ShotTable& t = shots();
    if (!t.list.empty())
        fprintf(stdout, "[%s] %zu screen copies, %zu KB in the save, %.1f ms\n", what, t.list.size(),
                t.stored / 1024, t.ms);
    t.clear();
}

// ---- function prototypes of the loaded scripts ----------------------------------

struct ProtoRegistry {
    std::unordered_map<const SQFunctionProto*, std::string> key_of;
    std::unordered_map<std::string, SQObjectPtr> by_key;
    std::vector<SQObjectPtr> keep;  // loaded files stay alive so pointers stay unique
};

ProtoRegistry& protos() {
    static ProtoRegistry r;
    return r;
}

void walk_protos(SQFunctionProto* p, const std::string& key) {
    ProtoRegistry& r = protos();
    r.key_of[p] = key;
    r.by_key.emplace(key, SQObjectPtr(p));
    for (SQInteger i = 0; i < p->_nfunctions; ++i)
        if (type(p->_functions[i]) == OT_FUNCPROTO)
            walk_protos(_funcproto(p->_functions[i]), key + "/" + std::to_string(i));
}

std::string file_of_key(const std::string& key) { return key.substr(0, key.find('#')); }

SQFunctionProto* proto_by_key(HSQUIRRELVM v, const std::string& key) {
    ProtoRegistry& r = protos();
    auto it = r.by_key.find(key);
    if (it == r.by_key.end()) {
        // The file has not been loaded in this session yet: load it (without
        // running it) to get its prototypes.
        SQInteger top = sq_gettop(v);
        host_of(v)->load(v, file_of_key(key));
        sq_settop(v, top);
        it = r.by_key.find(key);
        if (it == r.by_key.end()) return nullptr;
    }
    return _funcproto(it->second);
}

// ---- reference table (between CreateReferenceTable and ClearReferenceTable) -----

struct Saver;

struct RefTable {
    std::shared_ptr<Saver> saver;
    SQObjectPtr order_fn;
    std::vector<SQObjectPtr> ignored;  // kept alive while the table exists
    std::unordered_set<const void*> ignore;
    std::unordered_map<const void*, std::string> ignore_key;  // root slot holding it
};

RefTable& reftable() {
    static RefTable t;
    return t;
}

// ---- names of the live classes and native functions -------------------------------

SQObjectPtr str(SQSharedState* ss, const std::string& s) {
    return SQObjectPtr(SQString::Create(ss, s.c_str(), SQInteger(s.size())));
}

std::string to_std(const SQObjectPtr& o) {
    return type(o) == OT_STRING ? std::string(_stringval(o), size_t(_string(o)->_len)) : std::string();
}

template <class F>
void for_each_slot(SQTable* t, F f) {
    SQObjectPtr pos, k, val;
    SQInteger i;
    while ((i = t->Next(true, pos, k, val)) != -1) {
        pos = SQObjectPtr(i);
        f(k, val);
    }
}

// Native closures and classes reachable by name: root slots, methods of the
// classes stored in the root table, default delegates of the basic types.
struct LiveNames {
    std::unordered_map<const void*, std::string> native_key;
    std::unordered_map<std::string, SQObjectPtr> native_by_key;
    std::unordered_map<const void*, std::string> class_name;
    std::unordered_map<std::string, SQObjectPtr> class_by_name;

    // Natives without free variables, by C function: the base library is
    // registered again in the root table each time a thread is created, so a
    // thread may hold an older closure of the same function.
    std::unordered_map<SQFUNCTION, std::string> key_of_function;

    void add_native(const SQObjectPtr& f, const std::string& key) {
        if (type(f) != OT_NATIVECLOSURE) return;
        native_key.emplace(_nativeclosure(f), key);
        native_by_key.emplace(key, f);
        if (_nativeclosure(f)->_outervalues.size() == 0)
            key_of_function.emplace(_nativeclosure(f)->_function, key);
    }

    const std::string* key_of(SQNativeClosure* c) const {
        auto it = native_key.find(c);
        if (it != native_key.end()) return &it->second;
        if (c->_outervalues.size() != 0) return nullptr;
        auto jt = key_of_function.find(c->_function);
        return jt == key_of_function.end() ? nullptr : &jt->second;
    }

    explicit LiveNames(HSQUIRRELVM v) {
        SQSharedState* ss = _ss(v);
        SQTable* root = _table(v->_roottable);
        for_each_slot(root, [&](const SQObjectPtr& k, const SQObjectPtr& val) {
            if (type(k) != OT_STRING) return;
            std::string name = to_std(k);
            add_native(val, "root." + name);
            if (type(val) != OT_CLASS) return;
            SQClass* c = _class(val);
            class_name.emplace(c, name);
            class_by_name.emplace(name, val);
            for_each_slot(c->_members, [&](const SQObjectPtr& mk, const SQObjectPtr& idx) {
                if (_ismethod(idx))
                    add_native(c->_methods[_member_idx(idx)].val, "class." + name + "." + to_std(mk));
            });
            for (SQUnsignedInteger i = 0; i < c->_metamethods.size(); ++i)
                add_native(c->_metamethods[i], "class." + name + "." + to_std((*ss->_metamethods)[i]));
        });
        const SQObjectPtr* dd[] = {&ss->_table_default_delegate,     &ss->_array_default_delegate,
                                   &ss->_string_default_delegate,    &ss->_number_default_delegate,
                                   &ss->_generator_default_delegate, &ss->_closure_default_delegate,
                                   &ss->_thread_default_delegate,    &ss->_class_default_delegate,
                                   &ss->_instance_default_delegate,  &ss->_weakref_default_delegate};
        for (size_t i = 0; i < sizeof(dd) / sizeof(dd[0]); ++i)
            if (type(*dd[i]) == OT_TABLE)
                for_each_slot(_table(*dd[i]), [&](const SQObjectPtr& k, const SQObjectPtr& val) {
                    add_native(val, "delegate." + std::to_string(i) + "." + to_std(k));
                });
    }
};

// An engine class: its constructor (or one of its bases') is native.
bool is_native_class(SQClass* c, std::unordered_map<const void*, bool>& cache, SQSharedState* ss) {
    auto it = cache.find(c);
    if (it != cache.end()) return it->second;
    bool native = false;
    SQObjectPtr ctor;
    for (SQClass* k = c; k && !native; k = k->_base)
        if (k->Get(str(ss, "constructor"), ctor) && type(ctor) == OT_NATIVECLOSURE) native = true;
    cache[c] = native;
    return native;
}

// ---- streams ----------------------------------------------------------------------

enum Kind : uint8_t {
    K_ROOT = 0, K_TABLE, K_ARRAY, K_CLOSURE, K_NATIVE, K_CLASS, K_INSTANCE, K_THREAD, K_WEAKREF
};

enum Tag : uint8_t {
    V_NULL = 0, V_INT, V_FLOAT, V_BOOL, V_STRING, V_REF,
    V_ENGINE,  // engine object: keep the live one
    V_LIVE     // ignored object: the live value of a root table slot (name follows)
};

struct Writer {
    FileStream s;
    void put(const void* p, size_t n) {
        if (*s.pos + n > s.data->size()) s.data->resize(*s.pos + n);
        memcpy(s.data->data() + *s.pos, p, n);
        *s.pos += n;
    }
    void u8(uint8_t x) { put(&x, 1); }
    void u32(uint32_t x) { put(&x, 4); }
    void f32(float x) { put(&x, 4); }
    void text(const std::string& t) {
        u32(uint32_t(t.size()));
        put(t.data(), t.size());
    }
};

struct Reader {
    FileStream s;
    bool bad = false;
    bool get(void* p, size_t n) {
        if (bad || *s.pos + n > s.data->size()) {
            bad = true;
            memset(p, 0, n);
            return false;
        }
        memcpy(p, s.data->data() + *s.pos, n);
        *s.pos += n;
        return true;
    }
    uint8_t u8() { uint8_t x; get(&x, 1); return x; }
    uint32_t u32() { uint32_t x; get(&x, 4); return x; }
    float f32() { float x; get(&x, 4); return x; }
    std::string text() {
        uint32_t n = u32();
        if (bad || *s.pos + n > s.data->size()) { bad = true; return {}; }
        std::string t(reinterpret_cast<const char*>(s.data->data() + *s.pos), n);
        *s.pos += n;
        return t;
    }
};

bool call_callback(HSQUIRRELVM v, const SQObjectPtr& fn, const SQObjectPtr* arg, SQObjectPtr* result) {
    SQInteger top = sq_gettop(v);
    v->Push(fn);
    sq_pushroottable(v);
    if (arg) v->Push(*arg);
    bool ok = SQ_SUCCEEDED(sq_call(v, arg ? 2 : 1, result ? SQTrue : SQFalse, SQTrue));
    if (ok && result) *result = v->GetUp(-1);
    sq_settop(v, top);
    return ok;
}

// ---- saving -------------------------------------------------------------------------

struct Saver {
    HSQUIRRELVM v;
    SQSharedState* ss;
    LiveNames names;
    Writer w;
    std::unordered_map<const void*, uint32_t> ids;
    std::vector<SQObjectPtr> objs;
    std::vector<uint8_t> kinds;
    std::unordered_map<const void*, bool> native_cls;
    std::map<std::string, int> dropped;  // what became null, for the log

    std::vector<std::pair<int, uint32_t>> order;  // instances in creation order

    explicit Saver(HSQUIRRELVM vm) : v(vm), ss(_ss(vm)), names(vm) {}

    // How a value is stored: inline, by reference, or dropped.
    enum Enc { INLINE, REF, ENGINE, DROP, LIVE };

    Enc classify(const SQObjectPtr& o, Kind* kind) {
        if (ISREFCOUNTED(type(o)) && reftable().ignore.count(_refcounted(o))) return LIVE;
        switch (type(o)) {
        case OT_NULL: case OT_INTEGER: case OT_FLOAT: case OT_BOOL: case OT_STRING:
            return INLINE;
        case OT_TABLE: *kind = K_TABLE; return REF;
        case OT_ARRAY: *kind = K_ARRAY; return REF;
        case OT_WEAKREF: *kind = K_WEAKREF; return REF;
        case OT_CLASS: *kind = K_CLASS; return REF;
        case OT_CLOSURE: {
            auto& r = protos().key_of;
            if (!r.count(_funcproto(_closure(o)->_function))) {
                dropped["closure of " + to_std(_funcproto(_closure(o)->_function)->_sourcename)]++;
                return DROP;
            }
            *kind = K_CLOSURE;
            return REF;
        }
        case OT_NATIVECLOSURE:
            if (!names.key_of(_nativeclosure(o))) {
                dropped["native " + to_std(_nativeclosure(o)->_name)]++;
                return DROP;
            }
            *kind = K_NATIVE;
            return REF;
        case OT_INSTANCE:
            if (is_native_class(_instance(o)->_class, native_cls, ss)) return ENGINE;
            *kind = K_INSTANCE;
            return REF;
        case OT_THREAD:
            if (sq_getvmstate(_thread(o)) == SQ_VMSTATE_RUNNING) {
                dropped["running thread"]++;
                return DROP;
            }
            *kind = K_THREAD;
            return REF;
        default:
            dropped[std::string("value of type ") + IdType2Name(type(o))]++;
            return DROP;
        }
    }

    // Assigns an id to a reference value (discovery).
    void see(const SQObjectPtr& o) {
        Kind k;
        if (classify(o, &k) != REF) return;
        const void* p = _refcounted(o);
        if (ids.count(p)) return;
        ids[p] = uint32_t(objs.size());
        objs.push_back(o);
        kinds.push_back(k);
    }

    void value(const SQObjectPtr& o) {
        Kind k;
        switch (classify(o, &k)) {
        case DROP: w.u8(V_NULL); return;
        case ENGINE: w.u8(V_ENGINE); return;
        case LIVE: {
            auto it = reftable().ignore_key.find(_refcounted(o));
            if (it == reftable().ignore_key.end()) {
                dropped["ignored object outside the root table"]++;
                w.u8(V_NULL);
            } else {
                w.u8(V_LIVE);
                w.text(it->second);
            }
            return;
        }
        case REF: {
            auto it = ids.find(_refcounted(o));
            if (it == ids.end()) {  // made after CreateReferenceTable
                dropped["object not in the reference table"]++;
                w.u8(V_NULL);
            } else {
                w.u8(V_REF);
                w.u32(it->second);
            }
            return;
        }
        case INLINE: break;
        }
        switch (type(o)) {
        case OT_INTEGER: w.u8(V_INT); w.u32(uint32_t(_integer(o))); break;
        case OT_FLOAT: w.u8(V_FLOAT); w.f32(_float(o)); break;
        case OT_BOOL: w.u8(V_BOOL); w.u8(_integer(o) ? 1 : 0); break;
        case OT_STRING: w.u8(V_STRING); w.text(to_std(o)); break;
        default: w.u8(V_NULL); break;
        }
    }

    // Children of an object, in the order the content writer stores them.
    template <class F>
    void children(uint32_t id, F f) {
        // A copy: f() may add objects to objs, which moves its elements.
        const SQObjectPtr o = objs[id];
        switch (kinds[id]) {
        case K_ROOT:
        case K_TABLE: {
            SQTable* t = _table(o);
            for_each_slot(t, [&](const SQObjectPtr& k, const SQObjectPtr& val) { f(k); f(val); });
            if (kinds[id] == K_TABLE && t->_delegate) f(SQObjectPtr(t->_delegate));
            break;
        }
        case K_ARRAY: {
            SQArray* a = _array(o);
            for (SQUnsignedInteger i = 0; i < a->_values.size(); ++i) f(a->_values[i]);
            break;
        }
        case K_CLOSURE: {
            SQClosure* c = _closure(o);
            f(c->_env);
            for (SQUnsignedInteger i = 0; i < c->_outervalues.size(); ++i) f(c->_outervalues[i]);
            for (SQUnsignedInteger i = 0; i < c->_defaultparams.size(); ++i) f(c->_defaultparams[i]);
            break;
        }
        case K_CLASS: {
            SQClass* c = _class(o);
            if (c->_base) f(SQObjectPtr(c->_base));
            class_members(c, [&](const SQObjectPtr& k, bool, const SQObjectPtr& val) { f(k); f(val); });
            break;
        }
        case K_INSTANCE: {
            SQInstance* in = _instance(o);
            f(SQObjectPtr(in->_class));
            for_each_slot(in->_class->_members, [&](const SQObjectPtr& k, const SQObjectPtr& idx) {
                if (_isfield(idx)) f(in->_values[_member_idx(idx)]);
            });
            break;
        }
        case K_THREAD: {
            SQVM* t = _thread(o);
            for (SQInteger i = 0; i < t->_top; ++i) f(t->_stack[i]);
            for (SQUnsignedInteger i = 0; i < t->_vargsstack.size(); ++i) f(t->_vargsstack[i]);
            for (SQInteger i = 0; i < t->_callsstacksize; ++i) f(t->_callsstack[i]._closure);
            break;
        }
        case K_WEAKREF:
            f(SQObjectPtr(_weakref(o)->_obj));
            break;
        default:
            break;
        }
    }

    // Members of a class: fields (default values), methods and metamethods.
    template <class F>
    void class_members(SQClass* c, F f) {
        for_each_slot(c->_members, [&](const SQObjectPtr& k, const SQObjectPtr& idx) {
            if (_isfield(idx)) f(k, false, c->_defaultvalues[_member_idx(idx)].val);
            else f(k, true, c->_methods[_member_idx(idx)].val);
        });
        for (SQUnsignedInteger i = 0; i < c->_metamethods.size(); ++i)
            if (type(c->_metamethods[i]) != OT_NULL) f((*ss->_metamethods)[i], true, c->_metamethods[i]);
    }

    // The reference table: everything reachable from the root table when
    // CreateReferenceTable is called. Objects made afterwards (the save file
    // itself) are not saved.
    void discover() {
        objs.push_back(v->_roottable);
        kinds.push_back(K_ROOT);
        ids[_refcounted(v->_roottable)] = 0;
        for (uint32_t id = 0; id < objs.size(); ++id) children(id, [&](const SQObjectPtr& c) { see(c); });

        // Instances in creation order (CalcInstanceCreateOrder).
        for (uint32_t id = 0; id < objs.size(); ++id) {
            if (kinds[id] != K_INSTANCE) continue;
            int rank = 100000;
            SQObjectPtr r;
            if (type(reftable().order_fn) != OT_NULL && call_callback(v, reftable().order_fn, &objs[id], &r) &&
                type(r) == OT_INTEGER)
                rank = _integer(r);
            order.emplace_back(rank, id);
        }
        std::stable_sort(order.begin(), order.end(),
                         [](auto& a, auto& b) { return a.first < b.first; });
    }

    bool run(FileStream fs, const SQObjectPtr& recreate_cb, const SQObjectPtr& reset_cb) {
        w.s = fs;
        w.put("DPSV", 4);
        w.u32(kVersion);
        w.text(host_of(v)->options().save_root);
        w.u32(uint32_t(objs.size()));
        for (uint32_t id = 0; id < objs.size(); ++id) {
            const SQObjectPtr& o = objs[id];
            w.u8(kinds[id]);
            switch (kinds[id]) {
            case K_CLOSURE: w.text(protos().key_of.at(_funcproto(_closure(o)->_function))); break;
            case K_NATIVE: w.text(*names.key_of(_nativeclosure(o))); break;
            case K_CLASS: {
                auto it = names.class_name.find(_class(o));
                w.text(it == names.class_name.end() ? std::string() : it->second);
                value(_class(o)->_base ? SQObjectPtr(_class(o)->_base) : SQObjectPtr());
                break;
            }
            case K_INSTANCE: value(SQObjectPtr(_instance(o)->_class)); break;
            default: break;
            }
        }

        // Class contents.
        for (uint32_t id = 0; id < objs.size(); ++id) {
            if (kinds[id] != K_CLASS) continue;
            std::vector<std::tuple<SQObjectPtr, bool, SQObjectPtr>> m;
            class_members(_class(objs[id]), [&](const SQObjectPtr& k, bool method, const SQObjectPtr& val) {
                m.emplace_back(k, method, val);
            });
            w.u32(id);
            w.u32(uint32_t(m.size()));
            for (auto& [k, method, val] : m) {
                value(k);
                w.u8(method ? 1 : 0);
                value(val);
            }
        }

        // Recreate phase: the callback writes the kind of object.
        w.u32(uint32_t(order.size()));
        for (auto& [rank, id] : order) {
            w.u32(id);
            if (!call_callback(v, recreate_cb, &objs[id], nullptr)) return false;
        }

        // Weak references.
        for (uint32_t id = 0; id < objs.size(); ++id)
            if (kinds[id] == K_WEAKREF) {
                w.u32(id);
                value(SQObjectPtr(_weakref(objs[id])->_obj));
            }

        // Contents.
        for (uint32_t id = 0; id < objs.size(); ++id) write_content(id);

        // Reset phase: the callback writes the state of engine objects.
        w.u32(uint32_t(order.size()));
        for (auto& [rank, id] : order) {
            w.u32(id);
            if (!call_callback(v, reset_cb, &objs[id], nullptr)) return false;
        }
        w.put("END!", 4);

        for (auto& [what, n] : dropped) fprintf(stdout, "[save] not saved: %d x %s\n", n, what.c_str());
        fprintf(stdout, "[save] %zu objects, %zu instances\n", objs.size(), order.size());
        return true;
    }

    void write_content(uint32_t id) {
        const SQObjectPtr& o = objs[id];
        switch (kinds[id]) {
        case K_ROOT:
        case K_TABLE: {
            w.u32(id);
            SQTable* t = _table(o);
            w.u32(uint32_t(t->CountUsed()));
            for_each_slot(t, [&](const SQObjectPtr& k, const SQObjectPtr& val) { value(k); value(val); });
            value(kinds[id] == K_TABLE && t->_delegate ? SQObjectPtr(t->_delegate) : SQObjectPtr());
            break;
        }
        case K_ARRAY: {
            w.u32(id);
            SQArray* a = _array(o);
            w.u32(uint32_t(a->_values.size()));
            for (SQUnsignedInteger i = 0; i < a->_values.size(); ++i) value(a->_values[i]);
            break;
        }
        case K_CLOSURE: {
            w.u32(id);
            SQClosure* c = _closure(o);
            value(c->_env);
            w.u32(uint32_t(c->_outervalues.size()));
            for (SQUnsignedInteger i = 0; i < c->_outervalues.size(); ++i) value(c->_outervalues[i]);
            w.u32(uint32_t(c->_defaultparams.size()));
            for (SQUnsignedInteger i = 0; i < c->_defaultparams.size(); ++i) value(c->_defaultparams[i]);
            break;
        }
        case K_INSTANCE: {
            w.u32(id);
            SQInstance* in = _instance(o);
            std::vector<std::pair<SQObjectPtr, SQInteger>> fields;
            for_each_slot(in->_class->_members, [&](const SQObjectPtr& k, const SQObjectPtr& idx) {
                if (_isfield(idx)) fields.emplace_back(k, _member_idx(idx));
            });
            w.u32(uint32_t(fields.size()));
            for (auto& [k, i] : fields) {
                value(k);
                value(in->_values[i]);
            }
            break;
        }
        case K_THREAD: write_thread(id, _thread(o)); break;
        default: break;
        }
    }

    void write_thread(uint32_t id, SQVM* t) {
        w.u32(id);
        w.u32(uint32_t(t->_stack.size()));
        w.u32(uint32_t(t->_top));
        w.u32(uint32_t(t->_stackbase));
        for (SQInteger i = 0; i < t->_top; ++i) value(t->_stack[i]);
        w.u32(uint32_t(t->_vargsstack.size()));
        for (SQUnsignedInteger i = 0; i < t->_vargsstack.size(); ++i) value(t->_vargsstack[i]);
        // Call frames: only script frames remain on a suspended thread.
        w.u32(uint32_t(t->_callsstacksize));
        std::vector<SQFunctionProto*> frame_proto;
        for (SQInteger i = 0; i < t->_callsstacksize; ++i) {
            const SQVM::CallInfo& c = t->_callsstack[i];
            value(c._closure);
            SQFunctionProto* p = type(c._closure) == OT_CLOSURE ? _funcproto(_closure(c._closure)->_function) : nullptr;
            frame_proto.push_back(p);
            w.u32(p ? uint32_t(c._ip - p->_instructions) : 0);
            w.u32(uint32_t(c._etraps));
            w.u32(uint32_t(c._prevstkbase));
            w.u32(uint32_t(c._prevtop));
            w.u32(uint32_t(c._target));
            w.u32(uint32_t(c._ncalls));
            w.u8(c._root ? 1 : 0);
            w.u32(c._vargs.size);
            w.u32(c._vargs.base);
            if (c._generator) dropped["generator frame"]++;
        }
        // Exception traps, each in the frame that pushed it.
        w.u32(uint32_t(t->_etraps.size()));
        size_t frame = 0, used = 0;
        for (SQUnsignedInteger i = 0; i < t->_etraps.size(); ++i) {
            while (frame < frame_proto.size() && used >= size_t(t->_callsstack[frame]._etraps)) {
                ++frame;
                used = 0;
            }
            const SQExceptionTrap& e = t->_etraps[i];
            SQFunctionProto* p = frame < frame_proto.size() ? frame_proto[frame] : nullptr;
            w.u32(uint32_t(frame));
            w.u32(uint32_t(e._stackbase));
            w.u32(uint32_t(e._stacksize));
            w.u32(p ? uint32_t(e._ip - p->_instructions) : 0);
            w.u32(uint32_t(e._extarget));
            ++used;
        }
        w.u8(t->_suspended ? 1 : 0);
        w.u8(t->_suspended_root ? 1 : 0);
        w.u32(uint32_t(t->_suspended_target));
        w.u32(uint32_t(t->_suspended_traps));
        w.u32(t->_suspend_varargs.size);
        w.u32(t->_suspend_varargs.base);
    }
};

// ---- restoring a suspended script thread (both save formats) ---------------------

struct FrameState {
    SQObjectPtr closure;
    uint32_t ip = 0;
    int32_t etraps = 0, prevstkbase = 0, prevtop = 0, target = 0, ncalls = 0;
    bool root = false;
    uint16_t vsize = 0, vbase = 0;
};

struct TrapState {
    uint32_t frame = 0, ip = 0;
    int32_t stackbase = 0, stacksize = 0, extarget = 0;
};

struct ThreadState {
    std::vector<SQObjectPtr> stack;  // whole stack (size = stack.size())
    uint32_t top = 0, base = 0;
    std::vector<SQObjectPtr> vargs;
    std::vector<FrameState> frames;
    std::vector<TrapState> traps;
    bool suspended = false, suspended_root = false;
    int32_t suspended_target = 0, suspended_traps = 0;
    uint16_t svargs_size = 0, svargs_base = 0;
};

// Puts a saved state into a fresh thread. False (and the thread left idle) when
// a frame cannot resume: its function is missing or its position is outside it.
bool apply_thread(SQVM* t, ThreadState& st) {
    t->_stack.resize(SQUnsignedInteger(st.stack.size()));
    for (size_t i = 0; i < st.stack.size(); ++i) t->_stack[SQUnsignedInteger(i)] = st.stack[i];
    t->_top = SQInteger(st.top);
    t->_stackbase = SQInteger(st.base);
    t->_vargsstack.resize(SQUnsignedInteger(st.vargs.size()));
    for (size_t i = 0; i < st.vargs.size(); ++i) t->_vargsstack[SQUnsignedInteger(i)] = st.vargs[i];
    SQInteger nc = SQInteger(st.frames.size());
    SQInteger alloc = std::max<SQInteger>(4, nc);
    t->_callstackdata.resize(alloc);
    t->_alloccallsstacksize = alloc;
    t->_callsstack = &t->_callstackdata[0];
    std::vector<SQFunctionProto*> frame_proto;
    bool broken = false;
    for (SQInteger i = 0; i < nc; ++i) {
        const FrameState& f = st.frames[size_t(i)];
        SQVM::CallInfo& c = t->_callsstack[i];
        c._closure = f.closure;
        SQFunctionProto* p = type(c._closure) == OT_CLOSURE ? _funcproto(_closure(c._closure)->_function) : nullptr;
        frame_proto.push_back(p);
        if (!p || f.ip > uint32_t(p->_ninstructions)) broken = true;
        c._ip = p ? p->_instructions + f.ip : nullptr;
        c._literals = p ? p->_literals : nullptr;
        c._generator = nullptr;
        c._etraps = f.etraps;
        c._prevstkbase = f.prevstkbase;
        c._prevtop = f.prevtop;
        c._target = f.target;
        c._ncalls = f.ncalls;
        c._root = f.root ? SQTrue : SQFalse;
        c._vargs.size = f.vsize;
        c._vargs.base = f.vbase;
    }
    t->_callsstacksize = nc;
    t->ci = nc ? &t->_callsstack[nc - 1] : nullptr;
    t->_etraps.resize(0);
    for (const TrapState& e : st.traps) {
        SQFunctionProto* p = e.frame < frame_proto.size() ? frame_proto[e.frame] : nullptr;
        if (!p) broken = true;
        t->_etraps.push_back(SQExceptionTrap(e.stacksize, e.stackbase, p ? p->_instructions + e.ip : nullptr, e.extarget));
    }
    t->_suspended = st.suspended ? SQTrue : SQFalse;
    t->_suspended_root = st.suspended_root ? SQTrue : SQFalse;
    t->_suspended_target = st.suspended_target;
    t->_suspended_traps = st.suspended_traps;
    t->_suspend_varargs.size = st.svargs_size;
    t->_suspend_varargs.base = st.svargs_base;
    if (broken) {
        fprintf(stderr, "[load] a script thread cannot be restored\n");
        t->_callsstacksize = 0;
        t->ci = nullptr;
        t->_suspended = SQFalse;
        t->_etraps.resize(0);
        return false;
    }
    return true;
}

// ---- loading ------------------------------------------------------------------------

struct Loader {
    HSQUIRRELVM v;
    SQSharedState* ss;
    LiveNames names;
    Reader r;
    std::vector<uint8_t> kinds;
    std::vector<SQObjectPtr> objs;
    std::vector<bool> rebuilt_class;  // class created from the save (not a live one)
    std::vector<SQObjectPtr> instance_class;
    std::vector<std::string> class_name;
    std::vector<std::pair<uint8_t, uint32_t>> class_base;  // tag, id
    int failures = 0;
    std::string old_root, new_root;  // save folder when written / now

    Loader(HSQUIRRELVM vm, FileStream s) : v(vm), ss(_ss(vm)), names(vm) { r.s = s; }

    // A value; V_ENGINE sets *engine (the caller keeps its live object).
    SQObjectPtr value(bool* engine = nullptr) {
        if (engine) *engine = false;
        switch (r.u8()) {
        case V_NULL: return SQObjectPtr();
        case V_INT: return SQObjectPtr(SQInteger(int32_t(r.u32())));
        case V_FLOAT: return SQObjectPtr(r.f32());
        case V_BOOL: return SQObjectPtr(r.u8() != 0);
        case V_STRING: {
            // Paths in the save folder (the scripts keep some, such as the folder
            // of the read marks) follow the saves when they are moved.
            std::string t = r.text();
            if (!old_root.empty() && old_root != new_root && t.rfind(old_root, 0) == 0 &&
                (t.size() == old_root.size() || t[old_root.size()] == '/'))
                t = new_root + t.substr(old_root.size());
            return str(ss, t);
        }
        case V_REF: {
            uint32_t id = r.u32();
            if (id >= objs.size()) { r.bad = true; return SQObjectPtr(); }
            return objs[id];
        }
        case V_ENGINE:
            if (engine) *engine = true;
            return SQObjectPtr();
        case V_LIVE: {
            SQObjectPtr out;
            _table(v->_roottable)->Get(str(ss, r.text()), out);
            return out;
        }
        default:
            r.bad = true;
            return SQObjectPtr();
        }
    }

    void make_class(uint32_t id, std::vector<int>& state) {
        if (state[id] != 0) return;
        state[id] = 1;
        auto live = names.class_by_name.find(class_name[id]);
        if (!class_name[id].empty() && live != names.class_by_name.end()) {
            objs[id] = live->second;
        } else {
            SQClass* base = nullptr;
            if (class_base[id].first == V_REF) {
                uint32_t b = class_base[id].second;
                if (b < kinds.size() && kinds[b] == K_CLASS) {
                    make_class(b, state);
                    if (type(objs[b]) == OT_CLASS) base = _class(objs[b]);
                }
            }
            objs[id] = SQObjectPtr(SQClass::Create(ss, base));
            rebuilt_class[id] = true;
            if (!class_name[id].empty())
                fprintf(stdout, "[load] class %s rebuilt from the save\n", class_name[id].c_str());
        }
        state[id] = 2;
    }

    int run(const SQObjectPtr& recreate_cb, const SQObjectPtr& reset_cb, const SQObjectPtr& error_cb) {
        char magic[4];
        r.get(magic, 4);
        if (memcmp(magic, "DPSV", 4) != 0) {
            fprintf(stderr, "[load] not a save of this port\n");
            return -1;
        }
        uint32_t version = r.u32();
        if (version < 1 || version > kVersion) {
            fprintf(stderr, "[load] unknown save version\n");
            return -1;
        }
        if (version >= 2) old_root = r.text();
        new_root = host_of(v)->options().save_root;
        uint32_t n = r.u32();
        if (r.bad || n == 0 || n > 50000000) return -2;
        kinds.resize(n);
        objs.resize(n);
        rebuilt_class.assign(n, false);
        class_name.resize(n);
        class_base.assign(n, {V_NULL, 0});
        instance_class.resize(n);
        std::vector<std::pair<uint32_t, std::string>> pending_closures;

        // Object descriptions: shells first.
        for (uint32_t id = 0; id < n && !r.bad; ++id) {
            kinds[id] = r.u8();
            switch (kinds[id]) {
            case K_ROOT: objs[id] = v->_roottable; break;
            case K_TABLE: objs[id] = SQObjectPtr(SQTable::Create(ss, 0)); break;
            case K_ARRAY: objs[id] = SQObjectPtr(SQArray::Create(ss, 0)); break;
            case K_CLOSURE: pending_closures.emplace_back(id, r.text()); break;
            case K_NATIVE: {
                std::string key = r.text();
                auto it = names.native_by_key.find(key);
                if (it != names.native_by_key.end()) objs[id] = it->second;
                else fprintf(stderr, "[load] native %s not found\n", key.c_str());
                break;
            }
            case K_CLASS: {
                class_name[id] = r.text();
                uint8_t tag = r.u8();
                uint32_t b = tag == V_REF ? r.u32() : 0;
                if (tag != V_REF && tag != V_NULL) r.bad = true;
                class_base[id] = {tag, b};
                break;
            }
            case K_INSTANCE: {
                uint8_t tag = r.u8();
                uint32_t c = tag == V_REF ? r.u32() : 0;
                if (tag != V_REF) r.bad = true;
                instance_class[id] = SQObjectPtr(SQInteger(c));
                break;
            }
            case K_THREAD: {
                HSQUIRRELVM t = sq_newthread(v, 64);
                objs[id] = v->GetUp(-1);
                v->Pop();
                (void)t;
                break;
            }
            case K_WEAKREF: break;
            default: r.bad = true; break;
            }
        }
        if (r.bad) return -2;
        for (auto& [id, key] : pending_closures) {
            SQFunctionProto* p = proto_by_key(v, key);
            if (p) objs[id] = SQObjectPtr(SQClosure::Create(ss, p));
            else {
                fprintf(stderr, "[load] function %s not found\n", key.c_str());
                ++failures;
            }
        }
        std::vector<int> state(n, 0);
        for (uint32_t id = 0; id < n; ++id)
            if (kinds[id] == K_CLASS) make_class(id, state);

        // Class contents (applied to rebuilt classes only).
        for (uint32_t id = 0; id < n && !r.bad; ++id) {
            if (kinds[id] != K_CLASS) continue;
            if (r.u32() != id) { r.bad = true; break; }
            uint32_t m = r.u32();
            for (uint32_t i = 0; i < m && !r.bad; ++i) {
                SQObjectPtr k = value();
                bool method = r.u8() != 0;
                SQObjectPtr val = value();
                (void)method;
                if (rebuilt_class[id] && type(objs[id]) == OT_CLASS) _class(objs[id])->NewSlot(ss, k, val, false);
            }
        }
        if (r.bad) return -2;

        // Recreate phase.
        uint32_t ninst = r.u32();
        std::vector<uint32_t> order;
        for (uint32_t i = 0; i < ninst && !r.bad; ++i) {
            uint32_t id = r.u32();
            if (id >= n || kinds[id] != K_INSTANCE) { r.bad = true; break; }
            order.push_back(id);
            SQObjectPtr got;
            if (!call_callback(v, recreate_cb, nullptr, &got)) {
                fprintf(stderr, "[load] recreate callback failed\n");
                return -2;
            }
            if (type(got) == OT_INSTANCE) {
                objs[id] = got;
                continue;
            }
            uint32_t c = uint32_t(_integer(instance_class[id]));
            if (c < n && type(objs[c]) == OT_CLASS) {
                objs[id] = SQObjectPtr(_class(objs[c])->CreateInstance());
            } else {
                ++failures;
                SQObjectPtr res;
                call_callback(v, error_cb, &got, &res);
            }
        }
        if (r.bad) return -2;

        // Weak references.
        for (uint32_t id = 0; id < n && !r.bad; ++id) {
            if (kinds[id] != K_WEAKREF) continue;
            if (r.u32() != id) { r.bad = true; break; }
            SQObjectPtr target = value();
            if (ISREFCOUNTED(type(target)))
                objs[id] = SQObjectPtr(_refcounted(target)->GetWeakRef(type(target)));
        }
        if (r.bad) return -2;

        // Contents.
        for (uint32_t id = 0; id < n && !r.bad; ++id) read_content(id);
        if (r.bad) {
            fprintf(stderr, "[load] save data is inconsistent (contents)\n");
            return -2;
        }

        // Reset phase.
        if (r.u32() != ninst) return -2;
        for (uint32_t i = 0; i < ninst && !r.bad; ++i) {
            uint32_t id = r.u32();
            if (id != order[i]) { r.bad = true; break; }
            if (!call_callback(v, reset_cb, &objs[id], nullptr)) {
                fprintf(stderr, "[load] reset callback failed\n");
                return -2;
            }
        }
        char end[4];
        r.get(end, 4);
        if (r.bad || memcmp(end, "END!", 4) != 0) {
            fprintf(stderr, "[load] save data is inconsistent (end)\n");
            return -2;
        }
        fprintf(stdout, "[load] %u objects, %u instances, %d failures\n", n, ninst, failures);
        return failures ? -1 : 0;
    }

    void read_content(uint32_t id) {
        switch (kinds[id]) {
        case K_ROOT:
        case K_TABLE: {
            if (r.u32() != id) { r.bad = true; return; }
            uint32_t m = r.u32();
            SQTable* t = _table(objs[id]);
            for (uint32_t i = 0; i < m && !r.bad; ++i) {
                SQObjectPtr k = value();
                SQObjectPtr val = value();
                // The root table is merged: slots set since the save (the load
                // file, the replace table) stay.
                if (type(k) != OT_NULL) t->NewSlot(k, val);
            }
            SQObjectPtr d = value();
            if (kinds[id] == K_TABLE && type(d) == OT_TABLE) t->SetDelegate(_table(d));
            break;
        }
        case K_ARRAY: {
            if (r.u32() != id) { r.bad = true; return; }
            uint32_t m = r.u32();
            if (m > 100000000) { r.bad = true; return; }
            SQArray* a = _array(objs[id]);
            a->_values.resize(m);
            for (uint32_t i = 0; i < m && !r.bad; ++i) a->_values[i] = value();
            break;
        }
        case K_CLOSURE: {
            if (r.u32() != id) { r.bad = true; return; }
            SQObjectPtr env = value();
            std::vector<SQObjectPtr> outers, defs;
            for (uint32_t i = 0, m = r.u32(); i < m && !r.bad; ++i) outers.push_back(value());
            for (uint32_t i = 0, m = r.u32(); i < m && !r.bad; ++i) defs.push_back(value());
            if (type(objs[id]) != OT_CLOSURE) return;
            SQClosure* c = _closure(objs[id]);
            c->_env = env;
            for (auto& o : outers) c->_outervalues.push_back(o);
            for (auto& o : defs) c->_defaultparams.push_back(o);
            break;
        }
        case K_INSTANCE: {
            if (r.u32() != id) { r.bad = true; return; }
            uint32_t m = r.u32();
            for (uint32_t i = 0; i < m && !r.bad; ++i) {
                SQObjectPtr k = value();
                bool engine;
                SQObjectPtr val = value(&engine);
                if (engine || type(objs[id]) != OT_INSTANCE) continue;
                _instance(objs[id])->Set(k, val);
            }
            break;
        }
        case K_THREAD: read_thread(id); break;
        default: break;
        }
    }

    void read_thread(uint32_t id) {
        if (r.u32() != id) { r.bad = true; return; }
        ThreadState st;
        uint32_t size = r.u32(), top = r.u32(), base = r.u32();
        if (size > 10000000 || top > size) { r.bad = true; return; }
        st.stack.resize(size);
        for (uint32_t i = 0; i < top && !r.bad; ++i) st.stack[i] = value();
        st.top = top;
        st.base = base;
        uint32_t nv = r.u32();
        if (nv > 10000000) { r.bad = true; return; }
        st.vargs.resize(nv);
        for (uint32_t i = 0; i < nv && !r.bad; ++i) st.vargs[i] = value();
        uint32_t nc = r.u32();
        if (nc > 100000) { r.bad = true; return; }
        st.frames.resize(nc);
        for (uint32_t i = 0; i < nc && !r.bad; ++i) {
            FrameState& f = st.frames[i];
            f.closure = value();
            f.ip = r.u32();
            f.etraps = int32_t(r.u32());
            f.prevstkbase = int32_t(r.u32());
            f.prevtop = int32_t(r.u32());
            f.target = int32_t(r.u32());
            f.ncalls = int32_t(r.u32());
            f.root = r.u8() != 0;
            f.vsize = uint16_t(r.u32());
            f.vbase = uint16_t(r.u32());
        }
        uint32_t ne = r.u32();
        if (ne > 100000) { r.bad = true; return; }
        st.traps.resize(ne);
        for (uint32_t i = 0; i < ne && !r.bad; ++i) {
            TrapState& e = st.traps[i];
            e.frame = r.u32();
            e.stackbase = int32_t(r.u32());
            e.stacksize = int32_t(r.u32());
            e.ip = r.u32();
            e.extarget = int32_t(r.u32());
        }
        st.suspended = r.u8() != 0;
        st.suspended_root = r.u8() != 0;
        st.suspended_target = int32_t(r.u32());
        st.suspended_traps = int32_t(r.u32());
        st.svargs_size = uint16_t(r.u32());
        st.svargs_base = uint16_t(r.u32());
        if (r.bad) return;
        if (!apply_thread(_thread(objs[id]), st)) ++failures;
    }
};

// ---- loading a save of the Windows engine ("ROOT") -----------------------------------
//
// Layout written by the original engine (totono_Steam.exe, Mware's
// Squirrel serializer; see docs/original-engine.md, "Saves"). Every record is
// a 4-character tag, a zero byte and the stream position of its end. Objects
// are numbered by their place in the reference table; values are
//   i32 kind: -1 = not in the table, 0 = inline (u32 type, then u32 payload for
//   integers, floats and booleans), 1 = object of the table (u32 type, u32 index),
//   2 = object of the table of the thread being written (u32 type, u32 index).
// Sections: "ROOT" u32 n, u32 instances; "INSC" n x (u32 type, init record);
// "REFT" n x (u32 type, content record); "INSR" instances x (u32 index, "INRE").
// A thread's content holds a table of its own (objects only its stack reaches)
// before its state. Function prototypes are stored whole; they are matched to
// the prototypes of the same compiled script (source, name, lines, bytecode).
// As in the original reader, an object that cannot be rebuilt (instance whose
// type the recreate callback does not know, native or class not found by name)
// is "missing": table slots and instance fields that would get it are left as
// they are.

namespace wsave {

// End of the reset record being read, while a Windows save is loaded (0 otherwise):
// node_deserialize then has the engine part of that record to read.
size_t g_record_end = 0;

constexpr uint32_t T_NULL = 0x01000001, T_INT = 0x05000002, T_FLOAT = 0x05000004, T_BOOL = 0x01000008,
                   T_STRING = 0x08000010, T_TABLE = 0x0A000020, T_ARRAY = 0x08000040,
                   T_CLOSURE = 0x08000100, T_NATIVE = 0x08000200, T_THREAD = 0x08001000,
                   T_PROTO = 0x08002000, T_CLASS = 0x08004000, T_INSTANCE = 0x0A008000,
                   T_WEAKREF = 0x08010000, T_REFCOUNTED = 0x08000000;

struct Val {
    int32_t kind = -1;
    uint32_t type = T_NULL;
    uint32_t x = 0;
};

struct Scope {
    std::vector<uint32_t> type;
    std::vector<size_t> init;     // position of the init record (0 = none)
    std::vector<size_t> content;  // position of the content record
    std::vector<std::string> text;       // STRI, NTCI, CLSI
    std::vector<char> root;              // TABI: the root table
    std::vector<Val> link;               // CLOI: prototype, WEKI: target
    std::vector<SQFunctionProto*> proto; // FUNC: the matching loaded prototype
    std::vector<SQObjectPtr> obj;
    std::vector<char> present;
    std::vector<std::pair<uint32_t, size_t>> resets;  // instance index, INRE position
    std::map<uint32_t, std::unique_ptr<Scope>> local;  // thread index -> its table
    std::map<uint32_t, size_t> tail;                   // thread index -> its state
    void resize(uint32_t n) {
        type.assign(n, T_NULL);
        init.assign(n, 0);
        content.assign(n, 0);
        text.assign(n, std::string());
        root.assign(n, 0);
        link.assign(n, Val());
        proto.assign(n, nullptr);
        obj.assign(n, SQObjectPtr());
        present.assign(n, 0);
    }
};

struct WinLoader {
    HSQUIRRELVM v;
    SQSharedState* ss;
    LiveNames names;
    FileStream fs;
    Reader r;
    Scope global;
    int failures = 0, missing = 0;
    std::string absent_classes;
    std::map<std::string, std::vector<SQFunctionProto*>> file_protos;
    std::unordered_map<std::string, SQObjectPtr> native_by_name;

    WinLoader(HSQUIRRELVM vm, FileStream s) : v(vm), ss(_ss(vm)), names(vm), fs(s) {
        r.s = s;
        for_each_slot(_table(v->_roottable), [&](const SQObjectPtr& k, const SQObjectPtr& val) {
            if (type(k) == OT_STRING && type(val) == OT_NATIVECLOSURE) {
                native_by_name.emplace(to_std(k), val);
                if (type(_nativeclosure(val)->_name) == OT_STRING)
                    native_by_name.emplace(to_std(_nativeclosure(val)->_name), val);
            }
        });
    }

    size_t pos() const { return *fs.pos; }
    void seek(size_t p) {
        if (p > fs.data->size()) r.bad = true;
        else *fs.pos = p;
    }
    int32_t i32() { return int32_t(r.u32()); }
    uint16_t u16() { uint16_t x = 0; r.get(&x, 2); return x; }

    // "TAG\0" + end position; false if the tag differs.
    bool tag(const char* t, uint32_t* end) {
        char b[5];
        r.get(b, 5);
        if (r.bad || memcmp(b, t, 4) != 0 || b[4] != 0) {
            if (!r.bad) fprintf(stderr, "[load] Windows save: %.4s found where %s was expected (at %zu)\n", b, t, pos() - 5);
            r.bad = true;
            return false;
        }
        *end = r.u32();
        if (*end > fs.data->size() || *end < pos()) r.bad = true;
        return !r.bad;
    }

    Val value() {
        Val w;
        w.kind = i32();
        if (w.kind < 0) return w;
        w.type = r.u32();
        if (w.kind == 0) {
            if (w.type == T_INT || w.type == T_FLOAT || w.type == T_BOOL) w.x = r.u32();
        } else {
            w.x = r.u32();
        }
        return w;
    }

    std::string name_record() {  // u32 type, then (string) u32 length + bytes
        uint32_t t = r.u32();
        if (t != T_STRING) return std::string();
        uint32_t n = r.u32();
        if (r.bad || pos() + n > fs.data->size()) { r.bad = true; return std::string(); }
        std::string out(reinterpret_cast<const char*>(fs.data->data() + pos()), n);
        seek(pos() + n);
        return out;
    }

    // Paths into the save folder: the Windows engine writes "<APPDATA>/Nitroplus/totono/1.00".
    std::string moved(const std::string& t) const { return save_path_from_windows(v, t); }

    Scope* scope_of(const Val& w, Scope& cur) { return w.kind == 2 ? &cur : &global; }

    const std::string* text_of(const Val& w, Scope& cur) {
        if (w.kind != 1 && w.kind != 2) return nullptr;
        Scope* s = scope_of(w, cur);
        if (w.x >= s->type.size() || s->type[w.x] != T_STRING) return nullptr;
        return &s->text[w.x];
    }

    // ---- pass 1: read the layout, match the function prototypes ----

    void scan_table(Scope& s, uint32_t n) {
        s.resize(n);
        for (uint32_t i = 0; i < n && !r.bad; ++i) {
            s.type[i] = r.u32();
            uint32_t t = s.type[i];
            if (!(t & T_REFCOUNTED) || t == T_ARRAY || t == 0x0A000080 || t == 0x08000400) continue;
            s.init[i] = pos();
            char b[5];
            r.get(b, 5);
            uint32_t end = r.u32();
            if (r.bad || b[4] != 0 || end > fs.data->size() || end < pos()) { r.bad = true; break; }
            std::string tg(b, 4);
            if (tg == "STRI") {
                uint32_t len = r.u32();
                if (pos() + len > end) { r.bad = true; break; }
                s.text[i].assign(reinterpret_cast<const char*>(fs.data->data() + pos()), len);
            } else if (tg == "TABI") {
                s.root[i] = r.u32() != 0;
            } else if (tg == "NTCI" || tg == "CLSI") {
                s.text[i] = name_record();
            } else if (tg == "CLOI" || tg == "WEKI") {
                s.link[i] = value();
            }
            seek(end);
        }
    }

    void scan_contents(Scope& s) {
        for (uint32_t i = 0; i < s.type.size() && !r.bad; ++i) {
            uint32_t t = r.u32();
            if (t != s.type[i]) { r.bad = true; break; }
            s.content[i] = pos();
            uint32_t end = 0;
            switch (t) {
            case T_INT: case T_FLOAT: case T_BOOL: r.u32(); break;
            case T_TABLE: if (tag("TABL", &end)) seek(end); break;
            case T_ARRAY: if (tag("ARRY", &end)) seek(end); break;
            case T_CLOSURE: if (tag("CLOS", &end)) seek(end); break;
            case T_INSTANCE: if (tag("INST", &end)) seek(end); break;
            case T_PROTO: if (tag("FUNC", &end)) { match_proto(s, i, end); seek(end); } break;
            case T_THREAD: if (tag("THRD", &end)) { scan_thread(s, i); seek(end); } break;
            default: break;
            }
        }
    }

    void scan_thread(Scope& s, uint32_t i) {
        uint32_t n = r.u32(), ninst = r.u32();
        if (n > 10000000 || ninst > n) { r.bad = true; return; }
        auto local = std::make_unique<Scope>();
        scan_table(*local, n);
        scan_contents(*local);
        for (uint32_t k = 0; k < ninst && !r.bad; ++k) {
            uint32_t idx = r.u32();
            size_t at = pos();
            uint32_t end;
            if (!tag("INRE", &end)) return;
            local->resets.emplace_back(idx, at);
            seek(end);
        }
        s.tail[i] = pos();
        s.local[i] = std::move(local);
    }

    void match_proto(Scope& s, uint32_t i, uint32_t end) {
        Val src = value(), nm = value();
        uint32_t len = r.u32();
        if (r.bad || pos() + len > end || len % sizeof(SQInstruction)) { r.bad = true; return; }
        const uint8_t* code = fs.data->data() + pos();
        seek(pos() + len + 32 + 12);  // bytecode, SHA-256 of it, stack size and two flags
        // Counts from the FNCI record: [0] instructions [5] line infos [6] local variables.
        uint32_t counts[8] = {};
        {
            size_t back = pos();
            seek(s.init[i] + 9);
            for (uint32_t& c : counts) c = r.u32();
            seek(back);
        }
        for (uint32_t k = 0; k < counts[6] && !r.bad; ++k) {
            value();
            r.u32(); r.u32(); r.u32();
        }
        std::vector<int32_t> lines(size_t(counts[5]) * 2);
        for (auto& x : lines) x = i32();
        if (r.bad) return;
        const std::string* source = text_of(src, s);
        const std::string* fname = text_of(nm, s);
        if (!source) { ++failures; return; }
        auto& list = file_protos[*source];
        if (list.empty()) {
            proto_by_key(v, *source + "#");  // loads the script if needed
            for (auto& [p, key] : protos().key_of)
                if (file_of_key(key) == *source) list.push_back(const_cast<SQFunctionProto*>(p));
        }
        for (SQFunctionProto* p : list) {
            if (size_t(p->_ninstructions) * sizeof(SQInstruction) != len) continue;
            if (memcmp(p->_instructions, code, len) != 0) continue;
            if (SQUnsignedInteger(p->_nlineinfos) * 2 != lines.size()) continue;
            bool same = true;
            for (SQInteger k = 0; k < p->_nlineinfos && same; ++k)
                same = p->_lineinfos[k]._line == lines[size_t(k) * 2] && p->_lineinfos[k]._op == lines[size_t(k) * 2 + 1];
            if (!same) continue;
            bool named = type(p->_name) == OT_STRING;
            if (named != (fname != nullptr) || (named && to_std(p->_name) != *fname)) continue;
            s.proto[i] = p;
            return;
        }
        fprintf(stderr, "[load] Windows save: function %s of %s not found in the scripts\n",
                fname ? fname->c_str() : "(anonymous)", source->c_str());
        ++failures;
    }

    // ---- pass 2: objects ----

    void build(Scope& s, const SQObjectPtr& recreate_cb) {
        uint32_t n = uint32_t(s.type.size());
        auto set = [&](uint32_t i, const SQObjectPtr& o) { s.obj[i] = o; s.present[i] = 1; };
        for (uint32_t i = 0; i < n; ++i) {
            switch (s.type[i]) {
            case T_STRING: set(i, str(ss, moved(s.text[i]))); break;
            case T_TABLE: set(i, s.root[i] ? v->_roottable : SQObjectPtr(SQTable::Create(ss, 0))); break;
            case T_ARRAY: set(i, SQObjectPtr(SQArray::Create(ss, 0))); break;
            case T_PROTO: if (s.proto[i]) set(i, SQObjectPtr(s.proto[i])); break;
            case T_NATIVE: {
                auto it = native_by_name.find(s.text[i]);
                if (it != native_by_name.end()) set(i, it->second);
                else ++missing;  // natives the original reader cannot name either (methods...)
                break;
            }
            case T_CLASS: {
                auto it = names.class_by_name.find(s.text[i]);
                if (it != names.class_by_name.end()) set(i, it->second);
                else {
                    // Engine classes this port does not define (3D, physics...): as
                    // in the original, table slots that would get them keep theirs.
                    absent_classes += (absent_classes.empty() ? "" : " ") + s.text[i];
                    ++missing;
                }
                break;
            }
            case T_THREAD: {
                sq_newthread(v, 64);
                set(i, v->GetUp(-1));
                v->Pop();
                break;
            }
            default: break;
            }
        }
        for (uint32_t i = 0; i < n; ++i) {
            if (s.type[i] != T_CLOSURE) continue;
            SQObjectPtr p;
            if (resolve(s.link[i], s, &p) && type(p) == OT_FUNCPROTO)
                set(i, SQObjectPtr(SQClosure::Create(ss, _funcproto(p))));
            else
                ++failures;
        }
        // Instances, in table order: the recreate callback reads its data from the file.
        for (uint32_t i = 0; i < n && !r.bad; ++i) {
            if (s.type[i] != T_INSTANCE) continue;
            seek(s.init[i] + 9);
            SQObjectPtr got;
            if (!call_callback(v, recreate_cb, nullptr, &got)) {
                fprintf(stderr, "[load] recreate callback failed\n");
                r.bad = true;
                break;
            }
            if (type(got) == OT_INSTANCE) set(i, got);
            else ++missing;  // a type the scripts do not rebuild (engine object...)
        }
        for (uint32_t i = 0; i < n; ++i) {
            if (s.type[i] != T_WEAKREF) continue;
            SQObjectPtr target;
            if (resolve(s.link[i], s, &target) && ISREFCOUNTED(type(target)))
                set(i, SQObjectPtr(_refcounted(target)->GetWeakRef(type(target))));
        }
        for (auto& [i, local] : s.local) build(*local, recreate_cb);
    }

    // The object a value names; false when it is missing.
    bool resolve(const Val& w, Scope& cur, SQObjectPtr* out) {
        *out = SQObjectPtr();
        switch (w.kind) {
        case 0:
            switch (w.type) {
            case T_INT: *out = SQObjectPtr(SQInteger(int32_t(w.x))); break;
            case T_FLOAT: { float f; memcpy(&f, &w.x, 4); *out = SQObjectPtr(SQFloat(f)); break; }
            case T_BOOL: *out = SQObjectPtr(w.x != 0); break;
            default: break;
            }
            return true;
        case 1:
        case 2: {
            Scope* s = scope_of(w, cur);
            if (w.x >= s->obj.size() || !s->present[w.x]) return false;
            *out = s->obj[w.x];
            return true;
        }
        default: return false;
        }
    }

    bool value_to(Scope& cur, SQObjectPtr* out) { return resolve(value(), cur, out); }

    // ---- pass 3: contents ----

    void fill(Scope& s, const SQObjectPtr& recreate_cb, const SQObjectPtr& reset_cb, const SQObjectPtr& error_cb) {
        for (uint32_t i = 0; i < s.type.size() && !r.bad; ++i) {
            uint32_t end;
            switch (s.type[i]) {
            case T_TABLE: {
                seek(s.content[i]);
                if (!tag("TABL", &end)) return;
                int32_t m = i32();
                bool is_root = s.root[i] != 0;
                SQTable* t = _table(s.obj[i]);
                for (int32_t k = 0; k < m && !r.bad; ++k) {
                    SQObjectPtr key, val;
                    bool hk = value_to(s, &key), hv = value_to(s, &val);
                    // The root table is merged: classes stay the live ones, and the
                    // slots whose object was not saved (persistent tables) keep theirs.
                    if (!hk || !hv || type(key) == OT_NULL || (is_root && type(val) == OT_CLASS)) continue;
                    t->NewSlot(key, val);
                }
                if (pos() < end) {
                    SQObjectPtr d;
                    if (value_to(s, &d) && !is_root && type(d) == OT_TABLE) t->SetDelegate(_table(d));
                }
                seek(end);
                break;
            }
            case T_ARRAY: {
                seek(s.content[i]);
                if (!tag("ARRY", &end)) return;
                int32_t m = i32();
                if (m < 0 || m > 100000000) { r.bad = true; return; }
                SQArray* a = _array(s.obj[i]);
                a->_values.resize(SQUnsignedInteger(m));
                for (int32_t k = 0; k < m && !r.bad; ++k) {
                    SQObjectPtr val;
                    value_to(s, &val);
                    a->_values[SQUnsignedInteger(k)] = val;
                }
                seek(end);
                break;
            }
            case T_CLOSURE: {
                seek(s.content[i]);
                if (!tag("CLOS", &end)) return;
                SQObjectPtr env;
                value_to(s, &env);
                std::vector<SQObjectPtr> outers, defs;
                for (int32_t k = 0, m = i32(); k < m && !r.bad; ++k) { SQObjectPtr o; value_to(s, &o); outers.push_back(o); }
                for (int32_t k = 0, m = i32(); k < m && !r.bad; ++k) { SQObjectPtr o; value_to(s, &o); defs.push_back(o); }
                if (s.present[i] && type(s.obj[i]) == OT_CLOSURE) {
                    SQClosure* c = _closure(s.obj[i]);
                    c->_env = env;
                    for (auto& o : outers) c->_outervalues.push_back(o);
                    for (auto& o : defs) c->_defaultparams.push_back(o);
                }
                seek(end);
                break;
            }
            case T_INSTANCE: {
                seek(s.content[i]);
                if (!tag("INST", &end)) return;
                if (s.present[i] && type(s.obj[i]) == OT_INSTANCE) {
                    int32_t m = i32();
                    for (int32_t k = 0; k < m && !r.bad; ++k) {
                        uint32_t len = r.u32();
                        if (pos() + len > end) { r.bad = true; break; }
                        SQObjectPtr key = str(ss, std::string(reinterpret_cast<const char*>(fs.data->data() + pos()), len));
                        seek(pos() + len);
                        SQObjectPtr val;
                        if (value_to(s, &val)) _instance(s.obj[i])->Set(key, val);
                    }
                }
                seek(end);
                break;
            }
            case T_THREAD: {
                auto it = s.local.find(i);
                if (it == s.local.end() || !s.present[i]) break;
                Scope& local = *it->second;
                fill(local, recreate_cb, reset_cb, error_cb);
                resets(local, reset_cb, error_cb);
                seek(s.tail.at(i));
                if (!thread_state(local, _thread(s.obj[i]))) ++failures;
                break;
            }
            default: break;
            }
        }
    }

    bool thread_state(Scope& local, SQVM* t) {
        ThreadState st;
        uint32_t size = r.u32();
        st.top = r.u32();
        st.base = r.u32();
        st.suspended = r.u32() != 0;
        st.suspended_root = r.u32() != 0;
        st.suspended_target = i32();
        st.suspended_traps = i32();
        st.svargs_size = u16();
        st.svargs_base = u16();
        r.u32();  // native calls in progress (0 for a suspended thread)
        value();  // temporary register
        uint32_t nv = r.u32();
        if (size > 10000000 || st.top > size || nv > 10000000) { r.bad = true; return false; }
        st.vargs.resize(nv);
        for (auto& o : st.vargs) value_to(local, &o);
        uint32_t nc = r.u32();
        r.u32();  // allocated call frames
        r.u32();  // call frame storage
        if (nc > 100000) { r.bad = true; return false; }
        st.frames.resize(nc);
        bool traps = false;
        for (auto& f : st.frames) {
            f.etraps = i32();
            f.prevstkbase = i32();
            f.prevtop = i32();
            f.target = i32();
            f.ncalls = i32();
            f.root = r.u32() != 0;
            f.vsize = u16();
            f.vbase = u16();
            f.ip = r.u32();
            value_to(local, &f.closure);
            // The exception traps themselves are not saved: a frame inside a
            // try block resumes without it.
            if (f.etraps) traps = true, f.etraps = 0;
        }
        st.stack.resize(size);
        for (auto& o : st.stack) value_to(local, &o);
        if (r.bad) return false;
        if (traps) fprintf(stderr, "[load] Windows save: a script thread loses its try blocks\n");
        return apply_thread(t, st);
    }

    // ---- pass 4: reset callbacks (engine state of each instance) ----

    void resets(Scope& s, const SQObjectPtr& reset_cb, const SQObjectPtr& error_cb) {
        for (auto& [idx, at] : s.resets) {
            if (r.bad) return;
            if (idx >= s.obj.size() || !s.present[idx] || type(s.obj[idx]) != OT_INSTANCE) continue;
            seek(at + 5);
            g_record_end = r.u32();
            bool ok = call_callback(v, reset_cb, &s.obj[idx], nullptr);
            g_record_end = 0;
            if (!ok) {
                ++failures;
                SQObjectPtr res;
                call_callback(v, error_cb, &s.obj[idx], &res);
            }
        }
    }

    int run(const SQObjectPtr& recreate_cb, const SQObjectPtr& reset_cb, const SQObjectPtr& error_cb) {
        uint32_t end;
        auto t0 = std::chrono::steady_clock::now();
        char b[5];
        r.get(b, 5);
        if (memcmp(b, "ROOT", 5) != 0) return -2;
        uint32_t n = r.u32(), ninst = r.u32();
        if (r.bad || n == 0 || n > 50000000 || ninst > n) return -2;
        r.get(b, 5);
        if (memcmp(b, "INSC", 5) != 0) return -2;
        scan_table(global, n);
        r.get(b, 5);
        if (r.bad || memcmp(b, "REFT", 5) != 0) {
            fprintf(stderr, "[load] Windows save: unreadable object table\n");
            return -2;
        }
        scan_contents(global);
        r.get(b, 5);
        if (r.bad || memcmp(b, "INSR", 5) != 0) {
            fprintf(stderr, "[load] Windows save: unreadable contents\n");
            return -2;
        }
        for (uint32_t k = 0; k < ninst && !r.bad; ++k) {
            uint32_t idx = r.u32();
            size_t at = pos();
            if (!tag("INRE", &end)) break;
            global.resets.emplace_back(idx, at);
            seek(end);
        }
        if (r.bad) return -2;
        size_t stream_end = pos();

        build(global, recreate_cb);
        if (r.bad) return -2;
        if (!absent_classes.empty()) fprintf(stderr, "[load] Windows save: classes not here: %s\n", absent_classes.c_str());
        fill(global, recreate_cb, reset_cb, error_cb);
        if (r.bad) {
            fprintf(stderr, "[load] Windows save: contents could not be applied\n");
            return -2;
        }
        resets(global, reset_cb, error_cb);
        if (r.bad) return -2;
        seek(stream_end);
        long ms = long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
        fprintf(stdout, "[load] Windows save: %u objects, %u instances, %d not rebuilt, %d failures, %ld ms\n", n,
                ninst, missing, failures, ms);
        return failures ? -1 : 0;
    }
};

}  // namespace wsave

// ---- natives -------------------------------------------------------------------------

SQObjectPtr arg_obj(HSQUIRRELVM v, SQInteger i) {
    return sq_gettop(v) >= i ? stack_get(v, i) : SQObjectPtr();
}

// CreateReferenceTable(order_function, ignored_instances)
SQInteger n_CreateReferenceTable(HSQUIRRELVM v) {
    RefTable& t = reftable();
    t = RefTable();
    t.order_fn = arg_obj(v, 2);
    SQObjectPtr ign = arg_obj(v, 3);
    if (type(ign) == OT_ARRAY)
        for (SQUnsignedInteger i = 0; i < _array(ign)->_values.size(); ++i) {
            const SQObjectPtr& o = _array(ign)->_values[i];
            if (!ISREFCOUNTED(type(o))) continue;
            t.ignored.push_back(o);
            t.ignore.insert(_refcounted(o));
        }
    {
        SQTable* root = _table(v->_roottable);
        SQObjectPtr key, val;
        SQInteger idx = 0;
        while ((idx = root->Next(false, SQObjectPtr(idx), key, val)) != -1)
            if (type(key) == OT_STRING && ISREFCOUNTED(type(val)) && t.ignore.count(_refcounted(val)))
                t.ignore_key.emplace(_refcounted(val), to_std(key));
    }
    t.saver = std::make_shared<Saver>(v);
    t.saver->discover();
    return 0;
}

SQInteger n_ClearReferenceTable(HSQUIRRELVM) {
    reftable() = RefTable();
    return 0;
}

// SerializeRootTable(file_nut_name, recreate_callback, reset_callback): >= 0 on success.
SQInteger n_SerializeRootTable(HSQUIRRELVM v) {
    FileStream fs;
    HSQOBJECT keep;
    if (!nut_file_stream(v, args(v, 2), true, fs, &keep)) {
        fprintf(stderr, "[save] file %s is not open for writing\n", args(v, 2).c_str());
        return ret(v, -1);
    }
    std::shared_ptr<Saver> saver = reftable().saver;
    bool ok = false;
    shots().clear();
    auto t0 = std::chrono::steady_clock::now();
    if (saver) ok = saver->run(fs, arg_obj(v, 3), arg_obj(v, 4));
    else fprintf(stderr, "[save] SerializeRootTable without CreateReferenceTable\n");
    fprintf(stdout, "[save] %zu KB written in %.1f ms\n", *fs.pos / 1024,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    report_shots("save");
    sq_release(v, &keep);
    return ret(v, ok ? 0 : -1);
}

// DeserializeRootTable(file_nut_name, recreate_callback, reset_callback, error_callback):
// 0 on success, -1 when some objects could not be restored, -2 when the data is unusable.
SQInteger n_DeserializeRootTable(HSQUIRRELVM v) {
    FileStream fs;
    HSQOBJECT keep;
    if (!nut_file_stream(v, args(v, 2), false, fs, &keep)) {
        fprintf(stderr, "[load] file %s is not open for reading\n", args(v, 2).c_str());
        return ret(v, -2);
    }
    int result;
    shots().clear();
    if (*fs.pos + 5 <= fs.data->size() && memcmp(fs.data->data() + *fs.pos, "ROOT", 5) == 0) {
        wsave::WinLoader l(v, fs);  // a save of the Windows engine
        result = l.run(arg_obj(v, 3), arg_obj(v, 4), arg_obj(v, 5));
    } else {
        Loader l(v, fs);
        result = l.run(arg_obj(v, 3), arg_obj(v, 4), arg_obj(v, 5));
    }
    report_shots("load");
    sq_release(v, &keep);
    return ret(v, result);
}

}  // namespace

// serialize(file_nut_name) / deserialize(file_nut_name) of engine objects
// (SQSprite, SQText): called at the end of the reset callbacks, after the scripts
// have replayed the object's last actions. The replay restores everything this
// port keeps for a sprite or a text but the picture of a screen copy, which is
// the only thing in the block: "NSER", u32 payload size, payload (see the top of
// this file). Returns a BOOL (scripts throw on 0).

namespace {

constexpr int kShotLevel = 1;  // zstd level: more is slower for a few per cent

bool is_screen_picture(const Sprite& s) {
    const Texture* t = s.tex.get();
    return s.kind == SpriteKind::Image && t && t->path == "SCREEN" && t->w > 0 && t->h > 0 &&
           t->rgba.size() == size_t(t->w) * t->h * 4;
}

void put32(Bytes& b, uint32_t x) {
    for (int i = 0; i < 4; ++i) b.push_back(uint8_t(x >> (8 * i)));
}

uint32_t get32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

// Lossless prediction before zstd, which alone gains little on game pictures
// (half the size with it): each channel is predicted from its left, upper and
// upper-left neighbours (median predictor of LOCO-I, 0 outside the picture),
// the red and blue residuals are taken relative to the green one, and the
// residuals are stored as four planes: G, R - G, B - G, A (all modulo 256).
int predict(int l, int u, int ul) {
    int hi = std::max(l, u), lo = std::min(l, u);
    return ul >= hi ? lo : ul <= lo ? hi : l + u - ul;
}

Bytes shot_encode(const uint8_t* px, int w, int h) {
    size_t n = size_t(w) * h;
    Bytes out(n * 4);
    uint8_t* plane[4] = {out.data() + n, out.data(), out.data() + 2 * n, out.data() + 3 * n};  // R G B A
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            size_t i = size_t(y) * w + x;
            uint8_t res[4];
            for (int c = 0; c < 4; ++c) {
                int l = x ? px[(i - 1) * 4 + c] : 0, u = y ? px[(i - w) * 4 + c] : 0;
                int ul = x && y ? px[(i - w - 1) * 4 + c] : 0;
                res[c] = uint8_t(px[i * 4 + c] - predict(l, u, ul));
            }
            plane[0][i] = uint8_t(res[0] - res[1]);
            plane[1][i] = res[1];
            plane[2][i] = uint8_t(res[2] - res[1]);
            plane[3][i] = res[3];
        }
    return out;
}

void shot_decode(const uint8_t* in, int w, int h, uint8_t* px) {
    size_t n = size_t(w) * h;
    const uint8_t* plane[4] = {in + n, in, in + 2 * n, in + 3 * n};
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            size_t i = size_t(y) * w + x;
            uint8_t g = plane[1][i];
            uint8_t res[4] = {uint8_t(plane[0][i] + g), g, uint8_t(plane[2][i] + g), plane[3][i]};
            for (int c = 0; c < 4; ++c) {
                int l = x ? px[(i - 1) * 4 + c] : 0, u = y ? px[(i - w) * 4 + c] : 0;
                int ul = x && y ? px[(i - w - 1) * 4 + c] : 0;
                px[i * 4 + c] = uint8_t(res[c] + predict(l, u, ul));
            }
        }
}

// Payload for a screen copy: its pixels, or a reference to the same picture
// written earlier in this save.
void write_shot(Bytes& out, const std::shared_ptr<Texture>& t) {
    ShotTable& tab = shots();
    for (size_t id = 0; id < tab.list.size(); ++id) {
        const Texture& o = *tab.list[id];
        if (&o == t.get() || (o.w == t->w && o.h == t->h && o.rgba == t->rgba)) {
            out.insert(out.end(), {'S', 'R', 'E', 'F'});
            put32(out, uint32_t(id));
            return;
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    Bytes planes = shot_encode(t->rgba.data(), t->w, t->h);
    Bytes z(ZSTD_compressBound(planes.size()));
    size_t n = ZSTD_compress(z.data(), z.size(), planes.data(), planes.size(), kShotLevel);
    if (ZSTD_isError(n)) return;
    tab.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    tab.stored += n;
    out.insert(out.end(), {'S', 'C', 'R', 'N'});
    put32(out, uint32_t(tab.list.size()));
    put32(out, uint32_t(t->w));
    put32(out, uint32_t(t->h));
    put32(out, uint32_t(n));
    out.insert(out.end(), z.begin(), z.begin() + n);
    tab.list.push_back(t);
}

// The picture of a payload, or null (unknown kind, damaged data).
std::shared_ptr<Texture> read_shot(const uint8_t* p, size_t n) {
    ShotTable& tab = shots();
    if (n >= 8 && memcmp(p, "SREF", 4) == 0) {
        uint32_t id = get32(p + 4);
        return id < tab.list.size() ? tab.list[id] : nullptr;
    }
    if (n < 20 || memcmp(p, "SCRN", 4) != 0) return nullptr;
    uint32_t id = get32(p + 4), w = get32(p + 8), h = get32(p + 12), zn = get32(p + 16);
    if (id > 4096 || w == 0 || h == 0 || w > 8192 || h > 8192 || 20 + size_t(zn) > n) return nullptr;
    auto t0 = std::chrono::steady_clock::now();
    auto t = std::make_shared<Texture>();
    t->path = "SCREEN";
    t->w = int(w);
    t->h = int(h);
    t->keep_pixels = true;
    t->rgba.resize(size_t(w) * h * 4);
    Bytes planes(t->rgba.size());
    size_t got = ZSTD_decompress(planes.data(), planes.size(), p + 20, zn);
    if (ZSTD_isError(got) || got != planes.size()) return nullptr;
    shot_decode(planes.data(), int(w), int(h), t->rgba.data());
    tab.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    tab.stored += zn;
    if (tab.list.size() <= id) tab.list.resize(id + 1);
    tab.list[id] = t;
    return t;
}

// The engine part of a Windows reset record ends, for a screen copy, with its
// pixels: u32 (its own position in the stream), u32 byte count = w*h*4, then
// w*h RGBA pixels, rows top first, up to the end of the record. Seen on the
// menu's copies of the game screen (1024 x 576) in all four Windows saves;
// the blocks before it (renderer state) are not read.
std::shared_ptr<Texture> read_windows_shot(const Bytes& d, size_t from, size_t end, int w, int h) {
    size_t n = size_t(w) * h * 4;
    if (w <= 0 || h <= 0 || end > d.size() || end < from + 8 + n) return nullptr;
    size_t q = end - n - 8;
    if (get32(&d[q]) != q || get32(&d[q + 4]) != n) return nullptr;
    auto t = std::make_shared<Texture>();
    t->path = "SCREEN";
    t->w = w;
    t->h = h;
    t->keep_pixels = true;
    t->rgba.assign(d.begin() + long(q + 8), d.begin() + long(end));
    shots().list.push_back(t);
    shots().stored += n;
    return t;
}

// The scripts' replay made the sprite a screen copy again (taken at the next
// draw): give it the saved picture instead.
void restore_shot(Sprite& s, std::shared_ptr<Texture> t) {
    if (!t || !s.capture_pending) return;
    set_screen_copy(s, std::move(t));
}

}  // namespace

SQInteger node_serialize(HSQUIRRELVM v) {
    FileStream fs;
    HSQOBJECT keep;
    if (!nut_file_stream(v, args(v, 2), true, fs, &keep)) return retb(v, false);
    const Sprite& s = self<SpriteObj>(v)->s;
    Bytes payload;
    if (is_screen_picture(s)) write_shot(payload, s.tex);
    Writer w;
    w.s = fs;
    w.put("NSER", 4);
    w.u32(uint32_t(payload.size()));
    w.put(payload.data(), payload.size());
    sq_release(v, &keep);
    return retb(v, true);
}

SQInteger node_deserialize(HSQUIRRELVM v) {
    FileStream fs;
    HSQOBJECT keep;
    if (!nut_file_stream(v, args(v, 2), false, fs, &keep)) return retb(v, false);
    Sprite& s = self<SpriteObj>(v)->s;
    if (wsave::g_record_end) {
        // Engine part of a Windows reset record: a block of offsets into the record
        // (and, for screen copies, their pixels); the rest is made unnecessary by
        // the scripts' replay. The loader moves to the next record itself.
        size_t end = std::min(wsave::g_record_end, fs.data->size());
        int x, y, w, h;
        if (s.capture_pending && screen_copy_rect(s, 1024, 576, x, y, w, h))
            restore_shot(s, read_windows_shot(*fs.data, *fs.pos, end, w, h));
        *fs.pos = end;
        sq_release(v, &keep);
        return retb(v, true);
    }
    Reader r;
    r.s = fs;
    char tag[4];
    r.get(tag, 4);
    uint32_t n = r.u32();
    bool ok = !r.bad && memcmp(tag, "NSER", 4) == 0 && *fs.pos + n <= fs.data->size();
    if (ok) {
        if (n) restore_shot(s, read_shot(fs.data->data() + *fs.pos, n));
        *fs.pos += n;
    }
    sq_release(v, &keep);
    return retb(v, ok);
}

void register_script_protos(HSQUIRRELVM v, const std::string& path) {
    SQObjectPtr& top = v->GetUp(-1);
    if (type(top) != OT_CLOSURE) return;
    SQFunctionProto* p = _funcproto(_closure(top)->_function);
    protos().keep.push_back(SQObjectPtr(p));
    walk_protos(p, path + "#");
}

void clear_save_state() {
    reftable() = RefTable();
    protos() = ProtoRegistry();
}

void register_save_natives(ScriptHost&, HSQUIRRELVM v) {
    define_function(v, "CreateReferenceTable", n_CreateReferenceTable);
    define_function(v, "ClearReferenceTable", n_ClearReferenceTable);
    define_function(v, "SerializeRootTable", n_SerializeRootTable);
    define_function(v, "DeserializeRootTable", n_DeserializeRootTable);
}

}  // namespace diesel
