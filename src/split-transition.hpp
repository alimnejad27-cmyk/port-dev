#pragma once

/* A scene transition: two slanted halves with one word each slide in from the sides, meet in the middle, cover the
 * screen while the scene changes, then open again. Add it under Scene Transitions. Words, colours, font and length
 * are set in the transition's properties. */
namespace zoominator_split {

/* Registers the transition type. Call once from obs_module_load. */
void registerTransition();

} // namespace zoominator_split
