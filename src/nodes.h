// Script objects that own a drawable node (SQSprite, SQText).
#pragma once

#include <vector>

#include "bind.h"
#include "sprite.h"

namespace diesel {

struct SpriteObj {
    Sprite s;
    explicit SpriteObj(HSQUIRRELVM v) : s(args(v, 2)) {}
};

// Members shared by every node: priority, move, fade, scale, rotate, colours,
// links, hit tests... (natives_sprite.cpp). Objects must derive from SpriteObj
// first so that the instance pointer is also a SpriteObj*.
const std::vector<Method>& node_methods();

}  // namespace diesel
