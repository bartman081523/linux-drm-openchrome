CXX := g++
CXXFLAGS := -std=c++20 -O3 -march=native -fno-math-errno -ffp-contract=fast -Wall -Wextra -Wpedantic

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
	$(CXX) $(CXXFLAGS) $(PULSE_CFLAGS) mb_soft.cpp -o $@ \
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
