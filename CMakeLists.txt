cmake_minimum_required(VERSION 3.16)
project(MetalMarinesSNESRecomp C)

set(CMAKE_C_STANDARD 11)

# MSVC's RelWithDebInfo ships /Ob1, which inlines only what is marked inline.
# The renderer is a few dozen small static helpers called once per canvas
# pixel -- `color`, `composite`, `tile_row4`, `bg3_index`, `sprite_at` -- and
# at 684 x 224 that is 153k calls a frame that /Ob1 leaves as calls. Measured
# on the battlefield: 10.1 ms/frame at /Ob1 against 8.8 at /Ob2, which is
# more than every hand optimisation in the renderer put together. The debug
# info is worth keeping, so take the inlining with it.
if(MSVC)
    string(REPLACE "/Ob1" "/Ob2" CMAKE_C_FLAGS_RELWITHDEBINFO
           "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
    string(REPLACE "/Ob1" "/Ob2" CMAKE_CXX_FLAGS_RELWITHDEBINFO
           "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
endif()

# Prerequisites: a snesrecomp checkout at ./snesrecomp (pinned submodule); the
# generated C for the variant you build (run `bash tools/regen.sh` with the
# verified ROM staged, see CONTRIBUTING.md); SDL2 (vcpkg: `sdl2:x64-windows`,
# or your platform's SDL2 dev package).
set(SNESRECOMP_ROOT "${CMAKE_SOURCE_DIR}/snesrecomp" CACHE PATH
    "Path to the snesrecomp checkout used by this game")

# This host links SDL2 directly (find_package(SDL2), further down) rather than
# through snesrecomp_target_sdl, so the shared modules have to be told: the
# runner's default is SDL3, and recomp-ui picks its platform backend from this.
set(SNESRECOMP_SDL_BACKEND "SDL2" CACHE STRING "SDL major version" FORCE)

include(${SNESRECOMP_ROOT}/runner/runner.cmake)

# The pre-boot launcher -- ROM picker, window, aspect, audio -- comes from the
# shared recomp-ui submodule, which brings its own vendored Dear ImGui and
# enables CXX itself. Without the checkout the game builds and starts straight
# into itself with the settings in mm-video.ini / mm-launcher.ini, which is
# also what every headless measurement run does.
set(RECOMP_UI_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/recomp-ui" CACHE PATH
    "Shared launcher (recomp-ui) checkout")
if(EXISTS "${RECOMP_UI_ROOT}/recomp_ui.cmake")
    include(${RECOMP_UI_ROOT}/recomp_ui.cmake)
    set(METALMARINES_HAVE_LAUNCHER ON)
else()
    message(STATUS "MetalMarinesSNESRecomp: no recomp-ui checkout, building "
                   "without the launcher (git submodule update --init recomp-ui)")
    set(METALMARINES_HAVE_LAUNCHER OFF)
endif()

# Phase-1 bring-up (see README.md and src/main.c): MetalMarinesSNESRecomp runs
# the game entirely on the shared LLE interpreter tier (standalone interp816
# over the device models), NOT the AOT/CpuState hybrid runtime, exactly the
# same milestone SimCitySNESRecomp reached first on this framework. It is kept
# as the reference. The generated C under src/gen/ targets the CpuState ABI
# (cpu_state.c/common_cpu_infra.c/interp_bridge.c), which this executable does
# not link, so src/gen/*.c is left out of it; the hybrid host below is what
# runs it.
# ── Phase 2, step 1: prove the generated code compiles against the CpuState
# ABI, without disturbing the Phase-1 executable.
#
# METALMARINES_AOT=ON adds a separate static library holding src/gen plus the
# three runtime sources the generated code needs -- and with it the hybrid
# host, MetalMarinesAOTHost, the executable the game is played on. It started
# as a check that the generated code compiles at all, which was a far cheaper
# question than rewriting the host to find out.
option(METALMARINES_AOT "Build the generated AOT tier as a static library" OFF)

if(EXISTS ${CMAKE_SOURCE_DIR}/src/gen)
    file(GLOB METALMARINES_GEN_SOURCES ${CMAKE_SOURCE_DIR}/src/gen/*.c)
    list(LENGTH METALMARINES_GEN_SOURCES METALMARINES_GEN_COUNT)
    if(METALMARINES_GEN_SOURCES AND NOT METALMARINES_AOT)
        message(STATUS
            "MetalMarinesSNESRecomp: src/gen has ${METALMARINES_GEN_COUNT} generated "
            "AOT translation unit(s) from tools/regen.sh, not linked -- Phase 1 is "
            "interpreter-only. Configure with -DMETALMARINES_AOT=ON to build the hybrid host that runs them. "
            "See CMakeLists.txt / docs/PHASE2_AOT.md.")
    endif()
endif()

# One tier per ROM. The generated C names its functions after the addresses
# it found, so two ROMs' tiers cannot share a binary -- each gets its own
# static library and its own host executable. The second one is the Enhanced
# hack (RedMage77), whose program banks are rewritten wholesale; see the end
# of this file.
function(metalmarines_aot_library LIB GEN_SOURCES CFG_DIR)
    add_library(${LIB} STATIC
        ${GEN_SOURCES}
        ${SNESRECOMP_ROOT}/runner/src/cpu_state.c
        ${SNESRECOMP_ROOT}/runner/src/cpu_trace.c
        ${SNESRECOMP_ROOT}/runner/src/common_cpu_infra.c
        ${SNESRECOMP_ROOT}/runner/src/common_rtl.c
        ${SNESRECOMP_ROOT}/runner/src/execution_mode.c
        # New with the 143de36 pin: SnesInit looks a program module up by id.
        ${SNESRECOMP_ROOT}/runner/src/program_module.c
        ${SNESRECOMP_ROOT}/runner/src/recomp_hw.c
        ${SNESRECOMP_ROOT}/runner/src/snes/interp_bridge.c
        ${SNESRECOMP_ROOT}/runner/src/snes/msu1.c
        ${SNESRECOMP_ROOT}/runner/src/framedump.c
        ${SNESRECOMP_ROOT}/runner/src/host_report.c
        ${SNESRECOMP_ROOT}/runner/src/ppu_dma_trace.c
        ${SNESRECOMP_ROOT}/runner/src/mod_audio.c
        ${SNESRECOMP_ROOT}/runner/src/snes_runahead.c
        ${SNESRECOMP_ROOT}/runner/src/snes/tier2_capture.c
        ${CMAKE_SOURCE_DIR}/src/aot_host_stubs.c
    )
    target_include_directories(${LIB} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CFG_DIR}
        ${SNESRECOMP_RUNNER_INCLUDE_DIRS}
        # common_rtl.c includes "config.h", which lives beside the desktop
        # host rather than in SNESRECOMP_RUNNER_INCLUDE_DIRS.
        ${SNESRECOMP_ROOT}/runner/src/desktop
    )
    # debug_server.h defaults SNESRECOMP_REVERSE_DEBUG to 1, which compiles a
    # debug_on_block_enter() call into cpu_trace.c -- a symbol that only
    # debug_server.c defines, and that file is built only under
    # SNESRECOMP_ENABLE_TRACE. The default configuration therefore does not
    # link. 0 is what a playable build wants anyway.
    target_compile_definitions(${LIB} PRIVATE
        SDL_MAIN_HANDLED
        SNESRECOMP_REVERSE_DEBUG=0)
    # common_rtl.c pulls in SDL through config.h; the library needs the same
    # SDL headers the executable does.
    find_package(SDL2 CONFIG QUIET)
    if(TARGET SDL2::SDL2)
        target_link_libraries(${LIB} PRIVATE SDL2::SDL2)
    else()
        find_package(SDL2 REQUIRED)
        target_include_directories(${LIB} PRIVATE ${SDL2_INCLUDE_DIRS})
    endif()
    if(NOT MSVC)
        target_compile_options(${LIB} PRIVATE
            -w -Wno-implicit-function-declaration)
    endif()
    list(LENGTH GEN_SOURCES _n)
    message(STATUS "${LIB}: ${_n} generated unit(s) + the CpuState runtime")
endfunction()

if(METALMARINES_AOT)
    if(NOT METALMARINES_GEN_SOURCES)
        message(FATAL_ERROR
            "METALMARINES_AOT=ON but src/gen is empty -- run tools/regen.sh first.")
    endif()
    metalmarines_aot_library(MetalMarinesAOT "${METALMARINES_GEN_SOURCES}"
                             ${CMAKE_SOURCE_DIR}/recomp)
endif()

# Step 2 links that library into the game. Phase 1's own sources still provide
# the frame loop, so this does not yet *run* the AOT bodies -- it answers the
# next question in the same cheap way step 1 answered the first: does the
# CpuState tier coexist with the interpreter tier in one binary, and what does
# it drag in. Deferred to the bottom of this file so the executable target and
# its device sources already exist.
#
# METALMARINES_AOT_WHOLE forces every object in, which is the only way to get a
# real answer: a static library contributes only what something references, and
# Phase 1's frame loop references none of it, so a plain link succeeds while
# discarding 12.6 MB. Whole-archive turns that vacuous success into the list of
# symbols the hybrid host still has to provide.
option(METALMARINES_AOT_WHOLE "Force every AOT object into the link" OFF)

function(metalmarines_link_aot)
    target_link_libraries(MetalMarinesSNESRecomp PRIVATE MetalMarinesAOT)
    # Drops src/main.c's six Phase-1 RTL stubs in favour of the real
    # definitions the AOT tier brings in.
    target_compile_definitions(MetalMarinesSNESRecomp PRIVATE
        METALMARINES_AOT=1
        SNESRECOMP_REVERSE_DEBUG=0)
    if(METALMARINES_AOT_WHOLE)
        if(MSVC)
            target_link_options(MetalMarinesSNESRecomp PRIVATE
                "/WHOLEARCHIVE:$<TARGET_FILE:MetalMarinesAOT>")
        else()
            target_link_libraries(MetalMarinesSNESRecomp PRIVATE
                -Wl,--whole-archive MetalMarinesAOT -Wl,--no-whole-archive)
        endif()
        message(STATUS "MetalMarinesSNESRecomp: linking the AOT tier (whole archive)")
    else()
        message(STATUS "MetalMarinesSNESRecomp: linking the AOT tier (on demand)")
    endif()
endfunction()

add_executable(MetalMarinesSNESRecomp
    src/main.c
    src/phase1_cpu_stub.c
    src/widescreen.c
    src/mm_video.c
    src/mm_renderer.c
    src/mm_iso.c
    src/mm_native.c
    src/mm_png.c
    src/mm_objects.c
    src/mm_pool.c
)

target_include_directories(MetalMarinesSNESRecomp PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/recomp
    ${SNESRECOMP_RUNNER_INCLUDE_DIRS}
)

# Phase-1 needs only the SNES hardware/device models + the standalone
# interp816 core, not the AOT/CpuState runtime (common_rtl.c,
# common_cpu_infra.c, cpu_state.c, interp_bridge.c, debug_server.c) --
# see src/main.c's header comment for why. Compile those sources directly
# rather than the full SNESRECOMP_RUNNER_SOURCES list until the AOT hybrid
# tier is wired.
set(METALMARINES_DEVICE_SOURCES
    ${SNESRECOMP_ROOT}/runner/src/audio_trace.c
    ${SNESRECOMP_ROOT}/runner/src/crc32.c
    ${SNESRECOMP_ROOT}/runner/src/sha256.c
    ${SNESRECOMP_ROOT}/runner/src/util.c
    ${SNESRECOMP_ROOT}/runner/src/snes/apu.c
    ${SNESRECOMP_ROOT}/runner/src/snes/cart.c
    ${SNESRECOMP_ROOT}/runner/src/snes/cx4.c
    ${SNESRECOMP_ROOT}/runner/src/snes/cpu.c
    ${SNESRECOMP_ROOT}/runner/src/snes/dma.c
    ${SNESRECOMP_ROOT}/runner/src/snes/dsp.c
    ${SNESRECOMP_ROOT}/runner/src/snes/dsp1.c
    ${SNESRECOMP_ROOT}/runner/src/snes/dsp1_hle.c
    ${SNESRECOMP_ROOT}/runner/src/snes/joypad.c
    ${SNESRECOMP_ROOT}/runner/src/snes/ppu.c
    ${SNESRECOMP_ROOT}/runner/src/snes/ppu_legacy.c
    ${SNESRECOMP_ROOT}/runner/src/snes/sa1.c
    ${SNESRECOMP_ROOT}/runner/src/snes/sdd1.c
    ${SNESRECOMP_ROOT}/runner/src/snes/snes.c
    ${SNESRECOMP_ROOT}/runner/src/snes/snes_other.c
    ${SNESRECOMP_ROOT}/runner/src/snes/spc.c
    ${SNESRECOMP_ROOT}/runner/src/snes/superfx.c
    ${SNESRECOMP_ROOT}/runner/src/snes/ws_shadow.c
    ${SNESRECOMP_ROOT}/runner/src/snes/interp816.c
    ${SNESRECOMP_ROOT}/runner/src/snes/color_lut.c
)
target_sources(MetalMarinesSNESRecomp PRIVATE ${METALMARINES_DEVICE_SOURCES})

target_compile_definitions(MetalMarinesSNESRecomp PRIVATE SDL_MAIN_HANDLED)

if(NOT MSVC)
    target_compile_options(MetalMarinesSNESRecomp PRIVATE
        -w -Wno-implicit-function-declaration)
endif()

find_package(SDL2 CONFIG QUIET)
if(TARGET SDL2::SDL2)
    target_link_libraries(MetalMarinesSNESRecomp PRIVATE SDL2::SDL2)
else()
    find_package(SDL2 REQUIRED)
    target_include_directories(MetalMarinesSNESRecomp PRIVATE ${SDL2_INCLUDE_DIRS})
    target_link_libraries(MetalMarinesSNESRecomp PRIVATE ${SDL2_LIBRARIES})
endif()

if(WIN32)
    add_custom_command(TARGET MetalMarinesSNESRecomp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:SDL2::SDL2>
            $<TARGET_FILE_DIR:MetalMarinesSNESRecomp>
        COMMENT "Copying SDL2.dll next to MetalMarinesSNESRecomp.exe")
endif()

if(METALMARINES_AOT)
    metalmarines_link_aot()
endif()

# ── Phase 2, step 3: the hybrid host ────────────────────────────────────────
# A separate executable that does NOT contain src/main.c. It hands each frame
# to the shared runtime (RtlRunFrame), whose bridge enters the compiled bodies
# and interprets only what the runtime keeps interpreted by design. With
# --play it is the game, with the canvas, the F10 menu and the launcher;
# without, headless, the per-frame WRAM and hashes everything is checked by.
function(metalmarines_aot_host HOST LIB CFG_DIR LAUNCHER)
    add_executable(${HOST}
        src/aot_main.c
        src/widescreen.c
        src/mm_launcher.c
        src/mm_video.c
        src/mm_renderer.c
        src/mm_iso.c
        src/mm_native.c
        src/mm_png.c
        src/mm_objects.c
        src/mm_message.c
        src/mm_sampler.c
        src/mm_pool.c
        ${METALMARINES_DEVICE_SOURCES}
        # src/main.c stubs these out for Phase 1; the hybrid host takes the
        # real ones.
        ${SNESRECOMP_ROOT}/runner/src/snes/dsp_shadow.c
        ${SNESRECOMP_ROOT}/runner/src/snes/audio_shadow.c
    )
    target_include_directories(${HOST} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CFG_DIR}
        ${SNESRECOMP_RUNNER_INCLUDE_DIRS}
        ${SNESRECOMP_ROOT}/runner/src/desktop
    )
    target_compile_definitions(${HOST} PRIVATE
        SDL_MAIN_HANDLED
        SNESRECOMP_REVERSE_DEBUG=0)
    if(LAUNCHER)
        # Defines RECOMP_LAUNCHER on the target, links the launcher and its
        # ImGui, and stages assets/ next to the executable.
        recomp_target_launcher_ui(${HOST} CONSOLE snes)
    endif()
    target_link_libraries(${HOST} PRIVATE ${LIB})
    if(MSVC)
        target_link_options(${HOST} PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:${LIB}>")
    endif()
    find_package(SDL2 CONFIG QUIET)
    if(TARGET SDL2::SDL2)
        target_link_libraries(${HOST} PRIVATE SDL2::SDL2)
    else()
        find_package(SDL2 REQUIRED)
        target_include_directories(${HOST} PRIVATE ${SDL2_INCLUDE_DIRS})
        target_link_libraries(${HOST} PRIVATE ${SDL2_LIBRARIES})
    endif()
endfunction()

if(METALMARINES_AOT)
    metalmarines_aot_host(MetalMarinesAOTHost MetalMarinesAOT
                          ${CMAKE_SOURCE_DIR}/recomp
                          ${METALMARINES_HAVE_LAUNCHER})
endif()

# ── the Enhanced hack, as its own tier ──────────────────────────────────────
#
# RedMage77's "Metal Marines Enhanced" (split-screen VS, twenty hard levels)
# is a different ROM, not an option on this one: it rewrites bank 80 by 97%,
# 82 by 82% and 83 by 93%, and fills three previously empty banks with the new
# maps. So it gets its own generated C (src/gen-enhanced, from recomp-enhanced
# against metalmarines_enhanced.sfc) and its own executable, and the tier for
# the original is untouched.
#
#   python snesrecomp/tools/v2_emit.py --rom metalmarines_enhanced.sfc #       --cfg-dir recomp-enhanced --out-dir src/gen-enhanced --cfg-roots
#
# The renderer, the widescreen canvas and the launcher are the same sources:
# the terrain oracle reproduces the hack's battlefield pixel for pixel, 100%
# over 507 million pixels, because the engine under the new code is the same.
if(METALMARINES_AOT AND EXISTS ${CMAKE_SOURCE_DIR}/src/gen-enhanced)
    file(GLOB METALMARINES_ENHANCED_SOURCES
         ${CMAKE_SOURCE_DIR}/src/gen-enhanced/*.c)
    if(METALMARINES_ENHANCED_SOURCES)
        metalmarines_aot_library(MetalMarinesEnhancedAOT
                                 "${METALMARINES_ENHANCED_SOURCES}"
                                 ${CMAKE_SOURCE_DIR}/recomp-enhanced)
        metalmarines_aot_host(MetalMarinesEnhancedAOTHost MetalMarinesEnhancedAOT
                              ${CMAKE_SOURCE_DIR}/recomp-enhanced
                              ${METALMARINES_HAVE_LAUNCHER})
    endif()
endif()

# ── the unified tier: the message engine, rebuilt ───────────────────────────
#
# The third tier is the original ROM with a handful of bytes changed
# (tools/build_unified.py), so that the message engine can be taken apart
# without disturbing either tier that is known to work. Its ROM is the
# original's, which is why it keeps the original's cfgs: every one of the ~600
# hand-verified roots still points at the code it was verified against, and
# only what the patch *adds* needs declaring. That is the opposite of the
# Enhanced tier above, which had to start from bare vectors.
#
#   python tools/build_unified.py -o metalmarines_unified.sfc
#   bash tools/regen.sh --tier unified --no-tests
#
# Same renderer, same widescreen canvas, same launcher, same host sources.
if(METALMARINES_AOT AND EXISTS ${CMAKE_SOURCE_DIR}/src/gen-unified)
    file(GLOB METALMARINES_UNIFIED_SOURCES
         ${CMAKE_SOURCE_DIR}/src/gen-unified/*.c)
    if(METALMARINES_UNIFIED_SOURCES)
        metalmarines_aot_library(MetalMarinesUnifiedAOT
                                 "${METALMARINES_UNIFIED_SOURCES}"
                                 ${CMAKE_SOURCE_DIR}/recomp-unified)
        metalmarines_aot_host(MetalMarinesUnifiedAOTHost MetalMarinesUnifiedAOT
                              ${CMAKE_SOURCE_DIR}/recomp-unified
                              ${METALMARINES_HAVE_LAUNCHER})
        # src/mm_message.c delegates to a symbol only this tier generates,
        # and uses the cycle table derived beside it.
        target_compile_definitions(MetalMarinesUnifiedAOTHost PRIVATE
                                   MM_UNIFIED_TIER=1)
        target_include_directories(MetalMarinesUnifiedAOTHost PRIVATE
                                   ${CMAKE_SOURCE_DIR}/src/gen-unified)
    endif()
endif()
