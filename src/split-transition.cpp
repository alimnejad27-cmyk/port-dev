#include "split-transition.hpp"
#include "glass.hpp"

#include <obs-module.h>

#include <QColor>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QString>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

#include "paint-helpers.hpp"
#include "plugin-support.h"

namespace zoominator_split {
namespace {

constexpr const char *kId = "zoominator_split_transition";
constexpr const char *kOverlayId = "zoominator_split_overlay";

/* The dividing line leans like "/": this many pixels sideways per pixel of height. */
constexpr double kSlant = 0.232;

/* How far each half is from its closed place (1 = fully off screen), measured frame by frame from the reference
 * video: come in, pause a little open, close, hold, open a little, pause, leave. Times in seconds. */
struct Key {
	float t;
	float off;
};
constexpr Key kKeys[] = {
	{0.00f, 1.000f}, {0.06f, 0.660f}, {0.13f, 0.427f}, {0.20f, 0.298f}, {0.26f, 0.234f}, {0.33f, 0.208f},
	{0.53f, 0.197f}, {0.66f, 0.173f}, {0.73f, 0.124f}, {0.80f, 0.048f}, {0.86f, 0.013f}, {0.95f, 0.000f},
	{1.73f, 0.000f}, {1.86f, 0.007f}, {1.93f, 0.039f}, {2.00f, 0.114f}, {2.06f, 0.162f}, {2.13f, 0.182f},
	{2.33f, 0.190f}, {2.46f, 0.224f}, {2.53f, 0.288f}, {2.60f, 0.416f}, {2.66f, 0.649f}, {2.73f, 1.000f},
};
constexpr float kLength = 2.73f;
/* Seconds of movement smeared into one picture. */
constexpr float kShutter = 0.04f;

/* The sound effects: a whoosh as the halves come in, a soft hit as they meet, a whoosh as they leave. */
constexpr int kSounds = 3;
constexpr const char *kSoundFiles[kSounds] = {"sounds/split_close.wav", "sounds/split_hit.wav",
					      "sounds/split_open.wav"};
/* Output channels that carry them into the recording (the zoom sounds use 58 to 61). */
constexpr uint32_t kSoundChannel[kSounds] = {55, 56, 57};
/* When the hit and the opening sound start, in seconds of the reference timing. */
constexpr float kHitAt = 0.90f;
constexpr float kOpenAt = 1.78f;
/* Where the overlay stops when it is told to stay: closed, the words in place and the jolt over. */
constexpr float kHoldAt = 1.40f;
/* When the halves are seen to meet: the jolt starts here. */
constexpr float kImpactAt = 0.92f;

/* Speed of a half at key i. Zero where it stops or turns, so the curve never overshoots a pause. */
float slopeAt(int i)
{
	const int n = (int)(sizeof(kKeys) / sizeof(kKeys[0]));
	const auto secant = [](int k) {
		return (kKeys[k + 1].off - kKeys[k].off) / (kKeys[k + 1].t - kKeys[k].t);
	};
	if (i == 0)
		return secant(0);
	if (i == n - 1)
		return secant(n - 2);
	const float before = secant(i - 1);
	const float after = secant(i);
	return before * after <= 0.0f ? 0.0f : 2.0f * before * after / (before + after);
}

/* A smooth curve through the keys: straight lines between them would change speed, and blur, in visible steps. */
float offsetAt(float seconds)
{
	const int n = (int)(sizeof(kKeys) / sizeof(kKeys[0]));
	if (seconds <= kKeys[0].t)
		return kKeys[0].off;
	for (int i = 1; i < n; ++i) {
		if (seconds <= kKeys[i].t) {
			const Key &from = kKeys[i - 1];
			const Key &to = kKeys[i];
			const float h = to.t - from.t;
			const float k = (seconds - from.t) / h;
			const float k2 = k * k;
			const float k3 = k2 * k;
			return (2 * k3 - 3 * k2 + 1) * from.off + (k3 - 2 * k2 + k) * h * slopeAt(i - 1) +
			       (-2 * k3 + 3 * k2) * to.off + (k3 - k2) * h * slopeAt(i);
		}
	}
	return kKeys[n - 1].off;
}

struct Style {
	QString rightText;
	QString leftText;
	QColor rightInk;
	QColor leftInk;
	QString fontFile;
	double textScale = 1.0;

