# tanmatsu-wipeout-rewrite: working notes

## The human's answers

- 2026-12-19: "wipEout Rewrite sounds like a fun game to port". Asked, no
  answer yet: the game data (none on disk), and whether to publish, as
  upstream has no licence.

## Decisions

- Engine: phoboslab/wipeout-rewrite, submodule at b425ecb, unmodified. Port
  kit 1c01064. Scaffold from tanmatsu-dethrace.
- No GPL code in the app: upstream has no licence at all. So the crash record is
  tanmatsu-lara's (BSD-2-Clause), not tpk_crashlog, and there is no
  tpk_profiler.
- Renderer: port/wo_render.c in the place of render_software.c. Triangles are
  set up on core 0 and drawn in bands of 16 lines by both cores; band colour
  (RGB565) and depth (32-bit 1/w) in internal RAM, 38 KB a core. Textures
  are RGB555 + alpha bit. One frame is built while the one before it is drawn.
- Look as upstream's GL shader: colours up to 2x, fade out from 48000 to 64000.
- 400x240, exactly 2x on the panel. Options > Video > resolution switches.
- Data folder /wipeout on the card; saves and log.txt in it.
- sfx.c's mixer runs in the audio task on core 1. The game changes the music
  file under a lock (--wrap sfx_music_play, sfx_set_external_mix_cb).
- -fsingle-precision-constant and port/wo_prefix.h keep doubles out of the hot
  code. Left in double: system_time() and system_tick().

## Badge protocol

- MCP server: badge_claim (sd_folders: /sd/wipeout), appfs_install, app_start,
  badge_release. Slug com.annejan.wipeout.

## Builds

None on the badge yet. 2026-12-19: debug 799 KB, release 634 KB. PC: 400
random scenes against render_software.c, 0.5% of the pixels differ on average
(rounding in blends); ThreadSanitizer reports nothing.

## Lessons for the skill

- An upstream without a licence cannot be linked with the port kit's GPL
  components (tpk_crashlog, tpk_profiler, tpk_audio_ring) in a binary that
  is given away. Source: LICENSE. Badge: no. Belongs: choosing.md.
