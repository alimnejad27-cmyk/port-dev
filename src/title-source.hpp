#pragma once

/* "Zoominator Titles": a source that shows one short feature title at a time on a card, for Reels viewers who
 * watch without sound. The titles are written one per line in the source's properties; a hotkey (or button) shows
 * the next one. */
namespace zoominator_titles {

/* Registers the source type. Call once from obs_module_load. */
void registerSource();

} // namespace zoominator_titles
