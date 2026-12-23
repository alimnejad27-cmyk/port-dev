#pragma once

#include <obs-module.h>

/* A video filter that sends one soft, flat sheen of light diagonally across the live picture, once, when it is
 * started: the sheen enters at one side or corner and leaves at the opposite one. Add it to a source
 * under Filters > Effect Filters. It is started by the OBS hotkey "Zoominator: Play light sweep" (Settings >
 * Hotkeys) or by the "Play now" button in the filter's settings. */
namespace zoominator_sweep {

/* Registers the filter type. Call once from obs_module_load. */
void registerFilter();

/* Registers / removes the hotkey. Call from the controller's initialize() and shutdown(). Main thread only. */
void startHotkey();
void stopHotkey();

} // namespace zoominator_sweep
