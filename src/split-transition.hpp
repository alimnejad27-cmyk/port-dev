#pragma once

/* A scene transition: two slanted halves with one word each slide in from the sides, meet in the middle, cover the
 * screen while the scene changes, then open again. Add it under Scene Transitions. Words, colours, font and length
 * are set in the transition's properties.
 *
 * The same animation also exists as a source, "Zoominator Split Overlay": it plays over the current scene, without
 * changing it, when its hotkey or its Play button is pressed. */
namespace zoominator_split {

/* Registers the transition type and the overlay source. Call once from obs_module_load. */
void registerTransition();

} // namespace zoominator_split
