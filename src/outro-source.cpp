#include "outro-source.hpp"

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/platform.h>

#include <QCoreApplication>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

#include "paint-helpers.hpp"
#include "zoominator-controller.hpp"

namespace zoominator_outro {
namespace {

constexpr const char *kId = "zoominator_outro";
constexpr const char *kSplitId = "zoominator_split_overlay";
/* The split halves cover the screen from 0.95 s to 1.73 s of their 2.73 s: the change happens in between. */
constexpr double kSwitchShare = 1.05 / 2.73;
/* How far the slanted edges move per pixel, as in the split overlay. */
constexpr double kLean = 0.232;

/* The background and the four pieces of the message, in the order they appear. */
enum Piece { Background, Headline, Line, Button, Handle, PieceCount };

struct Look {
	QString headline, line, button, handle;
	QColor background, ink, accent;
	int camSize = 56; /* share of the canvas width, % */
	int camY = 33;    /* middle of the webcam, share of the canvas height, % */
};

/* The webcam item as it was, to be put back exactly. */
struct CamBefore {
	vec2 pos, scale, bounds;
	uint32_t alignment = 0, boundsAlignment = 0;
	obs_bounds_type boundsType = OBS_BOUNDS_NONE;
	int order = 0;
};

struct Data {
	obs_source_t *context = nullptr;
	gs_effect_t *effect = nullptr;
	gs_eparam_t *pImage = nullptr, *pOpacity = nullptr;

	std::mutex mutex; /* guards look, dirty and the canvas size */
	Look look;
	bool dirty = true;
	int canvasW = 0, canvasH = 0;

	std::atomic<uint64_t> shownSince{0}; /* 0 = not shown */

	/* Graphics thread only. */
	gs_texture_t *textures[PieceCount] = {};
	float tops[PieceCount] = {};

	/* UI thread only. */
	QString camName; /* empty = the webcam chosen in Zoominator's settings */
	bool busy = false;
	bool shown = false;
	obs_sceneitem_t *camItem = nullptr; /* referenced while shown */
	CamBefore before;

