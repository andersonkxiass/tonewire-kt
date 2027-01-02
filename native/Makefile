# Builds libtonewire.dylib for one architecture into build/$(ARCH)/.
#
# Driven by build-tonewire-macos.sh, which runs it once per architecture with -j and
# copies the result into the resource bundle. Run by hand from native/:
#
#   make -j12 ARCH=x86_64
#
# Objects are kept between runs, so only what changed is compiled again: editing a
# tonewire_*.c file takes seconds, where the Neural Amp Modeler sources (C++20, -O3, with
# Eigen) take minutes. Header changes are tracked (-MMD), and changing any flag below
# rebuilds everything for that architecture.

ARCH ?= $(shell uname -m)
OUT := build/$(ARCH)
LIB := $(OUT)/libtonewire.dylib

NAM := vendor/nam-deps/NeuralAmpModelerCore
EIGEN := vendor/nam-deps/eigen

MIN_MACOS := -mmacosx-version-min=11.0
BASE := -fPIC -arch $(ARCH) $(MIN_MACOS) -MMD -MP

C_FLAGS := -O2 $(BASE) -Ivendor/clap
OBJC_FLAGS := -O2 -fobjc-arc $(BASE)
# NAM is the costliest thing in the live callback, hence -O3. On Intel, AVX2+FMA: measured
# 25% less CPU for a standard capture than the SSE2 baseline; it needs a Haswell or newer.
# Apple silicon uses NEON either way.
NAM_SIMD := $(if $(filter x86_64,$(ARCH)),-mavx2 -mfma,)
NAM_FLAGS := -std=c++20 -O3 -DNDEBUG $(BASE) $(NAM_SIMD) -I$(NAM) -I$(NAM)/Dependencies/nlohmann -I$(EIGEN)
VST3_FLAGS := -std=c++17 -O2 $(BASE) -Ivendor/vst3 -Ivendor/clap
LINK_FLAGS := -dynamiclib -arch $(ARCH) $(MIN_MACOS) -install_name @loader_path/libtonewire.dylib \
	-framework Cocoa -framework AVFoundation -framework AudioToolbox -framework AudioUnit \
	-framework CoreAudio -framework CoreFoundation

# The engine is portable (tonewire_audio.c and what it pulls through its three seams); the
# rest is the desktop's: miniaudio for output, CLAP/VST3 hosting, and live input.
C_SOURCES := tonewire_audio.c tonewire_effects.c tonewire_chain.c tonewire_tracks.c tonewire_limiter.c tonewire_synth_fluidsynth.c \
	tonewire_device_miniaudio.c tonewire_plugins.c \
	tonewire_clap.c tonewire_bridge.c tonewire_live.c tonewire_sfizz.c
OBJC_SOURCES := tonewire_platform_window.m tonewire_live_permission.m
# The VST3 host is C++ and brings a little of the SDK's own code with it.
VST3_SOURCES := tonewire_vst3.cpp tonewire_vst3_iids.cpp \
	vendor/vst3/pluginterfaces/base/funknown.cpp \
	vendor/vst3/pluginterfaces/base/coreiids.cpp \
	vendor/vst3/pluginterfaces/base/conststringtable.cpp \
	vendor/vst3/pluginterfaces/base/ustring.cpp
NAM_SOURCES := $(sort $(shell find $(NAM)/NAM -name '*.cpp' 2>/dev/null)) tonewire_nam.cpp

# Objects mirror the source paths: NAM has two files called model.cpp.
C_OBJECTS := $(C_SOURCES:%.c=$(OUT)/c/%.o)
OBJC_OBJECTS := $(OBJC_SOURCES:%.m=$(OUT)/objc/%.o)
VST3_OBJECTS := $(VST3_SOURCES:%.cpp=$(OUT)/vst3/%.o)
NAM_OBJECTS := $(NAM_SOURCES:%.cpp=$(OUT)/nam/%.o)
OBJECTS := $(C_OBJECTS) $(OBJC_OBJECTS) $(VST3_OBJECTS) $(NAM_OBJECTS)

# Rewritten only when a flag changes, so every object depends on the flags it was built with.
FLAGS_STAMP := $(OUT)/flags
FLAGS_NOW := $(C_FLAGS) | $(OBJC_FLAGS) | $(NAM_FLAGS) | $(VST3_FLAGS) | $(LINK_FLAGS)

.PHONY: all clean FORCE
all: $(LIB)

$(LIB): $(OBJECTS)
	clang++ $(LINK_FLAGS) -o $@ $^

$(FLAGS_STAMP): FORCE
	@mkdir -p $(@D)
	@echo '$(FLAGS_NOW)' | cmp -s - $@ || echo '$(FLAGS_NOW)' > $@

$(OUT)/c/%.o: %.c $(FLAGS_STAMP)
	@mkdir -p $(@D)
	clang $(C_FLAGS) -c $< -o $@

$(OUT)/objc/%.o: %.m $(FLAGS_STAMP)
	@mkdir -p $(@D)
	clang $(OBJC_FLAGS) -c $< -o $@

$(OUT)/vst3/%.o: %.cpp $(FLAGS_STAMP)
	@mkdir -p $(@D)
	clang++ $(VST3_FLAGS) -c $< -o $@

$(OUT)/nam/%.o: %.cpp $(FLAGS_STAMP)
	@mkdir -p $(@D)
	clang++ $(NAM_FLAGS) -c $< -o $@

clean:
	rm -rf build

-include $(OBJECTS:.o=.d)
