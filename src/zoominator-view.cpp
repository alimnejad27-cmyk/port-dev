/* The view while zooming, applied on the graphics thread: where to look, how far the picture is shifted, and the
 * transforms that follow from it. applyZoomToScene runs the steps below in order. */

#include "zoominator-internal.hpp"

static inline double apply_easing(ZoominatorController::ZoomEasing easing, double t, bool zoomingIn)
{
	t = clampd(t, 0.0, 1.0);
	switch (easing) {
	case ZoominatorController::ZoomEasing::EaseOut: {
		const double u = 1.0 - t;
		return 1.0 - u * u * u;
	}
	case ZoominatorController::ZoomEasing::Expo:
		if (t <= 0.0)
			return 0.0;
		if (t >= 1.0)
			return 1.0;
		return t < 0.5 ? std::pow(2.0, 20.0 * t - 10.0) * 0.5 : (2.0 - std::pow(2.0, -20.0 * t + 10.0)) * 0.5;
	case ZoominatorController::ZoomEasing::Punch:
		/* Overshoot only when zooming in; running it backwards would make the
		 * zoom-out bulge outwards first. */
		if (zoomingIn)
			return punch_curve(t);
		return smoothstep(t);
	case ZoominatorController::ZoomEasing::Smooth:
		break;
	}
	return smoothstep(t);
}

/* Remembers when the cursor last moved, so follow mode can rest after a while. */
void ZoominatorController::updateCursorActivity(const CursorSample &cursor, qint64 nowMs)
{
	const float mx = cursor.x;
	const float my = cursor.y;
	const bool mapped = cursor.mapped;
	if (mapped) {
		const double sampleDx = (double)mx - (double)lastCursorSampleX;
		const double sampleDy = (double)my - (double)lastCursorSampleY;
		const bool cursorMoved = !lastCursorSampleValid || sampleDx * sampleDx + sampleDy * sampleDy >= 0.25;
		if (cursorMoved) {
			lastCursorSampleX = mx;
			lastCursorSampleY = my;
			lastCursorSampleValid = true;
			lastCursorMovementMs = nowMs;
			mouseTrackingIdle = false;
		} else if (mouseIdleTimeoutMs > 0 && lastCursorMovementMs > 0 &&
			   nowMs - lastCursorMovementMs >= mouseIdleTimeoutMs) {
			mouseTrackingIdle = true;
		}
	}
}