	bool operator==(const Style &o) const
	{
		return rightText == o.rightText && leftText == o.leftText && rightInk == o.rightInk &&
		       leftInk == o.leftInk && fontFile == o.fontFile && textScale == o.textScale;
	}
};

struct Data {
	obs_source_t *context = nullptr;
	gs_effect_t *effect = nullptr;
	gs_eparam_t *pA = nullptr, *pB = nullptr, *pLeft = nullptr, *pRight = nullptr;
	gs_eparam_t *pShowB = nullptr, *pShift = nullptr, *pBlur = nullptr;
	gs_eparam_t *pLineCenter = nullptr, *pLineLean = nullptr, *pGlowColor = nullptr, *pGlow = nullptr;
	gs_eparam_t *pShade = nullptr, *pPunch = nullptr;
	gs_eparam_t *pBlurred = nullptr, *pHasBlur = nullptr, *pTime = nullptr, *pAspect = nullptr, *pPixel = nullptr;
	gs_eparam_t *pWordRise = nullptr, *pWordAlpha = nullptr;
	zoominator_glass::Backdrop backdrop; /* graphics thread only */

	std::atomic<bool> glowOn{true}, impactOn{true}, shadowOn{true};
	std::atomic<uint32_t> glowColor{0xFF29A6EB};

	std::mutex mutex; /* guards everything below */
	Style style;
	QImage left, right;
	double lineShift = 0.0; /* how far the dividing line sits from the middle of the canvas, in pixels */
	bool dirty = true;      /* the pictures changed and the textures must be uploaded again */
	gs_texture_t *texLeft = nullptr, *texRight = nullptr;

	obs_source_t *sound[kSounds] = {}; /* private media sources, null when silent */
	std::atomic<int> stage{0};         /* 1: hit still to play, 2: opening sound still to play */
	QString soundKey;                  /* which files the sources hold (only touched by update) */

