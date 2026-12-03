#include "scene_manager.h"
// ─── SceneManager implementation ─────────────────────────────────────────────
// All rendering logic is now inlined in scene_manager.h (GX2-based).
// This translation unit is kept as the designated home for any out-of-line
// definitions that grow too large for header-only, or for explicit template
// instantiations in future milestones.
//
// The old SDL_RenderGeometry-based render(), renderUi(), getTexture(),
// resolveTexturePath() and releaseTextureCache() implementations have been
// replaced by the GX2Renderer pipeline defined in:
//   ports/wiiu/src/gfx/gx2_renderer.h      — hardware draw calls
//   ports/wiiu/src/gfx/gx2_texture_cache.h — texture loading
//   ports/wiiu/src/gfx/mesh_gpu_buffer.h   — persistent VBO/IBO
//
// Key differences:
//   • renderTV() / renderDRC() replace render().
//   • No per-frame std::vector allocation for vertices/indices.
//   • Hardware Z-test replaces CPU painter sort and triangle depth sort.
//   • Textures live in MEM2 as GX2Texture; samplers are bilinear/aniso ×4.
//
// See docs/ARCHITECTURE.md §3 "GX2 rendering pipeline" for the full design.
