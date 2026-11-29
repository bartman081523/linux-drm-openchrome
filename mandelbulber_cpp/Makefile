CXX := g++
CXXFLAGS := -std=c++20 -O3 -march=native -fno-math-errno -ffp-contract=fast -Wall -Wextra -Wpedantic

# -funsafe-math-optimizations is deliberately SEPARATE from CXXFLAGS, because it
# is only safe for the renderer and only after it was checked on this machine:
#
#   speed, 384x240, 20 frames, alternating runs
#     stock  3.14 / 3.09 fps      fast  3.25 / 3.31 fps     (+5%)
#   still, 512x320, spp 4
#     stock  5.23 s               fast  4.84 s              (+7.5%)
#   image
#     137 of 163840 pixels differ (0.08%), mean |delta| 0.0026/255,
#     max 19/255 on a single pixel. No visible change.
#   sound
#     synth_probe identical to four decimals on every band - peak 0.7211,
#     rms 0.1399, kickMax 0.8200, bass and high ranges equal.
#
#   The reason it is safe here at all: neither mb_soft.cpp nor math3d.hpp
#   contains a single isnan/isfinite/isinf test, so nothing depends on the
#   NaN and signed-zero semantics that this flag relaxes.
#
# It must NOT be applied to the shader build: the GLSL path is dead on this
# machine (GLEW missing) but on machines where it works, nothing here has
# verified what these flags do to the GL driver's own arithmetic.
FASTFLAGS := -funsafe-math-optimizations -fno-signed-zeros -fno-trapping-math

# Two renderers, two very different dependency sets.
#
#   mb_soft   CPU raymarcher into an X11 MIT-SHM image. Needs no GL at all.
#             Audio needs libpulse-simple; if pulse/simple.h is missing the
#             build still succeeds and mb_soft reports "built without
#             PulseAudio support" at startup instead of failing to link.
#
#   mb_exp1   the original GLSL version. Needs GLEW + a working GL driver.
#             It does NOT build or run on every machine: on the e5010 the
#             GLEW headers are not installed and GL resolves to llvmpipe, so
#             this target is opt-in (`make mb_exp1`) and deliberately not
#             part of `all`. `make check-deps` says whether it can work here.
#
# Keep the GL link flags off the CPU renderer: -lGLEW -lGL would make
# `make` fail on exactly the machine mb_soft exists for.

PULSE_CFLAGS := $(shell pkg-config --cflags libpulse-simple 2>/dev/null)
PULSE_LIBS   := $(shell pkg-config --libs libpulse-simple 2>/dev/null || echo -lpulse-simple -lpulse)

all: mb_soft

mb_soft: mb_soft.cpp synth.hpp math3d.hpp
	$(CXX) $(CXXFLAGS) $(FASTFLAGS) $(PULSE_CFLAGS) mb_soft.cpp -o $@ \
		-lX11 -lXext $(PULSE_LIBS) -lpthread -lm

mb_exp1: main.cpp exp1_shaders.hpp exp2_shaders.hpp exp3_shaders.hpp exp4_shaders.hpp math3d.hpp synth.hpp
	$(CXX) $(CXXFLAGS) main.cpp -o $@ -lGLEW -lGL -lX11 $(PULSE_LIBS) -lpthread -lm

# Offline probes - no X, no audio device. These are the evidence behind the
# audio numbers documented in mb_soft.cpp, so they stay buildable.
synth_probe: synth_probe.cpp synth.hpp
	$(CXX) $(CXXFLAGS) synth_probe.cpp -o $@

check-deps:
	@printf '%-22s ' 'GL/GLEW headers:'; \
	 if [ -f /usr/include/GL/glew.h ]; then echo present; else echo MISSING; fi
	@printf '%-22s ' 'pulse/simple.h:'; \
	 if pkg-config --exists libpulse-simple 2>/dev/null || [ -f /usr/include/pulse/simple.h ]; \
	 then echo present; else echo MISSING; fi
	@printf '%-22s ' 'renderer here:'; \
	 if [ -f /usr/include/GL/glew.h ]; then echo 'mb_exp1 (GLSL)'; else echo 'mb_soft (CPU) only'; fi

clean:
	rm -f mb_soft mb_exp1 synth_probe *.ppm

.PHONY: all clean check-deps