	obs_hotkey_id hotkey = OBS_INVALID_HOTKEY_ID;
};

/* Text centred on as few lines as fit maxWidth, optionally on a button of the given colour. */
QImage paintText(const QString &family, const QString &text, double pixelSize, double maxWidth, const QColor &ink,
		 const QColor &box)
{
	QFont font(family);
	font.setPixelSize(std::max(1, (int)std::lround(pixelSize)));
	const QFontMetricsF metrics(font);
	const bool rightToLeft = std::any_of(text.begin(), text.end(), [](QChar c) {
		return c.direction() == QChar::DirR || c.direction() == QChar::DirAL;
	});

	QList<QPainterPath> paths;
	double widest = 1.0;
	for (QString line : wrapWords(metrics, text, maxWidth)) {
		if (rightToLeft)
			line.prepend(QChar(0x200F)); /* right-to-left mark */
		QPainterPath path;
		path.addText(0.0, 0.0, font, line);
		/* Joined Persian letters overlap; the default odd-even rule would punch holes there. */
		path.setFillRule(Qt::WindingFill);
		widest = std::max(widest, path.boundingRect().width());
		paths << path;
	}

	const double lineHeight = pixelSize * 1.6;
	const double padX = box.isValid() ? pixelSize * 1.2 : pixelSize * 0.2;
	const double padY = box.isValid() ? pixelSize * 0.4 : 0.0;
	const double h = lineHeight * std::max<qsizetype>(1, paths.size()) + 2.0 * padY;
	/* The button's ends lean like the split overlay's dividing line. */
	const double lean = box.isValid() ? h * kLean : 0.0;
	const double w = widest + 2.0 * padX + lean;

	QImage image((int)std::ceil(w), (int)std::ceil(h), QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	if (box.isValid()) {
		p.setBrush(box);
		p.drawPolygon(QPolygonF({{lean, 0.0}, {w, 0.0}, {w - lean, h}, {0.0, h}}));
	}
	p.setBrush(ink);
	for (int i = 0; i < paths.size(); ++i) {
		const QRectF box = paths[i].boundingRect();
		p.save();
		p.translate(w / 2.0 - box.center().x(), padY + lineHeight * (i + 0.5) + metrics.capHeight() / 2.0);
		p.drawPath(paths[i]);
		p.restore();
	}
	p.end();
	return image.convertToFormat(QImage::Format_ARGB32);
}

/* The webcam's diameter and middle on this canvas, in pixels. */
void camPlace(const Look &look, int cw, int ch, double &size, double &cx, double &cy)
{
	size = std::min(cw * look.camSize / 100.0, ch * 0.5);
	cx = cw / 2.0;
	cy = ch * look.camY / 100.0;
}

/* The height, at the middle of the canvas, of the slanted edge below the webcam. */
double panelEdge(const Look &look, int cw, int ch)
{
	double size, cx, cy;
	camPlace(look, cw, ch, size, cx, cy);
	return cy + size / 2.0 + std::min(cw, ch) * 0.07;
}

/* The split overlay's two colours and lean: dark behind the webcam, the accent colour under the message, and a
 * thin stripe of it just above the edge. */
QImage paintBackground(const Look &look, int cw, int ch)
{
	const double edge = panelEdge(look, cw, ch);
	const double rise = cw * 0.5 * kLean;
	const double base = std::min(cw, ch);
	QImage image(cw, ch, QImage::Format_ARGB32_Premultiplied);
	image.fill(look.background);
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(look.accent);
	p.drawPolygon(QPolygonF(
		{{0.0, edge + rise}, {(double)cw, edge - rise}, {(double)cw, (double)ch}, {0.0, (double)ch}}));
	const double low = edge - base * 0.018;
	const double high = low - base * 0.010;
	p.drawPolygon(QPolygonF(
		{{0.0, high + rise}, {(double)cw, high - rise}, {(double)cw, low - rise}, {0.0, low + rise}}));
	p.end();
	return image.convertToFormat(QImage::Format_ARGB32);
}

/* Paints and uploads everything. Caller holds d->mutex and is on the graphics thread. */
void buildTextures(Data *d, int cw, int ch)
{
	const Look &look = d->look;
	char *path = obs_module_file("fonts/Arad-Black.ttf");
	const QString black = fontFamilyOfFile(QString::fromUtf8(path ? path : ""));
	bfree(path);
	path = obs_module_file("fonts/Arad-ExtraBold.ttf");
	const QString bold = fontFamilyOfFile(QString::fromUtf8(path ? path : ""));
	bfree(path);

	const double base = std::min(cw, ch);
	const double maxWidth = cw * 0.80;
	QImage images[PieceCount];
	images[Background] = paintBackground(look, cw, ch);
	/* The message sits on the accent colour, the button reverses it. */
	const QColor onAccent = look.accent.lightness() > 120 ? QColor(16, 16, 16) : QColor(Qt::white);
	if (!look.headline.isEmpty())
		images[Headline] = paintText(black, look.headline, base * 0.064, maxWidth, onAccent, QColor());
	if (!look.line.isEmpty()) {
		images[Line] = paintText(bold, look.line, base * 0.040, maxWidth, onAccent, QColor());
	}
	if (!look.button.isEmpty())
		images[Button] = paintText(black, look.button, base * 0.046, maxWidth, look.ink, look.background);
	if (!look.handle.isEmpty())
		images[Handle] = paintText(bold, look.handle, base * 0.034, maxWidth, onAccent, QColor());

	/* Below the edge even where it is lowest under the text. */
	double y = panelEdge(look, cw, ch) + maxWidth * 0.5 * kLean + base * 0.015;
	for (int i = 0; i < PieceCount; ++i) {
		gs_texture_destroy(d->textures[i]);
		d->textures[i] = nullptr;
		if (images[i].isNull())
			continue;
		const uint8_t *bits = images[i].constBits();
		d->textures[i] = gs_texture_create((uint32_t)images[i].width(), (uint32_t)images[i].height(), GS_BGRA,
						   1, &bits, 0);
		if (i == Background) {
			d->tops[i] = 0.0f;
		} else {
			d->tops[i] = (float)y;
			y += images[i].height() + base * (i == Line ? 0.030 : i == Button ? 0.022 : 0.008);
		}
	}
	d->canvasW = cw;
	d->canvasH = ch;
	d->dirty = false;
}

/* ---- The change of the scene (UI thread) ---- */

obs_sceneitem_t *findItem(obs_scene_t *scene, obs_source_t *source)
{
	struct Finder {
		obs_source_t *want;
		obs_sceneitem_t *found;
	} finder{source, nullptr};
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			auto *f = static_cast<Finder *>(param);
			if (obs_sceneitem_get_source(item) != f->want)
				return true;
			f->found = item;
			return false;
		},
		&finder);
	return finder.found;
}

/* The split overlays of the scene, bottom to top. */
std::vector<obs_sceneitem_t *> splitItems(obs_scene_t *scene)
{
	std::vector<obs_sceneitem_t *> found;
	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			const char *id = obs_source_get_id(obs_sceneitem_get_source(item));
			if (id && strcmp(id, kSplitId) == 0 && obs_sceneitem_visible(item))
				static_cast<std::vector<obs_sceneitem_t *> *>(param)->push_back(item);
			return true;
		},
		&found);
	return found;
}

