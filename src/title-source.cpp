#include "title-source.hpp"

#include <obs-module.h>

#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <mutex>

#include "paint-helpers.hpp"

namespace zoominator_titles {
namespace {

constexpr const char *kId = "zoominator_titles";
/* Output channel that carries the sound into the recording (55 to 61 are taken by the other effects). */
constexpr uint32_t kSoundChannel = 54;
constexpr double kInSeconds = 0.40;
constexpr double kOutSeconds = 0.25;

struct Style {
	QColor box;
	QColor ink;
	QColor accent;
	QString fontFile;
	double textScale = 1.0;
	double position = 0.66; /* middle of the card, as a share of the canvas height */

	bool samePicture(const Style &o) const
	{
		return box == o.box && ink == o.ink && accent == o.accent && fontFile == o.fontFile &&
		       textScale == o.textScale;
	}
};

enum class Request { None, Next, Previous, First, Hide };

struct Data {
	obs_source_t *context = nullptr;
	gs_effect_t *effect = nullptr;
	gs_eparam_t *pImage = nullptr, *pOpacity = nullptr;

	std::mutex mutex; /* guards everything below */
	Style style;
	QStringList titles;
	int index = -1;      /* the title on screen or shown last; -1 before the first */
	int holdSeconds = 4; /* 0 = stays until hidden or replaced */
	Request request = Request::None;
	bool dirty = true; /* the card must be painted and uploaded again */
	int canvasW = 0, canvasH = 0;
	obs_source_t *sound = nullptr; /* private media source, null when silent */

	/* Graphics thread only. */
	gs_texture_t *texture = nullptr;
	bool shown = false;
	double age = 0.0;      /* seconds since the current card appeared */
	double leaving = -1.0; /* seconds into the way out, -1 while staying */

