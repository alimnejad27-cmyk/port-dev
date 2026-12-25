#include "glass.hpp"

#include <graphics/vec2.h>
#include <graphics/vec4.h>

#include <algorithm>

#include "plugin-support.h"

namespace zoominator_glass {
namespace {

/* Draws source through one technique of the blur shader into a picture of w x h. */
gs_texture_t *pass(Backdrop &b, gs_texrender_t *target, gs_texture_t *source, const char *technique, float dx, float dy,
		   uint32_t w, uint32_t h)
{
	gs_texrender_reset(target);
	if (!gs_texrender_begin(target, w, h))
		return nullptr;
	gs_ortho(0.0f, (float)w, 0.0f, (float)h, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_enable_blending(false);
	vec2 offset;
	vec2_set(&offset, dx, dy);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(b.effect, "image"), source);
	gs_effect_set_vec2(gs_effect_get_param_by_name(b.effect, "offset"), &offset);
	while (gs_effect_loop(b.effect, technique))
		gs_draw_sprite(source, 0, w, h);
	gs_blend_state_pop();
	gs_texrender_end(target);
	return gs_texrender_get_texture(target);
}

} // namespace

gs_texture_t *blurred(Backdrop &b, gs_texture_t *source, uint32_t cx, uint32_t cy)
{
	if (!source || cx < 16 || cy < 16)
		return nullptr;
	if (!b.effect) {
		char *path = obs_module_file("glass_blur.effect");
		b.effect = path ? gs_effect_create_from_file(path, nullptr) : nullptr;
		bfree(path);
		if (!b.effect)
			return nullptr;
		b.quarter = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		b.ping = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		b.pong = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	}
	const uint32_t qw = cx / 4, qh = cy / 4;
	const uint32_t w = std::max(1u, cx / 8), h = std::max(1u, cy / 8);
	gs_texture_t *t = pass(b, b.quarter, source, "Box", 1.0f / (float)cx, 1.0f / (float)cy, qw, qh);
	if (t)
		t = pass(b, b.pong, t, "Box", 0.5f / (float)qw, 0.5f / (float)qh, w, h);
	for (int i = 0; i < 3 && t; ++i) {
		t = pass(b, b.ping, t, "Gauss", 1.0f / (float)w, 0.0f, w, h);
		if (t)
			t = pass(b, b.pong, t, "Gauss", 0.0f, 1.0f / (float)h, w, h);
	}
	return t;
}

void release(Backdrop &b)
{
	gs_texrender_destroy(b.quarter);
	gs_texrender_destroy(b.ping);
	gs_texrender_destroy(b.pong);
	gs_effect_destroy(b.effect);
	b = Backdrop();
}

} // namespace zoominator_glass