/* Puts the webcam back and lets the plugin manage its layers again. */
void hide(Data *d)
{
	d->shownSince = 0;
	if (!d->shown)
		return;
	d->shown = false;
	active = false;
	obs_sceneitem_t *cam = d->camItem;
	d->camItem = nullptr;
	if (!cam)
		return;
	const CamBefore &b = d->before;
	obs_sceneitem_set_alignment(cam, b.alignment);
	obs_sceneitem_set_bounds_type(cam, b.boundsType);
	obs_sceneitem_set_bounds_alignment(cam, b.boundsAlignment);
	obs_sceneitem_set_bounds(cam, &b.bounds);
	obs_sceneitem_set_scale(cam, &b.scale);
	obs_sceneitem_set_pos(cam, &b.pos);
	obs_sceneitem_set_order_position(cam, b.order);
	obs_sceneitem_release(cam);
}

/* Covers the scene with the outro and brings the webcam in front of it, large. */
void show(Data *d)
{
	obs_source_t *sceneSource = obs_frontend_get_current_scene();
	if (!sceneSource)
		return;
	obs_scene_t *scene = obs_scene_from_source(sceneSource);
	obs_sceneitem_t *self = scene ? findItem(scene, d->context) : nullptr;
	if (self) {
		const auto splits = splitItems(scene);
		active = true;
		d->shown = true;
		obs_sceneitem_set_order(self, OBS_ORDER_MOVE_TOP);

		const QString name = d->camName.isEmpty() ? ZoominatorController::instance().cam.sourceName
							  : d->camName;
		obs_source_t *camSource = obs_get_source_by_name(name.toUtf8().constData());
		obs_sceneitem_t *cam = camSource ? findItem(scene, camSource) : nullptr;
		const float sw = camSource ? (float)obs_source_get_width(camSource) : 0.0f;
		const float sh = camSource ? (float)obs_source_get_height(camSource) : 0.0f;
		obs_source_release(camSource);

		obs_video_info ovi = {};
		if (cam && sw >= 1.0f && sh >= 1.0f && obs_get_video_info(&ovi)) {
			obs_sceneitem_addref(cam);
			d->camItem = cam;
			CamBefore &b = d->before;
			obs_sceneitem_get_pos(cam, &b.pos);
			obs_sceneitem_get_scale(cam, &b.scale);
			obs_sceneitem_get_bounds(cam, &b.bounds);
			b.alignment = obs_sceneitem_get_alignment(cam);
			b.boundsType = obs_sceneitem_get_bounds_type(cam);
			b.boundsAlignment = obs_sceneitem_get_bounds_alignment(cam);
			b.order = obs_sceneitem_get_order_position(cam);

			double size, cx, cy;
			{
				std::lock_guard<std::mutex> lock(d->mutex);
				camPlace(d->look, (int)ovi.base_width, (int)ovi.base_height, size, cx, cy);
			}
			obs_sceneitem_crop crop = {};
			obs_sceneitem_get_crop(cam, &crop);
			const float rw = std::max(1.0f, sw - (float)(crop.left + crop.right));
			const float rh = std::max(1.0f, sh - (float)(crop.top + crop.bottom));
			const float s = (float)(size / std::min(rw, rh));
			vec2 scale, pos;
			vec2_set(&scale, s, s);
			vec2_set(&pos, (float)cx - rw * s * 0.5f, (float)cy - rh * s * 0.5f);
			obs_sceneitem_set_bounds_type(cam, OBS_BOUNDS_NONE);
			obs_sceneitem_set_alignment(cam, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
			obs_sceneitem_set_scale(cam, &scale);
			obs_sceneitem_set_pos(cam, &pos);
			obs_sceneitem_set_order(cam, OBS_ORDER_MOVE_TOP);
		}
		/* The halves are still opening over the new picture. */
		for (obs_sceneitem_t *split : splits)
			obs_sceneitem_set_order(split, OBS_ORDER_MOVE_TOP);
		d->shownSince = os_gettime_ns();
	}
	obs_source_release(sceneSource);
}

/* Shows or hides behind the split halves; without a split overlay in the scene, at once. */
void toggle(Data *d)
{
	if (d->busy)
		return;
	int delayMs = 0;
	if (obs_source_t *sceneSource = obs_frontend_get_current_scene()) {
		if (obs_scene_t *scene = obs_scene_from_source(sceneSource)) {
			const auto splits = splitItems(scene);
			if (!splits.empty()) {
				obs_source_t *split = obs_sceneitem_get_source(splits.back());
				obs_sceneitem_set_order(splits.back(), OBS_ORDER_MOVE_TOP);
				calldata_t cd = {};
				proc_handler_call(obs_source_get_proc_handler(split), "play", &cd);
				calldata_free(&cd);
				obs_data_t *settings = obs_source_get_settings(split);
				delayMs = (int)(obs_data_get_int(settings, "duration_ms") * kSwitchShare);
				obs_data_release(settings);
			}
		}
		obs_source_release(sceneSource);
	}

	d->busy = true;
	obs_weak_source_t *weak = obs_source_get_weak_source(d->context);
	QTimer::singleShot(delayMs, qApp, [d, weak]() {
		/* The source may have been removed while the halves were closing. */
		if (obs_source_t *alive = obs_weak_source_get_source(weak)) {
			d->busy = false;
			if (d->shown)
				hide(d);
			else
				show(d);
			obs_source_release(alive);
		}
		obs_weak_source_release(weak);
	});
}

void toggleTask(void *param)
{
	auto *weak = static_cast<obs_weak_source_t *>(param);
	if (obs_source_t *source = obs_weak_source_get_source(weak)) {
		if (auto *d = static_cast<Data *>(obs_obj_get_data(source)))
			toggle(d);
		obs_source_release(source);
	}
	obs_weak_source_release(weak);
}

void hotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	auto *d = static_cast<Data *>(data);
	if (pressed && obs_source_active(d->context))
		obs_queue_task(OBS_TASK_UI, toggleTask, obs_source_get_weak_source(d->context), false);
}