	obs_hotkey_id keys[3] = {OBS_INVALID_HOTKEY_ID, OBS_INVALID_HOTKEY_ID, OBS_INVALID_HOTKEY_ID};
};

/* The words of a title in as few lines as fit maxWidth. */
QStringList wrapWords(const QFontMetricsF &metrics, const QString &text, double maxWidth)
{
	QStringList lines;
	QString line;
	const auto words = text.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
	for (const QString &word : words) {
		const QString longer = line.isEmpty() ? word : line + QLatin1Char(' ') + word;
		if (!line.isEmpty() && metrics.horizontalAdvance(longer) > maxWidth) {
			lines << line;
			line = word;
		} else {
			line = longer;
		}
	}
	if (!line.isEmpty())
		lines << line;
	return lines;
}

/* The card with its shadow, only as large as it needs to be. */
QImage paintCard(const Style &s, const QString &title, int canvasW, int canvasH)
{
	const double base = std::min(canvasW, canvasH);
	double size = base * 0.062 * s.textScale;
	const double maxText = canvasW * 0.76;

	QFont font(fontFamilyOfFile(s.fontFile));
	font.setPixelSize(std::max(1, (int)std::lround(size)));
	QStringList lines = wrapWords(QFontMetricsF(font), title, maxText);

	/* A Persian title that starts with an English word must still read right to left. */
	const bool rightToLeft = std::any_of(title.begin(), title.end(), [](QChar c) {
		return c.direction() == QChar::DirR || c.direction() == QChar::DirAL;
	});

	QList<QPainterPath> paths;
	double widest = 1.0;
	for (QString line : lines) {
		if (rightToLeft)
			line.prepend(QChar(0x200F)); /* right-to-left mark */
		QPainterPath path;
		path.addText(0.0, 0.0, font, line);
		/* Joined Persian letters overlap; the default odd-even rule would punch holes there. */
		path.setFillRule(Qt::WindingFill);
		widest = std::max(widest, path.boundingRect().width());
		paths << path;
	}
	/* A single word can still be too wide: shrink the whole text then. */
	const double shrink = std::min(1.0, maxText / widest);
	size *= shrink;
	widest *= shrink;

	const double lineHeight = size * 1.55;
	const double padX = size * 0.75;
	const double padY = size * 0.38;
	const double bar = size * 0.16;
	const double margin = size * 0.6; /* room for the shadow */
	const double boxW = widest + 2.0 * padX;
	const double boxH = lineHeight * std::max<qsizetype>(1, paths.size()) + 2.0 * padY;

	QImage image((int)std::ceil(boxW + 2.0 * margin), (int)std::ceil(boxH + 2.0 * margin),
		     QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	QPainter p(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);

	const QRectF box(margin, margin, boxW, boxH);
	const double radius = size * 0.42;
	for (int i = 6; i >= 1; --i) {
		const double grow = margin * 0.8 * i / 6.0;
		p.setBrush(QColor(0, 0, 0, 14));
		p.drawRoundedRect(box.adjusted(-grow, -grow * 0.6, grow, grow), radius + grow, radius + grow);
	}
	p.setBrush(s.box);
	p.drawRoundedRect(box, radius, radius);
	/* The accent bar sits on the right, where Persian reading starts. */
	p.setBrush(s.accent);
	p.drawRoundedRect(QRectF(box.right() - bar * 2.2, box.top() + boxH * 0.24, bar, boxH * 0.52), bar / 2.0,
			  bar / 2.0);

	p.setBrush(s.ink);
	for (int i = 0; i < paths.size(); ++i) {
		const QRectF ink = paths[i].boundingRect();
		p.save();
		p.translate(box.center().x(), box.top() + padY + lineHeight * (i + 0.5));
		p.scale(shrink, shrink);
		/* Centred on the line by the letters' usual height, so dots and tails do not move the baseline. */
		p.translate(-ink.center().x(), QFontMetricsF(font).capHeight() / 2.0);
		p.drawPath(paths[i]);
		p.restore();
	}
	p.end();
	return image.convertToFormat(QImage::Format_ARGB32);
}

void releaseSound(Data *d)
{
	obs_source_t *old = nullptr;
	{
		std::lock_guard<std::mutex> lock(d->mutex);
		std::swap(old, d->sound);
	}
	if (!old)
		return;
	obs_source_t *onChannel = obs_get_output_source(kSoundChannel);
	if (onChannel == old)
		obs_set_output_source(kSoundChannel, nullptr);
	obs_source_release(onChannel);
	obs_source_release(old);
}

void loadSound(Data *d, obs_data_t *settings)
{
	const bool on = obs_data_get_bool(settings, "sound_on");
	const float volume = (float)obs_data_get_int(settings, "sound_volume") / 100.0f;
	if (on) {
		/* Already loaded: only the volume can have changed. */
		std::lock_guard<std::mutex> lock(d->mutex);
		if (d->sound) {
			obs_source_set_volume(d->sound, volume);
			return;
		}
	}
	releaseSound(d);
	if (!on)
		return;
	char *path = obs_module_file("sounds/split_hit.wav");
	if (!path)
		return;
	obs_data_t *s = obs_data_create();
	obs_data_set_bool(s, "is_local_file", true);
	obs_data_set_string(s, "local_file", path);
	obs_data_set_bool(s, "looping", false);
	obs_data_set_bool(s, "close_when_inactive", false);
	obs_data_set_bool(s, "restart_on_activate", false);
	obs_data_set_bool(s, "hw_decode", false);
	obs_data_set_bool(s, "clear_on_media_end", false);
	obs_source_t *source = obs_source_create_private("ffmpeg_source", "Zoominator Title sound", s);
	obs_data_release(s);
	bfree(path);
	if (!source)
		return;
	obs_source_set_volume(source, volume);
	std::lock_guard<std::mutex> lock(d->mutex);
	d->sound = source;
}

/* UI thread: output channels are not changed from the graphics thread. */
void playSound(void *param)
{
	auto *source = static_cast<obs_source_t *>(param);
	obs_set_output_source(kSoundChannel, source);
	obs_source_media_restart(source);
	obs_source_release(source);
}

void ask(Data *d, Request request)
{
	std::lock_guard<std::mutex> lock(d->mutex);
	d->request = request;
}

/* A copy in a scene that is not on air stays quiet. */
void hotkey(void *data, Request request, bool pressed)
{
	auto *d = static_cast<Data *>(data);
	if (pressed && obs_source_active(d->context))
		ask(d, request);
}

void nextKey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	hotkey(data, Request::Next, pressed);
}

void previousKey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	hotkey(data, Request::Previous, pressed);
}

void hideKey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	hotkey(data, Request::Hide, pressed);
}

bool nextClicked(obs_properties_t *, obs_property_t *, void *data)
{
	if (data)
		ask(static_cast<Data *>(data), Request::Next);
	return false;
}

bool firstClicked(obs_properties_t *, obs_property_t *, void *data)
{
	if (data)
		ask(static_cast<Data *>(data), Request::First);
	return false;
}

bool hideClicked(obs_properties_t *, obs_property_t *, void *data)
{
	if (data)
		ask(static_cast<Data *>(data), Request::Hide);
	return false;
}

const char *getName(void *)
{
	return obs_module_text("Title.Name");
}

