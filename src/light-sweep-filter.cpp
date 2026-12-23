#include "light-sweep-filter.hpp"

#include <obs-frontend-api.h>
#include <graphics/graphics.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <util/bmem.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace zoominator_sweep {
namespace {

constexpr const char *kId = "zoominator_light_sweep";
constexpr const char *kEffectFile = "light_sweep.effect";

constexpr const char *kDuration = "duration_ms";
constexpr const char *kDirection = "direction";
constexpr const char *kWidth = "width_pct";
constexpr const char *kIntensity = "intensity_pct";
constexpr const char *kLine = "line_pct";
constexpr const char *kStyle = "style";
constexpr const char *kHalo = "halo_pct";
constexpr const char *kLightColor = "light_color";
constexpr const char *kPlay = "play_now";

/* The way the band travels, as the side or corner it comes from. The vector is the travel direction (pixels, y
 * down). Index 0 is the default: from the top left corner to the bottom right one. */
constexpr int kDirCount = 8;
constexpr const char *kDirNames[kDirCount] = {"LightSweep.Dir.TopLeft",    "LightSweep.Dir.TopRight",
					      "LightSweep.Dir.BottomLeft", "LightSweep.Dir.BottomRight",
					      "LightSweep.Dir.Top",        "LightSweep.Dir.Bottom",
					      "LightSweep.Dir.Left",       "LightSweep.Dir.Right"};

vec2 travelDir(int index)
{
	const float k = 0.70710678f;
	static const float dirs[kDirCount][2] = {{k, k},       {-k, k},       {k, -k},      {-k, -k},
						 {0.0f, 1.0f}, {0.0f, -1.0f}, {1.0f, 0.0f}, {-1.0f, 0.0f}};
	vec2 v;
	const int i = std::clamp(index, 0, kDirCount - 1);
	vec2_set(&v, dirs[i][0], dirs[i][1]);
	return v;
}

/* OBS colour settings are 0xAABBGGRR: a clean white with a faint cool tint. */
constexpr uint32_t kDefaultLight = 0xFFFFF6F0;

struct SweepData {
	obs_source_t *context = nullptr;
	gs_effect_t *effect = nullptr;
	gs_eparam_t *pProgress = nullptr, *pSize = nullptr, *pDir = nullptr, *pWidth = nullptr, *pIntensity = nullptr,
		    *pLine = nullptr, *pLight = nullptr, *pAction = nullptr, *pHalo = nullptr;

	/* Written by the main thread (update), read by the graphics thread; plain values, a torn read at worst shows
	 * one odd frame. */
	std::atomic<float> durationSec{1.8f};
	std::atomic<int> direction{0};
	std::atomic<float> width{0.30f};
	std::atomic<float> intensity{0.35f};
	std::atomic<float> line{0.6f};
	std::atomic<int> style{1};
	std::atomic<float> halo{0.6f};
	std::atomic<uint32_t> lightColor{kDefaultLight};

