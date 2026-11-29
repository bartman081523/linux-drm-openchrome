CXX := g++
CXXFLAGS := -std=c++20 -O3 -march=native -fno-math-errno -ffp-contract=fast -Wall -Wextra -Wpedantic
LDFLAGS := -lGLEW -lGL -lX11 -lpulse-simple -lpulse -lpthread -lm

all: mb_exp1

mb_exp1: main.cpp exp1_shaders.hpp exp2_shaders.hpp exp3_shaders.hpp exp4_shaders.hpp math3d.hpp synth.hpp
	$(CXX) $(CXXFLAGS) main.cpp -o $@ $(LDFLAGS)

clean:
	rm -f mb_exp1
