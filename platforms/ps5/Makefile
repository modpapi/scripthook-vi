PYTHON ?= python3
# Host C compiler for the unit tests. A user-set CC (command line or env) wins;
# otherwise prefer cc, then clang-18/gcc (the WSL toolchain ships clang-18 but
# no `cc` symlink, so make's built-in `cc` default would fail).
ifeq ($(origin CC),default)
CC := $(shell command -v cc 2>/dev/null || command -v clang-18 2>/dev/null || command -v gcc 2>/dev/null || echo cc)
endif
# Host C++ compiler for the C++ unit tests (Scaleform scene builder). Prefers the matching clang++.
ifeq ($(origin CXX),default)
CXX := $(shell command -v c++ 2>/dev/null || command -v clang++-18 2>/dev/null || command -v g++ 2>/dev/null || echo c++)
endif

.PHONY: test pytest ctest payload

test: pytest ctest

pytest:
	$(PYTHON) -m unittest discover -s tests -v

# Host-side C unit tests for the payload's pure logic (no PS5 deps).
CTESTFLAGS := -Wall -Wextra -O2
ctest: build/test_proc build/test_profile build/test_detour build/test_elfmap build/test_native_call \
       build/test_scan build/test_scaleform build/test_flip
	./build/test_proc
	./build/test_profile
	./build/test_detour
	./build/test_elfmap
	./build/test_native_call
	./build/test_scan
	./build/test_scaleform
	./build/test_flip

build/test_proc: tests/test_proc.c payload/proc_select.c payload/proc.h
	mkdir -p build
	$(CC) $(CTESTFLAGS) -o $@ tests/test_proc.c payload/proc_select.c

# The game-profile resolver (signatures, RVA fill, call-site walk, control page).
build/test_profile: ../../tests/ps5/profile_tests.c payload/profile.c payload/profile.h runtime/game_profile.h
	mkdir -p build
	$(CC) $(CTESTFLAGS) -Ipayload -o $@ ../../tests/ps5/profile_tests.c payload/profile.c

# The x86-64 detour + call-site patch builder the hooks share.
build/test_detour: ../../tests/ps5/detour_tests.c payload/detour.c payload/detour.h
	mkdir -p build
	$(CC) $(CTESTFLAGS) -Ipayload -o $@ ../../tests/ps5/detour_tests.c payload/detour.c

# The pure ELF image analyzer.
build/test_elfmap: ../../tests/ps5/elfmap_tests.c payload/elfmap.c payload/elfmap.h
	mkdir -p build
	$(CC) $(CTESTFLAGS) -Ipayload -o $@ ../../tests/ps5/elfmap_tests.c payload/elfmap.c

# The native-handler call layout the control-block / sound paths use, and the handler sweep (driven by
# the loader's one pass over text, payload/scan.h).
build/test_native_call: ../../tests/ps5/native_call_tests.c runtime/native_call.c runtime/native_call.h \
                        payload/scan.c payload/scan.h payload/profile.c payload/profile.h
	mkdir -p build
	$(CC) $(CTESTFLAGS) -Iruntime -Ipayload -o $@ ../../tests/ps5/native_call_tests.c runtime/native_call.c \
	    payload/scan.c payload/profile.c

# The loader's signature engine (the C port of src/core/pattern.h).
build/test_scan: ../../tests/ps5/scan_tests.c payload/scan.c payload/scan.h payload/profile.c payload/profile.h
	mkdir -p build
	$(CC) $(CTESTFLAGS) -Ipayload -o $@ ../../tests/ps5/scan_tests.c payload/scan.c payload/profile.c

# The flip-overlay buffer selection (video-out globals -> surface descriptors).
build/test_flip: ../../tests/ps5/flip_tests.c runtime/flip.c runtime/flip.h runtime/runtime.h runtime/game_profile.h
	mkdir -p build
	$(CC) $(CTESTFLAGS) -Iruntime -o $@ ../../tests/ps5/flip_tests.c runtime/flip.c

# The Scaleform/GFx scene builder (draw::Frame -> AS3 display-object ops). C++; the game backend is
# PS5-only and compiled out here, so only the portable translation is linked.
build/test_scaleform: ../../tests/ps5/scaleform_tests.cpp runtime/draw_scaleform.cpp runtime/draw_scaleform.h
	mkdir -p build
	$(CXX) -std=c++20 $(CTESTFLAGS) -Iruntime -I../../src -o $@ \
	    ../../tests/ps5/scaleform_tests.cpp runtime/draw_scaleform.cpp

payload:
	$(MAKE) -C payload
