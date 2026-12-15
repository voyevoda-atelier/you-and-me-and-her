// Headless builds have no GL context: textures are never uploaded.
namespace diesel {
void release_gl_texture(unsigned) {}
}  // namespace diesel
