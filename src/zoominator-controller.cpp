/* Core: lifecycle, zoom state machine, per-frame tick and the zoom transform. */

#include "zoominator-internal.hpp"
#include "edge-zone.hpp"
#include "zoominator-hud.hpp"

bool ZoominatorController::usesWheelZoomGesture() const
{
	/* The wheel-zoom gesture and its settings were removed; X2 toggle is a plain toggle now. */
	return false;
}

/* Modifier + wheel: every notch is one small step. From 1x the first notch
 * only zooms in by one step (it does not jump to the full zoom level), more
 * notches go deeper, wheel down steps back and zooms out fully at 1x. The
 * configured zoom level is put back once the zoom has ended. */
void ZoominatorController::wheelZoom(int direction, int steps)
{
	if (shuttingDown || direction == 0 || steps <= 0)
		return;

	const bool zoomedNow = zoomedView() && animDir.load(std::memory_order_relaxed) >= 0;
	const double step = std::max(0.01, wheelZoomInStep);
	const double maxZoom = std::max(1.1, wheelZoomMaximum);

	if (wheelBaseZoom <= 1.0)
		wheelBaseZoom = std::max(1.1, zoomFactor);

	if (direction > 0) {
		wheelOutAccum = 0.0;
		if (!zoomedNow) {
			zoomFactor = clampd(1.0 + step * steps, 1.05, maxZoom);
			renderedZoomFactor = zoomFactor;
			/* A wheel notch is not a click, so it must not flash the halo. */
			zoomLatched = false;
			manualZoomIn();
			return;
		}
		zoomFactor = clampd(zoomFactor + step * steps, 1.05, maxZoom);
		return;
	}

	if (!zoomedNow)
		return;
	const double next = zoomFactor - step * steps;
	wheelOutAccum += step * steps;
	if ((wheelZoomExit > 0.0 && wheelOutAccum >= wheelZoomExit - 1e-9) || next <= 1.0 + step * 0.5) {
		wheelOutAccum = 0.0;
		manualZoomOut();
		return;
	}
	zoomFactor = next;
}

/* True while the view is zoomed in or zooming in. With "follow mouse sideways"
 * the zoom engine also runs at rest (1x), which does not count. */
bool ZoominatorController::zoomedView() const
{
	if (!zoomActive.load(std::memory_order_acquire))
		return false;
	const int dir = animDir.load(std::memory_order_relaxed);
	return dir > 0 || (dir == 0 && animT > 0.0);
}

/* Enters the always-on 1x state used by "follow mouse sideways": the normal
 * setup in onTick() captures the items, then the transform only pans them. */
void ZoominatorController::startIdlePan()
{
	markRecoveryActive();
	lastTickMs = 0;
	animT = 0.0;
	animDir.store(0, std::memory_order_relaxed);
	panHasPos = false;
	tickingWanted.store(true, std::memory_order_release);
	ensureTicking(true);
}

void ZoominatorController::requestFitScreen()
{
	if (shuttingDown)
		return;
	/* The sideways pan keeps the engine running at rest and would put the old
	 * layout back, so it is switched off; the engine then winds down by itself. */
	idleFollowX = false;
	if (!zoomActive.load(std::memory_order_acquire) && !pendingFinish.load(std::memory_order_acquire)) {
		pendingFit = false;
		fitScreenNow();
		return;
	}
	pendingFit = true;
	lastFitSummary.clear();
	ensureTicking(true);
}

static QString canvasKey(int cw, int ch)
{
	return QStringLiteral("%1x%2").arg(cw).arg(ch);
}

bool ZoominatorController::canvasIs(int w, int h) const
{
	int cw = 0, ch = 0;
	get_canvas_size(cw, ch);
	return cw == w && ch == h;
}

bool ZoominatorController::hasSavedLayoutForCanvas() const
{
	int cw = 0, ch = 0;
	get_canvas_size(cw, ch);
	return savedLayouts.contains(canvasKey(cw, ch));
}

/* Remembers where the target items sit right now (the resting, unzoomed layout)
 * for the current canvas size. While the engine is running the items are being
 * moved by the zoom, so the positions it captured at rest are used instead. */
int ZoominatorController::saveCurrentLayout(int wantW, int wantH)
{
	std::vector<obs_sceneitem_t *> items;
	enumerateTargetItemsInCurrentScene(items);
	int cw = 0, ch = 0;
	get_canvas_size(cw, ch);
	if (cw <= 0 || ch <= 0)
		return 0;
	if (cw != wantW || ch != wantH)
		return -1;

	QVector<SavedItemLayout> list;
	for (obs_sceneitem_t *item : items) {
		obs_source_t *src = item ? obs_sceneitem_get_source(item) : nullptr;
		if (!src)
			continue;
		OrigState o;
		if (zoomActive.load(std::memory_order_acquire)) {
			for (const auto &st : sceneItems) {
				if (st.item == item && st.orig.valid)
					o = st.orig;
			}
		}
		if (!o.valid)
			o = computeOrigState(item);
		if (!o.valid)
			continue;
		SavedItemLayout l;
		l.name = QString::fromUtf8(obs_source_get_name(src));
		l.px = o.effectivePos.x;
		l.py = o.effectivePos.y;
		l.sx = o.effectiveScale.x;
		l.sy = o.effectiveScale.y;
		l.cropL = o.crop.left;
		l.cropT = o.crop.top;
		l.cropR = o.crop.right;
		l.cropB = o.crop.bottom;
		list.push_back(l);
	}
	if (list.isEmpty())
		return 0;
	savedLayouts.insert(canvasKey(cw, ch), list);
	scheduleSettingsSave();
	return (int)list.size();
}

