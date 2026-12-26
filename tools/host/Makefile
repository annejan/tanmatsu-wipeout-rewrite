# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
#
# The port's renderer on the PC: `make test`, and `make tsan` for the two
# threads.
ROOT := ../..
UP   := $(ROOT)/components/wipeout/wipeout-rewrite/src
PORT := $(ROOT)/components/wipeout/port
OUT  ?= build
CFLAGS ?= -O2 -g
override CFLAGS += -std=gnu11 -Wall -Wno-missing-braces -I$(UP) -I$(UP)/libs -I$(PORT) -I. -DRENDERER_SOFTWARE
LDLIBS := -lm -lpthread

$(shell mkdir -p $(OUT))

$(OUT)/up_render.o: $(UP)/render_software.c
	$(CC) $(CFLAGS) -w -c $< -o $(OUT)/up_raw.o
	nm --defined-only -g $(OUT)/up_raw.o | awk '{print $$3, "up_"$$3}' > $(OUT)/up_syms
	objcopy --redefine-syms=$(OUT)/up_syms $(OUT)/up_raw.o $@

$(OUT)/render_test: render_test.c host_os.c $(PORT)/wo_render.c $(PORT)/wo_os.h $(OUT)/up_render.o
	$(CC) $(CFLAGS) render_test.c host_os.c $(PORT)/wo_render.c $(UP)/mem.c $(UP)/types.c $(UP)/utils.c $(OUT)/up_render.o -o $@ $(LDLIBS)

# The whole game, no window: see game_main.c.
# sfx.c and intro.c as CMakeLists.txt changes them.
PATCHED := $(OUT)/sfx.c $(OUT)/intro.c
$(OUT)/%.c: $(UP)/wipeout/%.c ../patch.py
	@mkdir -p $(OUT)
	python3 ../patch.py $< $@
GAME_SRC := $(filter-out $(UP)/wipeout/sfx.c $(UP)/wipeout/intro.c,$(wildcard $(UP)/wipeout/*.c)) $(PATCHED) $(UP)/input.c $(UP)/mem.c $(UP)/system.c $(UP)/types.c $(UP)/utils.c
$(OUT)/game: game_main.c host_os.c $(PORT)/wo_render.c $(PORT)/wo_cull.c $(GAME_SRC) | $(PORT)/wo_mix.inc
	$(CC) $(CFLAGS) -I$(UP)/wipeout -w $^ -o $@ $(LDLIBS) -Wl,--wrap=object_draw,--wrap=track_draw

.PHONY: test tsan game pad
pad:
	./pad_test.sh
game: $(OUT)/game
test: $(OUT)/render_test
	$(OUT)/render_test 400 $(OUT)
tsan:
	$(MAKE) OUT=$(OUT)-tsan CFLAGS="-O1 -g -fsanitize=thread" test