/* The point of the scene to look at (fx, fy) and where on the canvas it goes (anchor). */
ZoominatorController::ViewPoint ZoominatorController::computeViewPoint(const CursorSample &cursor, double z, double ttA,
								       double cw, double ch, bool centerAnchor)
{
	const double centerX = cw * 0.5;
	const double centerY = ch * 0.5;
	float fx = (float)centerX;
	float fy = (float)centerY;
	float anchorX = (float)centerX;
	float anchorY = (float)centerY;
	const float mx = cursor.x;
	const float my = cursor.y;
	const bool mapped = cursor.mapped;

	if (zoomAnchor == ZoomAnchorMode::CursorFollow && followMouseRuntimeEnabled && !mouseTrackingIdle) {
		targetHasPos = false;
		if (mapped) {
			if (!followHasPos) {
				followX = mx;
				followY = my;
				followHasPos = true;
				edgeZoneHasPos = false;
			}

			/* The easing heads for the cursor, or with an edge zone for the view that keeps the cursor
			 * inside its inner rectangle. On the first frame the two coincide, so nothing moves. */
			double goalX = mx;
			double goalY = my;
			followEdgeZoneGoal(mx, my, z, ttA, cw, ch, centerAnchor, goalX, goalY);

			const double dx = goalX - (double)followX;
			const double dy = goalY - (double)followY;
			const double dist = std::sqrt(dx * dx + dy * dy);

			const double effectiveSpeed = clampd(followSpeed, 0.25, 30.0);
			if (dist > 0.01) {
				const double response =
					1.0 - std::exp(-(2.0 + effectiveSpeed * 1.35) * tickDeltaSeconds);
				const double step = clampd(response, 0.01, 0.92);
				followX = (float)((double)followX + dx * step);
				followY = (float)((double)followY + dy * step);
			}
			fx = followX;
			fy = followY;
			if (centerAnchor) {
				anchorX = (float)((double)followX + ((double)centerX - (double)followX) * ttA);
				anchorY = (float)((double)followY + ((double)centerY - (double)followY) * ttA);
			} else {
				/* Scale around the tracked pointer itself. Anchoring at the canvas
				 * centre makes the first zoom frame pull content sideways before
				 * follow tracking catches up, especially when the pointer starts
				 * near an edge. */
				anchorX = followX;
				anchorY = followY;
			}
		} else if (followHasPos) {
			fx = followX;
			fy = followY;
			if (centerAnchor) {
				anchorX = (float)((double)followX + ((double)centerX - (double)followX) * ttA);
				anchorY = (float)((double)followY + ((double)centerY - (double)followY) * ttA);
			} else {
				anchorX = followX;
				anchorY = followY;
			}
		}
	} else {
		edgeZoneHasPos = false;
		if (!targetHasPos) {
			if (followHasPos) {
				/* Follow mode frozen mid-zoom by the runtime toggle or the
				 * idle timeout: hold the view where the cursor last led it. */
				targetX = followX;
				targetY = followY;
			} else if (mapped) {
				/* CursorStatic: anchor on wherever the cursor was when the
				 * zoom was triggered, then stay put. */
				targetX = mx;
				targetY = my;
			} else {
				targetX = (float)centerX;
				targetY = (float)centerY;
			}
			targetHasPos = true;
		}
		fx = targetX;
		fy = targetY;
		/* The anchor slides from the focal point to the canvas centre with the zoom, so at rest (no
		 * zoom) the transform is the identity. Anchoring at the centre from the start shifts the
		 * whole capture by (centre - focal) while idle - e.g. after Follow mouse (Alt+C) froze the
		 * focal point - and only the edge clamp hides it. */
		anchorX = (float)((double)targetX + ((double)centerX - (double)targetX) * ttA);
		anchorY = (float)((double)targetY + ((double)centerY - (double)targetY) * ttA);
	}

	return {fx, fy, anchorX, anchorY};
}

/* How far the zoomed picture is shifted so that it keeps covering the canvas. */
void ZoominatorController::computeViewOffset(const ViewPoint &view, double z, double cw, double ch, double &offsetX,
					     double &offsetY) const
{
	const float fx = view.fx;
	const float fy = view.fy;
	const float anchorX = view.anchorX;
	const float anchorY = view.anchorY;
	const double marginRatio = (double)edgeOverflowMarginPct / 100.0;
	const double baseMinX = sceneContentBoundsValid ? (double)sceneContentMin.x : 0.0;
	const double baseMinY = sceneContentBoundsValid ? (double)sceneContentMin.y : 0.0;
	const double baseMaxX = sceneContentBoundsValid ? (double)sceneContentMax.x : cw;
	const double baseMaxY = sceneContentBoundsValid ? (double)sceneContentMax.y : ch;
	const double refMinX = (double)anchorX + (baseMinX - (double)fx) * z;
	const double refMaxX = (double)anchorX + (baseMaxX - (double)fx) * z;
	const double refMinY = (double)anchorY + (baseMinY - (double)fy) * z;
	const double refMaxY = (double)anchorY + (baseMaxY - (double)fy) * z;
	const double minOffsetX = cw - refMaxX;
	const double maxOffsetX = -refMinX;
	const double minOffsetY = ch - refMaxY;
	const double maxOffsetY = -refMinY;

	const double overflowLimitX = cw * marginRatio;
	const double overflowLimitY = ch * marginRatio;

	const double minOffsetXClamped = minOffsetX - overflowLimitX;
	const double maxOffsetXClamped = maxOffsetX + overflowLimitX;
	const double minOffsetYClamped = minOffsetY - overflowLimitY;
	const double maxOffsetYClamped = maxOffsetY + overflowLimitY;

	offsetX = 0.0;
	offsetY = 0.0;

	if (minOffsetXClamped <= maxOffsetXClamped) {
		offsetX = clampd(0.0, minOffsetXClamped, maxOffsetXClamped);
	} else {
		offsetX = (minOffsetXClamped + maxOffsetXClamped) * 0.5;
	}

	if (minOffsetYClamped <= maxOffsetYClamped) {
		offsetY = clampd(0.0, minOffsetYClamped, maxOffsetYClamped);
	} else {
		offsetY = (minOffsetYClamped + maxOffsetYClamped) * 0.5;
	}

	/* Centre-focus: no edge clamp at all, so the focus point stays in the middle
	 * of the canvas. Near the capture edges this shows empty canvas. */
	if (centerFocus) {
		offsetX = 0.0;
		offsetY = 0.0;
	}
}

