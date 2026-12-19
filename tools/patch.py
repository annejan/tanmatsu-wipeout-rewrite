#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
"""patch.py <engine source> <changed copy>: the port's changes to the engine.

The engine's submodule stays as it is. A text that upstream changed is an
error here, not a change that silently does nothing.
"""

import os
import sys

PATCHES = {
    "sfx.c": [
        # The port's mixer takes its place.
        ("void sfx_stereo_mix(float *buffer", "void sfx_stereo_mix_upstream(float *buffer"),
    ],
    "intro.c": [
        # Sound is decoded ahead, so that a slow picture does not stop it.
        ("plm_set_audio_stream(plm, 0);", "plm_set_audio_stream(plm, 0);\n\tplm_set_audio_lead_time(plm, 0.3);"),
        # The intro is 15 pictures a second. MPEG-1 has no code for that: ffmpeg
        # writes the one of Xing, which pl_mpeg does not know.
        (
            "int h = plm_get_height(plm);",
            "int h = plm_get_height(plm);\n\tif (plm->video_decoder && plm->video_decoder->framerate == 0) {\n"
            "\t\tplm->video_decoder->framerate = 15;\n\t}",
        ),
    ],
}
APPEND = {"sfx.c": '\n#include "wo_mix.inc"\n'}

source, target = sys.argv[1:]
name = os.path.basename(source)
with open(source, encoding="utf-8") as f:
    text = f.read()
for old, new in PATCHES[name]:
    if text.count(old) != 1:
        sys.exit("%s changed upstream: %r is there %d times. Check tools/patch.py" % (name, old, text.count(old)))
    text = text.replace(old, new)
with open(target, "w", encoding="utf-8") as f:
    f.write(text + APPEND.get(name, ""))