void ZoominatorController::fitScreenNow()
{
	std::vector<obs_sceneitem_t *> items;
	enumerateTargetItemsInCurrentScene(items);
	int cw = 0, ch = 0;
	get_canvas_size(cw, ch);
	if (cw <= 0 || ch <= 0)
		return;
	int fitted = 0;
	const QVector<SavedItemLayout> saved = savedLayouts.value(canvasKey(cw, ch));
	for (obs_sceneitem_t *item : items) {
		obs_source_t *src = item ? obs_sceneitem_get_source(item) : nullptr;
		if (!src)
			continue;
		if (!saved.isEmpty()) {
			const QString name = QString::fromUtf8(obs_source_get_name(src));
			const SavedItemLayout *hit = nullptr;
			for (const auto &l : saved) {
				if (l.name == name)
					hit = &l;
			}
			if (hit) {
				obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_NONE);
				obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
				obs_sceneitem_set_rot(item, 0.0f);
				obs_sceneitem_crop sc2{};
				sc2.left = hit->cropL;
				sc2.top = hit->cropT;
				sc2.right = hit->cropR;
				sc2.bottom = hit->cropB;
				obs_sceneitem_set_crop(item, &sc2);
				vec2 scl{};
				scl.x = (float)hit->sx;
				scl.y = (float)hit->sy;
				obs_sceneitem_set_scale(item, &scl);
				vec2 p{};
				p.x = (float)hit->px;
				p.y = (float)hit->py;
				obs_sceneitem_set_pos(item, &p);
				lastFitSummary = QStringLiteral("saved layout for %1x%2: scale %3, pos (%4, %5)")
							 .arg(cw)
							 .arg(ch)
							 .arg(hit->sx, 0, 'f', 4)
							 .arg((int)hit->px)
							 .arg((int)hit->py);
				++fitted;
				continue;
			}
		}
		obs_sceneitem_crop crop{};
		obs_sceneitem_get_crop(item, &crop);
		const double w = (double)obs_source_get_width(src) - crop.left - crop.right;
		const double h = (double)obs_source_get_height(src) - crop.top - crop.bottom;
		if (w <= 0.0 || h <= 0.0)
			continue;
		/* Vertical canvas: fill the width. Horizontal canvas: show it all (contain). */
		const double s = (ch > cw) ? (double)cw / w : std::min((double)cw / w, (double)ch / h);
		obs_sceneitem_set_bounds_type(item, OBS_BOUNDS_NONE);
		obs_sceneitem_set_alignment(item, OBS_ALIGN_LEFT | OBS_ALIGN_TOP);
		obs_sceneitem_set_rot(item, 0.0f);
		vec2 sc{};
		sc.x = sc.y = (float)s;
		obs_sceneitem_set_scale(item, &sc);
		vec2 pos{};
		pos.x = (float)(((double)cw - w * s) * 0.5);
		pos.y = (float)(((double)ch - h * s) * 0.5);
		obs_sceneitem_set_pos(item, &pos);
		lastFitSummary = QStringLiteral("%1x%2 -> scale %3, pos (%4, %5), canvas %6x%7")
					 .arg((int)w)
					 .arg((int)h)
					 .arg(s, 0, 'f', 4)
					 .arg((int)pos.x)
					 .arg((int)pos.y)
					 .arg(cw)
					 .arg(ch);
		++fitted;
	}
	if (fitted == 0)
		lastFitSummary.clear();
	if (debug)
		blog(LOG_INFO, "[Zoominator] Fitted %d item(s) to the canvas", fitted);
	refreshFrame();
}

void ZoominatorController::beginWheelZoomGesture()
{
	zoomAdjustButtonHeld = true;
	zoomAdjustedDuringButtonHold = false;
	wheelDeltaRemainder = 0;
	captureMarkerClickPosition();
}

void ZoominatorController::adjustActiveZoomFromWheel(int direction, int steps)
{
	if (!zoomAdjustButtonHeld)
		return;
	if (direction == 0 || steps <= 0)
		return;

	const bool wasActive = zoomActive.load(std::memory_order_acquire);
	const double delta = direction > 0 ? wheelZoomInStep * steps : -wheelZoomOutStep * steps;
	zoomFactor = clampd(zoomFactor + delta, wheelZoomMinimum, wheelZoomMaximum);
	zoomAdjustedDuringButtonHold = true;
	if (zoomFactor > 1.0) {
		if (!wasActive || animDir.load(std::memory_order_relaxed) < 0) {
			/* The existing entrance animation supplies the first transition.
			 * Later wheel notches use renderedZoomFactor's smoothing above. */
			if (!wasActive)
				renderedZoomFactor = zoomFactor;
			startZoomIn();
		}
	} else {
		zoomLatched = false;
		startZoomOut();
	}
	scheduleSettingsSave();
	emit settingsChanged();
}