bool toggleClicked(obs_properties_t *, obs_property_t *, void *data)
{
	if (data)
		toggle(static_cast<Data *>(data));
	return false;
}

/* The scene must never be left (or saved) with the webcam still large. */
void frontendEvent(enum obs_frontend_event event, void *data)
{
	if (event == OBS_FRONTEND_EVENT_SCENE_CHANGED || event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING ||
	    event == OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN)
		hide(static_cast<Data *>(data));
}

const char *getName(void *)
{
	return obs_module_text("Outro.Name");
}

void update(void *data, obs_data_t *settings)
{
	auto *d = static_cast<Data *>(data);
	auto text = [settings](const char *key) {
		return QString::fromUtf8(obs_data_get_string(settings, key)).trimmed();
	};
	Look look;
	look.headline = text("headline");
	look.line = text("line");
	look.button = text("button");
	look.handle = text("handle");
	look.background = colorFromObs(obs_data_get_int(settings, "background"));
	look.ink = colorFromObs(obs_data_get_int(settings, "ink"));
	look.accent = colorFromObs(obs_data_get_int(settings, "accent"));
	look.camSize = (int)obs_data_get_int(settings, "cam_size");
	look.camY = (int)obs_data_get_int(settings, "cam_y");
	d->camName = text("cam");

	std::lock_guard<std::mutex> lock(d->mutex);
	d->look = look;
	d->dirty = true;
}

