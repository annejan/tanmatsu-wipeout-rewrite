# tanmatsu-wipeout-rewrite: working notes

## The human's answers

- 2026-12-19: "wipEout Rewrite sounds like a fun game to port".
- 2026-12-19: game data: a disc image of SCUS-94301
  (NTSC-U, 1 data and 8 audio tracks).
- 2026-12-19: publish it in the app repository, although upstream has no licence.
  The human has sent phoboslab a message.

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

- tools/data/prepare_data.py makes the card's folder from the disc. class.prm
  and champ.prm have lit polygons (types 16 and 18) and normals, which the
  engine refuses: the light is baked into colours. The intro is a PlayStation
  stream that ffmpeg reads (-f psxstr) from raw 2352-byte sectors.
- Songs 9 to 11 are not on the disc: platform_open_asset() plays 1 to 3.

## Badge protocol

- MCP server: badge_claim (sd_folders: /sd/wipeout), appfs_install, app_start,
  badge_release. Slug com.annejan.wipeout.

- AppFS is full (128 KB free): the app is on the card, in
  /sd/apps/com.annejan.wipeout. After a new binary there, the old copy in AppFS
  must go (port-game skill, release.md).

## Builds

PC (tools/host): 400 random scenes against render_software.c, 0.5% of the
pixels differ on average (rounding in blends); ThreadSanitizer reports nothing.
A race on each of the 7 circuits in both classes under ASan and UBSan: no memory
errors. 3700 to 5800 triangles a frame offered, 800 to 1300 drawn, 2469 at most
(the list holds 8192).

- Build 1 (7f21362), 2026-12-19, first boot: plays. Menus 60 fps, races 27 to
  37. Human: intro sound jittery; "texturing artifacts" on the rotating things
  when you choose a craft; what are the controls? Log: the intro fell to 9 to 25
  fps (MPEG decoding), the mixer took 400 ms a second in a race.
- Build 2 (d1e9567): own mixer (about 100 ms a second), intro at 15 pictures a
  second with the sound 0.3 s ahead, controls screen at the start, autorun.txt.
  Unattended: races 21 to 34 fps; a frame is game 10 to 29 ms, raster 44 to 64 ms
  on two cores. The pictures from the badge are the PC's (menus and race), so
  the artifacts are not a fault of the P4. Human: "looks quite fast"; the tails
  of the ships are glitchy.
- Build 3: the tails. A fin has two faces in one plane and they fought for each
  pixel: back faces were only dropped after the first race had asked for it. The
  GL renderer drops them from the start.
  Human: "this plays well". Log, 4 s averages: intro 43 to 59 fps, menus 60,
  race 27 on average, 19 to 34. Raster is the limit: 46 to 84 ms a frame on two
  cores, game 11 to 23 ms.
- Build 4: faster drawing. The same key script on the badge, 4 s averages in the
  race: 30 to 42 fps (build 3's renderer with only the cheaper pixel loops and
  the sky last: 25 to 37); raster 36 to 46 ms, game 9 to 17 ms. What it took:
  - Objects and track pieces outside the view or past the fade distance are
    skipped whole (wo_cull.c). The engine's own far limit for the track compares
    a distance with a squared distance and never holds: the whole circuit was
    pushed every frame. Triangles offered: 2200 to 2600 a frame, was 4000 to 5800;
    the same ones are drawn.
  - The sky covers nearly the whole screen and is drawn first: now after the
    solid triangles, only where there is no depth yet.
  - Small triangles are linear on the screen, with no division for each line.
    Perspective pieces are as long as half a texel of error allows.
  - Textures have copies of half, a quarter and an eighth of the size.
  - Set-up is still about half of the raster time; texture reads from PSRAM cost
    only about 5% (wo_render_bench(), in the log of an autorun with pictures).
  Pictures differ from build 3 in 0.1% of the pixels, but for the smaller
  textures far away.
  Log of that race, 4 s averages: 35 fps on average, 23 to 46 (build 3: 27, 19 to
  34); 16 of 95 averages are under 30, with raster 48 to 68 ms.
  Human, with a USB gamepad: "everything looked great"; only the d-pad works, not
  the analog inputs.
- Build 5: the left stick steers and pitches and L2 and R2 are the air brakes,
  unless the player bound them to something else. Upstream binds the sticks for
  the menus only. Dead zone 0.2. The log has a line when an axis first moves.
  Human, with the gamepad: half a push turns gently, the nose stays level, L2 and
  R2 brake; "everything is perfect".
- 0.1.0 (revision 1, tag v0.1.0, 47a6556), 2026-12-19: published. The build from
  GitHub Actions on the badge, human: "it played perfectly". App repository:
  https://github.com/Nicolai-Electronics/app-repository/pull/332, merged after the
  human talked the licence risk over with Renze. No answer from phoboslab yet.
- 0.1.1 (26 December 2026; on the badge only a start check, to the title screen,
  50 s without a restart; the controller not tried by hand): the pad check asked for the
  kit's device_connected, which any unplugged USB device clears, so a pad died
  when the mouse beside it was unplugged (found in Tyrian, tanmatsu-tyrian
  2220cfb). Only gamepad_seen counts now. Run on a PC: raw reports of a Stadia
  pad, a mouse and media keys through the kit's badge_hid and port/wo_input.c;
  before the change the pad was dead after each unplugging, now it lives.
  `make -C tools/host pad` keeps the check.

## Lessons for the skill

- An upstream without a licence cannot be linked with the port kit's GPL
  components (tpk_crashlog, tpk_profiler, tpk_audio_ring) in a binary that
  is given away. Source: LICENSE. Badge: no. Belongs: choosing.md.
- A key script with fixed time steps that runs on the PC and on the badge, with
  pictures saved on the card, proves the badge's renderer against the PC's
  without a human. Source: wo_autorun.c, wo_script.h (d1e9567). Badge: yes.
  Belongs: diagnostics.md.
- ffmpeg reads a PlayStation intro (-f psxstr) from raw 2352-byte sectors.
  MPEG-1 at 15 fps needs -strict unofficial and a decoder that knows rate code 9.
  Source: tools/data/prepare_data.py. Badge: not yet. Belongs: audio.md.
- Take a renderer's start state from the reference renderer's init function, not
  from a second one: upstream's software renderer starts with culling off, its GL
  one with culling on. Source: wo_render.c, cull_backface. Badge: yes. Belongs:
  symptoms/5-picture.md.
- Count what the engine offers against what is drawn before you tune the pixel
  loop: an engine written for a GPU pushes whole levels. Skipping by bounding
  sphere with the linker's --wrap took 4 to 5 ms from a 20 ms game frame.
  Source: wo_cull.c. Badge: yes. Belongs: symptoms/6-slow.md.
- Draw the last frame again on one core with parts left out (no pixels, texels
  from internal RAM) and read mcycle and minstret: it says in one run whether
  set-up, instructions or PSRAM is the limit. Source: wo_render_bench(). Badge:
  yes. Belongs: diagnostics.md.
- An engine can read analog sticks and still not bind them by default: ask for a
  race with the pad in the first playtest that has one, and look at the default
  bindings in the source. Source: wo_input.c, bind_free_axes(). Badge: yes.
  Belongs: input.md.
- Read upstream's README on its licence before you offer the human the choice to
  publish: this one says the code may come from a leak. Source: README.md,
  Licence. Badge: no. Belongs: choosing.md.