void update(void *data, obs_data_t *settings)
{
	auto *d = static_cast<Data *>(data);
	Style s;
	s.box = colorFromObs(obs_data_get_int(settings, "box"));
	s.ink = colorFromObs(obs_data_get_int(settings, "ink"));
	s.accent = colorFromObs(obs_data_get_int(settings, "accent"));
	s.textScale = (double)obs_data_get_int(settings, "text_scale") / 100.0;
	s.position = (double)obs_data_get_int(settings, "position") / 100.0;
	s.fontFile = QString::fromUtf8(obs_data_get_string(settings, "font_file"));
	if (s.fontFile.isEmpty()) {
		const bool extraBold = obs_data_get_int(settings, "font_weight") == 800;
		char *path = obs_module_file(extraBold ? "fonts/Arad-ExtraBold.ttf" : "fonts/Arad-Black.ttf");
		s.fontFile = QString::fromUtf8(path ? path : "");
		bfree(path);
	}

	QStringList titles;
	const auto lines = QString::fromUtf8(obs_data_get_string(settings, "titles")).split(QLatin1Char('\n'));
	for (const QString &line : lines) {
		if (!line.trimmed().isEmpty())
			titles << line.trimmed();
	}

	loadSound(d, settings);

	std::lock_guard<std::mutex> lock(d->mutex);
	d->holdSeconds = (int)obs_data_get_int(settings, "hold_seconds");
	d->dirty = d->dirty || !s.samePicture(d->style) || titles != d->titles;
	d->style = s;
	d->titles = titles;
	d->index = std::min(d->index, (int)titles.size() - 1);
}