void *create(obs_data_t *settings, obs_source_t *source)
{
	char *path = obs_module_file("title.effect");
	if (!path) {
		obs_log(LOG_WARNING, "[Zoominator] outro: shader file not found");
		return nullptr;
	}
	char *error = nullptr;
	obs_enter_graphics();
	gs_effect_t *effect = gs_effect_create_from_file(path, &error);
	obs_leave_graphics();
	bfree(path);
	if (!effect) {
		obs_log(LOG_WARNING, "[Zoominator] outro: shader failed to load: %s", error ? error : "(no message)");
		bfree(error);
		return nullptr;
	}
	bfree(error);

	auto *d = new Data();
	d->context = source;
	d->effect = effect;
	d->pImage = gs_effect_get_param_by_name(effect, "image");
	d->pOpacity = gs_effect_get_param_by_name(effect, "opacity");
	d->hotkey = obs_hotkey_register_source(source, "zoominator_outro.toggle", obs_module_text("Outro.Toggle"),
					       hotkey, d);
	obs_frontend_add_event_callback(frontendEvent, d);
	update(d, settings);
	return d;
}

void destroy(void *data)
{
	auto *d = static_cast<Data *>(data);
	obs_frontend_remove_event_callback(frontendEvent, d);
	if (d->hotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(d->hotkey);
	if (d->shown) {
		active = false;
		obs_sceneitem_release(d->camItem);
	}
	obs_enter_graphics();
	for (gs_texture_t *texture : d->textures)
		gs_texture_destroy(texture);
	gs_effect_destroy(d->effect);
	obs_leave_graphics();
	delete d;
}

/* Removed from the last scene while shown: give the webcam back first. */
void removed(void *param, calldata_t *)
{
	hide(static_cast<Data *>(param));
}

void render(void *data, gs_effect_t *)
{
	auto *d = static_cast<Data *>(data);
	const uint64_t since = d->shownSince.load();
	obs_video_info ovi = {};
	if (!since || !obs_get_video_info(&ovi))
		return;
	const int cw = (int)ovi.base_width;
	const int ch = (int)ovi.base_height;
	{
		std::lock_guard<std::mutex> lock(d->mutex);
		if (d->dirty || d->canvasW != cw || d->canvasH != ch)
			buildTextures(d, cw, ch);
	}

	const double age = (double)(os_gettime_ns() - since) / 1.0e9;
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	for (int i = 0; i < PieceCount; ++i) {
		gs_texture_t *texture = d->textures[i];
		if (!texture)
			continue;
		/* The background is there at once; the message follows, one piece after another, once the
		 * halves have opened. */
		const double k = i == Background ? 1.0 : std::clamp((age - 0.75 - 0.22 * i) / 0.45, 0.0, 1.0);
		if (k <= 0.0)
			continue;
		const double rise = ch * 0.025 * std::pow(1.0 - k, 3.0);
		const uint32_t w = gs_texture_get_width(texture);
		const uint32_t h = gs_texture_get_height(texture);
		/* The button breathes a little, to draw the eye. */
		const float pulse = i == Button && k >= 1.0 ? 1.0f + 0.025f * (float)(0.5 - 0.5 * std::cos(age * 4.0))
							    : 1.0f;
		gs_effect_set_texture_srgb(d->pImage, texture);
		gs_effect_set_float(d->pOpacity, (float)k);
		gs_matrix_push();
		gs_matrix_translate3f(cw / 2.0f, d->tops[i] + h / 2.0f + (float)rise, 0.0f);
		gs_matrix_scale3f(pulse, pulse, 1.0f);
		gs_matrix_translate3f(-(float)w / 2.0f, -(float)h / 2.0f, 0.0f);
		while (gs_effect_loop(d->effect, "Draw"))
			gs_draw_sprite(texture, 0, w, h);
		gs_matrix_pop();
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
}

uint32_t width(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_width : 0;
}

uint32_t height(void *)
{
	obs_video_info ovi = {};
	return obs_get_video_info(&ovi) ? ovi.base_height : 0;
}

void defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "headline", "کسب‌وکار شما برای ما مهمه");
	obs_data_set_default_string(settings, "line",
				    "فروشگاهی می‌سازیم که خرید ازش راحت باشه");
	obs_data_set_default_string(settings, "button", "برای مشاوره پیام بدید");
	obs_data_set_default_string(settings, "handle", "");
	obs_data_set_default_string(settings, "cam", "");
	/* Colours are stored as 0xAABBGGRR. */
	obs_data_set_default_int(settings, "background", 0xFF100C0A);
	obs_data_set_default_int(settings, "ink", 0xFFFFFFFF);
	obs_data_set_default_int(settings, "accent", 0xFF29A6EB);
	obs_data_set_default_int(settings, "cam_size", 56);
	obs_data_set_default_int(settings, "cam_y", 33);
}