void ZoominatorController::finishWheelZoomGesture()
{
	zoomAdjustButtonHeld = false;
	wheelDeltaRemainder = 0;
	if (zoomAdjustedDuringButtonHold)
		return;

	zoomFactor = 1.0;
	zoomLatched = false;
	startZoomOut();
	scheduleSettingsSave();
	emit settingsChanged();
}

/* Maps linear animation progress 0..1 to eased progress. Only Punch can leave
 * the 0..1 range (a small overshoot on the way in); callers that interpolate
 * positions rather than scale must clamp. */
static constexpr double kPunchPeakT = 0.636;

/* Inverse of punch_curve on its rising branch [0, kPunchPeakT]. Values at or
 * above 1.0 map to the end of the animation. */
static inline double punch_curve_inverse(double v)
{
	if (v <= 0.0)
		return 0.0;
	if (v >= 1.0)
		return 1.0;
	double lo = 0.0, hi = kPunchPeakT;
	for (int i = 0; i < 40; ++i) {
		const double mid = 0.5 * (lo + hi);
		(punch_curve(mid) < v ? lo : hi) = mid;
	}
	return 0.5 * (lo + hi);
}

/* Inverse of smoothstep on [0,1]. */
static inline double smoothstep_inverse(double y)
{
	y = clampd(y, 0.0, 1.0);
	return 0.5 - std::sin(std::asin(1.0 - 2.0 * y) / 3.0);
}

ZoominatorController &ZoominatorController::instance()
{
	static ZoominatorController inst;
	return inst;
}

ZoominatorController::ZoominatorController()
{
	tickTimer.setInterval(16);
	tickTimer.setTimerType(Qt::PreciseTimer);
	connect(&tickTimer, &QTimer::timeout, this, &ZoominatorController::onTick);
	hudTimer.setInterval(100);
	connect(&hudTimer, &QTimer::timeout, this, [this]() { refreshHud(); });
	hudTimer.start();
	countdownRt.timer.setInterval(1000);
	connect(&countdownRt.timer, &QTimer::timeout, this, [this]() { onCountdownTick(); });
	frameTimer.setInterval(500);
	connect(&frameTimer, &QTimer::timeout, this, [this]() {
		refreshFrame();
		refreshCamRing();
		refreshGuide();
		refreshCursorRing();
		refreshKeyDisplay();
	});
}

ZoominatorController::~ZoominatorController()
{
	mk.source = nullptr;
}

void ZoominatorController::initialize()
{
	loadSettings();
	rebuildTriggersFromSettings();
	obs_frontend_add_event_callback(frontendEventCallback, this);
	/* The output screen may be connected after OBS started (a phone used as a monitor, for example). Wait a moment,
	 * because the system moves and resizes a new screen a few times, then open the projector there. */
	connect(qApp, &QGuiApplication::screenAdded, this, [this](QScreen *) {
		if (projectorScreenKey.isEmpty())
			return;
		QTimer::singleShot(1500, this, [this]() {
			if (!shuttingDown && obsFinishedLoading)
				openOutputProjector();
		});
	});
	obs_add_tick_callback(videoTickCallback, this);
	tickCallbackAdded = true;
	frameTimer.start();
	registerCountdownHotkey();
	zoominator_caret::start();
	QTimer::singleShot(1500, this, [this]() {
		if (shuttingDown)
			return;
		installHooks();
		installRecordButtonFilter();
		/* Idle focus, the frame and idle 3D tilt are driven by the main tick, which
		 * otherwise only starts with the first zoom. Start it now if they need it. */
		refreshIdleFocusTicking();
	});
	QTimer::singleShot(3000, this, [this]() { requestRecoveryRestore(); });
	QTimer::singleShot(5000, this, [this]() {
		if (!shuttingDown)
			cleanup_legacy_marker_items_all_scenes(mk.source);
	});
}

/* Runs when OBS announces that it is exiting, while its sources and frontend still exist; obs_module_unload calls it
 * again, which then does nothing. */
