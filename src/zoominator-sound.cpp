/* Sound effects: short sounds for zoom in, zoom out, typing and mouse clicks.
 *
 * Each sound is a hidden-from-scenes ffmpeg_source set as a global output
 * channel, so it is mixed straight into the recording like Desktop Audio and
 * never goes through the speakers. Everything here runs on the Qt main thread. */

#include "zoominator-internal.hpp"

#include <obs-module.h>

#include <QTimer>
#include <QDir>

namespace {
constexpr int kSoundChannel[ZoominatorController::kSoundSlots] = {58, 59, 60, 61};
const char *kSoundSourceName[ZoominatorController::kSoundSlots] = {"Zoominator Sound: Zoom In",
								   "Zoominator Sound: Zoom Out",
								   "Zoominator Sound: Typing",
								   "Zoominator Sound: Click"};
const char *kDefaultFile(int slot, bool loop)
{
	if (slot == 0)
		return "sounds/zoom_in.wav";
	if (slot == 1)
		return "sounds/zoom_out.wav";
	if (slot == 3)
		return "sounds/click.wav";
	return loop ? "sounds/typing_loop.wav" : "sounds/typing_tick.wav";
}
} // namespace

QString ZoominatorController::soundDir() const
{
	char *p = obs_module_config_path("sounds");
	if (!p)
		return QString();
	QString dir = QString::fromUtf8(p);
	bfree(p);
	os_mkdirs(dir.toUtf8().constData());
	return dir;
}

QString ZoominatorController::effectiveSoundFile(int slot) const
{
	if (!sound.file[slot].isEmpty() && QFileInfo::exists(sound.file[slot]))
		return sound.file[slot];
	const bool loop = (slot == 2 && sound.typingMode == "loop");
	char *p = obs_module_file(kDefaultFile(slot, loop));
	if (!p)
		return QString();
	const QString path = QString::fromUtf8(p);
	bfree(p);
	return path;
}

void ZoominatorController::releaseSoundSources()
{
	soundRt.typingLooping = false;
	for (int i = 0; i < kSoundSlots; ++i) {
		if (!soundRt.src[i])
			continue;
		obs_set_output_source((uint32_t)kSoundChannel[i], nullptr);
		obs_source_release(soundRt.src[i]);
		soundRt.src[i] = nullptr;
		soundRt.srcPath[i].clear();
		soundRt.srcLoop[i].clear();
	}
}

void ZoominatorController::ensureSoundSources()
{
	if (!sound.enabled && !soundRt.src[0] && !soundRt.src[1] && !soundRt.src[2] && !soundRt.src[3])
		return;

	for (int i = 0; i < kSoundSlots; ++i) {
		const QString path = effectiveSoundFile(i);
		const QString loopKey = (i == 2 && sound.typingMode == "loop") ? QStringLiteral("1")
									       : QStringLiteral("0");

		if (path.isEmpty()) {
			if (soundRt.src[i]) {
				obs_set_output_source((uint32_t)kSoundChannel[i], nullptr);
				obs_source_release(soundRt.src[i]);
				soundRt.src[i] = nullptr;
			}
			continue;
		}

		if (soundRt.src[i] && (soundRt.srcPath[i] != path || soundRt.srcLoop[i] != loopKey)) {
			/* Different file or loop mode: start over so the old file is released. */
			obs_set_output_source((uint32_t)kSoundChannel[i], nullptr);
			obs_source_release(soundRt.src[i]);
			soundRt.src[i] = nullptr;
		}

		if (!soundRt.src[i]) {
			obs_data_t *s = obs_data_create();
			obs_data_set_bool(s, "is_local_file", true);
			obs_data_set_string(s, "local_file", path.toUtf8().constData());
			obs_data_set_bool(s, "looping", loopKey == "1");
			obs_data_set_bool(s, "close_when_inactive", false);
			obs_data_set_bool(s, "restart_on_activate", false);
			obs_data_set_bool(s, "hw_decode", false);
			obs_data_set_bool(s, "clear_on_media_end", false);
			soundRt.src[i] = obs_source_create("ffmpeg_source", kSoundSourceName[i], s, nullptr);
			obs_data_release(s);
			if (!soundRt.src[i]) {
				blog(LOG_WARNING, "[Zoominator] Could not create the sound source.");
				continue;
			}
			soundRt.srcPath[i] = path;
			soundRt.srcLoop[i] = loopKey;
			/* A media source starts playing when it becomes active; keep that silent. */
			obs_source_set_muted(soundRt.src[i], true);
			obs_set_output_source((uint32_t)kSoundChannel[i], soundRt.src[i]);
			obs_source_t *src = soundRt.src[i];
			obs_source_get_ref(src);
			QTimer::singleShot(400, this, [this, src, i]() {
				if (soundRt.src[i] == src) {
					obs_source_media_stop(src);
					obs_source_set_muted(src, false);
				}
				obs_source_release(src);
			});
		}
		obs_source_set_volume(soundRt.src[i], (float)sound.volume[i] / 100.0f);
	}
}

