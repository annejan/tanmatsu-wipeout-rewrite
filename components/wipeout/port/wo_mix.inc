// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// The engine's mixer, for a small CPU. Included at the end of a copy of
// src/wipeout/sfx.c (CMakeLists.txt), in the place of its sfx_stereo_mix():
// that one looks at every sound for every sample, which took 40% of a core in
// a race. This one mixes one sound after the other, in pieces of 32 samples.
// Volume and pan go to their target as upstream's do (0.999 a sample), in
// straight lines over a piece.

#define WO_MIX_PIECE 32
#define WO_MIX_KEEP  0.968491f  // 0.999 ^ 32

static void wo_mix_node(sfx_t *sfx, float *restrict out, int frames, float master) {
	const sfx_data_t *source = &sources[sfx->source];
	const float scale = master / 32768.0f;

	while (frames > 0) {
		const int piece = frames < WO_MIX_PIECE ? frames : WO_MIX_PIECE;
		const float left0 = sfx->current_volume * clamp(1.0f - sfx->current_pan, 0.0f, 1.0f) * scale;
		const float right0 = sfx->current_volume * clamp(1.0f + sfx->current_pan, 0.0f, 1.0f) * scale;
		const float keep = piece == WO_MIX_PIECE ? WO_MIX_KEEP : 1.0f - 0.001f * piece;
		sfx->current_volume = sfx->volume + (sfx->current_volume - sfx->volume) * keep;
		sfx->current_pan = sfx->pan + (sfx->current_pan - sfx->pan) * keep;
		const float left1 = sfx->current_volume * clamp(1.0f - sfx->current_pan, 0.0f, 1.0f) * scale;
		const float right1 = sfx->current_volume * clamp(1.0f + sfx->current_pan, 0.0f, 1.0f) * scale;
		const float left_step = (left1 - left0) / piece, right_step = (right1 - right0) / piece;
		float left = left0, right = right0;

		const float pitch = sfx->pitch > 0.0f ? sfx->pitch : 0.0f;
		int todo = piece;
		while (todo > 0) {
			if (sfx->position >= source->len) {
				if (flags_not(sfx->flags, SFX_LOOP) || source->len == 0) {
					flags_rm(sfx->flags, SFX_PLAY);
					return;
				}
				sfx->position = fmodf(sfx->position, source->len);
			}
			// How many samples until the end of the sound?
			int n = todo;
			const float rest = (float)source->len - sfx->position;
			if (pitch * n >= rest) {
				n = (int)(rest / pitch);
				n = n < 1 ? 1 : (n > todo ? todo : n);
			}
			const int whole = (int)sfx->position;
			const int16_t *restrict from = source->samples + whole;
			const uint32_t last = source->len - 1 - whole;
			uint32_t at = (uint32_t)((sfx->position - whole) * 65536.0f);
			const uint32_t step = (uint32_t)(pitch * 65536.0f);
			for (int i = 0; i < n; i++) {
				const uint32_t index = at >> 16;
				const float sample = from[index < last ? index : last];
				out[0] += sample * left;
				out[1] += sample * right;
				out += 2;
				left += left_step;
				right += right_step;
				at += step;
			}
			sfx->position += pitch * n;
			todo -= n;
		}
		frames -= piece;
	}
}

void sfx_stereo_mix(float *buffer, uint32_t len) {
	if (external_mix_cb) {
		external_mix_cb(buffer, len);
		return;
	}
	memset(buffer, 0, len * sizeof(float));
	const int frames = len / 2;

	int active = 0;
	for (int n = 0; n < SFX_MAX && active < SFX_MAX_ACTIVE; n++) {
		sfx_t *sfx = &nodes[n];
		if (flags_is(sfx->flags, SFX_PLAY) && (sfx->volume > 0 || sfx->current_volume > 0.01f)) {
			active++;
			wo_mix_node(sfx, buffer, frames, save.sfx_volume);
		}
	}

	if (music->mode == SFX_MUSIC_PAUSED || !music->file) {
		return;
	}
	const float volume = save.music_volume / 32768.0f;
	for (int done = 0; done < frames;) {
		if (music->sample_data_len == music->sample_data_pos) {
			if (!sfx_music_decode_frame()) {
				if (music->mode == SFX_MUSIC_RANDOM) {
					sfx_music_play(rand_int(0, len(def.music)));
				}
				else if (music->mode == SFX_MUSIC_SEQUENTIAL) {
					sfx_music_play((music->track_index + 1) % len(def.music));
				}
				else if (music->mode == SFX_MUSIC_LOOP) {
					sfx_music_rewind();
				}
				if (!music->file || !sfx_music_decode_frame()) {
					return;
				}
			}
		}
		int n = music->sample_data_len - music->sample_data_pos;
		n = n < frames - done ? n : frames - done;
		const short *restrict from = music->sample_data + music->sample_data_pos * 2;
		float *restrict out = buffer + done * 2;
		for (int i = 0; i < n * 2; i++) {
			out[i] += from[i] * volume;
		}
		music->sample_data_pos += n;
		done += n;
	}
}