void destroy(void *data)
{
	auto *d = static_cast<Data *>(data);
	for (obs_hotkey_id id : d->keys) {
		if (id != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_unregister(id);
	}
	releaseSound(d);
	obs_enter_graphics();
	gs_texture_destroy(d->texture);
	gs_effect_destroy(d->effect);
	obs_leave_graphics();
	delete d;
}

void *create(obs_data_t *settings, obs_source_t *source)
{
	char *path = obs_module_file("title.effect");
	if (!path) {
		obs_log(LOG_WARNING, "[Zoominator] titles: shader file not found");
		return nullptr;
	}
	char *error = nullptr;
	obs_enter_graphics();
	gs_effect_t *effect = gs_effect_create_from_file(path, &error);
	obs_leave_graphics();
	bfree(path);
	if (!effect) {
		obs_log(LOG_WARNING, "[Zoominator] titles: shader failed to load: %s", error ? error : "(no message)");
		bfree(error);
		return nullptr;
	}
	bfree(error);

	auto *d = new Data();
	d->context = source;
	d->effect = effect;
	d->pImage = gs_effect_get_param_by_name(effect, "image");
	d->pOpacity = gs_effect_get_param_by_name(effect, "opacity");
	d->keys[0] =
		obs_hotkey_register_source(source, "zoominator_titles.next", obs_module_text("Title.Next"), nextKey, d);
	d->keys[1] = obs_hotkey_register_source(source, "zoominator_titles.previous", obs_module_text("Title.Previous"),
						previousKey, d);
	d->keys[2] =
		obs_hotkey_register_source(source, "zoominator_titles.hide", obs_module_text("Title.Hide"), hideKey, d);
	update(d, settings);
	return d;
}

void tick(void *data, float seconds)
{
	auto *d = static_cast<Data *>(data);
	obs_source_t *sound = nullptr;
	{
		std::lock_guard<std::mutex> lock(d->mutex);
		const Request request = d->request;
		d->request = Request::None;
		const int count = (int)d->titles.size();
		if (request == Request::Hide) {
			if (d->shown && d->leaving < 0.0)
				d->leaving = 0.0;
		} else if (request != Request::None && count > 0) {
			if (request == Request::First)
				d->index = 0;
			else if (request == Request::Next)
				d->index = (d->index + 1) % count;
			else
				d->index = d->index <= 0 ? count - 1 : d->index - 1;
			d->shown = true;
			d->age = 0.0;
			d->leaving = -1.0;
			d->dirty = true;
			sound = obs_source_get_ref(d->sound);
		} else if (d->shown) {
			d->age += seconds;
			if (d->leaving >= 0.0)
				d->leaving += seconds;
			else if (d->holdSeconds > 0 && d->age >= kInSeconds + d->holdSeconds)
				d->leaving = 0.0;
			if (d->leaving >= kOutSeconds)
				d->shown = false;
		}
	}
	if (sound)
		obs_queue_task(OBS_TASK_UI, playSound, sound, false);
}

void render(void *data, gs_effect_t *)
{
	auto *d = static_cast<Data *>(data);
	obs_video_info ovi = {};
	if (!d->shown || !obs_get_video_info(&ovi))
		return;
	const int cw = (int)ovi.base_width;
	const int ch = (int)ovi.base_height;

	double position = 0.0;
	{
		std::lock_guard<std::mutex> lock(d->mutex);
		if (d->index < 0 || d->index >= d->titles.size())
			return;
		if (d->dirty || d->canvasW != cw || d->canvasH != ch) {
			const QImage card = paintCard(d->style, d->titles[d->index], cw, ch);
			const uint8_t *bits = card.constBits();
			gs_texture_destroy(d->texture);
			d->texture = gs_texture_create((uint32_t)card.width(), (uint32_t)card.height(), GS_BGRA, 1,
						       &bits, 0);
			d->canvasW = cw;
			d->canvasH = ch;
			d->dirty = false;
		}
		position = d->style.position;
	}
	if (!d->texture)
		return;

	/* In: rises a little past its place and settles. Out: sinks and fades. */
	const double in = std::min(1.0, d->age / kInSeconds);
	const double u = in - 1.0;
	const double eased = 1.0 + 2.4 * u * u * u + 1.4 * u * u;
	const double out = d->leaving < 0.0 ? 0.0 : std::min(1.0, d->leaving / kOutSeconds);
	const double drop = ch * 0.045 * ((1.0 - eased) + out * out);
	const double opacity = std::min(1.0, in * 2.0) * (1.0 - out);

	const uint32_t w = gs_texture_get_width(d->texture);
	const uint32_t h = gs_texture_get_height(d->texture);

	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(d->pImage, d->texture);
	gs_effect_set_float(d->pOpacity, (float)opacity);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f((float)((cw - (int)w) / 2.0), (float)(ch * position - h / 2.0 + drop), 0.0f);
	while (gs_effect_loop(d->effect, "Draw"))
		gs_draw_sprite(d->texture, 0, w, h);
	gs_matrix_pop();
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
	obs_data_set_default_string(
		settings, "titles",
		"فیلتر لحظه‌ای محصولات\nخرید در چند قدم ساده\nنمایش عالی روی موبایل");
	/* Colours are stored as 0xAABBGGRR. */
	obs_data_set_default_int(settings, "box", 0xFF141414);
	obs_data_set_default_int(settings, "ink", 0xFFFFFFFF);
	obs_data_set_default_int(settings, "accent", 0xFF29A6EB);
	obs_data_set_default_int(settings, "font_weight", 800);
	obs_data_set_default_string(settings, "font_file", "");
	obs_data_set_default_int(settings, "text_scale", 100);
	obs_data_set_default_int(settings, "position", 66);
	obs_data_set_default_int(settings, "hold_seconds", 4);
	obs_data_set_default_bool(settings, "sound_on", true);
	obs_data_set_default_int(settings, "sound_volume", 45);
}

obs_properties_t *properties(void *data)
{
	obs_properties_t *props = obs_properties_create();
	obs_properties_add_text(props, "titles", obs_module_text("Title.List"), OBS_TEXT_MULTILINE);
	obs_properties_add_button2(props, "next", obs_module_text("Title.Next"), nextClicked, data);
	obs_properties_add_button2(props, "first", obs_module_text("Title.First"), firstClicked, data);
	obs_properties_add_button2(props, "hide", obs_module_text("Title.Hide"), hideClicked, data);
	obs_properties_add_color(props, "box", obs_module_text("Title.Box"));
	obs_properties_add_color(props, "ink", obs_module_text("Title.Ink"));
	obs_properties_add_color(props, "accent", obs_module_text("Title.Accent"));
	obs_property_t *weight = obs_properties_add_list(props, "font_weight", obs_module_text("Split.Weight"),
							 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(weight, "Arad Black", 900);
	obs_property_list_add_int(weight, "Arad ExtraBold", 800);
	obs_properties_add_path(props, "font_file", obs_module_text("Split.FontFile"), OBS_PATH_FILE,
				"Fonts (*.ttf *.otf)", nullptr);
	obs_properties_add_int_slider(props, "text_scale", obs_module_text("Split.TextScale"), 60, 160, 1);
	obs_properties_add_int_slider(props, "position", obs_module_text("Title.Position"), 8, 92, 1);
	obs_properties_add_int_slider(props, "hold_seconds", obs_module_text("Title.Hold"), 0, 15, 1);
	obs_properties_add_bool(props, "sound_on", obs_module_text("Split.SoundOn"));
	obs_properties_add_int_slider(props, "sound_volume", obs_module_text("Split.SoundVolume"), 0, 100, 1);
	obs_properties_add_text(props, "hint", obs_module_text("Title.Hint"), OBS_TEXT_INFO);
	return props;
}

} // namespace

void registerSource()
{
	obs_source_info info = {};
	info.id = kId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.get_name = getName;
	info.create = create;
	info.destroy = destroy;
	info.update = update;
	info.get_defaults = defaults;
	info.get_properties = properties;
	info.video_tick = tick;
	info.video_render = render;
	info.get_width = width;
	info.get_height = height;
	obs_register_source(&info);
}

} // namespace zoominator_titles
