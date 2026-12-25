/* The frosted backdrop of the glass designs: a strongly blurred, small copy of a picture. */
#pragma once

#include <obs-module.h>

namespace zoominator_glass {

/* What one user of the blur keeps between frames. All calls need the graphics context. */
struct Backdrop {
	gs_effect_t *effect = nullptr;
	gs_texrender_t *quarter = nullptr, *ping = nullptr, *pong = nullptr;
};

/* A blurred copy of source, an eighth of cx x cy. Null when there is no source (OBS draws some previews straight
 * to the screen, which cannot be read back) or the shader did not load. The caller has sRGB writing enabled. */
gs_texture_t *blurred(Backdrop &b, gs_texture_t *source, uint32_t cx, uint32_t cy);

void release(Backdrop &b);

} // namespace zoominator_glass