void ZoominatorController::previewSound(int slot)
{
	if (slot < 0 || slot >= kSoundSlots)
		return;
	const bool was = sound.enabled;
	sound.enabled = true;
	ensureSoundSources();
	sound.enabled = was;
	if (!soundRt.src[slot])
		return;
	obs_source_set_volume(soundRt.src[slot], (float)sound.volume[slot] / 100.0f);
	obs_source_media_restart(soundRt.src[slot]);
	if (slot == 2 && sound.typingMode == "loop") {
		/* A loop would never end on its own. */
		obs_source_t *src = soundRt.src[slot];
		obs_source_get_ref(src);
		QTimer::singleShot(1800, this, [this, src, slot]() {
			if (soundRt.src[slot] == src)
				obs_source_media_stop(src);
			obs_source_release(src);
		});
	}
}

void ZoominatorController::playSound(int slot)
{
	if (!sound.enabled || shuttingDown || slot < 0 || slot > 1 || !sound.on[slot])
		return;
	ensureSoundSources();
	if (!soundRt.src[slot])
		return;
	obs_source_media_restart(soundRt.src[slot]);
}

void ZoominatorController::typingLoopWatch()
{
	if (!soundRt.typingLooping)
		return;
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (now - soundRt.typingLastMs >= 450) {
		soundRt.typingLooping = false;
		if (soundRt.src[2])
			obs_source_media_stop(soundRt.src[2]);
		return;
	}
	QTimer::singleShot(150, this, [this]() { typingLoopWatch(); });
}

void ZoominatorController::onTypingSound()
{
	if (!sound.enabled || shuttingDown || !sound.on[2])
		return;
	ensureSoundSources();
	if (!soundRt.src[2])
		return;
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (sound.typingMode == "loop") {
		soundRt.typingLastMs = now;
		if (!soundRt.typingLooping) {
			soundRt.typingLooping = true;
			obs_source_media_restart(soundRt.src[2]);
			QTimer::singleShot(150, this, [this]() { typingLoopWatch(); });
		}
		return;
	}
	/* One tick per key; very fast repeats are thinned out. */
	if (now - soundRt.typingLastMs < 45)
		return;
	soundRt.typingLastMs = now;
	obs_source_media_restart(soundRt.src[2]);
}

/* A mouse button went down somewhere. Called from the mouse hook, so the work is queued to the main thread. */
void ZoominatorController::onClickSound()
{
	if (!sound.enabled || shuttingDown || !sound.on[3])
		return;
	/* Clicks in OBS itself (Start Recording, this dialog) are not part of the video. */
	if (obs_window_is_foreground())
		return;
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	if (now - soundRt.clickLastMs < 40)
		return;
	soundRt.clickLastMs = now;
	ensureSoundSources();
	if (!soundRt.src[3])
		return;
	obs_source_media_restart(soundRt.src[3]);
}