void ZoominatorController::shutdown()
{
	if (shuttingDown)
		return;
	/* First: closing the settings window applies it, which would attach filters and hooks again. */
	if (dialog)
		dialog->close();
	shuttingDown = true;
	/* Must come first: obs_remove_tick_callback blocks until any in-flight tick
	 * returns, so after this the graphics thread can no longer touch our state
	 * while the teardown below dismantles it. */
	if (tickCallbackAdded) {
		obs_remove_tick_callback(videoTickCallback, this);
		tickCallbackAdded = false;
	}
	zoomActive.store(false, std::memory_order_release);
	tickingWanted.store(false, std::memory_order_release);
	obs_frontend_remove_event_callback(frontendEventCallback, this);
	frameTimer.stop();
	hudTimer.stop();
	unregisterCountdownHotkey();
	if (hud) {
		delete hud;
		hud = nullptr;
	}
	uninstallHooks();
	zoominator_caret::stop();
	ensureTicking(false);
	detachBlurFilters();
	detachIdleBlurs();
	detachTilt();
	releaseSoundSources();
	zoominator_frame::clearRect();
	hideGuideInAllScenes();
	hideCursorRingInAllScenes();
	hideKeyDisplayInAllScenes();
	if (camRt.filter) {
		zoominator_camring::detach(camRt.filterTarget, camRt.filter);
		camRt.filter = nullptr;
	}
	if (camRt.filterTarget) {
		obs_source_release(camRt.filterTarget);
		camRt.filterTarget = nullptr;
	}

	obs_source_t *staleRef = nullptr;
	{
		std::lock_guard<std::mutex> lock(inputMutex);
		staleRef = input.sceneRef;
		input.sceneRef = nullptr;
	}
	if (staleRef)
		obs_source_release(staleRef);
	releaseHelperSources();
}

/* The plugin holds one reference to each source and filter it created; the scenes hold their own. */
void ZoominatorController::releaseHelperSources()
{
	obs_source_t **helpers[] = {&mk.source,      &mk.filter,      &focusRt.source,      &focusRt.filter,
				    &frameRt.source, &guideRt.source, &cursorRingRt.source, &keysRt.source};
	for (obs_source_t **helper : helpers) {
		obs_source_release(*helper);
		*helper = nullptr;
	}
}