/* Adds the sideways follow of the not-zoomed view to the horizontal shift. */
void ZoominatorController::applyIdlePan(const CursorSample &cursor, float fx, double ttA, double cw, double &offsetX)
{
	const float mx = cursor.x;
	const bool mapped = cursor.mapped;
	const double centerX = cw * 0.5;
	const double baseMinX = sceneContentBoundsValid ? (double)sceneContentMin.x : 0.0;
	const double baseMaxX = sceneContentBoundsValid ? (double)sceneContentMax.x : cw;

	/* Follow mouse sideways: pan the capture so the cursor stays in the middle
	 * horizontally (clamped so the capture still covers the canvas). The pan fades
	 * out as the zoom comes in; with the cursor centred the two blend seamlessly. */
	if (idleFollowX) {
		double panFocal = 0.0;
		bool havePan = false;
		if (zoomAnchor == ZoomAnchorMode::CursorFollow) {
			/* Same focal point the zoom uses, so the pan fades into the zoom
			 * seamlessly and "Follow mouse" off (Alt+C) freezes the view. */
			panFocal = fx;
			havePan = true;
		} else {
			if (mapped && animT <= 0.0) {
				if (!panHasPos) {
					panFollowX = mx;
					panHasPos = true;
				} else {
					const double speed = clampd(followSpeed, 0.25, 30.0);
					const double resp = clampd(
						1.0 - std::exp(-(2.0 + speed * 1.35) * tickDeltaSeconds), 0.01, 0.92);
					panFollowX += ((double)mx - panFollowX) * resp;
				}
			}
			panFocal = panFollowX;
			havePan = panHasPos;
		}
		if (havePan && baseMaxX - baseMinX > cw + 1.0) {
			const double panX = clampd(centerX - panFocal, cw - baseMaxX, -baseMinX);
			offsetX += panX * (1.0 - ttA);
		}
	}
}

static bool contains_item(const std::vector<obs_sceneitem_t *> &items, obs_sceneitem_t *item)
{
	return item && std::find(items.begin(), items.end(), item) != items.end();
}

