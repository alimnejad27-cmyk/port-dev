/* Countdown before recording. See zoominator-countdown.hpp. The controller part starts the recording after the
 * countdown; it can be started from a hotkey (set in OBS Settings > Hotkeys) or from the Tools menu. */

#include "zoominator-countdown.hpp"
#include "zoominator-internal.hpp"

#include <QAbstractButton>
#include <QCursor>
#include <QFont>
#include <QGuiApplication>
#include <QPainter>
#include <QScreen>
#include <QMouseEvent>
#include <QTimer>

ZoominatorCountdown::ZoominatorCountdown(QWidget *parent) : QWidget(parent)
{
	setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus |
		       Qt::WindowTransparentForInput);
	setAttribute(Qt::WA_TranslucentBackground, true);
	setAttribute(Qt::WA_ShowWithoutActivating, true);
	setAttribute(Qt::WA_TransparentForMouseEvents, true);
	setFocusPolicy(Qt::NoFocus);
	resize(220, 220);
}

void ZoominatorCountdown::showNumber(int number)
{
	shown = number;
	QScreen *screen = QGuiApplication::screenAt(QCursor::pos());
	if (!screen)
		screen = QGuiApplication::primaryScreen();
	if (screen) {
		const QRect g = screen->geometry();
		move(g.center() - QPoint(width() / 2, height() / 2));
	}
	if (!isVisible())
		show();
	raise();
	update();
}

void ZoominatorCountdown::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(15, 15, 18, 215));
	p.drawEllipse(rect().adjusted(4, 4, -4, -4));
	QFont f = font();
	f.setBold(true);
	f.setPixelSize(130);
	p.setFont(f);
	p.setPen(QColor(240, 240, 245));
	p.drawText(rect(), Qt::AlignCenter, QString::number(shown));
}

/* Main thread. Starts the countdown, or cancels it when one is already running. Does nothing while recording. */
void ZoominatorController::startCountdownRecording()
{
	if (shuttingDown)
		return;
	if (countdownRt.timer.isActive()) {
		cancelCountdown();
		return;
	}
	if (obs_frontend_recording_active())
		return;

	countdownRt.left = std::clamp(countdown.sec, 1, 10);
	if (!countdownRt.widget)
		countdownRt.widget = new ZoominatorCountdown();
	countdownRt.widget->showNumber(countdownRt.left);
	countdownRt.timer.start();
}

void ZoominatorController::cancelCountdown()
{
	countdownRt.timer.stop();
	if (countdownRt.widget)
		countdownRt.widget->hide();
}

void ZoominatorController::onCountdownTick()
{
	if (shuttingDown) {
		cancelCountdown();
		return;
	}
	--countdownRt.left;
	if (countdownRt.left > 0) {
		countdownRt.widget->showNumber(countdownRt.left);
		return;
	}
	cancelCountdown();
	/* Let the number disappear from the screen before the first recorded frame. */
	QTimer::singleShot(250, this, [this]() {
		if (!shuttingDown && !obs_frontend_recording_active())
			obs_frontend_recording_start();
	});
}

namespace {
/* Sits on OBS's own Start Recording button. While the option is on, a click on it (when nothing is recording)
 * starts the countdown instead of the recording; the countdown then starts the recording itself. */
class RecordButtonFilter final : public QObject {
public:
	explicit RecordButtonFilter(ZoominatorController *c, QObject *parent) : QObject(parent), ctl(c) {}

	bool eventFilter(QObject *obj, QEvent *event) override
	{
		if (!ctl || !ctl->countdown.onDefaultRecord || obs_frontend_recording_active())
			return false;
		auto *button = qobject_cast<QAbstractButton *>(obj);
		if (!button)
			return false;
		switch (event->type()) {
		case QEvent::MouseButtonPress:
		case QEvent::MouseButtonDblClick:
			return static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton && button->isEnabled();
		case QEvent::MouseButtonRelease: {
			auto *me = static_cast<QMouseEvent *>(event);
			if (me->button() != Qt::LeftButton || !button->isEnabled())
				return false;
			if (button->rect().contains(me->position().toPoint()))
				ctl->startCountdownRecording();
			return true;
		}
		default:
			return false;
		}
	}

private:
	ZoominatorController *ctl;
};
} // namespace

/* Main thread. Finds OBS's Start Recording button and puts the filter on it. Retried by the caller until the
 * button exists. */
void ZoominatorController::installRecordButtonFilter()
{
	if (countdownRt.recordButtonFilterInstalled || shuttingDown)
		return;
	auto *mainWin = static_cast<QWidget *>(obs_frontend_get_main_window());
	if (!mainWin)
		return;
	auto *button = mainWin->findChild<QAbstractButton *>(QStringLiteral("recordButton"));
	if (!button)
		return;
	button->installEventFilter(new RecordButtonFilter(this, button));
	countdownRt.recordButtonFilterInstalled = true;
}

static void countdown_hotkey_cb(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	auto *ctl = static_cast<ZoominatorController *>(data);
	if (!pressed || !ctl)
		return;
	/* Called on OBS's hotkey thread. One key both starts (with the countdown) and stops. */
	QMetaObject::invokeMethod(
		ctl,
		[ctl]() {
			if (obs_frontend_recording_active())
				obs_frontend_recording_stop();
			else
				ctl->startCountdownRecording();
		},
		Qt::QueuedConnection);
}

static void pause_hotkey_cb(void *, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	/* OBS ignores this if the recording's encoder cannot pause. */
	if (pressed && obs_frontend_recording_active())
		obs_frontend_recording_pause(!obs_frontend_recording_paused());
}

static void countdown_save_cb(obs_data_t *saveData, bool saving, void *data)
{
	auto *ctl = static_cast<ZoominatorController *>(data);
	if (!ctl || ctl->countdownHotkeyId == OBS_INVALID_HOTKEY_ID)
		return;
	const std::pair<const char *, obs_hotkey_id> keys[] = {
		{"zoominator_countdown_hotkey", ctl->countdownHotkeyId},
		{"zoominator_pause_hotkey", ctl->pauseHotkeyId},
	};
	for (const auto &[name, id] : keys) {
		if (saving) {
			obs_data_array_t *arr = obs_hotkey_save(id);
			obs_data_set_array(saveData, name, arr);
			obs_data_array_release(arr);
		} else {
			obs_data_array_t *arr = obs_data_get_array(saveData, name);
			obs_hotkey_load(id, arr);
			obs_data_array_release(arr);
		}
	}
}

void ZoominatorController::registerCountdownHotkey()
{
	if (countdownHotkeyId != OBS_INVALID_HOTKEY_ID)
		return;
	countdownHotkeyId = obs_hotkey_register_frontend(
		"zoominator.countdown_record", obs_module_text("Hotkey.StartCountdown"), countdown_hotkey_cb, this);
	pauseHotkeyId = obs_hotkey_register_frontend("zoominator.pause_record",
						     obs_module_text("Hotkey.PauseRecording"), pause_hotkey_cb, this);
	obs_frontend_add_save_callback(countdown_save_cb, this);
}

void ZoominatorController::unregisterCountdownHotkey()
{
	cancelCountdown();
	delete countdownRt.widget;
	countdownRt.widget = nullptr;
	if (countdownHotkeyId == OBS_INVALID_HOTKEY_ID)
		return;
	obs_frontend_remove_save_callback(countdown_save_cb, this);
	obs_hotkey_unregister(countdownHotkeyId);
	obs_hotkey_unregister(pauseHotkeyId);
	countdownHotkeyId = OBS_INVALID_HOTKEY_ID;
	pauseHotkeyId = OBS_INVALID_HOTKEY_ID;
}
