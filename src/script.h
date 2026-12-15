// Squirrel 2.2.4 host for the Diesel engine's compiled scripts.
#pragma once

#include <functional>
#include <map>
#include <set>
#include <string>

#include <squirrel.h>

#include "npk.h"

namespace diesel {

struct ScriptOptions {
    bool stub_missing = true;   // log and fake natives that are not implemented yet
    bool verbose_stubs = false; // print every stub access, not only the first one
    std::string save_root;      // what GetSavePathRoot() returns (APPDATA/Nitroplus/totono/1.00)
    // Opens a web page in the system's browser (SystemCall); empty in test runs
    // (hidden window, scripted input), where the request is only logged.
    std::function<bool(const std::string& url)> open_url;
    // Applies the display settings (applySystemConfig); empty on Android and in
    // test runs, where they are only kept.
    std::function<void()> apply_display;
};

class ScriptHost {
public:
    ScriptHost(Vfs& vfs, ScriptOptions opt);
    ~ScriptHost();

    HSQUIRRELVM vm() const { return vm_; }
    Vfs& vfs() { return vfs_; }

    // Loads a compiled .nut from the archives and pushes the closure on `v`.
    bool load(HSQUIRRELVM v, const std::string& path);
    // Runs a file once with the root table as `this` (engine's Import).
    bool run_file(HSQUIRRELVM v, const std::string& path);
    bool script_exists(const std::string& path);

    // Starts media/script/main.nut in its own thread; it suspends every frame.
    bool start_main();
    // Resumes the main thread for one frame. Returns false once it ended or failed.
    bool step();
    bool finished() const { return finished_; }
    void request_exit() { exit_requested_ = true; }
    bool exit_requested() const { return exit_requested_; }
    // RebootRequest: the game restarts itself. The original (totono_Steam.exe,
    // native at 0x401cc0, frame hook at 0x401c10, reset at 0x42e770) hides its
    // window, waits 3 s, then at the end of the frame destroys every engine
    // object and the Squirrel VM and boots main.nut again in the same process.
    // The caller does the same with a new ScriptHost (see main_sdl.cpp).
    void request_reboot() { reboot_requested_ = true; }
    bool reboot_requested() const { return reboot_requested_; }
    // SQApp.setCloseCallback: closing the window calls it (with the root table
    // as `this`) so that the game asks before quitting. Returns false when no
    // callback is set: the caller then quits directly.
    void set_close_callback(HSQUIRRELVM v, SQInteger idx);
    // Debugging aid (--eval): compiles and runs Squirrel source with the root
    // table as `this`, between two frames.
    void eval(const std::string& src);
    // Value of a Squirrel expression taken as a boolean (false when it fails).
    bool eval_bool(const std::string& expr);
    // Value of a Squirrel expression as text ("" when it fails or is null).
    std::string eval_string(const std::string& expr);
    bool request_close();

    void report_stubs();
    bool stubs_enabled() const { return opt_.stub_missing; }
    const ScriptOptions& options() const { return opt_; }

    // Natives that replace script placeholders (bindfunction.nut declares empty
    // functions that the engine overrides once the file has run).
    void bind_after_load(const std::string& name, SQFUNCTION fn) { bound_[name] = fn; }

    // Game clock: sum of the frame lengths (so that scripted runs with a fixed
    // frame length are reproducible), and length of the current frame.
    unsigned now_ms() const { return unsigned(clock_ms_); }
    float frame_ms() const { return frame_ms_; }
    void set_frame_ms(float ms) { frame_ms_ = ms; }

    // Called by the stub prelude.
    bool note_stub(const std::string& kind, const std::string& path);  // false: runaway loop
    // Counts the use of an engine feature (blend modes, filters...), listed by report_stubs().
    void note_feature(const std::string& what) { ++feature_hits_[what]; }

private:
    bool load_constants(HSQUIRRELVM v, const Bytes& data, size_t pos);
    void register_natives();
    void install_stubs();

    Vfs& vfs_;
    ScriptOptions opt_;
    HSQUIRRELVM vm_ = nullptr;
    HSQOBJECT main_thread_{};
    bool finished_ = false;
    bool exit_requested_ = false;
    bool reboot_requested_ = false;
    HSQOBJECT close_cb_{};
    bool has_close_cb_ = false;
    void apply_bound();

    std::set<std::string> imported_;
    std::map<std::string, SQFUNCTION> bound_;
    float frame_ms_ = 1000.f / 60.f;
    double clock_ms_ = 0;
    std::map<std::string, int> stub_hits_;
    std::map<std::string, int> feature_hits_;
    int stubs_this_frame_ = 0;
};

ScriptHost* host_of(HSQUIRRELVM v);

}  // namespace diesel
