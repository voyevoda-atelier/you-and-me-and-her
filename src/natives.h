// Native classes and functions exposed to the game scripts.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include <squirrel.h>

#include "bind.h"
#include "npk.h"

namespace diesel {

class ScriptHost;

void register_core_natives(ScriptHost& host, HSQUIRRELVM v);    // natives_core.cpp

// Display settings of the Config menu (SQApp getConfig_* / setConfig_*), kept
// by saveSystemConfig in <save root>/diesel-system.ini. On Android the window
// is the whole screen: full screen and window size do not apply there.
struct DisplayConfig {
    bool full = false;
    int w = 1024, h = 576;    // window size chosen (desktop)
    int fixed_aspect = 1;     // 1: keep 16:9 with black bars, 0: fill the screen
    int window_w = 0, window_h = 0;  // actual window size, set by the frontend
};
DisplayConfig& display_config();
void register_sprite_natives(ScriptHost& host, HSQUIRRELVM v);  // natives_sprite.cpp
void register_text_natives(ScriptHost& host, HSQUIRRELVM v);    // natives_text.cpp
void register_camera_natives(ScriptHost& host, HSQUIRRELVM v);  // natives_camera.cpp (SQCamera, SQScene)
void update_texts(float ms);                                     // typing, once per frame
void register_sound_natives(ScriptHost& host, HSQUIRRELVM v);   // natives_sound.cpp
void update_sounds();                                            // volumes, once per frame
std::vector<Method> app_sound_methods();                         // SQApp sound volumes
// Volume of a sound type x SOUND_TYPE_ALL x the given groups (movies, natives_sprite.cpp).
float sound_mix_volume(int type, const std::vector<std::string>& groups);
void update_effects(float ms);                                   // ripple phase, afterimage history
void update_movies(float ms);                                    // movie pictures and sound, once per frame
void register_save_natives(ScriptHost& host, HSQUIRRELVM v);    // natives_save.cpp
// Remembers the function prototypes of a script file just loaded (closure on top
// of the stack) so that saves can name them.
void register_script_protos(HSQUIRRELVM v, const std::string& path);
// serialize/deserialize methods of sprites and texts (natives_save.cpp).
SQInteger node_serialize(HSQUIRRELVM v);
SQInteger node_deserialize(HSQUIRRELVM v);
// Drops the references kept by the save code (before the VM is closed).
void clear_save_state();
// Restart of the game (RebootRequest), once the old ScriptHost is destroyed:
// clears what the natives keep outside the VM and logs the engine objects that
// outlived it (none expected).
void reset_engine_state();
size_t reset_sound_state();  // natives_sound.cpp
size_t live_texts();         // natives_text.cpp
void reset_generic_props();  // bind.cpp: values kept by the placeholder natives

// Contents and position of an open SQFile, shared with the save serializer.
struct FileStream {
    Bytes* data = nullptr;
    size_t* pos = nullptr;
};
// True for a path below the save folder (the only place written on disk).
bool path_in_save_root(HSQUIRRELVM v, const std::string& path);
// "<APPDATA>/Nitroplus/totono/1.00/..." (paths kept in Windows saves) -> save folder.
std::string save_path_from_windows(HSQUIRRELVM v, const std::string& path);
// Finds the file object of a CNutFile by its nut name (root slot or g_NutManager).
// `keep` receives a reference to the nut that the caller releases (sq_release).
bool nut_file_stream(HSQUIRRELVM v, const std::string& nut_name, bool writing, FileStream& out,
                     HSQOBJECT* keep);

}  // namespace diesel