	/* Overlay only: a play request from the hotkey or the button, and the playback position. */
	std::atomic<bool> playRequested{false};
	std::atomic<float> progress{-1.0f}; /* 0..1 while playing, -1 when idle; written by videoTick */
	std::atomic<int> durationMs{2730};
	std::atomic<bool> holdRequested{false};
	std::atomic<float> heldFor{0.0f}; /* seconds spent closed; the lights keep drifting meanwhile */
	bool holding = false;             /* stay closed until asked again; graphics thread only */
	double elapsed = 0.0;             /* seconds, graphics thread only */
	obs_hotkey_id hotkey = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id holdHotkey = OBS_INVALID_HOTKEY_ID;
};

/* The word as an outline, baseline at y = 0. */
QPainterPath wordPath(const QString &family, const QString &text, double pixelSize)
{
	QFont font(family);
	font.setPixelSize(std::max(1, (int)std::lround(pixelSize)));
	QPainterPath path;
	path.addText(0.0, 0.0, font, text);
	/* Joined Persian letters overlap; the default odd-even rule would punch holes there. */
	path.setFillRule(Qt::WindingFill);
	return path;
}

/* Largest (side = 1) or smallest (side = -1) x of the outline, measured parallel to the slanted line. */
double slantedEdge(const QPainterPath &path, double midY, int side)
{
	double best = -1e12;
	const auto polygons = path.toSubpathPolygons();
	for (const QPolygonF &polygon : polygons) {
		for (const QPointF &p : polygon)
			best = std::max(best, side * (p.x() + kSlant * (p.y() - midY)));
	}
	return side * best;
}

/* A word on its own canvas-sized, transparent picture, over a soft shadow that lifts it off the glass. */
QImage wordImage(int w, int h, double size, const QColor &ink, const QPainterPath &word)
{
	QImage image(w, h, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.save();
	p.translate(0, size * 0.05);
	p.setBrush(Qt::NoBrush);
	for (int i = 1; i <= 4; ++i) {
		p.setPen(QPen(QColor(0, 0, 0, 16), size * 0.035 * i, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.drawPath(word);
	}
	p.restore();
	p.setPen(Qt::NoPen);
	p.setBrush(ink);
	p.drawPath(word);
	p.end();
	return image.convertToFormat(QImage::Format_ARGB32);
}

/* Draws both halves for the current canvas size. Caller holds d->mutex. */
void buildImages(Data *d, int w, int h)
{
	const Style &s = d->style;
	const QString family = fontFamilyOfFile(s.fontFile);

	/* Fit the wider word into its half; a tall canvas has less width to spare, so it may use more of it. */
	const double maxWidth = w * (h > w ? 0.44 : 0.38);
	const double maxSize = h * 0.20;
	const double probe = 200.0;
	const double widest = std::max({wordPath(family, s.rightText, probe).boundingRect().width(),
					wordPath(family, s.leftText, probe).boundingRect().width(), 1.0});
	const double size = std::min(maxSize, probe * maxWidth / widest) * s.textScale;

	QPainterPath right = wordPath(family, s.rightText, size);
	QPainterPath left = wordPath(family, s.leftText, size);

	/* Both words share one baseline, and together they sit in the middle of the height. */
	const QRectF ink = right.boundingRect().united(left.boundingRect());
	const double baseline = h / 2.0 - ink.center().y();
	right.translate(0, baseline);
	left.translate(0, baseline);

	const double gap = size * 0.16;
	right.translate(w / 2.0 + gap - slantedEdge(right, h / 2.0, -1), 0);
	left.translate(w / 2.0 - gap - slantedEdge(left, h / 2.0, 1), 0);

	/* The words differ in width, so centre the whole phrase and let the dividing line move with it. */
	const QRectF placed = right.boundingRect().united(left.boundingRect());
	d->lineShift = w / 2.0 - placed.center().x();
	right.translate(d->lineShift, 0);
	left.translate(d->lineShift, 0);

	d->right = wordImage(w, h, size, s.rightInk, right);
	d->left = wordImage(w, h, size, s.leftInk, left);
	d->dirty = true;
}

void releaseSounds(Data *d)
{
	for (int i = 0; i < kSounds; ++i) {
		obs_source_t *old = nullptr;
		{
			std::lock_guard<std::mutex> lock(d->mutex);
			std::swap(old, d->sound[i]);
		}
		if (!old)
			continue;
		obs_source_t *onChannel = obs_get_output_source(kSoundChannel[i]);
		if (onChannel == old)
			obs_set_output_source(kSoundChannel[i], nullptr);
		obs_source_release(onChannel);
		obs_source_release(old);
	}
}

obs_source_t *makeSound(const char *file, float volume)
{
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "is_local_file", true);
	obs_data_set_string(s, "local_file", file);
	obs_data_set_bool(s, "looping", false);
	obs_data_set_bool(s, "close_when_inactive", false);
	obs_data_set_bool(s, "restart_on_activate", false);
	obs_data_set_bool(s, "hw_decode", false);
	obs_data_set_bool(s, "clear_on_media_end", false);
	obs_source_t *source = obs_source_create_private("ffmpeg_source", "Zoominator Split sound", s);
	obs_data_release(s);
	if (source)
		obs_source_set_volume(source, volume);
	return source;
}

/* A file the user picked replaces all three sounds and plays once, from the start. */
void loadSounds(Data *d, obs_data_t *settings)
{
	const bool on = obs_data_get_bool(settings, "sound_on");
	const float volume = (float)obs_data_get_int(settings, "sound_volume") / 100.0f;
	const char *own = obs_data_get_string(settings, "sound_file");
	const QString key = on ? QStringLiteral("on:") + QString::fromUtf8(own) : QStringLiteral("off");
	if (key == d->soundKey) {
		/* Same files: only the volume can have changed. */
		std::lock_guard<std::mutex> lock(d->mutex);
		for (obs_source_t *source : d->sound) {
			if (source)
				obs_source_set_volume(source, volume);
		}
		return;
	}
	d->soundKey = key;
	releaseSounds(d);
	if (!on)
		return;
	obs_source_t *made[kSounds] = {};
	if (*own) {
		made[0] = makeSound(own, volume);
	} else {
		for (int i = 0; i < kSounds; ++i) {
			char *path = obs_module_file(kSoundFiles[i]);
			if (path)
				made[i] = makeSound(path, volume);
			bfree(path);
		}
	}
	std::lock_guard<std::mutex> lock(d->mutex);
	for (int i = 0; i < kSounds; ++i)
		d->sound[i] = made[i];
}

void restartSound(Data *d, int i)
{
	std::lock_guard<std::mutex> lock(d->mutex);
	if (d->sound[i])
		obs_source_media_restart(d->sound[i]);
}

struct StartTask {
	obs_source_t *sound[kSounds];
};

/* Puts this transition's sounds on the output channels and plays the first one (UI thread). */
void startSounds(void *param)
{
	auto *task = static_cast<StartTask *>(param);
	for (int i = 0; i < kSounds; ++i) {
		obs_set_output_source(kSoundChannel[i], task->sound[i]);
		if (i == 0 && task->sound[i])
			obs_source_media_restart(task->sound[i]);
		obs_source_release(task->sound[i]);
	}
	delete task;
}

/* Queues this effect's sounds and plays the first; the other two follow from renderHalves. */
void queueSounds(Data *d)
{
	auto *task = new StartTask();
	{
		std::lock_guard<std::mutex> lock(d->mutex);
		for (int i = 0; i < kSounds; ++i)
			task->sound[i] = obs_source_get_ref(d->sound[i]);
	}
	d->stage = 1;
	obs_queue_task(OBS_TASK_UI, startSounds, task, false);
}

const char *getName(void *)
{
	return obs_module_text("Split.Name");
}

void update(void *data, obs_data_t *settings)
{
	auto *d = static_cast<Data *>(data);
	Style s;
	s.rightText = QString::fromUtf8(obs_data_get_string(settings, "right_text"));
	s.leftText = QString::fromUtf8(obs_data_get_string(settings, "left_text"));
	s.rightInk = colorFromObs(obs_data_get_int(settings, "right_text_color"));
	s.leftInk = colorFromObs(obs_data_get_int(settings, "left_text_color"));
	s.textScale = (double)obs_data_get_int(settings, "text_scale") / 100.0;

	s.fontFile = QString::fromUtf8(obs_data_get_string(settings, "font_file"));
	if (s.fontFile.isEmpty()) {
		const bool extraBold = obs_data_get_int(settings, "font_weight") == 800;
		char *path = obs_module_file(extraBold ? "fonts/Arad-ExtraBold.ttf" : "fonts/Arad-Black.ttf");
		s.fontFile = QString::fromUtf8(path ? path : "");
		bfree(path);
	}

	d->durationMs = (int)obs_data_get_int(settings, "duration_ms");
	if (obs_source_get_type(d->context) == OBS_SOURCE_TYPE_TRANSITION)
		obs_transition_enable_fixed(d->context, true, (uint32_t)d->durationMs.load());

	loadSounds(d, settings);

	d->glowOn = obs_data_get_bool(settings, "glow_on");
	d->impactOn = obs_data_get_bool(settings, "impact_on");
	d->shadowOn = obs_data_get_bool(settings, "shadow_on");
	d->glowColor = (uint32_t)obs_data_get_int(settings, "glow_color") | 0xFF000000u;

	obs_video_info ovi = {};
	const bool haveVideo = obs_get_video_info(&ovi);

	std::lock_guard<std::mutex> lock(d->mutex);
	const bool sameCanvas = haveVideo && d->left.width() == (int)ovi.base_width &&
				d->left.height() == (int)ovi.base_height;
	if (s == d->style && sameCanvas)
		return;
	d->style = s;
	d->left = QImage();
	d->right = QImage();
	if (haveVideo)
		buildImages(d, (int)ovi.base_width, (int)ovi.base_height);
}

void *create(obs_data_t *settings, obs_source_t *source)
{
	char *path = obs_module_file("split_transition.effect");
	if (!path) {
		obs_log(LOG_WARNING, "[Zoominator] split transition: shader file not found");
		return nullptr;
	}
	char *error = nullptr;
	obs_enter_graphics();
	gs_effect_t *effect = gs_effect_create_from_file(path, &error);
	obs_leave_graphics();
	bfree(path);
	if (!effect) {
		obs_log(LOG_WARNING, "[Zoominator] split transition: shader failed to load: %s",
			error ? error : "(no message)");
		bfree(error);
		return nullptr;
	}
	bfree(error);

	auto *d = new Data();
	d->context = source;
	d->effect = effect;
	d->pA = gs_effect_get_param_by_name(effect, "tex_a");
	d->pB = gs_effect_get_param_by_name(effect, "tex_b");
	d->pLeft = gs_effect_get_param_by_name(effect, "tex_left");
	d->pRight = gs_effect_get_param_by_name(effect, "tex_right");
	d->pShowB = gs_effect_get_param_by_name(effect, "show_b");
	d->pShift = gs_effect_get_param_by_name(effect, "shift");
	d->pBlur = gs_effect_get_param_by_name(effect, "blur");
	d->pLineCenter = gs_effect_get_param_by_name(effect, "line_center");
	d->pLineLean = gs_effect_get_param_by_name(effect, "line_lean");
	d->pGlowColor = gs_effect_get_param_by_name(effect, "glow_color");
	d->pGlow = gs_effect_get_param_by_name(effect, "glow");
	d->pShade = gs_effect_get_param_by_name(effect, "shade");
	d->pPunch = gs_effect_get_param_by_name(effect, "punch");
	d->pBlurred = gs_effect_get_param_by_name(effect, "tex_blur");
	d->pHasBlur = gs_effect_get_param_by_name(effect, "has_blur");
	d->pTime = gs_effect_get_param_by_name(effect, "time");
	d->pAspect = gs_effect_get_param_by_name(effect, "aspect");
	d->pPixel = gs_effect_get_param_by_name(effect, "pixel");
	d->pWordRise = gs_effect_get_param_by_name(effect, "word_rise");
	d->pWordAlpha = gs_effect_get_param_by_name(effect, "word_alpha");
	update(d, settings);
	return d;
}

void destroy(void *data)
{
	auto *d = static_cast<Data *>(data);
	releaseSounds(d);
	obs_enter_graphics();
	gs_texture_destroy(d->texLeft);
	gs_texture_destroy(d->texRight);
	zoominator_glass::release(d->backdrop);
	gs_effect_destroy(d->effect);
	obs_leave_graphics();
	delete d;
}

gs_texture_t *upload(const QImage &image)
{
	const uint8_t *bits = image.constBits();
	return gs_texture_create((uint32_t)image.width(), (uint32_t)image.height(), GS_BGRA, 1, &bits, 0);
}

/* Draws the halves at position t (0..1). A transition passes the two scenes; the overlay passes none and the
 * halves are blended over whatever is below it. */
void renderHalves(Data *d, gs_texture_t *a, gs_texture_t *b, float t, uint32_t cx, uint32_t cy)
{

	double lineShift = 0.0;
	{
		std::lock_guard<std::mutex> lock(d->mutex);
		/* The canvas size may have changed since the pictures were drawn. */
		if (d->left.width() != (int)cx || d->left.height() != (int)cy)
			buildImages(d, (int)cx, (int)cy);
		if (d->dirty) {
			gs_texture_destroy(d->texLeft);
			gs_texture_destroy(d->texRight);
			d->texLeft = upload(d->left);
			d->texRight = upload(d->right);
			d->dirty = false;
		}
		lineShift = d->lineShift;
	}
	if (!d->texLeft || !d->texRight)
		return;

	const float seconds = t * kLength;
	/* Each plays once, even when the transition is drawn twice a frame (preview and program). */
	int expected = 1;
	if (seconds >= kHitAt && d->stage.compare_exchange_strong(expected, 2))
		restartSound(d, 1);
	expected = 2;
	if (seconds >= kOpenAt && d->stage.compare_exchange_strong(expected, 0))
		restartSound(d, 2);
	const float off = offsetAt(seconds);
	/* A half that is fully open has moved this share of the canvas width. */
	const float travel = 0.5f + (float)((kSlant * cy / 2.0 + std::fabs(lineShift)) / cx);
	/* Motion blur: the distance covered around this moment. The shader fades the ends of the streak, so it looks
	 * about half as long as this. */
	const float blur =
		std::fabs(offsetAt(seconds + kShutter / 2.0f) - offsetAt(seconds - kShutter / 2.0f)) * travel;

	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	const bool overlay = !a;
	/* What the glass frosts: the scene being left or entered, or whatever the overlay is being drawn over. */
	gs_texture_t *behind = overlay ? gs_get_render_target() : (t >= 0.5f ? b : a);
	gs_texture_t *frosted = zoominator_glass::blurred(d->backdrop, behind, cx, cy);
	gs_effect_set_float(d->pHasBlur, frosted ? 1.0f : 0.0f);
	if (frosted)
		gs_effect_set_texture(d->pBlurred, frosted);
	gs_effect_set_float(d->pTime, seconds + (a ? 0.0f : d->heldFor.load()));
	gs_effect_set_float(d->pAspect, (float)cy / (float)cx);
	gs_effect_set_float(d->pPixel, 1.0f / (float)cx);
	/* The words hop up into place one after the other while their halves arrive. */
	vec2 rise, alpha;
	const auto arrive = [seconds](float delay, float &lower, float &opacity) {
		const float k = std::clamp((seconds - delay) / 0.55f, 0.0f, 1.0f) - 1.0f;
		const float eased = 1.0f + 2.5f * k * k * k + 1.5f * k * k;
		lower = 0.024f * (1.0f - eased);
		opacity = std::clamp((seconds - delay) / 0.25f, 0.0f, 1.0f);
	};
	arrive(0.38f, rise.x, alpha.x);
	arrive(0.52f, rise.y, alpha.y);
	gs_effect_set_vec2(d->pWordRise, &rise);
	gs_effect_set_vec2(d->pWordAlpha, &alpha);
	if (!overlay) {
		gs_effect_set_texture_srgb(d->pA, a);
		gs_effect_set_texture_srgb(d->pB, b);
	}
	gs_effect_set_texture_srgb(d->pLeft, d->texLeft);
	gs_effect_set_texture_srgb(d->pRight, d->texRight);
	/* Nothing is drawn along the edges while they are off screen. */
	const float open = off * travel;
	const float onScreen = std::clamp((travel - open) / 0.15f, 0.0f, 1.0f);
	const float since = seconds - kImpactAt;
	const float hit = d->impactOn && since >= 0.0f ? std::exp(-since / 0.10f) : 0.0f;
	vec4 glowColor;
	vec4_from_rgba_srgb(&glowColor, d->glowColor.load());
	gs_effect_set_float(d->pLineCenter, (float)(0.5 + lineShift / cx));
	gs_effect_set_float(d->pLineLean, (float)(kSlant * cy / 2.0 / cx));
	gs_effect_set_vec4(d->pGlowColor, &glowColor);
	gs_effect_set_float(d->pGlow, d->glowOn ? onScreen : 0.0f);
	gs_effect_set_float(d->pShade, d->shadowOn ? 0.55f * onScreen : 0.0f);
	gs_effect_set_float(d->pPunch, 0.015f * hit);
	/* The scene changes while the screen is completely covered. */
	gs_effect_set_float(d->pShowB, t >= 0.5f ? 1.0f : 0.0f);
	gs_effect_set_float(d->pShift, off * travel);
	gs_effect_set_float(d->pBlur, blur);
	const char *technique = blur > 0.0f ? "Draw" : "DrawStill";
	if (overlay) {
		technique = blur > 0.0f ? "Overlay" : "OverlayStill";
		/* The shader returns premultiplied colour. */
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	}
	while (gs_effect_loop(d->effect, technique))
		gs_draw_sprite(nullptr, 0, cx, cy);
	if (overlay)
		gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

void draw(void *data, gs_texture_t *a, gs_texture_t *b, float t, uint32_t cx, uint32_t cy)
{
	renderHalves(static_cast<Data *>(data), a, b, t, cx, cy);
}

void transitionStart(void *data)
{
	queueSounds(static_cast<Data *>(data));
}

void videoRender(void *data, gs_effect_t *)
{
	auto *d = static_cast<Data *>(data);
	obs_transition_video_render(d->context, draw);
}

float mixA(void *, float t)
{
	return 1.0f - t;
}

float mixB(void *, float t)
{
	return t;
}

bool audioRender(void *data, uint64_t *ts_out, struct obs_source_audio_mix *audio, uint32_t mixers, size_t channels,
		 size_t sample_rate)
{
	auto *d = static_cast<Data *>(data);
	return obs_transition_audio_render(d->context, ts_out, audio, mixers, channels, sample_rate, mixA, mixB);
}

enum gs_color_space colorSpace(void *data, size_t, const enum gs_color_space *)
{
	auto *d = static_cast<Data *>(data);
	return obs_transition_video_get_color_space(d->context);
}

void defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "right_text", "مهندسین");
	obs_data_set_default_string(settings, "left_text", "سایت");
	/* Colours are stored as 0xAABBGGRR. */
	obs_data_set_default_int(settings, "right_text_color", 0xFFFFFFFF);
	obs_data_set_default_int(settings, "left_text_color", 0xFF23A6FF);
	obs_data_set_default_int(settings, "font_weight", 900);
	obs_data_set_default_string(settings, "font_file", "");
	obs_data_set_default_int(settings, "text_scale", 100);
	obs_data_set_default_int(settings, "duration_ms", 2730);
	obs_data_set_default_bool(settings, "glow_on", true);
	obs_data_set_default_int(settings, "glow_color", 0xFF29A6EB);
	obs_data_set_default_bool(settings, "impact_on", true);
	obs_data_set_default_bool(settings, "shadow_on", true);
	obs_data_set_default_bool(settings, "sound_on", true);
	obs_data_set_default_int(settings, "sound_volume", 70);
	obs_data_set_default_string(settings, "sound_file", "");
}

obs_properties_t *properties(void *)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_text(props, "right_text", obs_module_text("Split.RightText"), OBS_TEXT_DEFAULT);
	obs_properties_add_color(props, "right_text_color", obs_module_text("Split.RightInk"));
	obs_properties_add_text(props, "left_text", obs_module_text("Split.LeftText"), OBS_TEXT_DEFAULT);
	obs_properties_add_color(props, "left_text_color", obs_module_text("Split.LeftInk"));
	obs_property_t *weight = obs_properties_add_list(props, "font_weight", obs_module_text("Split.Weight"),
							 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(weight, "Arad Black", 900);
	obs_property_list_add_int(weight, "Arad ExtraBold", 800);
	obs_properties_add_path(props, "font_file", obs_module_text("Split.FontFile"), OBS_PATH_FILE,
				"Fonts (*.ttf *.otf)", nullptr);
	obs_properties_add_int_slider(props, "text_scale", obs_module_text("Split.TextScale"), 50, 140, 1);
	obs_properties_add_int_slider(props, "duration_ms", obs_module_text("Split.Duration"), 1000, 6000, 10);
	obs_properties_add_bool(props, "glow_on", obs_module_text("Split.GlowOn"));
	obs_properties_add_color(props, "glow_color", obs_module_text("Split.GlowColor"));
	obs_properties_add_bool(props, "impact_on", obs_module_text("Split.ImpactOn"));
	obs_properties_add_bool(props, "shadow_on", obs_module_text("Split.ShadowOn"));
	obs_properties_add_bool(props, "sound_on", obs_module_text("Split.SoundOn"));
	obs_properties_add_int_slider(props, "sound_volume", obs_module_text("Split.SoundVolume"), 0, 100, 1);
	obs_properties_add_path(props, "sound_file", obs_module_text("Split.SoundFile"), OBS_PATH_FILE,
				"Audio (*.wav *.mp3 *.ogg *.m4a *.flac)", nullptr);
	return props;
}

/* ---- The overlay: the same animation as a source, started by a hotkey or a button ---- */

const char *overlayName(void *)
{
	return obs_module_text("Split.OverlayName");
}

void overlayHotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	auto *d = static_cast<Data *>(data);
	/* A copy in a scene that is not on air stays quiet. */
	if (pressed && obs_source_active(d->context))
		d->playRequested = true;
}

void overlayHoldHotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	auto *d = static_cast<Data *>(data);
	if (pressed && obs_source_active(d->context))
		d->holdRequested = true;
}

bool overlayHoldClicked(obs_properties_t *, obs_property_t *, void *data)
{
	if (data)
		static_cast<Data *>(data)->holdRequested = true;
	return false;
}

bool overlayPlayClicked(obs_properties_t *, obs_property_t *, void *data)
{
	if (data)
		static_cast<Data *>(data)->playRequested = true;
	return false;
}

/* Lets the outro start the animation. */
void overlayPlayProc(void *data, calldata_t *)
{
	static_cast<Data *>(data)->playRequested = true;
}

void *overlayCreate(obs_data_t *settings, obs_source_t *source)
{
	auto *d = static_cast<Data *>(create(settings, source));
	if (d)
		proc_handler_add(obs_source_get_proc_handler(source), "void play()", overlayPlayProc, d);
	if (d)
		d->hotkey = obs_hotkey_register_source(source, "zoominator_split_overlay.play",
						       obs_module_text("Split.Play"), overlayHotkey, d);
	if (d)
		d->holdHotkey = obs_hotkey_register_source(source, "zoominator_split_overlay.hold",
							   obs_module_text("Split.Hold"), overlayHoldHotkey, d);
	return d;
}

void overlayDestroy(void *data)
{
	auto *d = static_cast<Data *>(data);
	if (d->hotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(d->hotkey);
	if (d->holdHotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(d->holdHotkey);
	destroy(d);
}

void overlayTick(void *data, float seconds)
{
	auto *d = static_cast<Data *>(data);
	const bool idle = d->progress.load() < 0.0f;
	const bool play = d->playRequested.exchange(false);
	const bool hold = d->holdRequested.exchange(false);
	/* While it is playing or held, only the hold request counts: it lets a held overlay go. */
	if ((play || hold) && idle) {
		d->holding = hold;
		d->heldFor = 0.0f;
		d->elapsed = 0.0;
		d->progress = 0.0f;
		queueSounds(d);
		return;
	}
	if (idle)
		return;
	if (hold)
		d->holding = false;
	const double length = std::max(1, d->durationMs.load()) / 1000.0;
	const double stop = length * kHoldAt / kLength;
	d->elapsed += seconds;
	if (d->holding && d->elapsed > stop) {
		d->heldFor = d->heldFor.load() + (float)(d->elapsed - stop);
		d->elapsed = stop;
	}
	const double t = d->elapsed / length;
	d->progress = t >= 1.0 ? -1.0f : (float)t;
}

void overlayRender(void *data, gs_effect_t *)
{
	auto *d = static_cast<Data *>(data);
	const float t = d->progress.load();
	obs_video_info ovi = {};
	if (t < 0.0f || !obs_get_video_info(&ovi))
		return;
	renderHalves(d, nullptr, nullptr, t, ovi.base_width, ovi.base_height);
}

uint32_t overlayWidth(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t overlayHeight(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

obs_properties_t *overlayProperties(void *data)
{
	obs_properties_t *props = properties(data);
	obs_properties_add_button2(props, "play", obs_module_text("Split.Play"), overlayPlayClicked, data);
	obs_properties_add_button2(props, "hold", obs_module_text("Split.Hold"), overlayHoldClicked, data);
	obs_properties_add_text(props, "hotkey_hint", obs_module_text("Split.HotkeyHint"), OBS_TEXT_INFO);
	return props;
}

void registerOverlay()
{
	obs_source_info info = {};
	info.id = kOverlayId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.get_name = overlayName;
	info.create = overlayCreate;
	info.destroy = overlayDestroy;
	info.update = update;
	info.get_defaults = defaults;
	info.get_properties = overlayProperties;
	info.video_tick = overlayTick;
	info.video_render = overlayRender;
	info.get_width = overlayWidth;
	info.get_height = overlayHeight;
	obs_register_source(&info);
}

} // namespace

void registerTransition()
{
	obs_source_info info = {};
	info.id = kId;
	info.type = OBS_SOURCE_TYPE_TRANSITION;
	info.get_name = getName;
	info.create = create;
	info.destroy = destroy;
	info.update = update;
	info.get_defaults = defaults;
	info.get_properties = properties;
	info.video_render = videoRender;
	info.audio_render = audioRender;
	info.video_get_color_space = colorSpace;
	info.transition_start = transitionStart;
	obs_register_source(&info);

	registerOverlay();
}

} // namespace zoominator_split