/* Moves and scales the captured items, and aims their focus blur. */
void ZoominatorController::applyItemTransforms(const ViewTransform &tf, const CursorSample &cursor, double ttA,
					       const std::vector<obs_sceneitem_t *> &liveItems)
{
	const float fx = tf.view.fx;
	const float fy = tf.view.fy;
	const float anchorX = tf.view.anchorX;
	const float anchorY = tf.view.anchorY;
	const double z = tf.z;
	const double offsetX = tf.offsetX;
	const double offsetY = tf.offsetY;
	const float mx = cursor.x;
	const float my = cursor.y;
	const bool mapped = cursor.mapped;
	const bool snapInside = cursor.inside;

	const uint32_t topLeftAlign = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
	for (auto &state : sceneItems) {
		if (!state.item || !state.orig.valid || !contains_item(liveItems, state.item))
			continue;

		if (!state.normalized) {
			if (obs_sceneitem_get_bounds_type(state.item) != OBS_BOUNDS_NONE)
				obs_sceneitem_set_bounds_type(state.item, OBS_BOUNDS_NONE);
			if (obs_sceneitem_get_alignment(state.item) != topLeftAlign)
				obs_sceneitem_set_alignment(state.item, topLeftAlign);
			state.normalized = true;
		}

		vec2 sc{};
		sc.x = state.orig.effectiveScale.x * (float)z;
		sc.y = state.orig.effectiveScale.y * (float)z;

		vec2 pos{};
		pos.x = (float)((double)anchorX + ((double)state.orig.effectivePos.x - (double)fx) * z + offsetX);
		pos.y = (float)((double)anchorY + ((double)state.orig.effectivePos.y - (double)fy) * z + offsetY);

		if (!state.lastAppliedValid || !nearly_equal_vec2(state.lastAppliedScale, sc, kScaleEpsilon)) {
			obs_sceneitem_set_scale(state.item, &sc);
			state.lastAppliedScale = sc;
		}

		if (!state.lastAppliedValid || !nearly_equal_vec2(state.lastAppliedPos, pos)) {
			obs_sceneitem_set_pos(state.item, &pos);
			state.lastAppliedPos = pos;
		}

		state.lastAppliedValid = true;

		if (state.blurFilter) {
			/* The cursor is in unzoomed scene coordinates, so mapping it through the
			 * item's original transform gives the source pixel under it directly;
			 * only sizes depend on the current zoom. Rotation is ignored. */
			const float osx = std::max(state.orig.effectiveScale.x, 0.0001f);
			const float osy = std::max(state.orig.effectiveScale.y, 0.0001f);
			const float cxSrc = (mx - state.orig.effectivePos.x) / osx + (float)state.orig.crop.left;
			const float cySrc = (my - state.orig.effectivePos.y) / osy + (float)state.orig.crop.top;
			const float shown = std::max(0.0001f, (osx + osy) * 0.5f * (float)z);
			const float blurSrc = std::min(12.0f, (float)focusBlurPx / shown);
			const bool on = focusEnabled && mapped && snapInside;
			if (showFocusWhenNotZoomed) {
				/* Stays fully on and only the radius eases between the two sizes. */
				const double idleS = focusIdleScale();
				const double rad =
					(double)coneRadius(focusIdleRadius) +
					((double)coneRadius(focusRadius) - (double)coneRadius(focusIdleRadius)) * ttA;
				const double softK = idleS + (1.0 - idleS) * ttA;
				zoominator_blur::setParams(state.blurFilter, cxSrc, cySrc, (float)rad / shown,
							   (float)(coneSoftness() * softK) / shown, blurSrc,
							   on ? 1.0f : 0.0f);
			} else {
				zoominator_blur::setParams(state.blurFilter, cxSrc, cySrc,
							   (float)coneRadius(focusRadius) / shown,
							   (float)coneSoftness() / shown, blurSrc,
							   on ? (float)ttA : 0.0f);
			}
		}
	}
}

/* Tells the overlays where the screen's rectangle is right now. */
void ZoominatorController::publishScreenRect(const std::vector<obs_sceneitem_t *> &liveItems)
{
	/* Frame: the screen's rectangle as it appears right now. */
	if (frameEnabled || tilt3dEnabled || focusEnabled) {
		vec2 fmn{}, fmx{};
		bool fvalid = false;
		for (auto &state : sceneItems) {
			if (!state.item || !state.orig.valid || !state.lastAppliedValid ||
			    !contains_item(liveItems, state.item))
				continue;
			if (!obs_sceneitem_visible(state.item))
				continue;
			OrigState moved = state.orig;
			moved.effectivePos = state.lastAppliedPos;
			moved.effectiveScale = state.lastAppliedScale;
			accumulateItemBounds(moved, obs_sceneitem_get_source(state.item), fmn, fmx, fvalid);
		}
		if (fvalid && focusEnabled)
			zoominator_dimmask::setSheet(fmn.x, fmn.y, fmx.x, fmx.y);
		if (fvalid && frameEnabled)
			zoominator_frame::setRect(fmn.x, fmn.y, fmx.x, fmx.y);
		if (fvalid && tilt3dEnabled)
			zoominator_tilt::setSheet(fmn.x, fmn.y, fmx.x, fmx.y);
	}
}

