// Headless runner: mounts the game's archives and runs the scripts with
// logged stubs in place of the natives that are not implemented yet.
//
//   diesel-cli <game folder> [frames] [save folder]
//
// The save folder stands for <APPDATA>/Nitroplus/totono/1.00; nothing else is
// written to disk.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "npk.h"
#include "script.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <game folder> [frames] [save folder]\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string dir = argv[1];
    int frames = argc > 2 ? atoi(argv[2]) : 60;

    diesel::Vfs vfs;
    std::string keylog;
    if (vfs.find_keys(dir, &keylog) == 0)
        fprintf(stderr, "[vfs] no archive key: the game's .exe must be in %s\n", dir.c_str());
    fputs(keylog.c_str(), stdout);
    // Base archives first, the patch folder last so that it wins.
    const char* archives[] = {"system.npk", "script.npk", "font.npk", "cg.npk",
                              "sound.npk",  "voice.npk",  "dx.npk",   "patch/_base.npk"};
    for (const char* a : archives) {
        std::string err;
        if (!vfs.mount(dir + "/" + a, &err)) fprintf(stderr, "[vfs] %s\n", err.c_str());
    }
    fprintf(stdout, "[vfs] %zu archives mounted\n", vfs.archive_count());

    diesel::ScriptOptions opt;
    opt.save_root = argc > 3 ? argv[3] : "saves/1.00";
    while (opt.save_root.size() > 1 && opt.save_root.back() == '/') opt.save_root.pop_back();
    diesel::ScriptHost host(vfs, opt);
    bool ok = host.start_main();
    int f = 0;
    while (ok && f < frames && !host.exit_requested() && host.step()) ++f;
    fprintf(stdout, "[run] %s after %d frames\n",
            host.finished() ? "stopped" : "still running", f);
    host.report_stubs();
    return 0;
}
