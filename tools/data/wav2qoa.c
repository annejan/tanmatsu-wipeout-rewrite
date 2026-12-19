// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
//
// Raw 16-bit little-endian stereo at 44.1 kHz (a CD track) to QOA, with the
// encoder that upstream has in libs/qoa.h.
//   wav2qoa <in.bin> <bytes to skip> <out.qoa>

#include <stdio.h>
#include <stdlib.h>

#define QOA_IMPLEMENTATION
#include "qoa.h"

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    FILE* f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    const long skip = atol(argv[2]);
    fseek(f, 0, SEEK_END);
    const long size = ftell(f) - skip;
    if (size <= 0) { fprintf(stderr, "%s: too short\n", argv[1]); return 1; }
    fseek(f, skip, SEEK_SET);
    short* pcm = malloc((size_t)size);
    if (!pcm || fread(pcm, 1, (size_t)size, f) != (size_t)size) return 1;
    fclose(f);
    qoa_desc qoa = {.channels = 2, .samplerate = 44100, .samples = (unsigned)(size / 4)};
    return qoa_write(argv[3], pcm, &qoa) ? 0 : 1;
}