/* Marker placement is published rather than applied: creating the marker source, rebuilding its image and setting
 * filter values all mutate the scene graph, which must not happen from the graphics tick. The Qt timer picks this
 * up. A cursor dot does not need frame-perfect timing; the zoom transform does, which is the whole point of this
 * split. "steady" is the shortcut taken when the followed view has not moved enough to move the items. */
void ZoominatorController::publishOverlayPlacement(const ViewTransform &tf, const CursorSample &cursor, double ttA,
						   double cw, double ch, bool steady)
{
	/* Without a click position the halo is hidden; its place then defaults to the canvas centre. */
	float markerSceneX = (float)(cw * 0.5);
	float markerSceneY = (float)(ch * 0.5);
	bool markerHasPoint = false;

	std::lock_guard<std::mutex> lock(inputMutex);
	if (showCursorMarker && mk.clickHasPos) {
		markerSceneX = mk.clickX;
		markerSceneY = mk.clickY;
		markerHasPoint = true;
	}

	auto canvasX = [&tf](double x) {
		return (double)tf.view.anchorX + (x - (double)tf.view.fx) * tf.z + tf.offsetX;
	};
	auto canvasY = [&tf](double y) {
		return (double)tf.view.anchorY + (y - (double)tf.view.fy) * tf.z + tf.offsetY;
	};

	pendingMarkerVisible = showCursorMarker && markerHasPoint;
	pendingMarkerX = canvasX(markerSceneX);
	pendingMarkerY = canvasY(markerSceneY);
	pendingFocusVisible = focusEnabled && cursor.mapped && cursor.inside;
	pendingFocusX = canvasX(cursor.x);
	pendingFocusY = canvasY(cursor.y);
	pendingFocusOpacity = (int)std::lround(ttA * 255.0);
	pendingCursorVisible = cursorRingEnabled && cursor.mapped && cursor.inside;
	pendingCursorZ = tf.z;
	pendingCursorX = canvasX(cursor.x);
	pendingCursorY = canvasY(cursor.y);
	/* Only the shortcut has ever set these two; kept as it was. */
	if (steady) {
		pendingMarkerZ = tf.z;
		pendingFocusFresh = true;
	}
}

