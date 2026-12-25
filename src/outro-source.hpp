#pragma once

#include <atomic>

/* "Zoominator Outro": the closing shot of a Reel. Its hotkey (or button) plays the split overlay and, while the
 * screen is covered, hides everything behind a clean background, shows the webcam large in the middle and adds a
 * short message with a call to action. The same key brings the scene back. */
namespace zoominator_outro {

/* Registers the source type. Call once from obs_module_load. */
void registerSource();

/* True while the closing shot is on screen. The plugin then leaves the layer order and the webcam's place alone.
 */
inline std::atomic<bool> active{false};

} // namespace zoominator_outro