	/* Start time of the running animation in os_gettime_ns(), 0 = not playing. */
	std::atomic<uint64_t> startNs{0};
};

std::mutex g_registryMutex;
std::vector<SweepData *> g_instances;
obs_hotkey_id g_hotkeyId = OBS_INVALID_HOTKEY_ID;

void play(SweepData *d)
{
	uint64_t now = os_gettime_ns();
	if (now == 0)
		now = 1;
	d->startNs.store(now, std::memory_order_release);
}

void playAll()
{
	std::lock_guard<std::mutex> lock(g_registryMutex);
	for (SweepData *d : g_instances)
		play(d);
}

const char *getName(void *)
{
	return obs_module_text("LightSweep.Name");
}

void loadEffect(SweepData *d)
{
	char *path = obs_module_file(kEffectFile);
	if (!path) {
		blog(LOG_WARNING,
		     "[Zoominator] Light sweep: could not locate %s (is the plugin data folder installed?)",
		     kEffectFile);
		return;
	}

	obs_enter_graphics();
	char *error = nullptr;
	d->effect = gs_effect_create_from_file(path, &error);
	if (!d->effect) {
		blog(LOG_WARNING, "[Zoominator] Light sweep: shader failed to load from %s: %s", path,
		     error ? error : "(no message)");
	} else {
		d->pProgress = gs_effect_get_param_by_name(d->effect, "progress");
		d->pSize = gs_effect_get_param_by_name(d->effect, "size_px");
		d->pDir = gs_effect_get_param_by_name(d->effect, "sweep_dir");
		d->pWidth = gs_effect_get_param_by_name(d->effect, "band_width");
		d->pIntensity = gs_effect_get_param_by_name(d->effect, "intensity");
		d->pLine = gs_effect_get_param_by_name(d->effect, "line_gain");
		d->pLight = gs_effect_get_param_by_name(d->effect, "light_color");
		d->pAction = gs_effect_get_param_by_name(d->effect, "action");
		d->pHalo = gs_effect_get_param_by_name(d->effect, "halo_gain");
		if (!d->pProgress || !d->pSize || !d->pDir || !d->pWidth || !d->pIntensity || !d->pLine || !d->pLight ||
		    !d->pAction || !d->pHalo) {
			blog(LOG_WARNING, "[Zoominator] Light sweep: %s is missing expected parameters", kEffectFile);
			gs_effect_destroy(d->effect);
			d->effect = nullptr;
		}
	}
	obs_leave_graphics();

	bfree(error);
	bfree(path);
}

void update(void *data, obs_data_t *settings)
{
	auto *d = static_cast<SweepData *>(data);
	d->durationSec = (float)std::clamp<long long>(obs_data_get_int(settings, kDuration), 300, 10000) / 1000.0f;
	d->direction = (int)std::clamp<long long>(obs_data_get_int(settings, kDirection), 0, kDirCount - 1);
	d->width = (float)std::clamp<long long>(obs_data_get_int(settings, kWidth), 8, 80) / 100.0f;
	d->intensity = (float)std::clamp<long long>(obs_data_get_int(settings, kIntensity), 0, 100) / 100.0f;
	d->line = (float)std::clamp<long long>(obs_data_get_int(settings, kLine), 0, 100) / 100.0f;
	d->lightColor = (uint32_t)obs_data_get_int(settings, kLightColor);
	d->style = (int)std::clamp<long long>(obs_data_get_int(settings, kStyle), 0, 1);
	d->halo = (float)std::clamp<long long>(obs_data_get_int(settings, kHalo), 0, 100) / 100.0f;
}

void *createData(obs_data_t *settings, obs_source_t *source)
{
	auto *d = new SweepData();
	d->context = source;
	loadEffect(d);
	update(d, settings);
	{
		std::lock_guard<std::mutex> lock(g_registryMutex);
		g_instances.push_back(d);
	}
	return d;
}

void destroyData(void *data)
{
	auto *d = static_cast<SweepData *>(data);
	if (!d)
		return;
	{
		std::lock_guard<std::mutex> lock(g_registryMutex);
		g_instances.erase(std::remove(g_instances.begin(), g_instances.end(), d), g_instances.end());
	}
	if (d->effect) {
		obs_enter_graphics();
		gs_effect_destroy(d->effect);
		obs_leave_graphics();
	}
	delete d;
}

void getDefaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, kDuration, 1800);
	obs_data_set_default_int(settings, kDirection, 0);
	obs_data_set_default_int(settings, kWidth, 30);
	obs_data_set_default_int(settings, kIntensity, 35);
	obs_data_set_default_int(settings, kLine, 60);
	obs_data_set_default_int(settings, kStyle, 1);
	obs_data_set_default_int(settings, kHalo, 60);
	obs_data_set_default_int(settings, kLightColor, (long long)kDefaultLight);
}

bool playClicked(obs_properties_t *, obs_property_t *, void *data)
{
	if (data)
		play(static_cast<SweepData *>(data));
	return false;
}