void ZoominatorController::applyZoomToScene(double t)
{
	if (sceneItems.empty())
		return;

	/* Scene and cursor come from the snapshot the Qt timer publishes; both
	 * obs_frontend_get_current_scene() and QCursor::pos() are main-thread only.
	 * Take our own ref under the lock so the main thread cannot release the
	 * scene out from under us mid-frame. */
	obs_source_t *sceneSource = nullptr;
	CursorSample cursor;
	{
		std::lock_guard<std::mutex> lock(inputMutex);
		if (input.sceneRef)
			sceneSource = obs_source_get_ref(input.sceneRef);
		cursor.mapped = input.mapped;
		cursor.inside = input.inside;
		cursor.x = input.sceneX;
		cursor.y = input.sceneY;
	}

	obs_scene_t *scene = sceneSource ? obs_scene_from_source(sceneSource) : nullptr;
	if (!scene) {
		if (sceneSource)
			obs_source_release(sceneSource);
		return;
	}

	/* Released at every exit below; applyZoomToScene has several. */
	struct SceneRefGuard {
		obs_source_t *ref;
		~SceneRefGuard()
		{
			if (ref)
				obs_source_release(ref);
		}
	} sceneRefGuard{sceneSource};

	std::vector<obs_sceneitem_t *> liveItems;
	collect_live_scene_items(scene, liveItems);

	const double tt = apply_easing(easing, t, animDir.load(std::memory_order_relaxed) >= 0);
	/* Position blends must stay inside 0..1 even when the scale overshoots. */
	const double ttA = clampd(tt, 0.0, 1.0);

	obs_video_info ovi{};
	const bool haveVi = obs_get_video_info(&ovi);
	const double cw = haveVi ? (double)ovi.base_width : 1920.0;
	const double ch = haveVi ? (double)ovi.base_height : 1080.0;

	/* Portrait cover: on a canvas taller than wide, a landscape capture is
	 * letterboxed. While active, add whatever extra scale is needed for the
	 * captured content to fill the canvas, so the view behaves like a camera
	 * panning across the capture instead of leaving gaps above and below. */
	double coverBase = 1.0;
	if (portraitCover && ch > cw && sceneContentBoundsValid) {
		const double contentW = std::max(1.0, (double)sceneContentMax.x - (double)sceneContentMin.x);
		const double contentH = std::max(1.0, (double)sceneContentMax.y - (double)sceneContentMin.y);
		coverBase = std::max(1.0, std::max(cw / contentW, ch / contentH));
	}
	const bool coverActive = coverBase > 1.0001;

	const double zBase = (renderedZoomFactor <= 1.0) ? 1.0 : renderedZoomFactor;
	const double zTarget = zBase * coverBase;
	hudZoom.store((float)(1.0 + (zBase - 1.0) * tt), std::memory_order_relaxed);
	const double z = 1.0 + (zTarget - 1.0) * tt;

	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
	updateCursorActivity(cursor, nowMs);

	/* Re-centre the view on the cursor when the margin is enabled or when cover
	 * mode is zooming far past the canvas; the clamp still keeps the capture
	 * covering the canvas. */
	const bool centerAnchor = edgeOverflowMarginPct > 0 || coverActive || centerFocus;

	ViewTransform tf;
	tf.z = z;
	tf.view = computeViewPoint(cursor, z, ttA, cw, ch, centerAnchor);
	computeViewOffset(tf.view, z, cw, ch, tf.offsetX, tf.offsetY);
	applyIdlePan(cursor, tf.view.fx, ttA, cw, tf.offsetX);

	const qint64 nowApplyMs = nowMs;
	const bool steadyFollow = zoomAnchor == ZoomAnchorMode::CursorFollow && followMouseRuntimeEnabled &&
				  !mouseTrackingIdle && animDir.load(std::memory_order_relaxed) == 0 && animT >= 0.999;
	if (steadyFollow) {
		const float dx = tf.view.fx - lastFollowAnchorX;
		const float dy = tf.view.fy - lastFollowAnchorY;
		const bool followMovedEnough = !lastFollowAnchorValid || ((dx * dx + dy * dy) >= 1.0f);
		if (!followMovedEnough && nowApplyMs - lastTransformApplyMs < 16) {
			publishOverlayPlacement(tf, cursor, ttA, cw, ch, true);
			return;
		}
	}

	lastTransformApplyMs = nowApplyMs;
	lastFollowAnchorX = tf.view.fx;
	lastFollowAnchorY = tf.view.fy;
	lastFollowAnchorValid = true;

	applyItemTransforms(tf, cursor, ttA, liveItems);

	/* Webcam placed by numbers: glides between the resting and the zoomed place. */
	/* Only while the zoom is moving is the webcam forced every frame. At rest, or
	 * held at full zoom, it is placed once per change, so it can still be dragged
	 * in OBS (idle follow keeps this function running at rest). */
	camProgress = ttA;
	applyCamLayout(scene, ttA, animDir.load(std::memory_order_relaxed) != 0);

	publishScreenRect(liveItems);
	publishOverlayPlacement(tf, cursor, ttA, cw, ch, false);
}