obs_properties_t *properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_button2(props, "toggle", obs_module_text("Outro.Toggle"), toggleClicked, data);
	obs_properties_add_text(props, "headline", obs_module_text("Outro.Headline"), OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "line", obs_module_text("Outro.Line"), OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "button", obs_module_text("Outro.Button"), OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "handle", obs_module_text("Outro.Handle"), OBS_TEXT_DEFAULT);
	obs_property_t *cam = obs_properties_add_list(props, "cam", obs_module_text("Outro.Cam"), OBS_COMBO_TYPE_LIST,
						      OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(cam, obs_module_text("Outro.CamDefault"), "");
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			const uint32_t flags = obs_source_get_output_flags(source);
			const char *id = obs_source_get_id(source);
			if ((flags & OBS_SOURCE_VIDEO) && (flags & OBS_SOURCE_ASYNC) && id) {
				const char *name = obs_source_get_name(source);
				obs_property_list_add_string(static_cast<obs_property_t *>(param), name, name);
			}
			return true;
		},
		cam);
	obs_properties_add_int_slider(props, "cam_size", obs_module_text("Outro.CamSize"), 30, 90, 1);
	obs_properties_add_int_slider(props, "cam_y", obs_module_text("Outro.CamY"), 15, 70, 1);
	obs_properties_add_color(props, "background", obs_module_text("Outro.Background"));
	obs_properties_add_color(props, "ink", obs_module_text("Outro.ButtonInk"));
	obs_properties_add_color(props, "accent", obs_module_text("Title.Accent"));
	obs_properties_add_text(props, "hint", obs_module_text("Outro.Hint"), OBS_TEXT_INFO);
	return props;
}

void *createAndWatch(obs_data_t *settings, obs_source_t *source)
{
	void *d = create(settings, source);
	if (d)
		signal_handler_connect(obs_source_get_signal_handler(source), "remove", removed, d);
	return d;
}

} // namespace

void registerSource()
{
	obs_source_info info = {};
	info.id = kId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.get_name = getName;
	info.create = createAndWatch;
	info.destroy = destroy;
	info.update = update;
	info.get_defaults = defaults;
	info.get_properties = properties;
	info.video_render = render;
	info.get_width = width;
	info.get_height = height;
	obs_register_source(&info);
}

} // namespace zoominator_outro