obs_properties_t *getProperties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_button2(props, kPlay, obs_module_text("LightSweep.Play"), playClicked, data);
	obs_property_t *style = obs_properties_add_list(props, kStyle, obs_module_text("LightSweep.Style"),
							OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(style, obs_module_text("LightSweep.Style.Flat"), 0);
	obs_property_list_add_int(style, obs_module_text("LightSweep.Style.Action"), 1);
	obs_property_t *dir = obs_properties_add_list(props, kDirection, obs_module_text("LightSweep.Direction"),
						      OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	for (int i = 0; i < kDirCount; ++i)
		obs_property_list_add_int(dir, obs_module_text(kDirNames[i]), i);
	obs_properties_add_int_slider(props, kDuration, obs_module_text("LightSweep.Duration"), 500, 6000, 50);
	obs_properties_add_int_slider(props, kWidth, obs_module_text("LightSweep.Width"), 8, 80, 1);
	obs_properties_add_int_slider(props, kIntensity, obs_module_text("LightSweep.Intensity"), 0, 100, 1);
	obs_properties_add_int_slider(props, kLine, obs_module_text("LightSweep.Line"), 0, 100, 1);
	obs_properties_add_int_slider(props, kHalo, obs_module_text("LightSweep.Halo"), 0, 100, 1);
	obs_properties_add_color(props, kLightColor, obs_module_text("LightSweep.LightColor"));
	return props;
}

void setColor(gs_eparam_t *param, uint32_t c)
{
	vec4 v;
	vec4_set(&v, (float)(c & 0xFF) / 255.0f, (float)((c >> 8) & 0xFF) / 255.0f, (float)((c >> 16) & 0xFF) / 255.0f,
		 1.0f);
	gs_effect_set_vec4(param, &v);
}

void videoRender(void *data, gs_effect_t *)
{
	auto *d = static_cast<SweepData *>(data);
	if (!d || !d->effect) {
		obs_source_skip_video_filter(d ? d->context : nullptr);
		return;
	}

	const uint64_t start = d->startNs.load(std::memory_order_acquire);
	if (start == 0) {
		obs_source_skip_video_filter(d->context);
		return;
	}
	const double elapsed = (double)(os_gettime_ns() - start) / 1e9;
	const double dur = std::max(0.1f, d->durationSec.load());
	if (elapsed >= dur) {
		uint64_t expected = start;
		d->startNs.compare_exchange_strong(expected, 0);
		obs_source_skip_video_filter(d->context);
		return;
	}

	obs_source_t *target = obs_filter_get_target(d->context);
	const uint32_t w = target ? obs_source_get_base_width(target) : 0;
	const uint32_t h = target ? obs_source_get_base_height(target) : 0;
	if (w == 0 || h == 0) {
		obs_source_skip_video_filter(d->context);
		return;
	}

	/* Not direct rendering: a screen capture draws itself with an opaque effect (its alpha channel is undefined), and
	 * with direct rendering this effect would replace that one and read alpha 0, which shows as a black picture.
	 * Rendering the source into a texture first gives the same opaque picture the rest of OBS sees. This only costs
	 * anything while the effect is playing, otherwise the filter is skipped. */
	if (!obs_source_process_filter_begin(d->context, GS_RGBA, OBS_NO_DIRECT_RENDERING))
		return;

	gs_effect_set_float(d->pProgress, (float)std::clamp(elapsed / dur, 0.0, 1.0));
	vec2 size;
	vec2_set(&size, (float)w, (float)h);
	gs_effect_set_vec2(d->pSize, &size);
	vec2 dir = travelDir(d->direction.load());
	gs_effect_set_vec2(d->pDir, &dir);
	gs_effect_set_float(d->pWidth, d->width.load());
	gs_effect_set_float(d->pIntensity, d->intensity.load());
	gs_effect_set_float(d->pLine, d->line.load());
	gs_effect_set_float(d->pAction, d->style.load() == 1 ? 1.0f : 0.0f);
	gs_effect_set_float(d->pHalo, d->halo.load());
	setColor(d->pLight, d->lightColor.load());

	obs_source_process_filter_end(d->context, d->effect, w, h);
}

void hotkeyCallback(void *, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (pressed)
		playAll();
}

void saveCallback(obs_data_t *saveData, bool saving, void *)
{
	if (g_hotkeyId == OBS_INVALID_HOTKEY_ID)
		return;
	if (saving) {
		obs_data_array_t *arr = obs_hotkey_save(g_hotkeyId);
		obs_data_set_array(saveData, "zoominator_light_sweep_hotkey", arr);
		obs_data_array_release(arr);
	} else {
		obs_data_array_t *arr = obs_data_get_array(saveData, "zoominator_light_sweep_hotkey");
		obs_hotkey_load(g_hotkeyId, arr);
		obs_data_array_release(arr);
	}
}

} // namespace

void registerFilter()
{
	obs_source_info info = {};
	info.id = kId;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = getName;
	info.create = createData;
	info.destroy = destroyData;
	info.update = update;
	info.get_defaults = getDefaults;
	info.get_properties = getProperties;
	info.video_render = videoRender;
	obs_register_source(&info);
}

void startHotkey()
{
	if (g_hotkeyId != OBS_INVALID_HOTKEY_ID)
		return;
	g_hotkeyId = obs_hotkey_register_frontend("zoominator.light_sweep", obs_module_text("Hotkey.LightSweep"),
						  hotkeyCallback, nullptr);
	obs_frontend_add_save_callback(saveCallback, nullptr);
}

void stopHotkey()
{
	if (g_hotkeyId == OBS_INVALID_HOTKEY_ID)
		return;
	obs_frontend_remove_save_callback(saveCallback, nullptr);
	obs_hotkey_unregister(g_hotkeyId);
	g_hotkeyId = OBS_INVALID_HOTKEY_ID;
}

} // namespace zoominator_sweep