void ZoominatorController::showDialog()
{
	if (!dialog) {
		dialog = new ZoominatorDialog(reinterpret_cast<QWidget *>(obs_frontend_get_main_window()));
		dialog->setAttribute(Qt::WA_DeleteOnClose, true);
		connect(dialog.data(), &QObject::destroyed, this, [this]() { dialog = nullptr; });
	}
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ZoominatorController::rebuildRuntimeHooks()
{
	camRt.ringUnavailable = false;
	refreshFrame();
	refreshCamRing();
	ensureSoundSources();
	rebuildTriggersFromSettings();
	uninstallHooks();
	installHooks();
	refreshIdleFocusTicking();
}

void ZoominatorController::ensureTicking(bool on)
{
	if (on) {
		if (!tickTimer.isActive())
			tickTimer.start();
	} else {
		if (tickTimer.isActive())
			tickTimer.stop();
	}
}

void ZoominatorController::startZoomIn()
{
	if (animDir.load(std::memory_order_relaxed) <= 0)
		playSound(0);
	markRecoveryActive();
	lastTickMs = 0;
	pendingFinish.store(false, std::memory_order_release);
	animDir.store(+1, std::memory_order_relaxed);
	tickingWanted.store(true, std::memory_order_release);
	ensureTicking(true);
	/* Sample immediately so the first rendered frame after the trigger already
	 * has a scene and a cursor position, rather than waiting for the Qt timer. */
	onTick();
}

void ZoominatorController::startZoomOut()
{
	if (animDir.load(std::memory_order_relaxed) >= 0 && zoomedView())
		playSound(1);
	lastTickMs = 0;
	animDir.store(-1, std::memory_order_relaxed);
	tickingWanted.store(true, std::memory_order_release);
	{
		std::lock_guard<std::mutex> lock(inputMutex);
		mk.flashStartMs = 0;
		mk.flashHoldUntilMs = 0;
		mk.flashFadeOutEndMs = 0;
		mk.clickHasPos = false;
	}
	ensureTicking(true);
}

void ZoominatorController::resetState()
{
	detachBlurFilters();
	detachIdleBlurs();
	zoomPressed = false;
	zoomLatched = false;
	zoomActive.store(false, std::memory_order_release);
	camRt.progress = 0.0;
	tickingWanted.store(false, std::memory_order_release);
	pendingFinish.store(false, std::memory_order_release);
	animT = 0.0;
	renderedZoomFactor = 1.0;
	hudZoom.store(1.0f, std::memory_order_relaxed);
	if (wheelBaseZoom > 1.0) {
		zoomFactor = wheelBaseZoom;
		wheelBaseZoom = 0.0;
	}
	animDir.store(0, std::memory_order_relaxed);
	followHasPos = false;
	edgeZoneHasPos = false;
	panHasPos = false;
	lastCursorSampleValid = false;
	lastCursorMovementMs = 0;
	mouseTrackingIdle = false;
	targetHasPos = false;
	tickDeltaSeconds = 1.0 / 60.0;
	lastTickMs = 0;
	lastTransformApplyMs = 0;
	lastFollowAnchorValid = false;
	sceneItems.clear();
	sceneContentBoundsValid = false;
	sceneContentMin = {};
	sceneContentMax = {};
	mk.currentOpacity = -1;
	{
		std::lock_guard<std::mutex> lock(inputMutex);
		mk.flashStartMs = 0;
		mk.flashHoldUntilMs = 0;
		mk.flashFadeOutEndMs = 0;
		mk.clickHasPos = false;
	}
	obs_source_t *sceneSource = obs_frontend_get_current_scene();
	if (sceneSource) {
		obs_scene_t *scene = obs_scene_from_source(sceneSource);
		if (scene)
			hideMarkerInScene(scene);
		obs_source_release(sceneSource);
	}
}

/* Where the follow easing should head for. Without an edge zone that is the cursor itself. With one, the view
 * holds still while the cursor is inside its inner rectangle and gives way by just the overshoot once the cursor
 * reaches the outer band (see edge-zone.hpp); the easing itself is unchanged, and the clamp to the capture is
 * still applied by the caller. Only active once the zoom-in ramp has finished: during the ramp the view starts
 * on the cursor exactly as without a zone. Runs on the graphics tick. */
void ZoominatorController::followEdgeZoneGoal(double cursorX, double cursorY, double zoom, double zoomRamp,
					      double canvasW, double canvasH, bool centerAnchor, double &goalX,
					      double &goalY)
{
	goalX = cursorX;
	goalY = cursorY;

	const double zone = (double)std::clamp(followEdgeZonePct, 0, kFollowEdgeZoneMaxPct) / 100.0;
	/* centerFocus pins the cursor to the middle of the canvas, which is the opposite of a dead zone. */
	if (zone <= 0.0 || centerFocus || zoomRamp < 0.999 || zoom < kEdgeZoneMinZoom) {
		edgeZoneHasPos = false;
		return;
	}

	using zoominator::edge_zone_center;
	using zoominator::edge_zone_rezoom;
	using zoominator::focal_to_view_center;
	using zoominator::view_center_to_focal;

	const double cx = canvasW * 0.5;
	const double cy = canvasH * 0.5;
	const double k = zoominator::focal_view_factor(zoom, zoomRamp, centerAnchor);

	if (!edgeZoneHasPos) {
		/* Start from the view as it is now, so the zone never makes it jump. */
		edgeZoneX = focal_to_view_center((double)followX, cx, k);
		edgeZoneY = focal_to_view_center((double)followY, cy, k);
		edgeZoneZoom = zoom;
		edgeZoneHasPos = true;
	} else if (zoom != edgeZoneZoom) {
		/* Wheel zoom: keep zooming about the cursor, as follow does without a zone. */
		edgeZoneX = edge_zone_rezoom(edgeZoneX, cursorX, edgeZoneZoom, zoom);
		edgeZoneY = edge_zone_rezoom(edgeZoneY, cursorY, edgeZoneZoom, zoom);
		edgeZoneZoom = zoom;
	}

	edgeZoneX = edge_zone_center(edgeZoneX, cursorX, canvasW / zoom, zone);
	edgeZoneY = edge_zone_center(edgeZoneY, cursorY, canvasH / zoom, zone);

	goalX = view_center_to_focal(edgeZoneX, cx, k);
	goalY = view_center_to_focal(edgeZoneY, cy, k);
}

/* Main-thread half of the loop. Samples everything the graphics thread is not
 * allowed to touch and publishes it. Deliberately does no animation work. */
void ZoominatorController::onTick()
{
	if (pendingFinish.exchange(false)) {
		finishZoomOnMainThread();
		return;
	}

	checkAutoIdle();
	updateTilt();

	if (pendingFit && !zoomActive.load(std::memory_order_acquire) &&
	    !pendingFinish.load(std::memory_order_acquire)) {
		pendingFit = false;
		fitScreenNow();
	}

	if (idleFollowX && !shuttingDown && !tickingWanted.load(std::memory_order_acquire) &&
	    !zoomActive.load(std::memory_order_acquire)) {
		const qint64 nowTry = QDateTime::currentMSecsSinceEpoch();
		if (nowTry - lastIdlePanTryMs >= 500) {
			lastIdlePanTryMs = nowTry;
			startIdlePan();
		}
	}

	const bool zoomTickWanted = tickingWanted.load(std::memory_order_acquire);
	if (!zoomTickWanted)
		updateCursorRingIdle();
	const bool idleFocus = !zoomTickWanted && wantsIdleFocus();
	if (idleFocus || (!zoomTickWanted && (focusRt.shown || !idleBlurs.empty())))
		updateIdleFocus(idleFocus);
	if (!zoomTickWanted && !mk.clickHasPos) {
		if (!idleFocus && !idleFollowX && !tilt.enabled && !wantsCursorRingIdle())
			ensureTicking(false);
		return;
	}
	if (!zoomTickWanted && !marker.showWhenNotZoomed) {
		std::lock_guard<std::mutex> lock(inputMutex);
		mk.clickHasPos = false;
		mk.flashStartMs = 0;
		mk.flashHoldUntilMs = 0;
		mk.flashFadeOutEndMs = 0;
		if (!idleFocus && !idleFollowX && !tilt.enabled && !wantsCursorRingIdle())
			ensureTicking(false);
		return;
	}

	/* A click halo has its own short lifetime and must keep rendering even when
	 * no zoom animation is active. Its captured position is already in canvas
	 * coordinates, so this path can display and fade it entirely on the main
	 * thread without starting or mutating zoom state. */
	if (!zoomTickWanted) {
		const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
		obs_source_t *sceneSource = obs_frontend_get_current_scene();
		if (obs_scene_t *scene = sceneSource ? obs_scene_from_source(sceneSource) : nullptr) {
			const int opacity = currentMarkerOpacity(nowMs);
			if (marker.enabled && opacity > 0) {
				double hx = mk.clickX, hy = mk.clickY;
				applyTiltToIdlePoint(hx, hy);
				updateMarkerPosition(scene, hx, hy, opacity);
			} else
				hideMarkerInScene(scene);
		}
		if (sceneSource)
			obs_source_release(sceneSource);

		if (!isMarkerFlashActive(nowMs)) {
			mk.clickHasPos = false;
			mk.flashStartMs = 0;
			mk.flashHoldUntilMs = 0;
			mk.flashFadeOutEndMs = 0;
			if (!idleFocus && !idleFollowX && !tilt.enabled && !wantsCursorRingIdle())
				ensureTicking(false);
		}
		return;
	}

	/* While the engine only idles at 1x (sideways follow) the items are expected to sit exactly
	 * where it last put them. If one was moved or resized from outside (Fit screen, Edit
	 * Transform, dragging in the preview) the captured original layout is stale and the engine
	 * would drag the item back to it - so the new layout is adopted as the original. The change
	 * has to be seen twice in a row, unchanged, to rule out racing the graphics thread. */
	const qint64 extNowMs = QDateTime::currentMSecsSinceEpoch();
	if (zoomActive.load(std::memory_order_acquire) && !pendingFinish.load(std::memory_order_acquire) &&
	    animDir.load(std::memory_order_relaxed) == 0 && animT <= 0.0 && !sceneItems.empty() &&
	    extNowMs - lastExtCheckMs >= 150) {
		/* Not every tick: this walks the scene under its lock, which the idle pan must not wait on. */
		lastExtCheckMs = extNowMs;
		bool adopt = false;
		std::vector<obs_sceneitem_t *> liveNow;
		if (obs_source_t *cs = obs_frontend_get_current_scene()) {
			if (obs_scene_t *csc = obs_scene_from_source(cs))
				collect_live_scene_items(csc, liveNow);
			obs_source_release(cs);
		}
		for (auto &st : sceneItems) {
			if (!st.item || !st.lastAppliedValid ||
			    std::find(liveNow.begin(), liveNow.end(), st.item) == liveNow.end())
				continue;
			vec2 lp{}, ls{};
			obs_sceneitem_get_pos(st.item, &lp);
			obs_sceneitem_get_scale(st.item, &ls);
			const bool differs = !nearly_equal_vec2(lp, st.lastAppliedPos) ||
					     !nearly_equal_vec2(ls, st.lastAppliedScale, kScaleEpsilon);
			if (!differs) {
				st.extSeen = false;
				continue;
			}
			if (st.extSeen && nearly_equal_vec2(lp, st.extPos) &&
			    nearly_equal_vec2(ls, st.extScale, kScaleEpsilon))
				adopt = true;
			st.extSeen = true;
			st.extPos = lp;
			st.extScale = ls;
		}
		if (adopt) {
			detachBlurFilters();
			detachIdleBlurs();
			zoomActive.store(false, std::memory_order_release);
			sceneItems.clear();
			sceneContentBoundsValid = false;
			panHasPos = false;
		}
	}

	if (!zoomActive.load(std::memory_order_acquire)) {
		std::vector<obs_sceneitem_t *> items;
		enumerateTargetItemsInCurrentScene(items);
		if (items.empty()) {
			if (debug)
				blog(LOG_WARNING, "[Zoominator] No movable scene items in current scene.");
			tickingWanted.store(false, std::memory_order_release);
			if (!idleFollowX && !tilt.enabled)
				ensureTicking(false);
			resetState();
			return;
		}

		/* Runs before zoomActive is published, so the graphics thread cannot be
		 * reading sceneItems while this mutates it. captureOriginalSceneItems
		 * may also saveSettings(), which does file IO - another reason it has
		 * to stay off the render path. */
		detachIdleBlurs();
		detachBlurFilters();
		captureOriginalSceneItems(items);
		if (sceneItems.empty())
			return;
		attachBlurFilters();
	} else {
		/* The sideways follow keeps the engine running, so a focus change must not wait for the next start. */
		syncBlurFilters();
	}

	obs_source_t *sceneSource = obs_frontend_get_current_scene();

	/* All marker scene-graph mutation happens here, on the main thread, using
	 * the placement the graphics tick published. */
	if (obs_scene_t *sc = sceneSource ? obs_scene_from_source(sceneSource) : nullptr) {
		bool markerVisible = false;
		double markerX = 0.0, markerY = 0.0;
		bool focusVisible = false;
		double focusX = 0.0, focusY = 0.0;
		int focusOpacity = 0;
		bool focusFresh = false;
		bool cursorVisible = false;
		double cursorX = 0.0, cursorY = 0.0, cursorZ = 1.0;
		{
			std::lock_guard<std::mutex> lock(inputMutex);
			cursorVisible = pendingCursorVisible;
			cursorX = pendingCursorX;
			cursorY = pendingCursorY;
			cursorZ = pendingCursorZ;
			markerVisible = pendingMarkerVisible;
			markerX = pendingMarkerX;
			markerY = pendingMarkerY;
			focusVisible = pendingFocusVisible;
			focusX = pendingFocusX;
			focusY = pendingFocusY;
			focusOpacity = pendingFocusOpacity;
			focusFresh = pendingFocusFresh;
		}

		/* With "show focus when not zoomed" the spotlight stays fully visible while
		 * zooming and only its radius eases; otherwise it fades with the zoom. */
		applyTiltToIdlePoint(focusX, focusY);
		applyTiltToIdlePoint(markerX, markerY);
		applyTiltToIdlePoint(cursorX, cursorY);
		{
			/* At 1x (sideways follow) the ring obeys "also when not zoomed". */
			const bool ringZoomed = zoomedView() || animT > 0.001;
			zoominator_cursorfx::setCursor(cursorVisible && (cursorRing.idle || ringZoomed), cursorX,
						       cursorY, std::max(1.0, cursorZ));
		}
		const bool keepIdle = focus.showWhenNotZoomed && wantsDim();
		if (wantsDim() && focusVisible && (focusOpacity > 0 || keepIdle)) {
			updateFocus(sc, focusX, focusY, keepIdle ? 255 : focusOpacity, false, focusOpacity);
		} else if (keepIdle && !focusFresh) {
			/* The zoom just started and has not produced a sample yet: leave the
			 * spotlight where it is instead of blinking it off. */
		} else if (focusRt.shown) {
			hideFocusInScene(sc);
			focusRt.shown = false;
		}

		/* The engine also runs at 1x (sideways follow), which is not zoomed: there the halo obeys "Show halo
		 * when not zoomed" and uses the not-zoomed size. */
		const bool zoomedNow = zoomedView() || animT > 0.001 ||
				       (mk.flashStartedZoomed.load(std::memory_order_relaxed) &&
					isMarkerFlashActive(QDateTime::currentMSecsSinceEpoch()));
		if (marker.enabled && markerVisible && (zoomedNow || marker.showWhenNotZoomed)) {
			const int opacity = currentMarkerOpacity(QDateTime::currentMSecsSinceEpoch());
			if (opacity > 0)
				updateMarkerPosition(sc, markerX, markerY, opacity);
			else
				hideMarkerInScene(sc);
		} else if (marker.enabled) {
			hideMarkerInScene(sc);
		}
	}

	int cx = 0, cy = 0;
	float sx = 0.0f, sy = 0.0f;
	bool insideNow = false;
	/* While typing in auto mode, aim at the text caret instead of the mouse so the
	 * view follows what is being written. A click or mouse-driven zoom, or an app
	 * that does not expose its caret, leaves the mouse in charge. */
	bool haveAim = false;
	if (caretFollow && triggerType == "auto") {
		const qint64 nowAimMs = QDateTime::currentMSecsSinceEpoch();
		if (autoLastTypingMs > 0 && nowAimMs - autoLastTypingMs < 1500 && autoLastTypingMs >= autoLastClickMs)
			haveAim = zoominator_caret::latestLogical(cx, cy, 600);
	}
	if (!haveAim)
		haveAim = getCursorPos(cx, cy);
	const bool mappedNow = haveAim && mapCursorToScenePixels(cx, cy, sx, sy, insideNow);

	obs_source_t *previousRef = nullptr;
	{
		std::lock_guard<std::mutex> lock(inputMutex);
		previousRef = input.sceneRef;
		input.sceneRef = sceneSource; /* ownership transferred */
		input.mapped = mappedNow;
		input.inside = insideNow;
		input.sceneX = sx;
		input.sceneY = sy;
	}
	if (previousRef)
		obs_source_release(previousRef);

	/* Published last: the graphics thread may start reading sceneItems the
	 * instant this lands, and by now it has a scene and a cursor sample. */
	zoomActive.store(true, std::memory_order_release);
}

/* Graphics-thread half. Called once per rendered frame with the real frame
 * delta, so motion is correct at any output frame rate. */
void ZoominatorController::videoTickCallback(void *param, float seconds)
{
	auto *self = static_cast<ZoominatorController *>(param);
	if (self)
		self->videoTick((double)seconds);
}

void ZoominatorController::videoTick(double seconds)
{
	if (!zoomActive.load(std::memory_order_acquire) || shuttingDown)
		return;

	/* OBS hands us the true frame delta. Clamp only to survive a stalled
	 * frame, not to impose a rate of our own. */
	tickDeltaSeconds = clampd(seconds, 1.0 / 480.0, 1.0 / 20.0);

	const int dir = animDir.load(std::memory_order_relaxed);
	/* Wheel notches change the target immediately, but the rendered scale
	 * approaches it exponentially. This keeps consecutive notches fluid and
	 * remains frame-rate independent. The normal zoom-out animation owns the
	 * path back to 1x, so do not also shrink the target during that animation. */
	if (dir >= 0 && zoomFactor > 1.0) {
		const double response = 1.0 - std::exp(-kWheelZoomSmoothingRate * tickDeltaSeconds);
		renderedZoomFactor += (zoomFactor - renderedZoomFactor) * response;
		if (std::fabs(zoomFactor - renderedZoomFactor) < 0.0001)
			renderedZoomFactor = zoomFactor;
	}
	/* Punch uses a different curve in than out. If the direction flips while
	 * the animation is in flight (click during a zoom-out, or releasing the
	 * trigger during a zoom-in) re-map animT so the eased value is unchanged,
	 * otherwise the view jumps by up to ~40% of the zoom. */
	if (easing == ZoomEasing::Punch && dir != 0 && lastTickDir != 0 && dir != lastTickDir && animT > 0.0 &&
	    animT < 1.0) {
		if (dir > 0)
			animT = punch_curve_inverse(smoothstep(animT));
		else
			animT = smoothstep_inverse(punch_curve(animT));
	}
	if (dir != 0)
		lastTickDir = dir;

	const int dur = (dir >= 0) ? animInMs : animOutMs;
	animT += (double)dir * (tickDeltaSeconds * 1000.0) / (double)std::max(1, dur);

	if (animT >= 1.0) {
		animT = 1.0;
		animDir.store(0, std::memory_order_relaxed);
	}
	if (animT <= 0.0) {
		animT = 0.0;
		animDir.store(0, std::memory_order_relaxed);
		targetHasPos = false;
		if (dir < 0 && wheelBaseZoom > 1.0) {
			/* Wheel zoom ended: put the configured zoom level back. */
			zoomFactor = wheelBaseZoom;
			wheelBaseZoom = 0.0;
		}
	}

	if (animT == 0.0 && animDir.load(std::memory_order_relaxed) == 0 && !idleFollowX) {
		/* Stop touching shared state here, then let the main thread do the
		 * restore, the settings write and the reset. */
		zoomActive.store(false, std::memory_order_release);
		pendingFinish.store(true, std::memory_order_release);
		return;
	}

	applyZoomToScene(animT);
}

void ZoominatorController::finishZoomOnMainThread()
{
	restoringRecovery = true;
	restoreOriginalSceneItemsFromState();
	restoringRecovery = false;
	clearRecoveryActive();
	tickingWanted.store(false, std::memory_order_release);
	ensureTicking(false);
	resetState();
	if (!wantsIdleFocus())
		hideFocusInAllScenes();
	refreshFrame();
	refreshIdleFocusTicking();
	if (wantsIdleFocus())
		updateIdleFocus(true); /* no gap between the zoom's spotlight and the idle one */
	{
		std::lock_guard<std::mutex> lock(inputMutex);
		pendingFocusVisible = false;
		pendingFocusFresh = false;
		pendingFocusOpacity = 0;
		pendingCursorVisible = false;
	}

	obs_source_t *staleRef = nullptr;
	{
		std::lock_guard<std::mutex> lock(inputMutex);
		staleRef = input.sceneRef;
		input.sceneRef = nullptr;
		input.mapped = false;
	}
	if (staleRef)
		obs_source_release(staleRef);
}

void ZoominatorController::refreshHud()
{
	if (shuttingDown)
		return;
	if (!showStatusHud) {
		if (hud)
			hud->hideBadge();
		return;
	}
	if (!hud)
		hud = new ZoominatorHud();

	ZoominatorHud::State st;
	st.zoomed = zoomedView();
	st.direction = zoomActive.load(std::memory_order_acquire) ? animDir.load(std::memory_order_relaxed) : 0;
	st.level = st.zoomed ? (double)hudZoom.load(std::memory_order_relaxed) : 1.0;
	if (st.level < 1.0)
		st.level = 1.0;

	st.flags << qMakePair(QStringLiteral("FOCUS"), focus.enabled);
	st.recording = obs_frontend_recording_active() ? (obs_frontend_recording_paused() ? 2 : 1) : 0;
	{
		qint64 ms = recAccumMs;
		if (recRunning)
			ms += QDateTime::currentMSecsSinceEpoch() - recSegStartMs;
		st.recElapsedSec = st.recording != 0 ? (int)std::max<qint64>(0, ms / 1000) : 0;
		st.recLimitSec = std::clamp(recLimitSec, 0, 600);
	}

	hud->setState(st);
	if (!hud->isVisible() || hud->corner() != statusHudCorner)
		hud->showInCorner(statusHudCorner);
	else
		hud->ensureExcluded();
}
