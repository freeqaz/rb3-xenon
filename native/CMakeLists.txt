cmake_minimum_required(VERSION 3.16)
project(rb3-xenon-native CXX C ASM)

# Requires Clang — the Milo engine is decompiled MSVC code and needs MSVC
# compatibility flags (-fms-extensions, -fms-compatibility) to compile.
if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(WARNING "rb3-xenon native build expects Clang; got ${CMAKE_CXX_COMPILER_ID}")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

if(APPLE)
    enable_language(OBJCXX)
    set(RB3_DEAD_STRIP -Wl,-dead_strip)
else()
    set(RB3_DEAD_STRIP -Wl,--gc-sections)
endif()

set(REPO_ROOT ${CMAKE_SOURCE_DIR}/..)

# --- Sanitizer build (W16-UO) -------------------------------------------------
# RB3X_SANITIZE=address builds every target (and the add_subdirectory'd engine,
# which is configured after this line) under AddressSanitizer. Default empty: the
# normal build and native_build_gate.sh never see these flags.
# Driven by tools/native_asan.sh, which configures native/build-asan and runs every
# native target there, failing on any sanitizer report.
#   -mllvm -asan-globals=0  global-variable metadata references every global, so
#                           --gc-sections (rb3-song/score2-4/vocal*/harmony/crowd/
#                           render) can no longer drop sections whose undefined
#                           references nothing reachable needs: 567 undefined
#                           symbols at link (measured by W16-UL). Heap and stack
#                           checks are unaffected; only global overflows go
#                           unchecked.
#   -fsanitize-recover=address  with ASAN_OPTIONS=halt_on_error=0 one run reports
#                           every finding, not just the first.
#   -g, and NO -O           -O0 on purpose (the default build type below is skipped
#                           for a sanitizer build). At -O1 the optimizer keeps short-lived
#                           locals in registers, and ASan then cannot see a stack
#                           use-after-scope like Tessellate's (W16-UO: a toy of
#                           that bug reports at -O0 and is silent at -O1).
# At runtime the shadow mapping needs `ulimit -d unlimited` on this box (32 GB data
# limit); native_asan.sh sets it.
# RB3X_SANITIZE=address,undefined (lane sanitize, 2026-11-22) adds UBSan on top:
#   -fsanitize=undefined        the default group, vptr and function included (RTTI is on)
#   -fsanitize-recover=undefined  each check prints and continues, so one run
#                           reports every site (UBSan prints each source location once)
set(RB3X_SANITIZE "" CACHE STRING "Sanitizer build: empty (off), 'address' or 'address,undefined'")
if(RB3X_SANITIZE STREQUAL "address" OR RB3X_SANITIZE STREQUAL "address,undefined")
    message(STATUS "RB3X_SANITIZE=${RB3X_SANITIZE}: building every target under AddressSanitizer")
    add_compile_options(-fsanitize=address -fsanitize-recover=address
                        -fno-omit-frame-pointer -fsanitize-address-use-after-scope
                        "SHELL:-mllvm -asan-globals=0" -g)
    add_link_options(-fsanitize=address -fsanitize-recover=address)
    if(RB3X_SANITIZE STREQUAL "address,undefined")
        message(STATUS "RB3X_SANITIZE: and UndefinedBehaviorSanitizer")
        add_compile_options(-fsanitize=undefined -fsanitize-recover=undefined)
        add_link_options(-fsanitize=undefined)
    endif()
elseif(NOT RB3X_SANITIZE STREQUAL "")
    message(FATAL_ERROR "RB3X_SANITIZE='${RB3X_SANITIZE}': only 'address' or 'address,undefined' is supported")
endif()

# --- Default build type: optimized ---------------------------------------------
# Until 2026-11-29 nothing set a build type, so every configure that did not pass
# -DCMAKE_BUILD_TYPE (native_build_gate.sh, build-macos.sh, the walk build.sh
# scripts, every GPD/Mac play build) compiled at clang's -O0: a perf profile of
# rb3-app in a song on the GPD had un-inlined std::array::operator[] and
# std::equal_to near the top. An empty build type now means RelWithDebInfo
# (-O2 -g -DNDEBUG, what dc3-decomp's native build uses). This also rewrites an
# existing build dir's empty cache entry, so its next build recompiles everything
# once. Ask for -O0 explicitly with -DCMAKE_BUILD_TYPE=Debug.
# The sanitizer build keeps an empty build type: it is -O0 on purpose (see above).
get_property(_rb3x_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT _rb3x_multi_config AND NOT CMAKE_BUILD_TYPE AND RB3X_SANITIZE STREQUAL "")
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING
        "Build type: empty means RelWithDebInfo here (Debug for -O0)" FORCE)
    message(STATUS "CMAKE_BUILD_TYPE was empty: defaulting to RelWithDebInfo (-O2 -g)")
endif()
message(STATUS "rb3-xenon native build type: '${CMAKE_BUILD_TYPE}'")

# --- MSVC-compat + decomp flags (mirrors dc3-decomp native build) ---
set(MS_COMPAT_FLAGS
    -fms-extensions
    -fms-compatibility
    -fms-compatibility-version=19.29
    -fdelayed-template-parsing
    -D__GNUC_STDC_INLINE__
    -D__GCC_ATOMIC_TEST_AND_SET_TRUEVAL=1
)
if(APPLE)
    list(APPEND MS_COMPAT_FLAGS -D_VA_LIST_T)
endif()
set(ATOMIC_COMPAT_FLAGS
    -D__GCC_ATOMIC_BOOL_LOCK_FREE=2
    -D__GCC_ATOMIC_CHAR_LOCK_FREE=2
    -D__GCC_ATOMIC_WCHAR_T_LOCK_FREE=2
    -D__GCC_ATOMIC_CHAR16_T_LOCK_FREE=2
    -D__GCC_ATOMIC_CHAR32_T_LOCK_FREE=2
    -D__GCC_ATOMIC_SHORT_LOCK_FREE=2
    -D__GCC_ATOMIC_INT_LOCK_FREE=2
    -D__GCC_ATOMIC_LONG_LOCK_FREE=2
    -D__GCC_ATOMIC_LLONG_LOCK_FREE=2
    -D__GCC_ATOMIC_POINTER_LOCK_FREE=2
)

# --- BaseMaterial -> RndMat bridge for the shared engine (KEEP -- see below) ----
# RB3-360 retail has ONE material class, RndMat, deriving directly from Hmx::Object;
# the BaseMaterial/RndMat split was a DC3-era refactor. Lane BASEMAT-1 settled that
# on retail bytes and BASEMAT-2 merged the two classes in src/system/rndobj.
#
# ⛔⛔ DO NOT "finish the job" by renaming BaseMaterial -> RndMat in
# ../milo-native-engine. Lane ENGINE-1 measured that and it BREAKS dc3-decomp.
# `BaseMaterial` in the engine is NOT a stale spelling of RndMat -- it is DC3's real
# base class, and DC3 has TWO subclasses of it:
#     DC3 : BaseMaterial : Hmx::Object ; RndMat : BaseMaterial ;
#           MetaMaterial : BaseMaterial      <- RndMat and MetaMaterial are SIBLINGS
#     RB3 : RndMat : Hmx::Object       ; MetaMaterial : RndMat
# DC3's RndMat::NextPass() returns BaseMaterial*, ours returns RndMat*, so a rename
# retypes the receiver and the assignment stops compiling. Measured by running DC3's
# OWN compile command over the engine TUs (baseline 5/5 OK; naive rename):
#     Mesh_Wgpu.cpp:297: cannot initialize a variable of type 'RndMat *' with an
#                        rvalue of type 'BaseMaterial *'
#     Mesh_Wgpu.cpp:329: incompatible pointer types assigning to 'RndMat *' from
#                        'BaseMaterial *'
# ⚠ dc3-decomp add_subdirectory()s the engine WORKING TREE and its MILO_ENGINE_PIN is
# only a message(WARNING), never a fetch -- so an engine edit reaches DC3 on its next
# configure, stale pin or not. rb3 (Wii) is unaffected either way: it builds
# MILO_ENGINE_GPU_BACKEND=rb3, which drops every one of these files.
#
# The engine's spelling is DELIBERATE, not sloppy: it already writes RndMat* for
# concrete materials (mesh->Mat() -- Mesh_Wgpu.cpp:31/154/173) and BaseMaterial* only
# where DC3's value really is the base type. Real scope is 8 engine sources + 2 test
# files, NOT the 4 this comment used to claim (it missed platform/TransparentQueue.cpp,
# platform/Mesh_Wgpu.cpp and gfx/PipelineManager.h).
#
# The proper fix is a per-consumer typedef IN THE ENGINE, filed as a change request in
# docs/decomp/basematerial-is-a-dc3-refactor-2026-08-13.md: a small
# platform/MaterialBase.h aliasing MiloMatBase -> BaseMaterial (default, DC3) or
# RndMat (flagged, RB3), with the engine's material sites spelling MiloMatBase. That
# needs the coordinator and a 3-consumer verification, so it is deliberately NOT done
# here -- and it would replace this define, not simply delete it.
#
# ⚠ This is a compile definition, NOT a header typedef, on purpose:
# MaterialSetup.h forward-declares `class BaseMaterial;` and is included BEFORE
# rndobj/BaseMaterial.h, so a typedef would collide and a header #define would be
# include-order dependent. A token rename is order-independent. Verified safe: every
# occurrence of `BaseMaterial` in the engine is the class (zero non-class tokens),
# and the only two functions taking RndMat*/BaseMaterial* have DIFFERENT names
# (BuildMaterialParams vs BuildPassMaterialParams), so no overload collapses.
#
# ⚠ ZERO effect on the X360 match build, which never sees this file and carries no
# /D at all. MILO_ENGINE_PIN is ALREADY at engine HEAD (40dd2a12), so there is no pin
# bump pending and nothing here is waiting on one.
add_compile_definitions(BaseMaterial=RndMat)
# --- Diagnostics policy ------------------------------------------------------
# This build used to pass a blanket `-w`. The native build is the ONLY instrument
# in this project that LINKS AND RUNS the engine (the X360 match build compiles
# TUs and byte-compares them, so ODR faults, uninitialized reads and dead
# branches are structurally invisible to it) -- and `-w` had its diagnostics
# muted since the port was created. See lane CC-5 / commit dc911261.
#
# ★ `-w` CANNOT be layered on. Measured, not assumed: with clang,
#   `-w -Wreturn-type` is SILENT, and even `-w -Werror=return-type` is SILENT,
#   in either order. `-w` wins absolutely. The mechanism that does work is
#   `-Wno-everything`, which mutes just as completely but permits selective
#   re-enable (verified: `-Wno-everything -Werror=return-type` errors).
#   So `-w` -> `-Wno-everything` is a NO-OP on its own, and every flag listed
#   below is an explicit, deliberate opt-in.
#
# ★ Each flag below was MEASURED to produce ZERO diagnostics across all 251
#   unique TUs (-fsyntax-only over compile_commands.json; raw counts are a
#   fan-out artifact, so counts are of unique file:line:col:message). They are
#   promoted to -Werror so this defect class CANNOT silently return -- a warning
#   scrolls past in a 171-step build, an error does not.
#
# ⚠ DELIBERATELY NOT ENABLED (measured non-zero; each needs the
#   transcription-error-vs-faithful-shipped-bug triage against retail bytes
#   BEFORE being touched -- fixing a faithful bug breaks the
#   match). Unique-site counts as of this measurement:
#     -Wshorten-64-to-32          455   (incl. the LP64 landmine)
#     -Woverloaded-virtual         36   (CC-5: 4 real, all faithful)
#     -Wpointer-to-int-cast        22 + -Wvoid-pointer-to-int-cast 6  (LP64)
#     -Wparentheses                13   (via -Wlogical-op-parentheses 7,
#                                        -Wbitwise-op-parentheses 6)
#     -Wformat                      5   (all "%s" fed a Symbol)
#     -Wint-to-pointer-cast         4 + -Wint-to-void-pointer-cast 3  (LP64:
#                                        MemTrack/PoolAlloc/MemHeap store
#                                        pointers in 32-bit words)
#     -Wreturn-type                 2   (MidiConstants.h:34, Debug.cpp:373 --
#                                        the latter deferred by CC-5, unverified)
#     -Warray-bounds                1   (GlitchFinder.cpp:361, index 1024 into
#                                        char[1024] -- looks like a real defect)
#     -Wswitch                      1   (NetCacheLoader.cpp:57)
#     -Wenum-compare                1   (PlayerTrackConfigList.cpp:164 --
#                                        VERIFIED FAITHFUL, values align 1:1)
#     -Wunused-result               1   (VocalScoreHistory.cpp:38)
#     -Wbitwise-instead-of-logical  1   (Geo.cpp:137 -- VERIFIED FAITHFUL, the
#                                        `|` MUST NOT short-circuit, ClampEq
#                                        mutates. DO NOT "FIX".)
set(DECOMP_WARNINGS
    -Wno-everything
    -Werror=uninitialized
    -Werror=sometimes-uninitialized
    -Werror=self-assign
    -Werror=self-move
    -Werror=delete-non-virtual-dtor
    -Werror=mismatched-new-delete
    -Werror=return-stack-address
    -Werror=dangling
    -Werror=sizeof-pointer-memaccess
    -Werror=memset-transposed-args
    -Werror=infinite-recursion
    -Werror=tautological-compare
    -Werror=tautological-pointer-compare
    -Werror=nonnull
    -Werror=logical-not-parentheses
    -Werror=bitwise-conditional-parentheses
    -Werror=constant-logical-operand
    -Werror=shift-count-overflow
    -Werror=string-compare
    -Werror=unevaluated-expression
    -Werror=unsequenced
    -Werror=varargs
    -Werror=user-defined-warnings
)
set(DECOMP_FLAGS
    -ferror-limit=0
    -fno-omit-frame-pointer
    ${DECOMP_WARNINGS}
    "SHELL:-include ${CMAKE_SOURCE_DIR}/src/msvc_compat.h"
)

# --- Diagnostic: which link STUBS actually execute? --------------------------
# The native build satisfies off-path symbols with hand-written stubs whose
# comments ASSERT they are never reached ("NONE is reached on the scoring
# path"). A stub that IS reached silently replaces real engine behaviour with a
# no-op, making a demo's output partly fictional -- and the X360 match build
# cannot see it, because it never links or runs. This option compiles ONLY the
# stub TUs with -finstrument-functions and links a recorder that dumps the
# distinct entered functions; resolve the addresses offline (see
# src/cc5_stub_probe.c). Off by default; a normal build is unaffected.
option(RB3_STUB_PROBE "Instrument link-stub TUs to record which stubs execute" OFF)
set(RB3_STUB_TUS
    ${CMAKE_SOURCE_DIR}/src/m8_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m10_leaf_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m4_save_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/native_undecomp_stubs.cpp
    # W16-PD: the list above omitted every stub TU added after CC-5, so the
    # instrument could not see them at all. Widened to the whole hand-written
    # link surface (the .s stubs cannot be instrumented this way).
    ${CMAKE_SOURCE_DIR}/src/milo_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/x7_band_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/x20_bandpatchmesh_link.cpp
    ${CMAKE_SOURCE_DIR}/src/native_link_glue.cpp
    ${CMAKE_SOURCE_DIR}/src/m8_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m10_support.cpp
    ${CMAKE_SOURCE_DIR}/src/xdk_shims.cpp
)
if(RB3_STUB_PROBE)
    set_source_files_properties(${RB3_STUB_TUS} PROPERTIES
        COMPILE_OPTIONS "-finstrument-functions")
    message(STATUS "[stub-probe] ENABLED on ${CMAKE_SOURCE_DIR}/src/*_link_stubs.cpp")
endif()

# Scatter-include handling: the decomp has ~250 .cpp-includes-.cpp edges to
# reproduce retail COMDAT placement. rb3_add_executable() derives, per target,
# which of those files must NOT also be compiled standalone. See the module.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ScatterIncludes.cmake)

# ⛔ `file(GLOB *.cpp)` MATCHES DOTFILES, and the permuter writes its working
# copies as hidden `.permuter_work_<pid>_<hash>_<Orig>.cpp` NEXT TO the original.
# Two of them for one TU are two full copies of every symbol in it, so the
# native LINK fails with `multiple definition` -- while the X360 match build,
# which compiles an explicit objects.json list, is completely unaffected and
# stays green.  Measured on main 2026-08-21: 78 stale scratch files left by four
# DEAD permuter PIDs took the gate to FAIL 1/18 (rb3-dta and 16 dependents), and
# `git status` was CLEAN throughout because `.permuter_work_*` is gitignored.
#
# A prior lane hit exactly this and filtered `MILO_FORK_SOURCES` (see the
# `list(FILTER ... "/\\.[^/]*\\.cpp$")` further down) -- but only that ONE
# variable, leaving the nine globs below exposed.  Same defect, same file,
# fixed once centrally instead of per-variable so the next glob added here
# inherits it.
function(rb3x_drop_hidden var)
  list(FILTER ${var} EXCLUDE REGEX "/\\.[^/]*\\.cpp$")
  set(${var} "${${var}}" PARENT_SCOPE)
endfunction()

# --- Engine core: the subset needed for DTA parsing ---
# obj (DataNode/DataArray/Object), utl (MemMgr/Str/Symbol/streams),
# os (File/Debug/System), math (already known-good).
# CONFIGURE_DEPENDS: a bare file(GLOB) expands once and never re-runs, so a
# newly added engine .cpp would be silently missing until someone deleted the
# build directory.
file(GLOB ENGINE_OBJ CONFIGURE_DEPENDS ${REPO_ROOT}/src/system/obj/*.cpp)
rb3x_drop_hidden(ENGINE_OBJ)
file(GLOB ENGINE_UTL CONFIGURE_DEPENDS ${REPO_ROOT}/src/system/utl/*.cpp)
rb3x_drop_hidden(ENGINE_UTL)
file(GLOB ENGINE_OS CONFIGURE_DEPENDS ${REPO_ROOT}/src/system/os/*.cpp)
rb3x_drop_hidden(ENGINE_OS)
file(GLOB ENGINE_MATH CONFIGURE_DEPENDS ${REPO_ROOT}/src/system/math/*.cpp)
rb3x_drop_hidden(ENGINE_MATH)
set(ENGINE_SOURCES ${ENGINE_OBJ} ${ENGINE_UTL} ${ENGINE_OS} ${ENGINE_MATH})

# Drop platform-specific TUs — native shims replace them.
list(FILTER ENGINE_SOURCES EXCLUDE REGEX "_(Xbox|Win|Wii|X360)\\.cpp$")
list(FILTER ENGINE_SOURCES EXCLUDE REGEX "(Dx9|DX9|Wgpu|Gpu|D3D|Xenon)")
# Case-variant duplicates (dc3 ships both Vec.cpp/vec.cpp etc.) — keep lowercase.
list(FILTER ENGINE_SOURCES EXCLUDE REGEX "/(Vec|Mtx)\\.cpp$")

# Flex-generated DTA lexer (C source).
set(DTA_LEXER ${REPO_ROOT}/src/system/obj/DataFlex.c)

# rndobj/Anim.cpp: not part of the obj/utl/os/math engine globs, but utl/Song.cpp
# derives Song from RndAnimatable and emits its vtable, which references the
# virtual thunks to RndAnimatable::Handle / ::SyncProperty. Those thunks (and the
# real method bodies) live in Anim.cpp's BEGIN_HANDLERS/BEGIN_PROPSYNCS blocks, so
# the native link needs this one TU. Compiles clean against the engine subset.
set(RNDOBJ_SOURCES ${REPO_ROOT}/src/system/rndobj/Anim.cpp)

# --- Native platform shims (from dc3-decomp) ---
file(GLOB PLATFORM_SHIMS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/platform/*.cpp)
rb3x_drop_hidden(PLATFORM_SHIMS)
set(NATIVE_SHIMS
    ${CMAKE_SOURCE_DIR}/src/xdk_shims.cpp
    ${CMAKE_SOURCE_DIR}/src/native_link_glue.cpp
    ${CMAKE_SOURCE_DIR}/src/native_undecomp_stubs.cpp
    ${PLATFORM_SHIMS}
)
if(RB3_STUB_PROBE)
    list(APPEND NATIVE_SHIMS ${CMAKE_SOURCE_DIR}/src/cc5_stub_probe.c)
endif()

rb3_add_executable(rb3-dta
    ${CMAKE_SOURCE_DIR}/src/main_dta.cpp
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
)
target_compile_options(rb3-dta PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS})
target_compile_definitions(rb3-dta PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
# native/include shadows libc++ __wrap_iter (MSVC STL iterator->pointer compat).
target_include_directories(rb3-dta SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-dta PRIVATE
    ${CMAKE_SOURCE_DIR}/src          # native shims + stl/ STLport-style shim headers
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
target_link_libraries(rb3-dta PRIVATE Threads::Threads ZLIB::ZLIB)

# Rendering/MIDI/synth/Win32 symbols referenced by compiled-but-unused engine
# vtables are satisfied by weak no-op stubs in src/dta_link_stubs.s (none are
# on the DTA-parse path).

# --- M1: SongMgr / BandSongMgr cluster ---------------------------------------
# The engine base (meta/) is NOT in the obj/utl/os/math globs, so list the three
# TUs the song-manager path needs explicitly. The rest of meta/ is UI/net code
# that doesn't compile natively and isn't on the load path.
set(META_SONG_SOURCES
    ${REPO_ROOT}/src/system/meta/SongMgr.cpp
    ${REPO_ROOT}/src/system/meta/SongMetadata.cpp
    ${REPO_ROOT}/src/system/meta/DataArraySongInfo.cpp
    # Added 2026-08-03: lane DP-1's BandSongMgr::Handle match (c6e8408f) calls
    # Jukebox::Jukebox(int), defined in meta/Jukebox.cpp. The X360 build compiles
    # it; rb3-song links a superset and did not, so main's native gate went 17/18.
    ${REPO_ROOT}/src/system/meta/Jukebox.cpp
)
# RB3 game-layer song manager + metadata (src/band3/meta_band). MetaPerformer /
# MusicLibrary are NOT wired: they aren't on the load path (off-path symbols are
# link-stubbed in dta_link_stubs.s) and don't yet compile natively (math/Key.h
# Symbol call-operator + UILabel protected-member issues).
set(M1_SOURCES
    ${REPO_ROOT}/src/band3/meta_band/BandSongMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandSongMetadata.cpp
    # W16-PD: real TrackTypeToSym (was a weak no-op in m1_link_stubs.s).
    ${REPO_ROOT}/src/system/beatmatch/TrackType.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongUpgradeMgr.cpp
    # W16-PJ: real AllowedToAccessContent / MaxAllowedHmxMaturityLevel (was a
    # weak return-0 in m1_link_stubs.s, i.e. every rated song read RESTRICTED).
    ${REPO_ROOT}/src/band3/meta_band/Utl.cpp
    # W16-PJ: real ControllerType/ScoreType <-> TrackType tables Utl.cpp calls.
    ${REPO_ROOT}/src/band3/game/Defines.cpp
    ${REPO_ROOT}/src/band3/meta_band/LicenseMgr.cpp
)

rb3_add_executable(rb3-song
    ${CMAKE_SOURCE_DIR}/src/main_song.cpp
    ${CMAKE_SOURCE_DIR}/src/m1_symbols.cpp
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${META_SONG_SOURCES}
    ${M1_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m1_link_stubs.s
)
target_compile_options(rb3-song PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
# W16-PJ: the same link model as rb3-score2/3/4. Utl.cpp is linked whole for
# AllowedToAccessContent (BandSongMgr::IsRestricted); its UI-side functions
# (UtlInit's DataFunc handlers, GetUserFontChar, IsVignette, IsLeaderLocal, the
# fake-upload cheat) reference BandUser / MetaPerformer / SessionMgr / UIPanel /
# SongStatusMgr / OvershellPanel, none of which links here and none of which the
# song driver reaches. --gc-sections drops those unreferenced sections instead of
# stubbing their callees.
target_link_options(rb3-song PRIVATE ${RB3_DEAD_STRIP})
target_compile_definitions(rb3-song PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-song SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-song PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3     # M1: game-layer meta_band/ headers
    ${REPO_ROOT}/src/network   # M1: BandSongMgr pulls network/ headers transitively
)
target_link_libraries(rb3-song PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M2: MIDI parser cluster -------------------------------------------------
# The midi/ TUs are not in the obj/utl/os/math globs; list them explicitly. They
# compile clean against the engine subset (MidiReader/MidiParser/MidiParserMgr/
# DataEventList/MidiReceiver/MidiVarLen). TempoMap/MeasureMap/BeatMap/
# TimeConversion come from the utl glob. gems=null on the load path, so no
# beatmatch/ TU is needed (GemListInterface is a header-only pure interface).
set(M2_SOURCES
    ${REPO_ROOT}/src/system/midi/MidiReader.cpp
    ${REPO_ROOT}/src/system/midi/MidiReceiver.cpp
    ${REPO_ROOT}/src/system/midi/MidiParser.cpp
    ${REPO_ROOT}/src/system/midi/MidiParserMgr.cpp
    ${REPO_ROOT}/src/system/midi/DataEventList.cpp
    ${REPO_ROOT}/src/system/midi/MidiVarLen.cpp
)

rb3_add_executable(rb3-midi
    ${CMAKE_SOURCE_DIR}/src/main_midi.cpp
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-midi PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS})
target_compile_definitions(rb3-midi PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-midi SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-midi PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
)
target_link_libraries(rb3-midi PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M3a: beatmatch gem pipeline ---------------------------------------------
# SongParser (the real gem parser, a MidiReceiver) + the concrete gem containers
# (GameGem / GameGemList / GameGemDB, the retail gem containers). Reuses the
# M2 MIDI cluster (MidiReader drives SongParser; MidiParserMgr fires the gem
# branch). BeatMatchUtl / SongInfoCopy come in via M3_SOURCES; the rest of
# beatmatch/ (BeatMatcher, TrackWatcher*, controllers) is NOT on the parse path
# and needs no stubs (m3_link_stubs.s / m3b_link_stubs.s were empty; deleted,
# W16-PD).
set(M3_SOURCES
    ${REPO_ROOT}/src/system/beatmatch/SongParser.cpp
    ${REPO_ROOT}/src/system/beatmatch/GameGem.cpp
    ${REPO_ROOT}/src/system/beatmatch/GameGemList.cpp
    ${REPO_ROOT}/src/system/beatmatch/GameGemDB.cpp
    ${REPO_ROOT}/src/system/beatmatch/BeatMatchUtl.cpp
    ${REPO_ROOT}/src/system/beatmatch/TrackType.cpp
    ${REPO_ROOT}/src/system/utl/SongInfoCopy.cpp
)

rb3_add_executable(rb3-gem
    ${CMAKE_SOURCE_DIR}/src/main_gem.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-gem PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS})
target_compile_definitions(rb3-gem PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-gem SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-gem PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
)
target_link_libraries(rb3-gem PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M3b: beatmatch hit detection --------------------------------------------
# Extends the M3a gem pipeline with the real scoring engine: TrackWatcher +
# TrackWatcherImpl + the guitar/bass 5-fret impl (BaseGuitar/Guitar).
# NewTrackWatcherImpl is HX_NATIVE-guarded to the guitar impl, so no other
# per-instrument impl is compiled.
#
# M4: the REAL SongData.cpp is now wired (was a minimal stand-in). It brings the
# full chart surface — phrases, fills, roll/trill lanes, drum-mix, disco-flip,
# backup tracks, PlayerTrackConfigList-driven per-player difficulty. The six
# dependency TUs it needs (DrumMap/DrumMixDB/PhraseDB/PhraseAnalyzer/
# PlayerTrackConfigList/FillInfo) are ported too; PhraseList
# + VocalNoteList + TimeSpanVector are also pulled in (SongData's ctor news a
# VocalNoteList; PostLoadVocals + IntersectTimeSpans need the rest).
# beatmatch_native_support.cpp is now only the LogFile shim + TheBeatMatchOutput.
set(M3B_SOURCES
    ${REPO_ROOT}/src/system/beatmatch/TrackWatcher.cpp
    ${REPO_ROOT}/src/system/beatmatch/TrackWatcherImpl.cpp
    ${REPO_ROOT}/src/system/beatmatch/BaseGuitarTrackWatcherImpl.cpp
    ${REPO_ROOT}/src/system/beatmatch/GuitarTrackWatcherImpl.cpp
    ${REPO_ROOT}/src/system/beatmatch/SongData.cpp
    ${REPO_ROOT}/src/system/beatmatch/DrumMap.cpp
    ${REPO_ROOT}/src/system/beatmatch/DrumMixDB.cpp
    ${REPO_ROOT}/src/system/beatmatch/PhraseDB.cpp
    ${REPO_ROOT}/src/system/beatmatch/PhraseList.cpp
    ${REPO_ROOT}/src/system/beatmatch/PhraseAnalyzer.cpp
    ${REPO_ROOT}/src/system/beatmatch/PlayerTrackConfigList.cpp
    ${REPO_ROOT}/src/system/beatmatch/FillInfo.cpp
    ${REPO_ROOT}/src/system/beatmatch/TimeSpanVector.cpp
    ${REPO_ROOT}/src/system/beatmatch/VocalNoteList.cpp
    ${CMAKE_SOURCE_DIR}/src/beatmatch_native_support.cpp
)

rb3_add_executable(rb3-hit
    ${CMAKE_SOURCE_DIR}/src/main_hit.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-hit PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS})
target_compile_definitions(rb3-hit PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-hit SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-hit PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3   # M4: real SongData->BeatMatcher.h pulls game/Player.h
)
target_link_libraries(rb3-hit PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M5: game-layer scorer ---------------------------------------------------
# Extends the M4 hit pipeline (identical sources) with the RB3 game-layer
# scorer: real TrackWatcher Hit/Miss/Pass verdicts drive a faithful native
# ScoreState (src/score_engine.*) implementing the real Performer/Player/Scoring/
# Stats formulas over the real config/scoring.dta values, producing genuine
# score / streak multiplier / overdrive meter / solo star rating. The full
# GemPlayer (Player -> Performer + Band/BandUser/BeatMaster/CrowdMeter/meta_band/
# net/tour object graph) is NOT constructed here — that is the M6 frontier; both
# it and the real Scoring/Stats TUs compile natively but drag that cascade at
# link time. See src/score_engine.h for the per-formula source citations.
rb3_add_executable(rb3-score
    ${CMAKE_SOURCE_DIR}/src/main_score.cpp
    ${CMAKE_SOURCE_DIR}/src/score_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-score PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS})
target_compile_definitions(rb3-score PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-score SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-score PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
)
target_link_libraries(rb3-score PRIVATE Threads::Threads ZLIB::ZLIB)

# W16-PJ: the REAL SongDB (+ the MultiplayerAnalyzer its ctor builds), replacing
# the synthetic SongDB that m8_support.cpp / m10_support.cpp / the m6/m8/m10 link
# stubs used to define. Drivers parse into TheSongDB->GetData() and run the real
# SongData::PostLoad, which feeds the SongDB through its parser-sink interface.
set(SONGDB_SOURCES
    ${REPO_ROOT}/src/band3/game/SongDB.cpp
    ${REPO_ROOT}/src/band3/game/MultiplayerAnalyzer.cpp
)

# --- M6: REAL scoring object graph -------------------------------------------
# Replaces M5's interim score_engine transcription with the genuine band3
# scoring TUs — Performer / Player / Scoring / Stats / Band — driven through
# their real methods (see src/main_score2.cpp for the graph census). Those TUs
# reference a cascade of game/net/UI singletons the scoring path never executes;
# m8_link_stubs.cpp satisfies them (honest leaf stubs; W16-PJ retired the
# separate m6_link_stubs.cpp once its SongDB/capturer/Game stubs were replaced by
# real code -- what remained was m8's set). score2/score3 also link the real
# SongDB + CommonPhraseCapturer and m8_support.cpp. score_engine.cpp is linked
# only for the side-by-side cross-check.
set(M6_GAME_SOURCES
    ${REPO_ROOT}/src/band3/game/Performer.cpp
    ${REPO_ROOT}/src/band3/game/Player.cpp
    ${REPO_ROOT}/src/band3/game/Scoring.cpp
    ${REPO_ROOT}/src/band3/game/Stats.cpp
    ${REPO_ROOT}/src/band3/game/Band.cpp
    # W16-PD: real TU replaces the hand copies in the m6/m8/m10/m12 link stubs.
    ${REPO_ROOT}/src/band3/game/PlayerBehavior.cpp
    # W16-PD: the real crowd meter replaces the m6/m8/m10 stubs everywhere (it
    # used to link only in rb3-crowd).
    ${REPO_ROOT}/src/band3/game/CrowdRating.cpp
)
rb3_add_executable(rb3-score2
    ${CMAKE_SOURCE_DIR}/src/main_score2.cpp
    ${CMAKE_SOURCE_DIR}/src/score_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${REPO_ROOT}/src/band3/game/CommonPhraseCapturer.cpp
    ${SONGDB_SOURCES}
    ${M6_GAME_SOURCES}
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/m8_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m8_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m6_symbols.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-score2 PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
# Drop unreferenced methods of the real scoring TUs (and their off-path link
# refs) so the stub surface is only what the scoring chain actually reaches.
target_link_options(rb3-score2 PRIVATE ${RB3_DEAD_STRIP})
target_compile_definitions(rb3-score2 PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-score2 SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-score2 PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
)
target_link_libraries(rb3-score2 PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M7: the REAL overdrive / band-energy cycle ------------------------------
# Same object graph as rb3-score2 (real Player/Band/Scoring/Stats + the M2/M3/M3b
# beatmatch parse pipeline) but the driver closes the overdrive loop: note-116
# OD phrases parse into the real SongData/PhraseList, phrase completion credits
# energy via the real Player::CompleteCommonPhrase/AddEnergy, and deploy runs the
# real Band::UpdateBonusLevel/EnergyMultiplier multiplier machinery (not the shim).
rb3_add_executable(rb3-score3
    ${CMAKE_SOURCE_DIR}/src/main_score3.cpp
    ${CMAKE_SOURCE_DIR}/src/score_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${REPO_ROOT}/src/band3/game/CommonPhraseCapturer.cpp
    ${SONGDB_SOURCES}
    ${M6_GAME_SOURCES}
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/m8_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m8_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m6_symbols.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-score3 PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
target_link_options(rb3-score3 PRIVATE ${RB3_DEAD_STRIP})
target_compile_definitions(rb3-score3 PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-score3 SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-score3 PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
)
target_link_libraries(rb3-score3 PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M8: the full-song run-through (clock-driven) ----------------------------
# Same real object graph as rb3-score3 (Player/Band/Scoring/Stats/Performer + the
# M2/M3/M3b beatmatch parse pipeline) but the driver runs an advancing clock: the
# REAL SongData::CalcSongPos turns the headless-audio clock into a SongPos and the
# REAL Player::Poll re-evaluates scoring/energy every frame, start-to-finish. Adds
# the PORTED CommonPhraseCapturer (X360-inert; drives real overdrive credit) plus
# the M8 support/stub layer (the REAL SongDB since W16-PJ, real-body Game hooks,
# headless clock) and m8_link_stubs; m6_symbols still supplies the singleton
# globals.
rb3_add_executable(rb3-score4
    ${CMAKE_SOURCE_DIR}/src/main_score4.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${REPO_ROOT}/src/band3/game/CommonPhraseCapturer.cpp
    ${SONGDB_SOURCES}
    ${M6_GAME_SOURCES}
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/m8_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m8_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m6_symbols.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-score4 PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
target_link_options(rb3-score4 PRIVATE ${RB3_DEAD_STRIP})
target_compile_definitions(rb3-score4 PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-score4 SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-score4 PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
)
target_link_libraries(rb3-score4 PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M9: vocal pitch-track run-through ----------------------------------------
# Parses a real chart's PART VOCALS through the REAL SongParser -> SongData ->
# VocalNoteList path (same Stage-1 as M8), prints the vocal note/phrase/lyric
# table, then drives a synthetic singer through the REAL VocalPart pitch-matching
# engine (ScoreNote / GetBestHit / CalcNoteWeights / CalcPhraseScoreMax). The
# mic input is synthetic; all matching/scoring is real engine code. VocalPart.cpp
# is added on top of the M8 object graph; unused Poll/Singer/VocalPlayer code is
# dropped by --gc-sections. See native/src/main_vocal.cpp for the census.
rb3_add_executable(rb3-vocal
    ${CMAKE_SOURCE_DIR}/src/main_vocal.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${REPO_ROOT}/src/band3/game/VocalPart.cpp
    ${REPO_ROOT}/src/band3/game/CommonPhraseCapturer.cpp
    ${SONGDB_SOURCES}
    ${M6_GAME_SOURCES}
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/m8_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m8_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m6_symbols.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-vocal PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
target_link_options(rb3-vocal PRIVATE ${RB3_DEAD_STRIP})
target_compile_definitions(rb3-vocal PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-vocal SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-vocal PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
)
target_link_libraries(rb3-vocal PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M10: full vocal-gameplay orchestration ----------------------------------
# The REAL VocalPlayer::Poll each frame: real Singers, real VocalParts, greedy
# singer<->part assignment, real ScoreSinger / phrase accumulation / phrase-end
# rating. Adds the three real vocal game TUs (VocalPlayer/Singer/VocalPart +
# TambourineManager) on top of the M8 object graph, plus faithful native
# ports of the leaf helpers (VibratoDetector, TambourineDetector, VocalScoreHistory,
# VoiceBeat/TalkyMatcher) and m10_support (synthetic GameMic/GameMicManager +
# vocal SongDB queries -- the SongDB part retired by W16-PJ, which links the real
# SongDB.cpp). m10_link_stubs.cpp (once m8 minus the GetVocalNoteListCount->0
# stub, plus NetSession::IsLocal) became code-identical to m8_link_stubs.cpp and
# was deleted (W16-PJ). Only the mic is synthetic; all scoring is real. See
# native/src/main_vocal2.cpp for the census.
rb3_add_executable(rb3-vocal2
    ${CMAKE_SOURCE_DIR}/src/main_vocal2.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${REPO_ROOT}/src/band3/game/VocalPlayer.cpp
    ${REPO_ROOT}/src/band3/game/Singer.cpp
    ${REPO_ROOT}/src/band3/game/VocalPart.cpp
    ${REPO_ROOT}/src/band3/game/TambourineManager.cpp
    ${REPO_ROOT}/src/band3/game/VocalScoreHistory.cpp
    ${REPO_ROOT}/src/band3/game/TambourineDetector.cpp
    ${REPO_ROOT}/src/system/dsp/VibratoDetector.cpp
    ${REPO_ROOT}/src/system/synth/VoiceBeat.cpp
    ${REPO_ROOT}/src/band3/game/CommonPhraseCapturer.cpp
    ${SONGDB_SOURCES}
    ${M6_GAME_SOURCES}
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/m8_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m10_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m10_leaf_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m8_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m6_symbols.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-vocal2 PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
target_link_options(rb3-vocal2 PRIVATE ${RB3_DEAD_STRIP})
target_compile_definitions(rb3-vocal2 PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-vocal2 SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-vocal2 PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
)
target_link_libraries(rb3-vocal2 PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M11: multi-part HARMONY scoring topology --------------------------------
# Same real object graph as rb3-vocal2 (M10), but drives the multi-part path:
# a real RB3 harmony chart (PART VOCALS + HARM1/HARM2/HARM3) parsed with
# UseVocalHarmony() -> multiple VocalNoteLists -> multiple VocalParts, scored by
# TWO synthetic Singers through the REAL greedy singer<->part assignment
# (FindBestPart / AddSingerCandidate) and ambiguity machinery (AddAmbiguousPart /
# AllScoresAreIn / ResolveAmbiguity). Only main_harmony.cpp differs from vocal2.
# See native/src/main_harmony.cpp for the census.
rb3_add_executable(rb3-harmony
    ${CMAKE_SOURCE_DIR}/src/main_harmony.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${REPO_ROOT}/src/band3/game/VocalPlayer.cpp
    ${REPO_ROOT}/src/band3/game/Singer.cpp
    ${REPO_ROOT}/src/band3/game/VocalPart.cpp
    ${REPO_ROOT}/src/band3/game/TambourineManager.cpp
    ${REPO_ROOT}/src/band3/game/VocalScoreHistory.cpp
    ${REPO_ROOT}/src/band3/game/TambourineDetector.cpp
    ${REPO_ROOT}/src/system/dsp/VibratoDetector.cpp
    ${REPO_ROOT}/src/system/synth/VoiceBeat.cpp
    ${REPO_ROOT}/src/band3/game/CommonPhraseCapturer.cpp
    ${SONGDB_SOURCES}
    ${M6_GAME_SOURCES}
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/m8_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m10_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m10_leaf_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m8_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m6_symbols.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-harmony PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
target_link_options(rb3-harmony PRIVATE ${RB3_DEAD_STRIP})
target_compile_definitions(rb3-harmony PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-harmony SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-harmony PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
)
target_link_libraries(rb3-harmony PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M12: the REAL crowd-rating / band-failure meter --------------------------
# Same object graph as rb3-score4 (M8), but links the REAL
# src/band3/game/CrowdRating.cpp instead of the no-op stubs, and feeds it RB3's
# genuine shipped config/scoring.dta (crowd ...) block.
#
# WHY: the stub-execution probe (RB3_STUB_PROBE, src/cc5_stub_probe.c) measured
# CrowdRating::Poll running 25,905 times in ONE rb3-score4 run -- the crowd meter
# was a no-op on the hot path while the demo reported results as if it were real.
# The implementation had been decompiled in-tree the whole time; only the native
# build stubbed it. (W16-PD: every scoring target now links the real TU through
# M6_GAME_SOURCES, which made m12_link_stubs.cpp -- "m8 minus CrowdRating" --
# identical to m8_link_stubs.cpp, so it was deleted and this target uses m8.)
rb3_add_executable(rb3-crowd
    ${CMAKE_SOURCE_DIR}/src/main_crowd.cpp
    ${CMAKE_SOURCE_DIR}/src/m3_symbols.cpp
    ${REPO_ROOT}/src/band3/game/CommonPhraseCapturer.cpp
    ${SONGDB_SOURCES}
    ${M6_GAME_SOURCES}
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${M2_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/m8_support.cpp
    ${CMAKE_SOURCE_DIR}/src/m8_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/m6_symbols.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${CMAKE_SOURCE_DIR}/src/m2_link_stubs.s
)
target_compile_options(rb3-crowd PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
target_link_options(rb3-crowd PRIVATE ${RB3_DEAD_STRIP})
target_compile_definitions(rb3-crowd PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-crowd SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-crowd PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
)
target_link_libraries(rb3-crowd PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M4: profile / save serialization round-trip -----------------------------
# Runs RB3's real FixedSizeSaveable machinery natively (src/system/meta) and
# round-trips two real FixedSizeSaveable subclasses (GameplayOptions, StandIn)
# plus the full versioned + symbol-table + encrypted memcard envelope
# (SaveLoadManager / HamMemcardAction flow) to a plain heap buffer. No XContent/
# STFS packaging. Off-path singletons the two saveable TUs reference but the
# serialization path never executes (TheProfileMgr, ThePlatformMgr, …) are
# satisfied by weak stubs in m4_save_link_stubs.cpp.
set(M4_SAVE_SOURCES
    ${REPO_ROOT}/src/system/meta/FixedSizeSaveable.cpp
    ${REPO_ROOT}/src/system/meta/FixedSizeSaveableStream.cpp
    ${REPO_ROOT}/src/system/meta/Profile.cpp
    ${REPO_ROOT}/src/band3/meta_band/GameplayOptions.cpp
    ${REPO_ROOT}/src/band3/meta_band/StandIn.cpp
)
rb3_add_executable(rb3-save
    ${CMAKE_SOURCE_DIR}/src/main_save.cpp
    ${M4_SAVE_SOURCES}
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/m4_save_link_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
)
target_compile_options(rb3-save PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS})
target_compile_definitions(rb3-save PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-save SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-save PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
)
target_link_libraries(rb3-save PRIVATE Threads::Threads ZLIB::ZLIB)

# --- M13: mount the REAL .ark archive ----------------------------------------
# Every other target reads loose, pre-extracted files. This one mounts RB3's
# shipped ten-part main_xbox archive through the engine's own Archive/ArkFile
# stack and proves it byte-exactly.
#
# The only new engine-facing code is src/platform/ArkRead_Native.cpp, which
# defines NativeArkRead — the single weak no-op in dta_link_stubs.s that the
# HX_NATIVE branch of src/system/os/ArkFile.cpp delegates to. It is picked up by
# the PLATFORM_SHIMS glob, so all targets link the strong definition; the other
# 13 never call it (they do not SetUsingCD(true), so NewFile never builds an
# ArkFile), leaving their behaviour unchanged.
rb3_add_executable(rb3-ark
    ${CMAKE_SOURCE_DIR}/src/main_ark.cpp
    ${ENGINE_SOURCES}
    ${RNDOBJ_SOURCES}
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
)
target_compile_options(rb3-ark PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS})
target_compile_definitions(rb3-ark PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(rb3-ark SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(rb3-ark PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
)
target_link_libraries(rb3-ark PRIVATE Threads::Threads ZLIB::ZLIB)

# =============================================================================
# X1 — milo-native-engine (shared LP64 engine), dc3 GPU flavor
# =============================================================================
# SPIKE-X0 (docs/plans/spike-x0-engine-dc3-flavor-2026-08-01.md) proved the
# engine's `dc3` GPU backend flavor COMPOSES against rb3-xenon's headers:
# 14/14 flavor-critical TUs compile, libmilo-engine.a links, ZERO source edits
# on either side, with a 5-entry MILO_ENGINE_DECOMP_PLATFORM_EXCLUDE. This block
# promotes that out-of-tree harness into the real build.
#
# WHY `dc3` AND NOT `rb3`: rb3-xenon's src/system/rndobj/ is DC3-lineage, which
# supplies NgRnd (rndobj/Rnd_NG.h:14), RndCam::
# GetViewProjectXfms (Cam.h:46), RndParticleSys::NumTilesAcross/Down (Part.h:
# 284), and the fat RndMesh::Vert (Mesh.h:74). Every structural reason the
# engine's `rb3` BandRnd flavor exists is absent here. So xenon
# takes the engine's most-mature backend and needs only 5 platform
# exclusions.
#
# ⚠ COMPILE-COMPAT IS NOT BEHAVIOURAL COMPAT. src/system/rndobj/Rnd.h:354-360
# documents an Rnd/NgRnd member-layout shift vs the shape the DC3 headers
# assume. Nothing below instantiates WgpuRnd/NgRnd — rb3-frame deliberately
# exercises ONLY the decomp-agnostic gfx core (GpuDevice + Screenshot), so a
# silent member-offset bug cannot masquerade as a working frame. Standing up
# WgpuRnd is X3's job, on top of this known-good clear-frame baseline.
# =============================================================================
option(RB3X_BUILD_ENGINE "Build + link milo-native-engine (needs Dawn + glfw3)" ON)

# =============================================================================
# WHERE ARE OUR SIBLINGS? — resolve from the REAL repo, not from the source tree
# =============================================================================
# MILO_ENGINE_PATH and Dawn_DIR used to default RELATIVE TO THE SOURCE TREE
# (`${CMAKE_SOURCE_DIR}/../..`). Every lane works in a worktree under `~/tmp`
# (house rule — CoW reflinks only work on the repo's own btrfs), so those
# defaults resolved to `~/tmp/milo-native-engine` and `~/tmp/dc3-decomp-deps/…`,
# which do not exist. The engine then auto-disabled (below) and rb3-frame,
# rb3-milo and rb3-render silently left the ninja graph, so
# `tools/native_build_gate.sh` reported
# `PASS (INCOMPLETE: 15/18 verified, 3 SKIPPED)` AT rc=0 — the three targets its
# own comment calls "most likely to break" were the three never tested, in the
# only location any lane ever runs it.
#
# Same bug class, same fix, already landed in this repo: `60837907` taught
# `tools/pin_from_symnames.py::_find_dc3()` to find dc3-decomp from a worktree
# via the gitdir pointer, after the sibling-relative guess made every row read
# `obj=-` — a false negative shaped exactly like a legitimate "not applicable".
# This is a port of that resolution order, not new design:
#
#   1. sibling of the REAL repository, located with `git rev-parse
#      --git-common-dir` (the probe `tools/ab_measure.py` already uses to tell a
#      worktree from main). Measured 2026-08-17: that command answers `../.git`
#      (RELATIVE to cwd) in a primary checkout and `<mainrepo>/.git` (absolute)
#      from a linked worktree, so both spellings are handled below;
#   2. sibling of the source tree — today's default, so a primary checkout
#      resolves byte-for-byte as it did before this block existed;
#   3. `$ENV{HOME}/code/milohax` — covers decomp-synth's agent-tools mode, which
#      MOVES `<wt>/.git` to a sidecar so rule 1 has nothing to read, and the
#      frozen tree copies under `decomp-bench/` and `decomp-synth/out/`.
#
# ⚠ EACH CANDIDATE MUST PASS A WITNESS TEST — and the witness is the very file
# CMake branches on below and `native_build_gate.sh::conditional_reason()`
# re-checks independently (`src/platform/NativeSettings.h`, `DawnConfig.cmake`).
# A resolver that returns something no matter what would make that adjudication
# VACUOUS and reopen the exact hole the gate exists to close. So when no
# candidate is witnessed we hand back the historical relative guess and let the
# auto-disable + SKIP path run precisely as it does today, and an explicit
# `-DMILO_ENGINE_PATH=/nonexistent` still SKIPs — an existing cache entry is
# never overwritten by the `set(… CACHE …)` calls below. Both legs are verified
# in the lane record; do not "simplify" the witness away.

# The directory CONTAINING the real repository, or "" if git cannot say.
set(_RB3X_SIBLING_DIR "")
execute_process(COMMAND git rev-parse --git-common-dir
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE _rb3x_gitcommon OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET RESULT_VARIABLE _rb3x_git_rc)
if(_rb3x_git_rc EQUAL 0 AND _rb3x_gitcommon)
    if(NOT IS_ABSOLUTE "${_rb3x_gitcommon}")
        set(_rb3x_gitcommon "${CMAKE_SOURCE_DIR}/${_rb3x_gitcommon}")
    endif()
    # <repo>/.git -> <repo> -> the directory that holds <repo>
    get_filename_component(_RB3X_SIBLING_DIR "${_rb3x_gitcommon}/../.." ABSOLUTE)
endif()

# _rb3x_resolve_sibling(<outvar> <path-under-the-sibling-dir> <witness-file>)
function(_rb3x_resolve_sibling outvar tail witness)
    # Parallel lists: base directory + the rule name that produced it, so the
    # configure log says WHICH rule answered (rule 1 firing is the whole point
    # of this block; rule 2 answering in a worktree would mean it did not).
    set(_bases "")
    set(_names "")
    if(_RB3X_SIBLING_DIR)
        list(APPEND _bases "${_RB3X_SIBLING_DIR}")
        list(APPEND _names "1:real-repo-sibling")
    endif()
    list(APPEND _bases "${REPO_ROOT}/.." "$ENV{HOME}/code/milohax")
    list(APPEND _names "2:source-tree-sibling" "3:HOME/code/milohax")
    set(_i 0)
    foreach(_base IN LISTS _bases)
        list(GET _names ${_i} _name)
        math(EXPR _i "${_i} + 1")
        get_filename_component(_p "${_base}/${tail}" ABSOLUTE)
        if(EXISTS "${_p}/${witness}")
            message(STATUS "[sibling] ${tail} -> ${_p} (rule ${_name}, witness ${witness})")
            set(${outvar} "${_p}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    get_filename_component(_p "${REPO_ROOT}/../${tail}" ABSOLUTE)
    message(STATUS "[sibling] ${tail} NOT FOUND by any rule (no ${witness}); "
                   "keeping the relative default ${_p} — dependent targets will SKIP")
    set(${outvar} "${_p}" PARENT_SCOPE)
endfunction()

_rb3x_resolve_sibling(_rb3x_milo_default
    "milo-native-engine" "src/platform/NativeSettings.h")
set(MILO_ENGINE_PATH "${_rb3x_milo_default}"
    CACHE PATH "Path to milo-native-engine checkout")
# Soft SHA pin (warn, never fail) — mirrors rb3/native/CMakeLists.txt:88-102.
# Seeded from the engine HEAD SPIKE-X0 measured against.
# FORCE, so the source value is authoritative. Without it a build directory's
# CMakeCache.txt shadows this line permanently: measured 2026-11-06 in an
# isolated CMake project, a cached "OLD" survived a source change to "NEW"
# (effective=OLD) and only FORCE made the source win (effective=NEW). This
# repo's native/build was still carrying 40dd2a12 while this file said
# cb124a75, i.e. the bump had never taken effect in the build directory.
# dc3-decomp's pin has carried FORCE since 2026-08-19 for the same reason.
set(MILO_ENGINE_PIN "534c840745bb3703a237e10ca314c58af7e42946"
    CACHE STRING "Engine commit SHA verified against" FORCE)

# Dawn (WebGPU) lives in the shared dc3 deps tree; glfw3 is system-installed.
# Defaulted (not required) so a bare `cmake -B build` finds it; override with
# -DDawn_DIR=... . If it is absent we DISABLE the engine rather than hard-fail:
# find_package(Dawn REQUIRED) inside the engine would abort configure and take
# all 15 pre-existing targets down with it on a machine without the deps tree.
if(NOT DEFINED Dawn_DIR)
    _rb3x_resolve_sibling(_rb3x_dawn_default
        "dc3-decomp-deps/dawn/lib/cmake/Dawn" "DawnConfig.cmake")
    set(Dawn_DIR "${_rb3x_dawn_default}"
        CACHE PATH "Path to Dawn's CMake package config")
endif()
if(RB3X_BUILD_ENGINE AND NOT EMSCRIPTEN AND NOT EXISTS "${Dawn_DIR}/DawnConfig.cmake")
    message(WARNING
        "RB3X_BUILD_ENGINE=ON but no Dawn at ${Dawn_DIR} — disabling the engine "
        "(rb3-frame will not be built). Point -DDawn_DIR at a Dawn install to "
        "enable it. The other targets are unaffected.")
    set(RB3X_BUILD_ENGINE OFF)
endif()

if(RB3X_BUILD_ENGINE)
    if(EXISTS "${MILO_ENGINE_PATH}/.git")
        execute_process(COMMAND git rev-parse HEAD
            WORKING_DIRECTORY ${MILO_ENGINE_PATH}
            OUTPUT_VARIABLE _milo_engine_head OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT _milo_engine_head MATCHES "^${MILO_ENGINE_PIN}")
            message(WARNING
                "milo-native-engine HEAD is ${_milo_engine_head}\n"
                "  but rb3-xenon-native pins ${MILO_ENGINE_PIN}\n"
                "  (update MILO_ENGINE_PIN once the new engine state is canonical)")
        endif()
    endif()

    # --- Context injection (verbatim from the SPIKE-X0 harness) --------------
    # Include ORDER IS LOAD-BEARING: `src` MUST precede `src/system`, or a stub
    # at src/<dir>/Foo.h shadows the real src/system/<dir>/Foo.h (the shadowing
    # hazard documented in CLAUDE.md "Build wiring"). MEASURED in X0: adding
    # src/band3, src/network or src/system/oggvorbis changes nothing — the build
    # is byte-for-byte as clean without them, so they are deliberately absent.
    # The engine generates its own host-STL shim at configure time
    # (cmake/MiloHostStlShim.cmake: the toolchain's own <vector> iterator
    # header plus one implicit operator T*()) and puts it on milo-engine's
    # include path BEFORE PUBLIC, so the targets that link the engine get a
    # shim matched to the compiler in use. It is no longer byte-identical to
    # native/include/bits/stl_iterator.h (a checked-in GCC 15.2.1 copy that the
    # other targets still use); no consumer-side STL shim injection is needed.
    set(MILO_ENGINE_DECOMP_INCLUDE_DIRS
        ${CMAKE_SOURCE_DIR}/src        # native shims + stl/ STLport-shape shims
        ${REPO_ROOT}/src
        ${REPO_ROOT}/src/system)
    # compat/darwin/hash_map is a libc++ shim; emscripten's STL is libc++ too.
    if(APPLE OR EMSCRIPTEN)
        list(APPEND MILO_ENGINE_DECOMP_INCLUDE_DIRS ${CMAKE_SOURCE_DIR}/src/compat/darwin)
    endif()

    # ⚠ DECOMP_WARNINGS (the -Werror= opt-in list) is DELIBERATELY NOT PASSED to
    # the engine. That policy was measured against xenon's own 251 TUs, never
    # against the engine's. X0 measured what happens if you do pass it: exactly
    # one engine TU fails, src/platform/Mesh_Wgpu.cpp:206,:299, on
    # -Wtautological-constant-out-of-range-compare — `TheRnd.GetDrawMode() == 8`
    # against a Rnd::DrawMode enum topping out at kDrawVelocity = 6. That is a
    # REAL latent engine defect (two two-sided-cull overrides dead on every
    # consumer, incl. DC3, whose blanket `-w` hides it) and it is on the engine
    # backlog — not something to block xenon's build on. Re-enable this once the
    # engine is clean under the full policy; it is a net asset to the engine.
    set(MILO_ENGINE_DECOMP_COMPAT_FLAGS
        ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS}
        -ferror-limit=0
        -fno-omit-frame-pointer
        -Wno-everything
        "SHELL:-include ${CMAKE_SOURCE_DIR}/src/msvc_compat.h")
    # MILO_ENGINE_DECOMP_PCH deliberately unset: xenon's PCH (system.pch, built
    # from src/system/decomp_pch.h) is a MATCH-BUILD device whose contents are
    # codegen-load-bearing. It has nothing to do with the native build.

    # Platform TUs whose xenon header twins differ. ALL five are off the gfx
    # path and ALL have a xenon-side replacement — this is exactly what the
    # exclude mechanism exists for. Category (b) in the X0 taxonomy:
    #
    #  DataParser_Native.cpp  engine declares `extern int gDataLine`; xenon's
    #                         obj/DataFile_Flex.h:9 declares `extern DataType
    #                         gDataLine`. xenon parses DTA via DataFlex.c
    #                         compiled directly (DTA_LEXER above), so the TU is
    #                         redundant here. One-WORD type disagreement, not a
    #                         shape gap — cheap to close later.
    #  FxSendNative.cpp       xenon's EQEffect::Params lacks mBand4Q/mBand5Freq
    #                         (DC3 synth-FxSend shape). Off the render path.
    #  Joypad_Native.cpp      xenon's JoypadData lacks mNumAnalogSticks. (Its
    #                         input sources are the engine's separate
    #                         JoypadNativeSource.cpp, which is NOT excluded:
    #                         rb3-app reads them through JoypadNativeSource.h.)
    #  Synth_Stub.cpp         xenon synth/VorbisReader.h ctor takes 5 args (engine
    #                         passes 4), StandardStream.h takes 6 (engine passes
    #                         7); NewStreamDecoder doesn't override.
    #  (FFmpegMovieImpl.cpp was excluded here for a `bool` vs `void`
    #  SetPaused. Lane movie (2026-11-23) made movie/MovieImpl.h's SetPaused
    #  void, as retail's ?SetPaused@Impl@Movie@@QAAX_N@Z is, so the engine's
    #  copy now compiles against this tree and rb3-app plays movies through
    #  it: rb3_app_native_glue.cpp's Rb3AppMovieImpl derives from it.)
    #
    # NOT excluded, and each is a tell that xenon is DC3-lineage (every one is
    # on the engine's `rb3`-backend exclusion list): CDReader_Native, Keygen_Stub,
    # SampleInst_Native, StreamReceiver_Native, BoneSetup, CharTwistSolver,
    # FFmpegAudioReader.
    #
    # === X3: the 13 basename collisions, PAID ===============================
    # X1 §7.5 deferred them ("the first target that links the engine AND
    # NATIVE_SHIMS needs an exclude-or-delete decision on each"); rb3-render is
    # that target. The decision is UNIFORM and it is exclude-the-ENGINE's-twin,
    # for one reason: xenon's native/src/platform/ shims are what the other 16
    # targets already link and what rb3-ark's byte-exact archive gate certifies.
    # Swapping in the engine's copies would re-open a proven path for no gain.
    #
    # ⚠ The pair is not always same-named, so a basename diff UNDERCOUNTS this.
    # Keyboard_Native.cpp (engine) and Keyboard_Stub.cpp (xenon) are different
    # FILE names defining the SAME symbols; ditto Joypad_Native/Joypad_Stub
    # (already excluded above for an unrelated header gap, which happens to
    # cover it). Excluded by symbol overlap, not by name.
    #
    # ⚠ AND THE MEASURED COLLISION SET IS 10, NOT 13. X1's list of 13 was a
    # basename diff of the two DIRECTORIES; three of those engine files are not
    # in the engine's own source list at all (CMakeLists.txt:361-370 defers
    # PlatformMgr_Native.cpp, RenderState_Native.cpp and Skeleton_Native.cpp as
    # DC3 glue), so they never enter libmilo-engine.a and cannot collide. That
    # also means the engine does NOT supply TheRenderState / the 17
    # RndRenderState::Set* bodies — X2's stub-section-(2) mapping claimed it
    # does, and it is wrong on exactly that row. See milo_link_stubs.cpp.
    set(MILO_ENGINE_DECOMP_PLATFORM_EXCLUDE
        DataParser_Native.cpp
        FxSendNative.cpp
        Joypad_Native.cpp
        Synth_Stub.cpp
        # --- X3: xenon's native/src/platform/ owns these ---
        AsyncFile_Native.cpp
        Cache_Stub.cpp
        ChecksumData_Stub.cpp
        File_Native.cpp
        Keyboard_Native.cpp      # twin of xenon's Keyboard_Stub.cpp
        MapFile_Stub.cpp
        Memory_Native.cpp
        Net_Stub.cpp
        NetworkSocket_Stub.cpp
        ThreadCall_Native.cpp
        VirtualKeyboard_Stub.cpp)
    if(EMSCRIPTEN)
        # rb3x-web: xenon's File_Native.cpp (POSIX over MEMFS) and the real
        # os/CDReader.cpp + ArkRead_Native.cpp (ark bytes over HTTP Range) own
        # file access on the web too; the engine's MEMFS-only web twins, which
        # bypass the archive (dc3/rb3-web's extracted-tree model), stay out.
        list(APPEND MILO_ENGINE_DECOMP_PLATFORM_EXCLUDE File_Web.cpp CDReader_Web.cpp)
    endif()

    # Sticky CACHE + FORCE so a stale value from an earlier configure can't linger.
    set(MILO_ENGINE_BUILD_GFX   ON  CACHE BOOL   "xenon: build the WebGPU gfx core" FORCE)
    set(MILO_ENGINE_GPU_BACKEND dc3 CACHE STRING "xenon: WgpuRnd : NgRnd GPU backend" FORCE)
    set(MILO_ENGINE_BUILD_TESTS OFF CACHE BOOL   "" FORCE)

    # rb3x-web (2026-12-12): under emcmake the engine builds its web platform
    # layer (emdawnwebgpu instead of Dawn, WebAssets fetch, Web audio/GpuDevice),
    # as dc3-web and rb3-web do. Unlike those two, the *_Web.cpp TUs stay in
    # libmilo-engine.a for now (no target-specific canvas header yet).
    if(EMSCRIPTEN)
        set(MILO_BUILD_WEB ON CACHE BOOL "Engine web platform layer" FORCE)
    endif()
    add_subdirectory(${MILO_ENGINE_PATH} milo-engine)
    if(APPLE)
        # Dear ImGui creates its Metal layer through Cocoa.
        include(FetchContent)
        FetchContent_GetProperties(imgui SOURCE_DIR _rb3_imgui_source)
        set_source_files_properties(
            "${_rb3_imgui_source}/backends/imgui_impl_wgpu.cpp"
            DIRECTORY "${MILO_ENGINE_PATH}" PROPERTIES LANGUAGE OBJCXX)
    endif()

    # -------------------------------------------------------------------------
    # rb3-frame — X1 smoke target: engine GPU device + CLEAR + headless
    # screenshot. Deliberately the SMALLEST thing that proves the engine link
    # surface works end to end (configure -> compile -> link -> run -> pixels).
    #
    # It links libmilo-engine.a and NOTHING ELSE from either tree: no
    # ENGINE_SOURCES, no NATIVE_SHIMS, no dta_link_stubs.s. That is a RESULT,
    # not a shortcut — the engine's gfx core (gfx/GpuDevice.cpp, gfx/Screenshot.cpp)
    # is decomp-agnostic and pulls no Milo symbols, so the archive satisfies
    # itself. It also means rb3-frame touches ZERO xenon rndobj members, which is
    # the whole point: the Rnd/NgRnd layout caveat above cannot contaminate this
    # baseline. The moment a target does instantiate WgpuRnd (X3), it will need
    # the shim set AND a resolution for the 13 basename collisions between
    # native/src/platform/ and the engine's src/platform/.
    # -------------------------------------------------------------------------
    add_executable(rb3-frame ${CMAKE_SOURCE_DIR}/src/main_frame.cpp)
    target_compile_options(rb3-frame PRIVATE
        ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS})
    target_compile_definitions(rb3-frame PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
    target_include_directories(rb3-frame SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
    target_include_directories(rb3-frame PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${REPO_ROOT}/src
        ${REPO_ROOT}/src/system)
    target_link_libraries(rb3-frame PRIVATE milo-engine Threads::Threads)
endif()

# =============================================================================
# X2 — rb3-milo: load a real .milo_xbox from the mounted ark as a live object
#      graph. LOAD ONLY; nothing here draws.
# =============================================================================
# X1 proved the engine links and clears a frame; it deliberately touched ZERO
# xenon rndobj members so the Rnd/NgRnd member-layout caveat
# (src/system/rndobj/Rnd.h:354-360) stayed unmeasured. X2 keeps that caveat
# intact from the other direction: it stands up the xenon OBJECT graph without
# a renderer at all.
#
# ⚠ THIS TARGET DOES NOT LINK libmilo-engine.a, AND THAT IS DELIBERATE.
# Loading a .milo needs DirLoader + the object factories, which are 100% xenon
# fork code; the engine supplies the GPU. Linking it here would (a) drag the
# 13 native/src/platform <-> engine src/platform basename collisions into a
# milestone that gains nothing from paying them, and (b) put WgpuRnd/NgRnd
# member offsets on the critical path of a result that must be interpretable
# without them. The ONE thing X2 takes from the engine tree is the header-only
# platform/NativeSettings.h (no .cpp exists; NativeSettings::Get() is inline),
# which rndobj/Cam.cpp includes under #ifdef HX_NATIVE.
#
# X3 is where the engine link and the collision table come due together.
# =============================================================================
file(GLOB ENGINE_RNDOBJ CONFIGURE_DEPENDS ${REPO_ROOT}/src/system/rndobj/*.cpp)
rb3x_drop_hidden(ENGINE_RNDOBJ)
file(GLOB ENGINE_CHAR CONFIGURE_DEPENDS ${REPO_ROOT}/src/system/char/*.cpp)
rb3x_drop_hidden(ENGINE_CHAR)
file(GLOB ENGINE_WORLD CONFIGURE_DEPENDS ${REPO_ROOT}/src/system/world/*.cpp)
rb3x_drop_hidden(ENGINE_WORLD)
# ui/ is 38/38 clang-LP64-clean as measured -- not one exclusion. It is here
# because the world/ and rndobj/ object graphs reach PanelDir, UIComponent and
# TheUI, and PanelDir is an ObjectDir SUBCLASS: stubbing it would be the exact
# desync hazard main_milo.cpp gates against, not a cosmetic gap.
file(GLOB ENGINE_UI CONFIGURE_DEPENDS ${REPO_ROOT}/src/system/ui/*.cpp)
rb3x_drop_hidden(ENGINE_UI)
set(MILO_FORK_SOURCES ${ENGINE_RNDOBJ} ${ENGINE_CHAR} ${ENGINE_WORLD} ${ENGINE_UI})

# ---- X4b STEP-0: the classes every RB3 venue root needs -------------------
# X4a measured 684 factory misses over 14 classes on a venue root and called
# them "band3", concluding that a venue needs a compiled src/band3/. THAT
# ATTRIBUTION IS WRONG, and the correction is most of the cost:
#
#   NONE of the 14 is in src/band3/. 5 are src/system/bandobj/, 7 are
#   src/system/synth/, 1 is src/system/world/ and 1 is src/system/ui/ --
#   and the last two (WorldCrowd in world/Crowd.cpp, UIColor in ui/UIColor.cpp)
#   are ALREADY COMPILED here via ENGINE_WORLD/ENGINE_UI. They were missing
#   only a line in the hand-rolled factory list, not any code at all.
#
# Measured with -fsyntax-only under this target's exact flags: 12 of the 13
# defining TUs compile with ZERO errors. The single exception is
# bandobj/BandCharacter.cpp (18 errors ~ 4 root defects, all stale
# pre-DC3 code inside its own HX_NATIVE arms -- protected-member
# access on mDraws/mLods/mStoredFile, a reference to RndMesh::
# mNativeBonesRebound that xenon's RndMesh does not have, Refs() used as a
# std::vector<ObjRef*>, and a MergeFilter::Action/SubdirAction mixup).
# Counting TUs would have said "1 of 14 blocked"; counting DEFECTS says four,
# in one file -- the same lesson X2 recorded when 13 rndobj failures turned
# out to be 6 root causes.
#
# ⛔ SO WHY ARE THEY STILL NOT COMPILED HERE? A DIFFERENT BLOCKER, AND IT IS
# THE BUILD SYSTEM, NOT THE CODE. X4b ATTEMPTED the wiring and backed it out.
# Adding the 10 clean TUs above to MILO_FORK_SOURCES produces **807 duplicate
# definition errors at link**, from exactly three colliding emitters:
#
#     EventTrigger.cpp  313    Font.cpp  244    CharIKScale.cpp  162
#
# None is a code defect. cmake/ScatterIncludes.cmake drops an `#include "*.cpp"`
# includee only when that includee is ITSELF a target source. Here two DIFFERENT
# target sources scatter-include the same NON-source file --
#     bandobj/BandCamShot.cpp -> math/Geo.cpp   <- char/CharIKScale.cpp
#     bandobj/BandCamShot.cpp -> flow/*.cpp     <- rndobj/EventTrigger.cpp
#     bandobj/BandLabel.cpp   -> char/CharClip.cpp, bandobj/BandDirector.cpp
#                                                  <- rndobj/Font.cpp
# -- so the module has no reason to drop either copy and both get emitted.
#
# The fix is a dedupe pass in ScatterIncludes.cmake: compute the transitive
# includee set per target and assign each includee to exactly ONE emitter. That
# is a change to a module all 18 targets share, so it needs its own lane with an
# A/B on every target -- the same reason X2 declined to make that module
# transitive and listed _MILO_SCATTER_TRANSITIVE_PRUNE by hand instead.
#
# ⇒ Corrected cost of "a venue root loads": ONE build-system change (scatter
# dedupe) + FOUR source defects in bandobj/BandCharacter.cpp. NOT "compile
# src/band3/", which is 260 TUs this does not need at all.

# Same platform/GFX filters the engine globs use. rndobj/ has no *_Xbox.cpp, but
# keep the filters symmetric so a future one is dropped automatically. NOTE the
# *_NG.cpp files (Rnd_NG, Env_NG, Lit_NG, Mat_NG, Fur_NG, PostProc_NG,
# DOFProc_NG, SpotlightDrawer_NG) are KEPT: NgRnd/NgEnviron/... are the
# DC3-lineage classes the assets actually name, not a platform backend.
list(FILTER MILO_FORK_SOURCES EXCLUDE REGEX "_(Xbox|Win|Wii|X360)\\.cpp$")
list(FILTER MILO_FORK_SOURCES EXCLUDE REGEX "(Dx9|DX9|Wgpu|D3D|Xenon)")
# file(GLOB) matches dotfiles; the permuter writes hidden .permuter_work_*.cpp.
list(FILTER MILO_FORK_SOURCES EXCLUDE REGEX "/\\.[^/]*\\.cpp$")

# TUs that still do not compile under clang/LP64, each with the reason and who
# owns it. Measured with -fsyntax-only under this target's exact flags AFTER the
# shared-src repairs in bf03982c (which took rndobj 73->83 / 86, char 55->59 / 60,
# world 19->22 / 24). Everything named here loses only its own object classes;
# DirLoader degrades gracefully on an unregistered class (obj/DirLoader.cpp:927
# "Can't make %s" + ReadDead skip), and main_milo.cpp REPORTS every such class
# so a gap can never pass silently as a clean load.
#
#   BeatClock    xenon's SongPos has no Phrase field, and BeatClock.cpp reads
#                AccessPhrase()/GetPhrase() unconditionally (:31, :147, :153).
#                A genuine header-shape divergence against the beatmatch
#                SongPos, NOT a native-only break -- it wants a SongPos audit,
#                not a guard, so it is left alone.
#
# ⚠ THIS LIST SHRANK FROM 8 TO 3 DURING X2, and the reason is worth recording:
# five of the eight were NOT independent failures. Console, Font and Crowd all
# died on ONE defect -- BandCharacter's TextureCompressed(int) failing to
# override an intptr_t pure virtual under LP64 (fixed in bf03982c) -- reached
# through three different scatter chains. CubeTex and CharBonesMeshes fell out
# with the band3-include-root and GemManager fixes. Counting TUs before finding
# root causes badly overstates the work: 13 rndobj failures were 6 defects.
#
#
# ★ X3: 3 -> 1. X2 predicted MeshAnim/MeshDeform would fall out cheaply once
# `7ca1ef8a` closed the Symbols*.h x POSIX collision. RE-MEASURED, and the
# prediction was HALF right: the Symbols collision is indeed gone, but it was
# never the only cause. MeshAnim still failed inside synth_xbox/Voice.cpp
# (XAUDIO2 send descriptors + CreateThread, 2 errors) and MeshDeform inside
# band3/meta_band/BandUI.cpp (InterstitialMgr::mRandomOverride, 1 error) -- all
# three sites in SCATTER-INCLUDED tails, none in the TU's own body. So the fix
# is not "the blocker went away", it is an #ifndef HX_NATIVE on the two tails
# (see the note at the top of each). X3 needs both classes because Rnd::PreInit
# registers their factories inline, and PreInit is now on the live path.
#
# Anchored on /Name.cpp$ so e.g. Font.cpp does not also drop FontBase.cpp.
set(_MILO_FORK_EXCLUDE
    BeatClock)                                   # world   (1 of 24)
                                                 # rndobj  (0 of 86)
                                                 # char    (0 of 60)
                                                 # ui      (0 of 38)
foreach(_tu ${_MILO_FORK_EXCLUDE})
    list(FILTER MILO_FORK_SOURCES EXCLUDE REGEX "/${_tu}\\.cpp$")
endforeach()

# Transitive scatter-include prune -- a gap in cmake/ScatterIncludes.cmake, not
# a compile failure.
#
# That module scans the TARGET'S OWN sources for `#include "*.cpp"` edges and
# drops any includee that is also a source. It does NOT follow edges out of a
# file that is not itself a target source. Both TUs below are reached through
# exactly such a chain --
#     rndobj/Font.cpp -> bandobj/BandDirector.cpp -> char/CharClip.cpp
#     rndobj/Font.cpp -> bandobj/BandDirector.cpp -> ... -> char/Character.cpp
# -- and bandobj/BandDirector.cpp is NOT compiled here, so the module never sees
# the second hop and leaves CharClip/Character compiling standalone as well.
# Result: ~30 duplicate definitions at link.
#
# Listing them here rather than "fixing" the module is deliberate: making the
# module transitive changes pruning for all 16 pre-existing targets, which is a
# behaviour change X2 has no way to validate. Recorded as an X3 item.
set(_MILO_SCATTER_TRANSITIVE_PRUNE CharClip Character)
foreach(_tu ${_MILO_SCATTER_TRANSITIVE_PRUNE})
    list(FILTER MILO_FORK_SOURCES EXCLUDE REGEX "/${_tu}\\.cpp$")
endforeach()

list(LENGTH MILO_FORK_SOURCES _milo_fork_count)
message(STATUS "[X2] rb3-milo fork surface: ${_milo_fork_count} rndobj/char/world/ui TUs")

# platform/NativeSettings.h is header-only (no .cpp anywhere in the engine), so
# this is an include path and NOT a link dependency -- rb3-milo needs no Dawn,
# no glfw, and builds on a machine with no dc3-decomp-deps tree. If the engine
# checkout is missing entirely, skip the target rather than break configure for
# the 15 targets that predate it (same defensive stance as the Dawn check above).
if(EXISTS "${MILO_ENGINE_PATH}/src/platform/NativeSettings.h")

# The fork+shim source set shared by rb3-milo (X2, load-only) and rb3-render
# (X3, load-and-draw). Factored out rather than copied so the two targets cannot
# drift: the ONLY differences between them are the driver TU, the engine link,
# and RB3_ENGINE_RENDER (which retires the stub bodies the engine supplies).
# ---- L4: the scatter guests that reached NO native target ------------------
# tools/scatter_audit.py reported 47 files that are neither compiled standalone
# in any target nor emitted by any scatter host any target compiles. Lane
# S5-NATIVE recorded the count (drifted 42 -> 47 over a month, unnoticed);
# docs/decomp/NATIVE_HEALTH.md explicitly left "whether they matter" unverified.
#
# They are all unlinked for ONE reason, measured per-file: the guest's only
# unconditional scatter host is itself compiled in no target. The pairings are
# retail COMDAT placement, so they are arbitrary -- synth/MidiInstrument.cpp
# hosts bandtrack/GemTrack.cpp, rnddx9/CubeTex.cpp hosts meta_band/AppLabel.cpp
# -- which means a guest's fitness for the native build has nothing whatever to
# do with its host's. Compiling each one STANDALONE is therefore the fix, and it
# is safe precisely BECAUSE the host is absent (nothing else emits these bodies).
#
# Every entry below was measured, not assumed:
#   * compiles standalone under this target's flags (clang -fsyntax-only), and
#   * its own scatter closure collides with nothing rb3-milo already emits, and
#   * the link is clean -- 0 undefined references AND 0 multiple definitions.
# None of them needed a stub of any kind. --gc-sections (already on these two
# targets) drops whatever stays unreferenced, so the shipped image does not
# grow; what is bought is that the ODR / undefined-symbol / "does it even
# compile" class is finally COVERED for 31 TUs the X360 build cannot check.
#
# Deliberately NOT here, with the reason recorded in docs/decomp/NATIVE_HEALTH.md:
# the 12 platform-only guests (rnddx9 x7 -- the DX9 renderer this build replaces
# with the Wgpu backend; synth_xbox x3; synth/Mic.cpp; gesture/LiveCameraInput.cpp
# -- Kinect NUI), and bandtrack/GemTrack.cpp (NOT actually
# unlinked -- ui/UIList.cpp already emits it behind a self-defined sentinel that
# scatter_audit.py cannot see; see tools/scatter_emitted_truth.py).
#
# W3-G closed the three that L4 left needing a source decision -- they are wired
# below, each with its decision recorded at the source site rather than only here:
#   * MainHubPanel.cpp       -- retail's `Str() != ""` really is a pointer compare
#                               and really is always true at that site; the bug is
#                               observable (ClearData() does not reset the motd), so
#                               native gets the corrected behaviour under HX_NATIVE.
#   * SongUpgradeMgr.cpp     -- needed the std::hash<Symbol> specialization this
#                               tree already carries in NextSongPanel.h and
#                               meta/FixedSizeSaveableStream.h, NOT an stlpmtx_std
#                               shim (that would compile and then be ignored).
#   * CriticalUserListener.cpp -- its flow/FlowManager.cpp scatter-include was
#                               removed (W16-TX: retail has no Flow system and the
#                               include paired no retail row). W16-TZ then
#                               removed the GemManager.cpp include too, so
#                               FlowManager is compiled directly from
#                               MILO_TARGET_COMMON_SOURCES below.
set(L4_SCATTER_WIRE
    # --- src/band3/meta_band (RB3 game layer) --------------------------------
    # AccomplishmentProgress drags net/WebSvcMgr.cpp and AccomplishmentTrainer-
    # Conditional drags AccomplishmentPlayerConditional; both are also listed
    # below and ScatterIncludes.cmake prunes their standalone compiles (it
    # prints "[scatter] ... not compiling ... standalone"). That is the dedupe
    # working, not a conflict -- verified in the configure log.
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentManager.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentPlayerConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentProgress.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentSongListConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentTrainerConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AppLabel.cpp
    # --- W3-G: the three L4 left as "needs a source decision" ----------------
    ${REPO_ROOT}/src/band3/meta_band/CriticalUserListener.cpp
    ${REPO_ROOT}/src/band3/meta_band/MainHubPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongUpgradeMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/SessionUsersProviders.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortByPlays.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/Utl.cpp
    # --- src/band3/game -----------------------------------------------------
    ${REPO_ROOT}/src/band3/game/ChordbookPanel.cpp
    ${REPO_ROOT}/src/band3/game/DirectInstrument.cpp
    ${REPO_ROOT}/src/band3/game/Game.cpp
    ${REPO_ROOT}/src/band3/game/NetGameMsgs.cpp
    # Needed <climits> for INT_MAX under libc++ (HX_NATIVE-guarded in the file).
    ${REPO_ROOT}/src/band3/game/GemPlayer.cpp
    # --- src/band3/bandtrack ------------------------------------------------
    ${REPO_ROOT}/src/band3/bandtrack/GemRepTemplate.cpp
    ${REPO_ROOT}/src/band3/bandtrack/TrackConfig.cpp
    # TrackPanel carried an #ifdef HX_NATIVE block (the note-highway depth
    # composite) that could NEVER have compiled -- it spelled the `Rnd &TheRnd`
    # reference as a pointer. Being unlinked is exactly why nobody found out.
    ${REPO_ROOT}/src/band3/bandtrack/TrackPanel.cpp
    # --- src/system/hamobj (no target compiled ANY hamobj TU before this) ----
    ${REPO_ROOT}/src/system/hamobj/DancerSequence.cpp
    ${REPO_ROOT}/src/system/hamobj/HamBattleData.cpp
    ${REPO_ROOT}/src/system/hamobj/HamLabel.cpp
    ${REPO_ROOT}/src/system/hamobj/HamNavProvider.cpp
    ${REPO_ROOT}/src/system/hamobj/HamRibbon.cpp
    # --- src/system/bandobj / meta / synth / net ----------------------------
    ${REPO_ROOT}/src/system/bandobj/BandCrowdMeter.cpp
    ${REPO_ROOT}/src/system/bandobj/BandList.cpp
    ${REPO_ROOT}/src/system/meta/ConnectionStatusPanel.cpp
    ${REPO_ROOT}/src/system/meta/Meta.cpp
    ${REPO_ROOT}/src/system/meta/MetaMusicManager.cpp
    ${REPO_ROOT}/src/system/synth/FxSendWah.cpp
    # MicNull is the NULL capture backend -- the portable half of synth/Mic.cpp,
    # which stays out as platform-only.
    ${REPO_ROOT}/src/system/synth/MicNull.cpp
    ${REPO_ROOT}/src/system/net/WebSvcMgr.cpp
)

# ---- W16-PX: the track and vocal-highway drawing path ----------------------
# The in-game note highway is two layers: the band3/bandtrack controllers
# (Track, VocalTrack, GemTrack, Gem, Lyric, GemSmasher) and the bandobj
# directories they drive (TrackPanelDir, VocalTrackDir, GemTrackDir, BandTrack,
# NoteTube, PitchArrow, the meters). Until this lane no native target linked
# either VocalTrack or a single bandobj track directory, so ui/track/gen/*.milo
# could not load (VocalTrackDir/GemTrackDir/StreakMeterDir are ObjectDir
# subclasses: no factory means a stream desync) and none of this code ran.
# rb3-render registers the directory factories (BandInit's subset, see
# milo_object_factories.cpp RegisterTrackFactories) and drives the controllers
# over the loaded directories (main_render.cpp RunBandTrackPhase).
set(BANDTRACK_DRAW_SOURCES
    ${REPO_ROOT}/src/band3/bandtrack/Track.cpp
    ${REPO_ROOT}/src/band3/bandtrack/VocalTrack.cpp
    ${REPO_ROOT}/src/band3/bandtrack/Lyric.cpp
    ${REPO_ROOT}/src/band3/bandtrack/Gem.cpp
    ${REPO_ROOT}/src/band3/bandtrack/GemSmasher.cpp
    ${REPO_ROOT}/src/system/bandobj/TrackPanelDirBase.cpp
    ${REPO_ROOT}/src/system/bandobj/TrackPanelDir.cpp
    ${REPO_ROOT}/src/system/bandobj/VocalTrackDir.cpp
    ${REPO_ROOT}/src/system/bandobj/GemTrackDir.cpp
    ${REPO_ROOT}/src/system/bandobj/GemTrackResourceManager.cpp
    ${REPO_ROOT}/src/system/bandobj/BandTrack.cpp
    ${REPO_ROOT}/src/system/bandobj/NoteTube.cpp
    ${REPO_ROOT}/src/system/bandobj/PitchArrow.cpp
    ${REPO_ROOT}/src/system/bandobj/StreakMeter.cpp
    ${REPO_ROOT}/src/system/bandobj/OverdriveMeter.cpp
    ${REPO_ROOT}/src/system/bandobj/CrowdMeterIcon.cpp
    ${REPO_ROOT}/src/system/bandobj/EndingBonus.cpp
    ${REPO_ROOT}/src/system/bandobj/BandLabel.cpp
    ${REPO_ROOT}/src/system/bandobj/BandScoreboard.cpp
    ${REPO_ROOT}/src/system/bandobj/UnisonIcon.cpp
    # Their link closure, measured from the first link with the factories
    # registered (342 undefined references): GemTrackDir derives from the
    # engine's track/TrackDir, which drags TrackWidget; the track milos carry
    # ChordShapeGenerator/FingerShape, BandStarDisplay and BandButton members.
    ${REPO_ROOT}/src/system/track/TrackDir.cpp
    ${REPO_ROOT}/src/system/track/TrackWidget.cpp
    ${REPO_ROOT}/src/system/track/TrackWidgetImp.cpp
    ${REPO_ROOT}/src/system/bandobj/ChordShapeGenerator.cpp
    ${REPO_ROOT}/src/system/bandobj/FingerShape.cpp
    ${REPO_ROOT}/src/system/bandobj/BandStarDisplay.cpp
    ${REPO_ROOT}/src/system/bandobj/BandButton.cpp
    # Real-guitar chord-shape helpers (ChordShapeGenerator, Gem) and the
    # TU that defines BandTrack::SetTambourine.
    ${REPO_ROOT}/src/system/beatmatch/RGState.cpp
    ${REPO_ROOT}/src/system/beatmatch/RGUtl.cpp
    ${REPO_ROOT}/src/band3/game/TambourineManager.cpp
)
# Same reason as X20's OutfitConfig note below: once these property tables are
# live, the default SYNC_PROP/HANDLE arms name `extern Symbol` globals that are
# declared in utl/Symbols*.h and defined nowhere. The LOCAL_STATIC arms spell
# the identical comparison with a function-local static. Native-only.
# BandCrowdMeter.cpp is linked by L4 below but first becomes live here
# (RegisterTrackFactories registers it), so it needs the same arms.
set_source_files_properties(${BANDTRACK_DRAW_SOURCES}
    ${REPO_ROOT}/src/system/bandobj/BandCrowdMeter.cpp
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")

# W16-PX: the gameplay layer a live VocalTrack controller reaches through its
# vtable (VocalPlayer/Singer/VocalPart, SongDB, the M6 scoring graph, BandUser,
# GameConfig, MetaPerformer, ProfileMgr, ...). rb3-render only: it is what
# native/src/bandtrack_phase.cpp needs to construct a real VocalTrack.
set(VOCALTRACK_GAME_SOURCES
    ${REPO_ROOT}/src/band3/game/VocalPlayer.cpp
    ${REPO_ROOT}/src/band3/game/Singer.cpp
    ${REPO_ROOT}/src/band3/game/VocalPart.cpp
    ${REPO_ROOT}/src/band3/game/VocalScoreHistory.cpp
    ${REPO_ROOT}/src/band3/game/TambourineDetector.cpp
    ${REPO_ROOT}/src/system/dsp/VibratoDetector.cpp
    ${REPO_ROOT}/src/system/synth/VoiceBeat.cpp
    ${REPO_ROOT}/src/band3/game/CommonPhraseCapturer.cpp
    ${REPO_ROOT}/src/band3/game/BandUser.cpp
    ${REPO_ROOT}/src/band3/game/GameConfig.cpp
    ${REPO_ROOT}/src/band3/game/GameMode.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandSongMetadata.cpp
    ${REPO_ROOT}/src/band3/game/Defines.cpp
    ${REPO_ROOT}/src/band3/meta_band/GameplayOptions.cpp
    ${REPO_ROOT}/src/band3/meta_band/CharData.cpp
    ${REPO_ROOT}/src/band3/tour/TourChar.cpp
    ${REPO_ROOT}/src/band3/tour/TourCharLocal.cpp
    ${REPO_ROOT}/src/band3/tour/TourSavable.cpp
    ${SONGDB_SOURCES}
    ${M6_GAME_SOURCES}
    ${M3_SOURCES}
    ${M3B_SOURCES}
)
set_source_files_properties(
    ${REPO_ROOT}/src/band3/game/BandUser.cpp
    ${REPO_ROOT}/src/band3/game/GameConfig.cpp
    ${REPO_ROOT}/src/band3/game/GameMode.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandSongMetadata.cpp
    ${REPO_ROOT}/src/band3/game/Defines.cpp
    ${REPO_ROOT}/src/band3/meta_band/GameplayOptions.cpp
    ${REPO_ROOT}/src/band3/meta_band/CharData.cpp
    ${REPO_ROOT}/src/band3/tour/TourChar.cpp
    ${REPO_ROOT}/src/band3/tour/TourCharLocal.cpp
    ${REPO_ROOT}/src/band3/tour/TourSavable.cpp
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")

# ---- W16-SH: in-scope band3/bandobj files no native target compiled ------
# (CAMPAIGN_STATE_2026-10-07 lever 5). rb3-render only, like
# VOCALTRACK_GAME_SOURCES.
set(W16SH_LINK_SOURCES
    ${REPO_ROOT}/src/band3/meta_band/CustomizePanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/UIStats.cpp
    ${REPO_ROOT}/src/system/bandobj/LayerDir.cpp
    ${REPO_ROOT}/src/band3/meta_band/MetaPerformer.cpp
    ${REPO_ROOT}/src/band3/meta_band/StoreOfferProvider.cpp
    ${REPO_ROOT}/src/band3/game/PerfectSectionTracker.cpp
    ${REPO_ROOT}/src/system/synth/EQEffect.cpp
    ${REPO_ROOT}/src/band3/meta_band/NextSongPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/MusicLibraryNetSetlists.cpp
    ${REPO_ROOT}/src/band3/meta_band/PatchPanel.cpp
    ${REPO_ROOT}/src/band3/game/TrainerGemTab.cpp
    ${REPO_ROOT}/src/system/dsp/SndAnalysis.cpp
    ${REPO_ROOT}/src/band3/meta_band/StoreMainPanel.cpp
    ${REPO_ROOT}/src/band3/game/PerfectOverdriveTracker.cpp
    ${REPO_ROOT}/src/band3/meta_band/OvershellSlot.cpp
    ${REPO_ROOT}/src/band3/meta_band/OvershellPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/Leaderboard.cpp
    ${REPO_ROOT}/src/band3/game/VocalTrainerPanel.cpp
    ${REPO_ROOT}/src/system/bandobj/MicInputArrow.cpp
    ${REPO_ROOT}/src/system/bandobj/PatchDir.cpp
    ${REPO_ROOT}/src/band3/meta_band/ProfileMgr.cpp
    ${REPO_ROOT}/src/system/synth/FlangerEffect.cpp
    ${REPO_ROOT}/src/band3/meta_band/SetlistMergePanel.cpp
    ${REPO_ROOT}/src/system/beatmatch/JoypadController.cpp
    ${REPO_ROOT}/src/system/synth/WahEffect.cpp
    ${REPO_ROOT}/src/band3/game/FocusTracker.cpp
    ${REPO_ROOT}/src/band3/game/GameMic.cpp
    ${REPO_ROOT}/src/band3/meta_band/AssetMgr.cpp
    ${REPO_ROOT}/src/band3/game/GameMicManager.cpp
    ${REPO_ROOT}/src/band3/meta_band/Accomplishment.cpp
    ${REPO_ROOT}/src/band3/game/FretHand.cpp
    ${REPO_ROOT}/src/band3/meta_band/ClosetPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/Campaign.cpp
    ${REPO_ROOT}/src/band3/meta_band/SessionMgr.cpp
    ${REPO_ROOT}/src/system/synth/DelayEffect.cpp
    ${REPO_ROOT}/src/system/bandobj/BandLeadMeter.cpp
    ${REPO_ROOT}/src/band3/game/BandUserMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/UploadErrorMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/EditSetlistPanel.cpp
    ${REPO_ROOT}/src/system/beatmatch/MasterAudio.cpp
    ${REPO_ROOT}/src/system/beatmatch/KeyboardTrackWatcherImpl.cpp
    ${REPO_ROOT}/src/band3/game/TrackerUtils.cpp
    ${REPO_ROOT}/src/band3/meta_band/CharacterCreatorPanel.cpp
    ${REPO_ROOT}/src/band3/net_band/EntityUploader.cpp
    ${REPO_ROOT}/src/band3/meta_band/FriendsProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/StoreMenuPanel.cpp
    ${REPO_ROOT}/src/system/beatmatch/Submix.cpp
    ${REPO_ROOT}/src/system/synth/DistortionEffect.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandMachine.cpp
    ${REPO_ROOT}/src/system/bandobj/MiniLeaderboardDisplay.cpp
    ${REPO_ROOT}/src/band3/meta_band/StoreInfoPanel.cpp
    ${REPO_ROOT}/src/system/beatmatch/SlotChannelMapping.cpp
    ${REPO_ROOT}/src/band3/tour/QuestManager.cpp
    ${REPO_ROOT}/src/band3/meta_band/ModifierMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/CalibrationPanel.cpp
    ${REPO_ROOT}/src/band3/game/StatCollector.cpp
    ${REPO_ROOT}/src/system/beatmatch/DrumTrackWatcherImpl.cpp
    ${REPO_ROOT}/src/band3/game/OverdriveTracker.cpp
    ${REPO_ROOT}/src/system/beatmatch/GuitarController.cpp
    ${REPO_ROOT}/src/band3/meta_band/Matchmaker.cpp
    ${REPO_ROOT}/src/system/bandobj/BandSongPref.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongRecord.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortNode.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongStatusMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/PerformanceData.cpp
    ${REPO_ROOT}/src/system/bandobj/MeterDisplay.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortByArtist.cpp
    ${REPO_ROOT}/src/band3/meta_band/TokenRedemptionPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/CharProvider.cpp
    ${REPO_ROOT}/src/system/bandobj/ReviewDisplay.cpp
    ${REPO_ROOT}/src/band3/meta_band/StoreSongSortNode.cpp
    ${REPO_ROOT}/src/system/beatmatch/BeatMaster.cpp
    ${REPO_ROOT}/src/band3/net_band/DataResults.cpp
    ${REPO_ROOT}/src/band3/meta_band/ViewSetting.cpp
    ${REPO_ROOT}/src/band3/game/GamePanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/MusicLibrary.cpp
    ${REPO_ROOT}/src/system/dsp/PitchDetector.cpp
    ${REPO_ROOT}/src/band3/meta_band/SaveLoadManager.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSort.cpp
    ${REPO_ROOT}/src/band3/game/TrainerPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/InterstitialMgr.cpp
    ${REPO_ROOT}/src/band3/tour/Tour.cpp
)
# Their link closure: TUs outside the 96 that the linked files need.
set(W16SH_DEP_SOURCES
    ${REPO_ROOT}/src/band3/meta_band/BandProfile.cpp
    ${REPO_ROOT}/src/system/meta/Profile.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandMachineMgr.cpp
    ${REPO_ROOT}/src/system/synth/Faders.cpp
    ${REPO_ROOT}/src/band3/tour/TourBand.cpp
    ${REPO_ROOT}/src/band3/meta_band/SavedSetlist.cpp
    ${REPO_ROOT}/src/system/net/JsonUtils.cpp
    ${REPO_ROOT}/src/network/net/NetMessage.cpp
    ${REPO_ROOT}/src/system/synth/MicClientMapper.cpp
    ${REPO_ROOT}/src/system/net/json-c/arraylist.c
    ${REPO_ROOT}/src/system/net/json-c/debug.c
    ${REPO_ROOT}/src/system/net/json-c/json_object.c
    ${REPO_ROOT}/src/system/net/json-c/json_tokener.c
    ${REPO_ROOT}/src/system/net/json-c/linkhash.c
    ${REPO_ROOT}/src/system/net/json-c/printbuf.c
    ${REPO_ROOT}/src/system/synth/Common_Xbox.cpp
    ${REPO_ROOT}/src/system/dsp/IIRFilter.cpp
)
set_source_files_properties(${W16SH_LINK_SOURCES} ${W16SH_DEP_SOURCES}
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")
# ViewSetting and MusicLibrary call UILabel::SetDisplayText, which UILabel.h
# declares protected. Retail's cl accepted it (both TUs build in the X360
# match build unchanged); clang does not. Relaxing access checking in these two
# TUs changes no codegen, and editing UILabel.h would touch every UI TU.
set_source_files_properties(
    ${REPO_ROOT}/src/band3/meta_band/ViewSetting.cpp
    ${REPO_ROOT}/src/band3/meta_band/MusicLibrary.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-access-control")

# ---- W16-TJ: what the three W16-TJ gates reach ------------------------------
# native/src/w16tj_phase.cpp constructs a CustomizePanel and a GemManager.
# Until then both were compiled into rb3-render and dropped by --gc-sections,
# so their link closure had never been resolved. These are the real TUs that
# closure names (measured from the first link: 81 undefined references).
# rb3-render only.
set(W16TJ_LINK_SOURCES
    ${REPO_ROOT}/src/band3/bandtrack/GraphicsUtl.cpp
    ${REPO_ROOT}/src/band3/meta_band/ClosetMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/AssetTypes.cpp
    ${REPO_ROOT}/src/band3/meta_band/Asset.cpp
    ${REPO_ROOT}/src/band3/meta_band/AssetProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/NewAssetProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/CurrentOutfitProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/MakeupProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/InstrumentFinishProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/ProfileAssets.cpp
    ${REPO_ROOT}/src/band3/meta_band/CharCache.cpp
    ${REPO_ROOT}/src/band3/meta_band/UIEventMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/MetaPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/PrefabMgr.cpp
    ${REPO_ROOT}/src/system/meta/SongMetadata.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandSongMgr.cpp
    ${REPO_ROOT}/src/band3/game/GemTrainerPanel.cpp
    # Second round: BandSongMgr's base and its cache/licence members, the UI
    # event queue ClosetMgr and UIEventMgr post to, and the asset store.
    ${REPO_ROOT}/src/system/meta/SongMgr.cpp
    ${REPO_ROOT}/src/system/meta/DataArraySongInfo.cpp
    ${REPO_ROOT}/src/system/meta/Jukebox.cpp
    ${REPO_ROOT}/src/band3/meta_band/LicenseMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/UIEvent.cpp
    ${REPO_ROOT}/src/band3/meta_band/Award.cpp
    ${REPO_ROOT}/src/band3/meta_band/AssetStore.cpp
    ${REPO_ROOT}/src/band3/meta_band/NetSync.cpp
    # StorePurchaseable, the base of the (stubbed) AssetOffer.
    ${REPO_ROOT}/src/system/meta/StoreOffer.cpp
)
set_source_files_properties(${W16TJ_LINK_SOURCES}
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")
# ui/UIList.cpp scatter-includes bandtrack/GemTrack.cpp, whose handler table
# becomes live once w16tj_phase.cpp gives a BandUser a real GemTrack. Its
# default HANDLE arms name the undefined utl/Symbols*.h globals; the
# LOCAL_STATIC arms are the same comparisons with function-local statics.
set_source_files_properties(${REPO_ROOT}/src/system/ui/UIList.cpp
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")
# The VocalPlayer the UpdateScrolling gates construct. Its vtable makes the
# whole player live (Poll, Handle, the Player/Performer/Band handler tables),
# which until now only the headless vocal targets linked, against their own
# symbol TUs. The real TUs for what it names; the scoring TUs' handler tables
# get the LOCAL_STATIC arms (identical comparisons, function-local statics),
# which every target linking them accepts.
set(W16TJ_VOCAL_SOURCES
    ${REPO_ROOT}/src/system/synth/FxSendSynapse.cpp
    ${REPO_ROOT}/src/system/synth/FxSendDelay.cpp
    ${REPO_ROOT}/src/system/synth/SlipTrack.cpp
)
set_source_files_properties(${W16TJ_VOCAL_SOURCES}
    ${REPO_ROOT}/src/band3/game/VocalPlayer.cpp
    ${REPO_ROOT}/src/band3/game/Player.cpp
    ${REPO_ROOT}/src/band3/game/Performer.cpp
    ${REPO_ROOT}/src/band3/game/Band.cpp
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")

# ---- W16-TM: the VIA-DC3 files no native target compiled ------------------
# CAMPAIGN_STATE_2026-10-07b lever 4: 27 VIA-DC3 files (16,408 B of gap) that
# native did not compile. StoreOffer.cpp was linked by W16-TJ in the meantime;
# meta/StoreEnumeration.cpp (XboxEnumeration: XMarketplace* / XEnumerate /
# XOverlapped) is the Xbox Live Marketplace backend and native replaces it by
# rule. The rest are below. rb3-render only. Dispositions, gates and the link
# rounds: docs/decomp/W16TM_VIA_DC3_NATIVE_LINK_2026-10-07.md.
set(W16TM_LINK_SOURCES
    # --- synth: the stream / codec / instrument stack -----------------------
    ${REPO_ROOT}/src/system/synth/StandardStream.cpp
    ${REPO_ROOT}/src/system/synth/VorbisReader.cpp
    ${REPO_ROOT}/src/system/synth/OggMap.cpp
    ${REPO_ROOT}/src/system/synth/StreamReceiver.cpp
    ${REPO_ROOT}/src/system/synth/StreamNull.cpp
    ${REPO_ROOT}/src/system/synth/ByteGrinder.cpp
    ${REPO_ROOT}/src/system/synth/MetaMusic.cpp
    ${REPO_ROOT}/src/system/synth/CompressionEffect.cpp
    ${REPO_ROOT}/src/system/synth/Emitter.cpp
    ${REPO_ROOT}/src/system/synth/MidiSynth.cpp
    ${REPO_ROOT}/src/system/synth/MidiInstrument.cpp
    ${REPO_ROOT}/src/system/synth/SampleInst.cpp
    ${REPO_ROOT}/src/system/synth/FxSendPitchShift.cpp
    ${REPO_ROOT}/src/system/synth/Utl.cpp
    ${REPO_ROOT}/src/system/synth/tomcrypt/aes.c
    ${REPO_ROOT}/src/system/synth/tomcrypt/ctr.c
    # --- flow ---------------------------------------------------------------
    ${REPO_ROOT}/src/system/flow/FlowIf.cpp
    ${REPO_ROOT}/src/system/flow/FlowSwitchCase.cpp
    ${REPO_ROOT}/src/system/flow/FlowValueCase.cpp
    ${REPO_ROOT}/src/system/flow/FlowOnStop.cpp
    # --- meta / movie -------------------------------------------------------
    ${REPO_ROOT}/src/system/meta/StorePanel.cpp
    ${REPO_ROOT}/src/system/meta/HAQManager.cpp
    ${REPO_ROOT}/src/system/meta/Achievements.cpp
    ${REPO_ROOT}/src/system/meta/DeJitterPanel.cpp
    ${REPO_ROOT}/src/system/movie/Movie.cpp
)
# What the 25 need that no target compiled either (measured from the link).
set(W16TM_DEP_SOURCES
    ${REPO_ROOT}/src/system/synth/tomcrypt/crypt.c
    # The gates construct a null Synth and FlowIf/FlowNode, whose vtables make
    # the synth object layer and the flow helpers live (measured: 55 undefined
    # symbols on the first link with the phase).
    ${REPO_ROOT}/src/system/synth/Stream.cpp
    ${REPO_ROOT}/src/system/synth/ADSR.cpp
    ${REPO_ROOT}/src/system/synth/SynthSample.cpp
    ${REPO_ROOT}/src/system/synth/SampleZone.cpp
    ${REPO_ROOT}/src/system/synth/SfxMap.cpp
    ${REPO_ROOT}/src/system/synth/MoggClip.cpp
    ${REPO_ROOT}/src/system/synth/MoggClipMap.cpp
    ${REPO_ROOT}/src/system/synth/MidiInstrumentMgr.cpp
    ${REPO_ROOT}/src/system/synth/MidiChannel.cpp
    ${REPO_ROOT}/src/system/synth/StreamReceiverFile.cpp
    ${REPO_ROOT}/src/system/synth/FxSendReverb.cpp
    ${REPO_ROOT}/src/system/synth/FxSendMeterEffect.cpp
    ${REPO_ROOT}/src/system/synth/FxSendFlanger.cpp
    ${REPO_ROOT}/src/system/synth/FxSendEQ.cpp
    ${REPO_ROOT}/src/system/synth/FxSendDistortion.cpp
    ${REPO_ROOT}/src/system/synth/FxSendCompress.cpp
    ${REPO_ROOT}/src/system/synth/FxSendChorus.cpp
    ${REPO_ROOT}/src/system/flow/DrivenPropertyEntry.cpp
    ${REPO_ROOT}/src/system/flow/DrivenPropertyMathOps.cpp
    ${REPO_ROOT}/src/system/flow/FlowPtr.cpp
    ${REPO_ROOT}/src/system/flow/FlowLabel.cpp
    ${REPO_ROOT}/src/system/flow/PropertyEventListener.cpp
    # The in-tree libogg/libvorbis retail ships (the same 18 C TUs objects.json
    # lists). VorbisReader compiles against these headers, so linking a system
    # libvorbis would pair them with another version's struct layouts.
    # OggMalloc/OggFree come from native_link_glue.cpp under HX_NATIVE.
    ${REPO_ROOT}/src/system/oggvorbis/bitrate.c
    ${REPO_ROOT}/src/system/oggvorbis/bitwise.c
    ${REPO_ROOT}/src/system/oggvorbis/block.c
    ${REPO_ROOT}/src/system/oggvorbis/codebook.c
    ${REPO_ROOT}/src/system/oggvorbis/envelope.c
    ${REPO_ROOT}/src/system/oggvorbis/floor0.c
    ${REPO_ROOT}/src/system/oggvorbis/floor1.c
    ${REPO_ROOT}/src/system/oggvorbis/framing.c
    ${REPO_ROOT}/src/system/oggvorbis/info.c
    ${REPO_ROOT}/src/system/oggvorbis/lsp.c
    ${REPO_ROOT}/src/system/oggvorbis/mapping0.c
    ${REPO_ROOT}/src/system/oggvorbis/mdct.c
    ${REPO_ROOT}/src/system/oggvorbis/psy.c
    ${REPO_ROOT}/src/system/oggvorbis/res0.c
    ${REPO_ROOT}/src/system/oggvorbis/sharedbook.c
    ${REPO_ROOT}/src/system/oggvorbis/smallft.c
    ${REPO_ROOT}/src/system/oggvorbis/synthesis.c
    ${REPO_ROOT}/src/system/oggvorbis/window.c
    # Not a retail TU (retail has no vorbis_lpc_* symbol). The in-tree block.c
    # carries libvorbis's encoder path, which calls vorbis_lpc_from_data; native
    # never encodes, but the reference has to resolve.
    ${REPO_ROOT}/src/system/oggvorbis/lpc.c
    # Not in objects.json either: the _floor_P/_residue_P/_mapping_P dispatch
    # tables mapping0.c decodes through. Retail has them; no unit lists this TU.
    ${REPO_ROOT}/src/system/oggvorbis/registry.c
)
set_source_files_properties(${W16TM_LINK_SOURCES} ${W16TM_DEP_SOURCES}
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")
# The codec's own <ogg.h>/<os_types.h> includes. Scoped to its 18 TUs: on any
# wider include path its os.h and info.c names would shadow the engine's.
set(W16TM_OGGVORBIS_SOURCES ${W16TM_DEP_SOURCES})
list(FILTER W16TM_OGGVORBIS_SOURCES INCLUDE REGEX "/oggvorbis/")
set_source_files_properties(${W16TM_OGGVORBIS_SOURCES}
    PROPERTIES INCLUDE_DIRECTORIES "${REPO_ROOT}/src/system/oggvorbis")

# ---- W16-TR: what a live StorePanel needs ---------------------------------
# w16tr_phase.cpp constructs a StorePanel, so its vtable is live. Its bodies
# reach StreamPlayer (StorePreviewMgr's song previews) and FirstSortChar
# (StoreOffer::FirstChar), both portable. The Marketplace backend it also
# reaches (XboxEnumeration, XboxPurchaser) is replaced by rule and stubbed in
# w16tr_link_stubs.cpp. docs/decomp/W16TR_DISCARDED_CALLERS_2026-10-07.md.
set(W16TR_DEP_SOURCES
    ${REPO_ROOT}/src/system/meta/StreamPlayer.cpp
    ${REPO_ROOT}/src/system/meta/Sorting.cpp
)
set_source_files_properties(${W16TR_DEP_SOURCES}
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")

set(MILO_TARGET_COMMON_SOURCES
    ${CMAKE_SOURCE_DIR}/src/milo_object_factories.cpp
    ${ENGINE_SOURCES}
    ${MILO_FORK_SOURCES}
    # char/CharCollide.cpp unconditionally scatter-includes midi/MidiParserMgr.cpp,
    # which pulls the whole MidiParser/MidiReader/MidiReceiver surface. These are
    # the exact six TUs rb3-midi already links (M2_SOURCES), so this is reusing a
    # proven set rather than stubbing a live parser -- and CharClip's midi-driven
    # bone channels are real content, not a detour.
    ${M2_SOURCES}
    # Two synth leaves, and only two. char/Waypoint.cpp scatter-includes
    # synth/Sequence.cpp (so `typeinfo for Sequence` needs its SynthPollable
    # base) and char/CharMeshHide.cpp instantiates ObjRefConcrete<FxSend>, whose
    # dynamic_cast needs `typeinfo for FxSend`. Both TUs are clang-clean, so
    # compiling them is strictly better than hand-forging two type_info objects
    # -- and it does NOT open synth/ generally (no tomcrypt, no audio device).
    ${REPO_ROOT}/src/system/synth/Pollable.cpp
    ${REPO_ROOT}/src/system/synth/FxSend.cpp
    # W16-TZ: the Flow system. Retail has none (W16-TU), so the X360 build no
    # longer scatter-includes it into GemManager, BandDirector, Morph,
    # EventTrigger and UI. Those includes were also how every native target
    # got these bodies (UISlider's ObjDirItr<Flow> needs `typeinfo for Flow`,
    # and the W16-TM flow gates need FlowNode/FlowManager), so they are
    # compiled here directly.
    ${REPO_ROOT}/src/system/flow/Flow.cpp
    ${REPO_ROOT}/src/system/flow/FlowNode.cpp
    ${REPO_ROOT}/src/system/flow/FlowManager.cpp
    ${REPO_ROOT}/src/system/flow/FlowQueueable.cpp
    ${REPO_ROOT}/src/system/flow/FlowTrigger.cpp
    # ---- X7: the band-slot placement TU ---------------------------------
    # X6 ported bandobj/BandConfiguration.cpp and wired it into objects.json
    # (the X360 objdiff build) but NOT into this list, so the native driver
    # still answered "Can't make BandConfiguration" and the venue's four
    # band-slot transforms were still never read. Adding it here is what
    # actually closes that.
    #
    # It is a clean STANDALONE add and is NOT gated on the ScatterIncludes
    # dedupe: measured with `grep -rn 'include "bandobj/BandConfiguration.cpp"'
    # src/` (no includer) and by reading the TU (it scatter-includes nothing).
    # It therefore participates in ZERO scatter edges in either direction and
    # cannot collide. The 807-duplicate figure in the X4b note above is the
    # cost of adding all TEN bandobj TUs at once; it is not the cost of this
    # one, and re-deriving that per-TU is what let this land without the
    # dedupe lane.
    ${REPO_ROOT}/src/system/bandobj/BandConfiguration.cpp
    # ---- X7: the band MEMBERS ------------------------------------------
    ${REPO_ROOT}/src/system/bandobj/BandCharacter.cpp
    ${REPO_ROOT}/src/system/bandobj/BandCharDesc.cpp
    # W16-IF: the real CharKeyHandMidi TU (keyboard-hand MIDI driver) replaces
    # x7_band_stubs.cpp's empty virtuals.
    ${REPO_ROOT}/src/system/bandobj/CharKeyHandMidi.cpp
    # BandCharacter's own dependency layer, measured from the link, not guessed:
    # OutfitConfig (outfit recompose / texture patching), BandHeadShaper (face
    # visemes), BandPatchMesh + BandRetargetVignette (leaf drawables), and
    # meta/FixedSizeSaveable (BandCharDesc's serialization base).
    ${REPO_ROOT}/src/system/bandobj/BandHeadShaper.cpp
    ${REPO_ROOT}/src/system/bandobj/OutfitConfig.cpp
    ${REPO_ROOT}/src/system/bandobj/BandPatchMesh.cpp
    ${REPO_ROOT}/src/system/bandobj/BandRetargetVignette.cpp
    ${REPO_ROOT}/src/system/bandobj/BandFaceDeform.cpp
    ${REPO_ROOT}/src/system/bandobj/BandIKEffector.cpp
    ${REPO_ROOT}/src/system/meta/FixedSizeSaveable.cpp
    ${REPO_ROOT}/src/system/meta/FixedSizeSaveableStream.cpp
    ${DTA_LEXER}
    ${NATIVE_SHIMS}
    ${CMAKE_SOURCE_DIR}/src/milo_link_stubs.cpp
    # X20: the residual link surface that registering OutfitConfig makes live --
    # nine faithful BandPatchMesh members the 191-line partial port omitted,
    # gRB3OutfitComposeActive, and two COUNTED stubs. Native-only. See the file.
    ${CMAKE_SOURCE_DIR}/src/x20_bandpatchmesh_link.cpp
    # X7: band-member undecomp stubs. NOT in NATIVE_SHIMS -- see the file header;
    # putting them there broke 8 of 18 targets that compile no char/ or bandobj.
    ${CMAKE_SOURCE_DIR}/src/x7_band_stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s
    ${L4_SCATTER_WIRE}
    ${BANDTRACK_DRAW_SOURCES}
)

rb3_add_executable(rb3-milo
    ${CMAKE_SOURCE_DIR}/src/main_milo.cpp
    # A8: the ~ObjectDir cascade notifies owner-control holders (unit gates).
    ${CMAKE_SOURCE_DIR}/src/cascade_notify_phase.cpp
    # A8: an async ~ObjectDir leaves refs alone until each object dies.
    ${CMAKE_SOURCE_DIR}/src/async_unload_phase.cpp
    # A9: a proxy RndDir's Enter chains its owner through MsgSource.
    ${CMAKE_SOURCE_DIR}/src/proxy_chain_phase.cpp
    # CharClip transitions ref-count their clips (deleting one cannot dangle).
    ${CMAKE_SOURCE_DIR}/src/charclip_refs_phase.cpp
    # A LightPreset holds the objects its four lists name by reference.
    ${CMAKE_SOURCE_DIR}/src/lightpreset_refs_phase.cpp
    # A11: Rnd::Mode is RB3 retail's numbering; SelectConfig keys off it.
    ${CMAKE_SOURCE_DIR}/src/rnd_mode_phase.cpp
    # A13: Spotlight::Generate is retail's body (no edit-mode regen).
    ${CMAKE_SOURCE_DIR}/src/spotlight_generate_phase.cpp
    # A15: RndText::UpdateLineColor is retail's body (startIdx*4, no early-out).
    ${CMAKE_SOURCE_DIR}/src/text_line_color_phase.cpp
    # A18: RndFont::Replace is retail's body plus the native MsgSinks forward.
    ${CMAKE_SOURCE_DIR}/src/font_replace_phase.cpp
    # A ScriptTask ends when an object it watches dies (Task.cpp, retail 0x82749968).
    ${CMAKE_SOURCE_DIR}/src/script_task_watch_phase.cpp
    # strnode: DTA script ops on string nodes and native-width union reads.
    ${CMAKE_SOURCE_DIR}/src/string_node_phase.cpp
    # lp64: retail CRT and LP64 behaviour (snprintf, strtok, rand, atoi, sort, thread ids).
    ${CMAKE_SOURCE_DIR}/src/lp64_crt_phase.cpp
    ${MILO_TARGET_COMMON_SOURCES}
    # W16-RW: Rnd::TestPoint asks the engine's point-test seam for an occlusion
    # tester (rndobj/Rnd.cpp, HX_NATIVE). rb3-render gets the seam's storage
    # from libmilo-engine.a; rb3-milo links no engine, so it compiles the one
    # dependency-free TU (it includes only its own header) and, registering no
    # tester, keeps TestPoint's "visible, unoccluded" fallback.
    ${MILO_ENGINE_PATH}/src/platform/PointTestHook.cpp
    # Text.cpp marks each glyph page it creates (HX_NATIVE; rb3-app has no render
    # hook, so it says SetGameMarksTextGlyphMeshes). The marks' table is the
    # engine's dependency-free TextGlyphMarks.cpp; rb3-milo compiles it alone, as
    # it does PointTestHook.cpp above.
    ${MILO_ENGINE_PATH}/src/platform/TextGlyphMarks.cpp
)
set(MILO_TARGETS rb3-milo)

# =============================================================================
# X3 — rb3-render: the same object graph, DRAWN, through the engine's dc3
#      WebGPU backend, headless, to a PNG.
# =============================================================================
# rb3-milo's charter was "load, and prove the load without a renderer". X3 keeps
# every one of its gates and adds the renderer on top: SAME fork surface, SAME
# shims, SAME factories, SAME archive. The delta is exactly three things --
# main_render.cpp, `milo-engine` on the link line, and RB3_ENGINE_RENDER.
#
# ⚠ THIS IS THE FIRST TARGET IN THE TREE THAT INSTANTIATES WgpuRnd, i.e. the
# first one on which src/system/rndobj/Rnd.h:354-360's member-layout caveat can
# actually bite. It cannot bite as an ABI problem -- the engine is compiled with
# MILO_ENGINE_DECOMP_INCLUDE_DIRS pointing at xenon's OWN headers, so both sides
# see one rndobj/Rnd.h and offsets agree by construction. The live risk is
# SEMANTIC: the dc3 backend reading a xenon member that exists at the right
# offset and means something else. main_render.cpp --dump-rnd prints every
# Rnd/NgRnd member the backend actually reads, so that class of bug is
# measurable rather than inferred.
# W16-TS: real TUs the phase's BandDirector reaches (TheCrowdAudio, SetBank).
set(W16TS_LINK_SOURCES
    ${REPO_ROOT}/src/system/bandobj/CrowdAudio.cpp
    # RemoteBandUser's ctor news a TourCharRemote (UIStats::MaybePublish fixture).
    ${REPO_ROOT}/src/band3/tour/TourCharRemote.cpp
    # SaveLoadManager::SetState's edge: StandIn::SaveSize (BandProfile::SaveSize)
    # and the two memcard actions it news (the memcard layer itself is stubbed loudly in
    # w16ts_link_support.cpp).
    ${REPO_ROOT}/src/band3/meta_band/StandIn.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandMemcardAction.cpp
    ${REPO_ROOT}/src/system/meta/MemcardAction.cpp
)
set_source_files_properties(${W16TS_LINK_SOURCES}
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")

# W16-UF: real TUs the phase's fixtures reach (JoypadController's base, the
# store banner panel's bases).
set(W16UF_LINK_SOURCES
    ${REPO_ROOT}/src/system/beatmatch/BeatMatchController.cpp
    ${REPO_ROOT}/src/system/meta/StoreArtLoaderPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandStorePanel.cpp
    # AppLabel's Handle reaches StoreMenuPanel::GetCrumbText, which calls this.
    ${REPO_ROOT}/src/band3/meta_band/StoreMenuProvider.cpp
    # ... and MetaPerformer, whose typeinfo names its Synchronizable base.
    ${REPO_ROOT}/src/network/net/Synchronize.cpp
)
set_source_files_properties(${W16UF_LINK_SOURCES}
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")
# The phase registers the AppLabel, BandCamShot and BandFaceDeform factories (as
# retail's meta init and BandInit do), which makes AppLabel::Handle, BandCamShot's
# property table (emitted by BandCharDesc.cpp) and BandFaceDeform's live. Their default arms name `extern
# Symbol` globals defined nowhere natively; the LOCAL_STATIC arms are the same
# comparisons with function-local statics.
set_source_files_properties(
    ${REPO_ROOT}/src/band3/meta_band/AppLabel.cpp
    ${REPO_ROOT}/src/system/bandobj/BandCharDesc.cpp
    ${REPO_ROOT}/src/system/bandobj/BandFaceDeform.cpp
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")

if(RB3X_BUILD_ENGINE)
    rb3_add_executable(rb3-render
        ${CMAKE_SOURCE_DIR}/src/main_render.cpp
        # A18: Rnd::DrawPreClear selects retail's list (fn_824158B8).
        ${CMAKE_SOURCE_DIR}/src/preclear_select_phase.cpp
        # The engine's two CONSUMER SEAMS (ShouldSkipMesh, DebugPanel::*) —
        # header-declared, deliberately undefined in libmilo-engine.a. See the
        # file for why RB3's answers differ from DC3's.
        ${CMAKE_SOURCE_DIR}/src/rb3_render_glue.cpp
        # W16-PX: drives the track/vocal highway over the loaded ui/track milos.
        ${CMAKE_SOURCE_DIR}/src/bandtrack_phase.cpp
        ${CMAKE_SOURCE_DIR}/src/bandtrack_link_stubs.cpp
        ${CMAKE_SOURCE_DIR}/src/w16sh_link_support.cpp
        # W16-SH: gates over the dsp/synth/meta code linked above.
        ${CMAKE_SOURCE_DIR}/src/w16sh_phase.cpp
        # W16-TF: gates over engine math/utl rows no native target entered.
        ${CMAKE_SOURCE_DIR}/src/w16tf_phase.cpp
        # W16-TJ: VocalTrack::UpdateScrolling, GemManager::SetupGems and
        # CustomizePanel::Handle over a real parsed song and a populated panel.
        ${CMAKE_SOURCE_DIR}/src/w16tj_phase.cpp
        # W16-TM: crypto, mogg decode, compressor, synth/Utl and FlowIf gates
        # over the VIA-DC3 files linked below (W16TM_LINK_SOURCES).
        ${CMAKE_SOURCE_DIR}/src/w16tm_phase.cpp
        # W16-TR: callers for MetaMusic, DeJitterPanel, StorePanel and
        # MidiSynth, which W16-TM linked but --gc-sections discarded.
        ${CMAKE_SOURCE_DIR}/src/w16tr_phase.cpp
        ${CMAKE_SOURCE_DIR}/src/w16tr_link_stubs.cpp
        # W16-TS: in-scope rows linked but never entered (HasPart, song
        # filters, ModifierMgr, BandDirector::OnFileLoaded, UIStats,
        # SaveLoadManager::SetState) over shipped data.
        ${CMAKE_SOURCE_DIR}/src/w16ts_phase.cpp
        ${CMAKE_SOURCE_DIR}/src/w16ts_link_support.cpp
        # W16-TW: Locale::Init, FileMakePath and DirLoader::SaveObjects (and
        # the rows below) over shipped data.
        ${CMAKE_SOURCE_DIR}/src/w16tw_phase.cpp
        # W16-TY: VIA-DC3 engine rows linked but never entered (mesh utilities,
        # RndScaleObject, Spotlight/LightPreset/CamShot, CharBones, IK, AO).
        ${CMAKE_SOURCE_DIR}/src/w16ty_phase.cpp
        # W16-UB: X360 literal sizes/offsets fixed for LP64 (velocity buffer
        # clear, MemHeap's FreeBlock word count, LoadDtz/LoadBmp/CDReadExternal,
        # MemTrack's name stacks), checked on synthetic inputs.
        ${CMAKE_SOURCE_DIR}/src/w16ub_phase.cpp
        # W16-UF: the rest of lever 2's unentered in-scope rows (keyhand
        # fingering, IsCymbal, JoypadClient repeats, camshot targets, store
        # panel, song data, crowd meter, heap, boot config) on shipped data.
        ${CMAKE_SOURCE_DIR}/src/w16uf_phase.cpp
        # W16-UJ: every shipped venue milo loads and unloads cleanly; float
        # Min/Max/Clamp follow retail's fsel on NaN.
        ${CMAKE_SOURCE_DIR}/src/w16uj_phase.cpp
        ${W16TS_LINK_SOURCES}
        ${W16UF_LINK_SOURCES}
        ${VOCALTRACK_GAME_SOURCES}
        ${W16SH_LINK_SOURCES}
        ${W16SH_DEP_SOURCES}
        ${W16TJ_LINK_SOURCES}
        ${W16TJ_VOCAL_SOURCES}
        ${W16TM_LINK_SOURCES}
        ${W16TM_DEP_SOURCES}
        ${W16TR_DEP_SOURCES}
        ${MILO_TARGET_COMMON_SOURCES}
    )
    list(APPEND MILO_TARGETS rb3-render)

    # RB3_ENGINE_RENDER retires the milo_link_stubs.cpp bodies that
    # libmilo-engine.a defines for real (TheNgRnd/TheShaderMgr, the RndTex GPU
    # residency four, RndMesh::DrawShowing/OnSync + CleanupGpuMesh,
    # DrawParticlesBillboard, the two draw-order flushes, TheUI). It does NOT
    # retire TheRenderState / RndRenderState::Set* -- see the exclude-list note
    # above for why the engine does not supply those.
    target_compile_definitions(rb3-render PRIVATE RB3_ENGINE_RENDER=1)
    target_link_libraries(rb3-render PRIVATE milo-engine)
    # W16-TW: the SaveObjects gate inflates shipped milos itself (zlib), so its
    # reference does not go through DirLoader or ChunkStream.
    target_link_libraries(rb3-render PRIVATE ZLIB::ZLIB)
endif()

# W16-TS: the phase reads members of the objects it drives (BandDirector's
# cached finds, UIStats' last-published state, SaveLoadManager's state). Access
# checking is relaxed for that one driver file only; no decomp TU changes.
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/w16ts_phase.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-access-control")
# W16-TW: same rule for its driver (Locale's tables, the objects it drives).
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/w16tw_phase.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-access-control")
# W16-TY: same rule for its driver file (it reads Spotlight, LightPreset,
# CamShot, CharIKHand and RndAmbientOcclusion members directly).
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/w16ty_phase.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-access-control")
# W16-UB: same rule (MemHeap's free chain, RndVelocityBuffer, MemTracker).
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/w16ub_phase.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-access-control")
# W16-UF: same rule for its driver file.
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/w16uf_phase.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-access-control")
# W16-UJ: same rule (it reads LightPreset::mKeyframes).
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/w16uj_phase.cpp
    PROPERTIES COMPILE_OPTIONS "-fno-access-control")

# ---- X20: OutfitConfig's property table needs the LOCAL_STATIC Symbol arm ----
# ObjMacros.h's SYNC_PROP family has two spellings, selected by
# RB3_SYNCPROP_LOCAL_STATIC (ObjMacros.h:372/529). The default (`#else`) arm
# compares `sym == primary_color`, i.e. against a NAMESPACE-SCOPE
# `extern Symbol` global. Those globals are DECLARED ~7083 times across
# src/system/utl/Symbols{,2,3,4}.h and DEFINED NOWHERE IN THE TREE -- the X360
# match build never links, so nothing there can notice.
#
# Natively they are undefined references that survive only because
# --gc-sections drops the referencing section. The moment a TU's property table
# becomes LIVE (here: registering OutfitConfig makes its vtable, hence its
# virtual SyncProperty, reachable) they all come due at once. MEASURED for
# OutfitConfig.cpp: 36 of the 48 undefined symbols were exactly these.
#
# The LOCAL_STATIC arm spells the same comparison as a function-local
# `static Symbol _ps("primary_color")`, which is semantically identical and
# self-contained. Native-only: this is a compile definition in native/, so the
# X360 build's codegen is untouched BY CONSTRUCTION.
#
# Scoped to the one TU this lane needed. Every other TU carrying a property
# table is one GC decision away from the same failure -- see
# docs/plans/x20-textures-2026-08-03.md for why that was not widened here.
set_source_files_properties(
    ${REPO_ROOT}/src/system/bandobj/OutfitConfig.cpp
    PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")
# symempty (2026-11-22): rb3-milo links these three TUs without the intern step
# rb3-render and rb3-app have, so their HANDLE/SYNC_PROP arms compared against
# the empty `Symbol` globals milo_link_stubs.cpp default-constructs (measured
# under gdb; docs/decomp/NATIVE_EMPTY_SYMBOLS_MEASURED_2026-11-22.md). Each gets
# exactly the extra_cflags X360 gives it in config/45410914/objects.json, which
# is the retail form: a function-local static built with the name. APPEND, so
# no other property on these files is replaced. Native-only.
set_property(SOURCE ${REPO_ROOT}/src/system/bandobj/BandCharacter.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS RB3_HANDLE_LOCAL_STATIC RB3_SYNCPROP_LOCAL_STATIC)
set_property(SOURCE ${REPO_ROOT}/src/system/bandobj/BandConfiguration.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS RB3_HANDLE_LOCAL_STATIC)
set_property(SOURCE ${REPO_ROOT}/src/system/world/EventAnim.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS RB3_SYNCPROP_LOCAL_STATIC)

# ---- rb3-app: the real App boot (lane A0, 2026-11-22) -------------------------
# src/Main.cpp + src/App.cpp, the band3/system TUs the boot can reach, and the
# engine. It LINKS; it is not yet driven (A1 writes main_app.cpp). Sources are
# every TU that compiles natively and that retail's boot can reach, so
# --gc-sections decides reachability from main(). What is deliberately NOT here:
#   * the Xbox store TUs (StoreEnumeration/StorePurchaser): replaced by rule,
#     W16-TR's aborting stubs in w16tr_link_stubs.cpp stand in;
#   * the online ring (RockCentral, Quazal context, entity upload, curl web
#     services): rb3_app_link_stubs.cpp fails loudly if any of it is reached;
#   * rb3-render's phase stub files (bandtrack_link_stubs.cpp,
#     w16ts_link_support.cpp, w16sh_link_support.cpp): they stub bodies whose
#     real TUs this target compiles, so they never meet a real TU here.
# Bare `extern Symbol` globals: a generated TU defines every name declared in
# utl/Symbols*.h (weak, so a hand definition elsewhere wins) and interns them
# right after Symbol::Init() through a link-time --wrap. Measured against the
# alternative of RB3_{SYNCPROP,HANDLE}_LOCAL_STATIC on every TU: those defines
# leave 30 of 405 Symbol globals undefined; the generated TU leaves 0.
set(RB3_APP_SOURCES
    # ContextCheckerInit (App.cpp:240): ContextChecker.cpp's only host is
    # OutfitConfig.cpp's owner region, which is `#if !HX_NATIVE` (X7), so no
    # native TU emitted it and the census counted it reached. Compiled here.
    ${REPO_ROOT}/src/band3/meta_band/ContextChecker.cpp
    # A1: TheMemcardMgr is constructed at static init (meta/MemcardMgr.cpp);
    # its ctor/dtor/Handle/Init are the retail 360 bodies in this TU, which
    # compiles natively as-is. Its device/container calls land on TheMC, the
    # MemcardXbox of os/Memcard_Xbox.cpp below.
    ${REPO_ROOT}/src/system/meta/MemcardMgr_Xbox.cpp
    # memcard lane: TheMC is retail's MemcardXbox (os/Memcard_Xbox.cpp, no X360
    # extra_cflags), in place of the empty platform/Memcard_Stub.cpp every
    # other target still links (removed from _rb3_app_all below). The TU sits
    # only on XContent and Win32 file calls, which xdk_shims.cpp models as a
    # hard drive (DeviceID 1) holding a host-directory content store; the
    # device selector answers through ShowDeviceSelector's XOVERLAPPED and
    # Poll (retail 0x8252B9A8, 0x8252B858), which SaveLoadManager state 8
    # (kS_AutoloadSetDevice) waits on.
    ${REPO_ROOT}/src/system/os/Memcard_Xbox.cpp
    # postcal lane: TheContentMgr is retail's XboxContentMgr (os/ContentMgr_Xbox.cpp,
    # no X360 extra_cflags), bound in rb3_app_native_glue.cpp through a subclass
    # that only answers TitleContentPath natively. Its StartRefresh/PollRefresh
    # (retail 0x82520FD0, 0x82520C18) run the content refresh that
    # `content_mgr refresh_done` waits on (meta_loading after calibration);
    # the cross-title enumerations land on xdk_shims.cpp's content store.
    ${REPO_ROOT}/src/system/os/ContentMgr_Xbox.cpp
    # A1b: TheEntityUploader (App.cpp: TheEntityUploader.Init()) is a reference
    # bound in this TU to gXboxEntityUploader, a static-init object (retail
    # dynamic initializer 0x82C3F610). Init is offline: SetName, the submit
    # time, an empty DataArray. Its upload paths go to RockCentral, whose entry
    # points are aborting stubs (ring online-rockcentral).
    ${REPO_ROOT}/src/band3/net_band/XboxEntityUploader.cpp
    # A2: ProfileMgr::Init constructs a ProfilePicture per pad (retail ctor in
    # ProfilePicture_Xbox.cpp: six member stores, no Xbox call). The fetch path
    # (XUserReadGamerPicture into a D3D texture) runs since lane profpic:
    # xdk_shims.cpp answers the read for the offline profile and
    # rb3_app_d3d_native.cpp backs the texture with an engine RndTex.
    ${REPO_ROOT}/src/system/os/ProfilePicture.cpp
    ${REPO_ROOT}/src/system/os/ProfilePicture_Xbox.cpp
    # A3: the idle online objects an OFFLINE retail 360 has. App::App always
    # runs Net::Init, which builds NetSession::New() = new XboxSession()
    # (kIdle, online disabled), and TheRockCentral is a static-init object
    # whose ctor is three stores and a JobMgr. ProfileMgr::Init,
    # SessionMgr::Init and MemcardMgr subscribe to both. The Quazal transport
    # the two session ctors touch has native bodies in
    # rb3_app_quazal_native.cpp (no Quazal stack natively: default context,
    # settings stored, nothing transmitted); everything networked still
    # aborts through rb3_app_link_stubs.s (rings online-*).
    ${REPO_ROOT}/src/band3/net_band/RockCentral.cpp
    ${REPO_ROOT}/src/network/net/NetSession.cpp
    ${REPO_ROOT}/src/network/net/NetSession_Xbox.cpp
    ${REPO_ROOT}/src/network/net/SessionMessages.cpp
    ${REPO_ROOT}/src/network/net/MatchmakingSettings.cpp
    # A23: the offline Net::Poll now polls the session (retail 0x823E03D0,
    # XboxSession::Poll -> NetSession::Poll), whose last call is the static
    # QuazalSession::Poll (0x823F2B80): it frees a terminating Quazal session's
    # call context and NetZ once the call has left CallPending. None exists
    # offline, so it does nothing; the TU's other bodies (HasHostLeft, the
    # make-session job) are reached only with a Quazal session (mQNet), which
    # offline is never made. No X360 extra_cflags.
    ${REPO_ROOT}/src/network/net/QuazalSession.cpp
    # A4: SessionMgr's ctor does `new BandNetGameData()` (SessionMgr.cpp:45).
    # rb3-xenon-07 wrote this TU from retail clean TU5 0x82650B74..0x82651928
    # (bngd, 672687738); with it the SessionMgr::Init gate is lifted
    # (rb3_app_gates.cpp). Its ctor calls TheNet.SetGameData(this), which is
    # real since A5 (next entry).
    ${REPO_ROOT}/src/band3/meta_band/BandNetGameData.cpp
    # A5: TheNet is the real static object (retail dynamic initializer
    # 0x82C3EB80), so BandNetGameData's ctor reaches retail Net::SetGameData
    # (0x823E0420: store, then mSearcher->AllocateNetSearchResults()). The
    # Net::Init gate (rb3_app_gates.cpp) builds the idle members an offline
    # 360 has: the XboxSession and the XSessionSearcher (retail
    # SessionSearcher::New 0x823EE140 = new XSessionSearcher, sizeof 0xCC).
    # Per-file flags below, after the target is assembled.
    ${REPO_ROOT}/src/network/net/Net.cpp
    ${REPO_ROOT}/src/network/net/SessionSearcher.cpp
    ${REPO_ROOT}/src/network/net/SessionSearcher_Xbox.cpp
    # A5, pulled in by the three above: AllocateNetSearchResults news a
    # NetSearchResult (retail NetSearchResult::New 0x823F5C20; its ctor builds
    # an XSessionData and copies TheNetSession's settings, no network), and
    # Net::ToggleLogging names the NetLog LogFile (a static-init object whose
    # ctor only stores; retail 0x82c3ec00). Without NetLog.cpp the empty link
    # made NetLog a FUNCTION stub, i.e. a data object backed by code bytes.
    ${REPO_ROOT}/src/network/net/NetSearchResult.cpp
    ${REPO_ROOT}/src/network/net/NetLog.cpp
    # postcal: TheNet.mSyncStore (retail Net::Init `new SyncStore`, 0x823E06C0),
    # built by the offline Net::Init gate and polled by the offline Net::Poll.
    # NetSync::SyncScreen polls it on a leader-local screen sync (meta_loading's
    # check_advance). A registry only: it sends nothing while it holds no
    # objects, and natively Synchronizable::Publish does not insert.
    ${REPO_ROOT}/src/network/net/SyncStore.cpp
    # A5: with the Net stop gone, MetaPanel's ctor -> Campaign::Campaign ->
    # AccomplishmentManager::Init builds every accomplishment; the song
    # conditionals derive from AccomplishmentConditional, whose TU was not in
    # rb3-app (the ctor/dtor/CanBeLaunched/GetRequiredDifficulty/
    # InqRequiredScoreTypes rows were a1-absent-body stubs). Retail ctor
    # 0x8266AED0 = Accomplishment ctor, empty condition list, Configure.
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentConditional.cpp
    # A5: MetaPanel's ctor then builds TheNameGenerator (retail ctor 0x82643A60:
    # hash_map ctor, TheNameGenerator = this, SetName, ConfigureNameData). The
    # TU failed natively only on NameGenerator.h's STLport-only hash<Symbol>;
    # rb3_hash_symbol_native.h (force-included, flags below) supplies the
    # HX_NATIVE arm FixedSizeSaveableStream.h already carries.
    ${REPO_ROOT}/src/band3/meta_band/NameGenerator.cpp
    # A6: with MetaPanel done, UIManager::Init's UI script DTA-`new`s the two
    # campaign leaderboard panels (CampaignGoalsLeaderboardPanel::NewObject was
    # the a6-failing-tu stop; retail ctors 0x825EFED8 / 0x825F11F8 = UIPanel
    # ctor, provider = null, then goal = gNullStr / mScoreType = kScoreBand (10),
    # mUseDLC = false, as the source). Each TU failed natively only on
    # `(MILO_ASSERT(p, n), true)` inside HANDLE_ACTION_IF: the native
    # MILO_ASSERT is a do/while statement. rb3_assert_expr_native.h
    # (force-included, flags below) swaps in an expression form with the same
    # test and failure path. No src/ edit.
    ${REPO_ROOT}/src/band3/meta_band/CampaignGoalsLeaderboardPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/CampaignCareerLeaderboardPanel.cpp
    # The leaderboard objects the two panels build (PlayerCampaignGoal/Career
    # Leaderboard ctors, SetScoreType, EnumerateFromID, EnumerateRankRange,
    # GetStats): rb3-xenon-07's cldb wrote them from retail TU5
    # 0x8266B4C0-0x8266BDC8. Until then they were a1-absent-body stubs here.
    # X360 gives this TU no extra_cflags, so it gets no per-file flags.
    ${REPO_ROOT}/src/band3/meta_band/CampaignLeaderboards.cpp
    # A6: the UI script's next DTA `new` is SongSelectPanel (its ctor was the
    # a6-failing-tu stop; retail ctor 0x82637500 zeroes the same six fields,
    # unk58 = -1.0f). The TU failed natively on its own HX_NATIVE arm:
    # FinishLoad calls SetMiniLeaderboardGroupShowing, which the header never
    # declared (fixed by an HX_NATIVE declaration in SongSelectPanel.h), and on
    # the expression-form MILO_ASSERT in two handlers (the same force-include
    # as the campaign panels, flags below).
    ${REPO_ROOT}/src/band3/meta_band/SongSelectPanel.cpp
    # A6: then JoinInvitePanel (its ctor stub was the a6-failing-tu stop; retail
    # ctor 0x826308C0 = UIPanel ctor, mJoiningUser = 0, as the source). With
    # X360's extra_cflags (RB3_HANDLE_LOCAL_STATIC, flags below) it compiles
    # as-is: PLAN 2.1's `undeclared set_joining_user` is its handler Symbol,
    # a function-local static in retail.
    ${REPO_ROOT}/src/band3/meta_band/JoinInvitePanel.cpp
    # A6: then GemTrainerPanel's ctor builds its Metronome member (the
    # Metronome ctor stub was the a6-failing-tu stop; retail ctor 0x826F0708 =
    # mEnabled = false, mBeat = -1, three nulls, as the source). The TU failed
    # only on -Werror=tautological-constant-out-of-range-compare: Poll's
    # `oe != 2` compares Metronome::OverrideEnabled, which Metronome.h declares
    # EMPTY (a placeholder, the same artifact as Mat_NG.cpp's ClampMode). The
    # comparison is live in retail and clang keeps it (no -fstrict-enums), so
    # the warning is silenced for this TU only (flags below).
    ${REPO_ROOT}/src/band3/game/Metronome.cpp
    # A17: TexMovie (its ctor stub was the a6-failing-tu stop: a background
    # DirLoader of ui/startup/gen/startup_movie_keep.milo_xbox, whose
    # splash.tmov embeds startup.bik). Its HX_FFMPEG arm (an RGBA upload in
    # DrawToTexture) stays off here: rb3-app compiles the retail
    # DrawToTexture, which draws the movie through Movie::Draw into the
    # texture. Its Movie is rb3_app_native_glue.cpp's Rb3AppMovieImpl
    # (retail Movie::Impl over the engine's FFmpegMovieImpl, lane movie).
    ${REPO_ROOT}/src/system/movie/TexMovie.cpp
    # rbx-audmgr: App::App calls TheAuditionMgr->Init() after TheUI->Init (the
    # AuditionMgr::Init stub was the a1-absent-body stop). AuditionMgr.cpp is
    # the retail TU5 body; AuditionSongFiles.cpp holds the song-file paths it
    # names (retail 0x825EC3A0..0x825EC4F8) and gUGCAuditionFiles. The
    # audition-mode-only collaborators (the Validator class, the UGCNet_Server
    # download client) have no source and stay aborting stubs (ring
    # audition-only). AuditionSessionPanel.cpp is what the UI script's
    # audition_session_screen builds (retail ctor 0x826033F8 = UIPanel ctor
    # only); MetaPanel::Init registers it under RB3_NATIVE_AUDITION (below).
    # Flags below.
    ${REPO_ROOT}/src/band3/meta_band/AuditionMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/AuditionSongFiles.cpp
    ${REPO_ROOT}/src/band3/meta_band/AuditionSessionPanel.cpp
    # A1b: TheUI. Retail binds `UIManager *TheUI = &TheBandUI` in this TU and
    # constructs TheBandUI at static init; natively TheUI was the engine's weak
    # null, so BandInit -> BandButton::Init -> TheUI->InitResources crashed.
    ${REPO_ROOT}/src/band3/meta_band/BandUI.cpp
    ${REPO_ROOT}/src/band3/game/AccuracyTracker.cpp
    ${REPO_ROOT}/src/band3/game/BandPerformer.cpp
    ${REPO_ROOT}/src/band3/game/ChordPreview.cpp
    ${REPO_ROOT}/src/band3/game/DeployCountTracker.cpp
    ${REPO_ROOT}/src/band3/game/FadePanel.cpp
    ${REPO_ROOT}/src/band3/game/FreestylePanel.cpp
    ${REPO_ROOT}/src/band3/game/GuitarFx.cpp
    ${REPO_ROOT}/src/band3/game/HeldNote.cpp
    ${REPO_ROOT}/src/band3/game/HitTracker.cpp
    ${REPO_ROOT}/src/band3/game/KeysFx.cpp
    ${REPO_ROOT}/src/band3/game/OverdriveTimeTracker.cpp
    ${REPO_ROOT}/src/band3/game/PracticePanel.cpp
    ${REPO_ROOT}/src/band3/game/PracticeSectionProvider.cpp
    ${REPO_ROOT}/src/band3/game/PresenceMgr.cpp
    ${REPO_ROOT}/src/band3/game/RGTrainerPanel.cpp
    ${REPO_ROOT}/src/band3/game/RGTutor.cpp
    ${REPO_ROOT}/src/band3/game/RKTrainerPanel.cpp
    ${REPO_ROOT}/src/band3/game/RealGuitarGemPlayer.cpp
    ${REPO_ROOT}/src/band3/game/ScoreTracker.cpp
    ${REPO_ROOT}/src/band3/game/ScoreUtl.cpp
    ${REPO_ROOT}/src/band3/game/Shuttle.cpp
    ${REPO_ROOT}/src/band3/game/StatMemberTracker.cpp
    ${REPO_ROOT}/src/band3/game/StreakTracker.cpp
    ${REPO_ROOT}/src/band3/game/SyncGameStartPanel.cpp
    ${REPO_ROOT}/src/band3/game/Tracker.cpp
    ${REPO_ROOT}/src/band3/game/TrackerDisplay.cpp
    ${REPO_ROOT}/src/band3/game/TrackerManager.cpp
    ${REPO_ROOT}/src/band3/game/TrackerSource.cpp
    ${REPO_ROOT}/src/band3/game/TrainerProgressMeter.cpp
    ${REPO_ROOT}/src/band3/game/UISyncNetMsgs.cpp
    ${REPO_ROOT}/src/band3/game/UITransitionNetMsgs.cpp
    ${REPO_ROOT}/src/band3/game/VocalGuidePitch.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentCategory.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentDiscSongConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentGroup.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentLessonDiscSongConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentLessonSongListConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentOneShot.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentSetlist.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentSongConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentSongFilterConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentTourConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentTrainerCategoryConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AccomplishmentTrainerListConditional.cpp
    ${REPO_ROOT}/src/band3/meta_band/AppInlineHelp.cpp
    ${REPO_ROOT}/src/band3/meta_band/AppMiniLeaderboardDisplay.cpp
    ${REPO_ROOT}/src/band3/meta_band/AppScoreDisplay.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandPreloadPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandScreen.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandStoreOffer.cpp
    ${REPO_ROOT}/src/band3/meta_band/BandStoreUIPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/CampaignGoalsLeaderboardChoicePanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/CampaignKey.cpp
    ${REPO_ROOT}/src/band3/meta_band/CampaignLevel.cpp
    ${REPO_ROOT}/src/band3/meta_band/CampaignSongInfoPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/CharSync.cpp
    ${REPO_ROOT}/src/band3/meta_band/ChooseColorPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/ContentDeletePanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/ContentLoadingPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/CymbalSelectionProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/EventDialogPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/EyebrowsProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/FaceHairProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/FaceTypeProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/GameTimePanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/HeaderPerformanceProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/InputMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/Instarank.cpp
    ${REPO_ROOT}/src/band3/meta_band/InterstitialPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/LessonMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/LessonProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/LockStepMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/MainHubMessageProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/ManageBandPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/MetaNetMsgs.cpp
    ${REPO_ROOT}/src/band3/meta_band/MultiSelectListPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/MusicLibraryStore.cpp
    ${REPO_ROOT}/src/band3/meta_band/NewAwardPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/OutfitProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/OvershellPartSelectProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/OvershellSlotState.cpp
    ${REPO_ROOT}/src/band3/meta_band/ParentalControlPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/PassiveMessagesPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/PassiveMessenger.cpp
    ${REPO_ROOT}/src/band3/meta_band/PatchSelectPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/PlayerLeaderboards.cpp
    ${REPO_ROOT}/src/band3/meta_band/RetryAudioPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/SaveLoadStatusPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/SelectDifficultyPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/SetlistSortByLocation.cpp
    ${REPO_ROOT}/src/band3/meta_band/SetlistToStorePanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/ShellInputInterceptor.cpp
    ${REPO_ROOT}/src/band3/meta_band/SigninScreen.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSetlistProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortByDiff.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortByRank.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortByRecent.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortByReview.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortBySong.cpp
    ${REPO_ROOT}/src/band3/meta_band/SongSortByStars.cpp
    ${REPO_ROOT}/src/band3/meta_band/StandInProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/TexLoadPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/TrainerProvider.cpp
    ${REPO_ROOT}/src/band3/meta_band/TrainingMgr.cpp
    ${REPO_ROOT}/src/band3/meta_band/TrainingPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/UGCPurchasePanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/VoiceoverPanel.cpp
    ${REPO_ROOT}/src/band3/meta_band/WaitingUserGate.cpp
    ${REPO_ROOT}/src/band3/tour/FixedSetlist.cpp
    ${REPO_ROOT}/src/band3/tour/GigFilter.cpp
    ${REPO_ROOT}/src/band3/tour/Quest.cpp
    ${REPO_ROOT}/src/band3/tour/QuestFilterPanel.cpp
    ${REPO_ROOT}/src/band3/tour/QuestJournal.cpp
    ${REPO_ROOT}/src/band3/tour/TourChallengeResultsPanel.cpp
    ${REPO_ROOT}/src/band3/tour/TourCondition.cpp
    ${REPO_ROOT}/src/band3/tour/TourDesc.cpp
    ${REPO_ROOT}/src/band3/tour/TourDescPanel.cpp
    ${REPO_ROOT}/src/band3/tour/TourGameModifier.cpp
    ${REPO_ROOT}/src/band3/tour/TourGameRules.cpp
    ${REPO_ROOT}/src/band3/tour/TourPerformer.cpp
    ${REPO_ROOT}/src/band3/tour/TourPerformerLocal.cpp
    ${REPO_ROOT}/src/band3/tour/TourPerformerRemote.cpp
    ${REPO_ROOT}/src/band3/tour/TourProgress.cpp
    ${REPO_ROOT}/src/band3/tour/TourProperty.cpp
    ${REPO_ROOT}/src/band3/tour/TourPropertyCollection.cpp
    ${REPO_ROOT}/src/band3/tour/TourQuestGameRules.cpp
    ${REPO_ROOT}/src/band3/tour/TourReward.cpp
    ${REPO_ROOT}/src/band3/tour/TourWeightManager.cpp
    ${REPO_ROOT}/src/system/meta/CreditsPanel.cpp
    ${REPO_ROOT}/src/system/meta/HeldButtonPanel.cpp
    ${REPO_ROOT}/src/system/meta/MemcardMgr.cpp
    ${REPO_ROOT}/src/system/meta/MetaMusicScene.cpp
    ${REPO_ROOT}/src/system/meta/MoviePanel.cpp
    ${REPO_ROOT}/src/system/meta/PreloadPanel.cpp
    ${REPO_ROOT}/src/system/meta/SongPreview.cpp
    ${REPO_ROOT}/src/system/movie/MovieImpl.cpp
    ${REPO_ROOT}/src/system/movie/MovieSys.cpp
    ${REPO_ROOT}/src/system/movie/Splash.cpp
    ${REPO_ROOT}/src/system/synth/BinkClip.cpp
    ${REPO_ROOT}/src/system/synth/BinkReader.cpp
    ${REPO_ROOT}/src/system/synth/BitCrushEffect.cpp
    ${REPO_ROOT}/src/system/synth/FxSendBitCrush.cpp
    ${REPO_ROOT}/src/system/synth/MeterEffectMonitor.cpp
    ${REPO_ROOT}/src/system/synth/WavMgr.cpp
    ${REPO_ROOT}/src/system/synth/WavReader.cpp
    ${REPO_ROOT}/src/system/synth/complex.cpp
    ${REPO_ROOT}/src/system/synth/filterdesign.cpp
    ${REPO_ROOT}/src/system/bandobj/BandDirectorStubs.cpp
    ${REPO_ROOT}/src/system/bandobj/BandHighlight.cpp
    ${REPO_ROOT}/src/system/bandobj/BandSwatch.cpp
    ${REPO_ROOT}/src/system/bandobj/CheckboxDisplay.cpp
    ${REPO_ROOT}/src/system/bandobj/DialogDisplay.cpp
    ${REPO_ROOT}/src/system/bandobj/InstrumentDifficultyDisplay.cpp
    ${REPO_ROOT}/src/system/bandobj/OvershellDir.cpp
    ${REPO_ROOT}/src/system/bandobj/PatchRenderer.cpp
    ${REPO_ROOT}/src/system/bandobj/PlayerDiffIcon.cpp
    ${REPO_ROOT}/src/system/bandobj/ScoreDisplay.cpp
    ${REPO_ROOT}/src/system/bandobj/ScrollbarDisplay.cpp
    ${REPO_ROOT}/src/system/bandobj/StarDisplay.cpp
    ${REPO_ROOT}/src/system/beatmatch/BeatMatcher.cpp
    ${REPO_ROOT}/src/system/beatmatch/ButtonGuitarController.cpp
    ${REPO_ROOT}/src/system/beatmatch/DrumFillTrackWatcherImpl.cpp
    ${REPO_ROOT}/src/system/beatmatch/DrumPlayer.cpp
    ${REPO_ROOT}/src/system/beatmatch/JoypadGuitarController.cpp
    ${REPO_ROOT}/src/system/beatmatch/JoypadMidiController.cpp
    ${REPO_ROOT}/src/system/beatmatch/JoypadTrackWatcherImpl.cpp
    ${REPO_ROOT}/src/system/beatmatch/KeyboardController.cpp
    ${REPO_ROOT}/src/system/beatmatch/MercurySwitchFilter.cpp
    ${REPO_ROOT}/src/system/beatmatch/Output.cpp
    ${REPO_ROOT}/src/system/beatmatch/Playback.cpp
    ${REPO_ROOT}/src/system/beatmatch/RGGemMatcher.cpp
    ${REPO_ROOT}/src/system/beatmatch/RealGuitarController.cpp
    ${REPO_ROOT}/src/system/beatmatch/RealGuitarTrackWatcherImpl.cpp
    ${REPO_ROOT}/src/system/flow/FlowAnimate.cpp
    ${REPO_ROOT}/src/system/flow/FlowCommand.cpp
    ${REPO_ROOT}/src/system/flow/FlowDistance.cpp
    ${REPO_ROOT}/src/system/flow/FlowEventListener.cpp
    ${REPO_ROOT}/src/system/flow/FlowMultiSetProperty.cpp
    ${REPO_ROOT}/src/system/flow/FlowOutPort.cpp
    ${REPO_ROOT}/src/system/flow/FlowPickOne.cpp
    ${REPO_ROOT}/src/system/flow/FlowRun.cpp
    ${REPO_ROOT}/src/system/flow/FlowSequence.cpp
    ${REPO_ROOT}/src/system/flow/FlowSetProperty.cpp
    ${REPO_ROOT}/src/system/flow/FlowSlider.cpp
    ${REPO_ROOT}/src/system/flow/FlowSound.cpp
    ${REPO_ROOT}/src/system/flow/FlowSwitch.cpp
    ${REPO_ROOT}/src/system/flow/FlowTimer.cpp
    ${REPO_ROOT}/src/system/flow/FlowWhile.cpp
    ${REPO_ROOT}/src/system/flow/PropertyEventProvider.cpp
)
if(RB3X_BUILD_ENGINE)
    set(_rb3_app_sym_cpp ${CMAKE_BINARY_DIR}/generated/rb3_app_symbols.cpp)
    file(GLOB _rb3_sym_headers ${REPO_ROOT}/src/system/utl/Symbols*.h)
    list(SORT _rb3_sym_headers)
    # A7: a namespace-scope `Symbol poll;` is the linker symbol `poll`, so a
    # definition here takes the C library's name for the whole process: the
    # executable exports it and every shared object's poll() call (libdbus,
    # loaded by the NVIDIA EGL/Vulkan driver) and the engine's own AudioDevice
    # poll() jumped into a Symbol's 8 bytes (SIGSEGV in poll() <- libdbus, before
    # SynthInit, on the 3090). These names are defined in libc/libz and no
    # rb3-app TU names the Symbol (measured: no object holds `U <name>` for any
    # of them except AudioDevice.cpp.o's libc poll), so none is defined; a TU
    # that does name one fails to link instead of interposing libc.
    set(_rb3_app_sym_libc_names compress login logout mount poll splice wait)
    if(EMSCRIPTEN)
        # synth/filterdesign.cpp defines a C function `expand`. ELF lets the
        # strong function override the weak `Symbol expand`; wasm-ld refuses
        # the data/function type clash, so the Symbol is not generated there.
        list(APPEND _rb3_app_sym_libc_names expand)
    endif()
    if(APPLE)
        list(APPEND _rb3_app_sym_libc_names major minor)
        # Keep weak symbol fallbacks in the executable. dyld can otherwise
        # coalesce an unrelated dylib export with a generated Symbol.
        set(_rb3_app_sym_attributes "__attribute__((weak, visibility(\"hidden\")))")
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        set(_rb3_app_elf_stubs "${CMAKE_SOURCE_DIR}/src/rb3_app_link_stubs.s")
        set(_rb3_app_stub_converter "${REPO_ROOT}/tools/rb3_app_macho_stubs.py")
        set(_rb3_app_stubs "${CMAKE_BINARY_DIR}/generated/rb3_app_link_stubs.S")
        add_custom_command(OUTPUT "${_rb3_app_stubs}"
            COMMAND "${Python3_EXECUTABLE}" "${_rb3_app_stub_converter}"
                "${_rb3_app_elf_stubs}" "${_rb3_app_stubs}"
            DEPENDS "${_rb3_app_elf_stubs}" "${_rb3_app_stub_converter}"
            VERBATIM)
    else()
        set(_rb3_app_sym_attributes "__attribute__((weak))")
        set(_rb3_app_stubs "${CMAKE_SOURCE_DIR}/src/rb3_app_link_stubs.s")
        if(EMSCRIPTEN)
            # The stub file is x86-64 assembly. On wasm, unresolved references
            # are left as imports (--allow-undefined below) and the engine's
            # missing_stubs.js warns at the first call, as rb3-web does.
            set(_rb3_app_stubs "")
        endif()
    endif()
    set(_defs "")
    set(_interns "")
    foreach(_h IN LISTS _rb3_sym_headers)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_h}")
        file(STRINGS "${_h}" _lines REGEX "^extern Symbol [A-Za-z_][A-Za-z0-9_]*;")
        # Names the headers hide natively (`#endif // index: POSIX glibc name
        # collision`): no native TU can name them, so none is defined.
        file(STRINGS "${_h}" _hidden REGEX "^#endif // [A-Za-z_][A-Za-z0-9_]*: POSIX glibc name collision")
        list(TRANSFORM _hidden REPLACE "^#endif // ([A-Za-z_][A-Za-z0-9_]*):.*" "\\1")
        foreach(_l IN LISTS _lines)
            string(REGEX REPLACE "^extern Symbol ([A-Za-z_][A-Za-z0-9_]*);.*" "\\1" _n "${_l}")
            if("${_n}" IN_LIST _hidden OR "${_n}" IN_LIST _rb3_app_sym_libc_names)
                continue()
            endif()
            string(APPEND _defs "${_rb3_app_sym_attributes} Symbol ${_n};\n")
            string(APPEND _interns "    ${_n} = Symbol(\"${_n}\");\n")
        endforeach()
    endforeach()
    set(_body "// GENERATED by native/CMakeLists.txt (rb3-app) from src/system/utl/Symbols*.h.\n// Every bare `extern Symbol` global, default-null at static init (the ctor\n// needs gStringTable) and interned right after Symbol::Init().\n#include \"utl/Symbol.h\"\n\n${_defs}\nstatic void RB3AppInternSymbolGlobals() {\n${_interns}}\n\n// -Wl,--wrap=_ZN6Symbol4InitEv routes SystemInit's call here.\nextern \"C\" void __real__ZN6Symbol4InitEv();\nextern \"C\" void __wrap__ZN6Symbol4InitEv() {\n    __real__ZN6Symbol4InitEv();\n    RB3AppInternSymbolGlobals();\n}\n")
    if(EXISTS "${_rb3_app_sym_cpp}")
        file(READ "${_rb3_app_sym_cpp}" _old)
    else()
        set(_old "")
    endif()
    if(NOT "${_old}" STREQUAL "${_body}")
        file(WRITE "${_rb3_app_sym_cpp}" "${_body}")
    endif()

    set(_rb3_app_all
        ${REPO_ROOT}/src/Main.cpp
        ${REPO_ROOT}/src/App.cpp
        ${_rb3_app_sym_cpp}
        # Failing stubs, each tagged with its ring (tools/native_stub_census.py
        # --rings rb3-app). The .s is generated: tools/rb3_app_link_stubs_gen.py.
        ${CMAKE_SOURCE_DIR}/src/rb3_app_link_stubs.cpp
        ${_rb3_app_stubs}
        # Real native definitions of the globals dta_link_stubs.s used to zero.
        ${CMAKE_SOURCE_DIR}/src/rb3_app_native_glue.cpp
        # Native RB3Enhanced layer (RB3E DTA macros + functions, rb3.ini
        # settings); on only under RB3 Deluxe or RB3_APP_RB3E=1.
        ${CMAKE_SOURCE_DIR}/src/rb3_app_rb3e.cpp
        # profpic: the D3D texture calls of ProfilePicture's gamer-picture
        # fetch, backed by engine RndTex objects (retail 0x82B903B8 creates
        # the texture before the read, so there is no texture-less path).
        ${CMAKE_SOURCE_DIR}/src/rb3_app_d3d_native.cpp
        # Quazal String/RootObject as plain data (DataResults, ProfileMgr ctor).
        ${CMAKE_SOURCE_DIR}/src/rb3_app_quazal_native.cpp
        # The engine's consumer seams (ShouldSkipMesh, DebugPanel::*).
        ${CMAKE_SOURCE_DIR}/src/rb3_render_glue.cpp
        # W16-TR's store stubs: abort if reached (the store TUs are excluded above).
        ${CMAKE_SOURCE_DIR}/src/w16tr_link_stubs.cpp
        ${W16TS_LINK_SOURCES} ${W16UF_LINK_SOURCES} ${VOCALTRACK_GAME_SOURCES}
        ${W16SH_LINK_SOURCES} ${W16SH_DEP_SOURCES} ${W16TJ_LINK_SOURCES}
        ${W16TJ_VOCAL_SOURCES} ${W16TM_LINK_SOURCES} ${W16TM_DEP_SOURCES}
        ${W16TR_DEP_SOURCES} ${MILO_TARGET_COMMON_SOURCES}
        ${RB3_APP_SOURCES})
    # The real beatmatch/Output.cpp defines TheBeatMatchOutput here, so the
    # M3B shim that stands in for it elsewhere must not meet it.
    list(REMOVE_ITEM _rb3_app_all ${CMAKE_SOURCE_DIR}/src/beatmatch_native_support.cpp)
    # A1: dta_link_stubs.s is 63 weak NO-OP stubs (return 0 / zero storage)
    # written for rb3-dta, where none is on the parse path. rb3-app runs the
    # real boot, so a silent no-op here could replace live behaviour. It is
    # dropped; what rb3-app still needs from it is either an aborting
    # ring-tagged stub in rb3_app_link_stubs.s or a real, commented native body
    # in rb3_app_native_glue.cpp.
    list(REMOVE_ITEM _rb3_app_all ${CMAKE_SOURCE_DIR}/src/dta_link_stubs.s)
    # rb3_app_native_glue.cpp defines both checksum registrars (registering
    # nothing, measured reason there) in place of the uncommented no-op every
    # other target links.
    list(REMOVE_ITEM _rb3_app_all ${CMAKE_SOURCE_DIR}/src/platform/ChecksumData_Stub.cpp)
    # os/Memcard_Xbox.cpp (RB3_APP_SOURCES) defines TheMC and every MemcardXbox,
    # MCContainerXbox and MCFileXbox member the stub would.
    list(REMOVE_ITEM _rb3_app_all ${CMAKE_SOURCE_DIR}/src/platform/Memcard_Stub.cpp)
    # A2: OvershellProfileProvider's ctor, GetUser and Reload are retail 360
    # code (100% matched, rb3-xenon-07); rb3-app had them as a4-wii-residue
    # stubs only because this TU was not compiled. Its Handle names the bare
    # `num_data` Symbol global, which no native TU defines; the LOCAL_STATIC
    # arm spells the same comparison with a function-local static, which is
    # what the X360 build emits. Native-only.
    list(APPEND _rb3_app_all ${REPO_ROOT}/src/band3/meta_band/OvershellProfileProvider.cpp)
    set_source_files_properties(${REPO_ROOT}/src/band3/meta_band/OvershellProfileProvider.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC;RB3_HANDLE_LOCAL_STATIC")
    # A5: Net.cpp, SessionSearcher.cpp and NetSearchResult.cpp take
    # RB3_HANDLE_LOCAL_STATIC, the
    # same extra_cflags the X360 build gives them (config/45410914/objects.json):
    # their handler Symbols (toggle_logging, stop_searching, get_mode_name) are
    # function-local statics in retail. Net.cpp also force-includes
    # rb3_app_net_shim.h, which gives native the retail-ABI MemOrPoolAlloc(int) /
    # MemOrPoolFreeSTL(int, void*) its two Quazal allocator hooks call (the
    # native MemMgr.h declares only the debug-argument forms). Native-only;
    # no src/ edit.
    set_source_files_properties(${REPO_ROOT}/src/network/net/SessionSearcher.cpp
        ${REPO_ROOT}/src/network/net/NetSearchResult.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_HANDLE_LOCAL_STATIC")
    set_source_files_properties(${REPO_ROOT}/src/network/net/Net.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_HANDLE_LOCAL_STATIC"
        COMPILE_OPTIONS "-include;${CMAKE_SOURCE_DIR}/src/rb3_app_net_shim.h")
    # A5: NameGenerator.cpp: X360's extra_cflags (RB3_HANDLE_LOCAL_STATIC) plus
    # the native hash<Symbol> arm, defined before NameGenerator.h's STLport one.
    set_source_files_properties(${REPO_ROOT}/src/band3/meta_band/NameGenerator.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_HANDLE_LOCAL_STATIC"
        COMPILE_OPTIONS "-include;${CMAKE_SOURCE_DIR}/src/rb3_hash_symbol_native.h")
    # A6: the campaign leaderboard panels and SongSelectPanel: X360's
    # extra_cflags (RB3_HANDLE_LOCAL_STATIC, the same for all three) plus the
    # expression-form native MILO_ASSERT.
    set_source_files_properties(${REPO_ROOT}/src/band3/meta_band/CampaignGoalsLeaderboardPanel.cpp
        ${REPO_ROOT}/src/band3/meta_band/CampaignCareerLeaderboardPanel.cpp
        ${REPO_ROOT}/src/band3/meta_band/SongSelectPanel.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_HANDLE_LOCAL_STATIC"
        COMPILE_OPTIONS "-include;${CMAKE_SOURCE_DIR}/src/rb3_assert_expr_native.h")
    # A6: JoinInvitePanel.cpp: X360's extra_cflags only.
    set_source_files_properties(${REPO_ROOT}/src/band3/meta_band/JoinInvitePanel.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_HANDLE_LOCAL_STATIC")
    # A6: Metronome.cpp: no X360 extra_cflags; the empty OverrideEnabled enum
    # makes Poll's live `oe != 2` read as out of range.
    set_source_files_properties(${REPO_ROOT}/src/band3/game/Metronome.cpp
        PROPERTIES COMPILE_OPTIONS "-Wno-tautological-constant-out-of-range-compare")
    # rbx-audmgr: AuditionSessionPanel.cpp: X360's extra_cflags
    # (RB3_HANDLE_LOCAL_STATIC). AuditionMgr.cpp and AuditionSongFiles.cpp get
    # none on X360 and none here.
    set_source_files_properties(${REPO_ROOT}/src/band3/meta_band/AuditionSessionPanel.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_HANDLE_LOCAL_STATIC")
    # rbx-net: the offline server and the two SystemInit managers.
    #  * network/net/Server.cpp: Server's shared code and XboxServer, with the
    #    static gXboxServer (retail dynamic initializer 0x82C3EC40, XboxServer
    #    ctor 0x823EC638). rb3_app_native_glue.cpp binds TheServer to it (retail
    #    .data 0x82C6EB50 holds &gXboxServer, 0x82CBFD14) and the Net::Init gate
    #    runs its offline part. X360 extra_cflags: RB3_HANDLE_LOCAL_STATIC. Its
    #    Quazal LSP calls (XboxServer::Init/Login/Terminate) stay aborting stubs.
    #  * system/utl/NetCacheMgr_Xbox.cpp + system/net/XLSPConnection.cpp:
    #    NetCacheMgrInit's `new NetCacheMgrXbox` (named "net_cache_mgr").
    #    No X360 extra_cflags. The XLSP enumerate path's XDK calls stay stubs.
    #  * system/utl/CacheMgr_Xbox.cpp + system/utl/Cache_Xbox.cpp (postsplash):
    #    CacheMgrInit's `new CacheMgrXbox` (TheCacheMgr). SaveLoadManager's
    #    song-cache search (state 0x14) runs on the first Start press and
    #    dereferences TheCacheMgr. Its XContent calls go to xdk_shims.cpp, which
    #    model a hard drive that holds no saved game. No X360 extra_cflags.
    list(APPEND _rb3_app_all ${REPO_ROOT}/src/network/net/Server.cpp
        ${REPO_ROOT}/src/system/utl/NetCacheMgr_Xbox.cpp
        ${REPO_ROOT}/src/system/net/XLSPConnection.cpp
        ${REPO_ROOT}/src/system/utl/CacheMgr_Xbox.cpp
        ${REPO_ROOT}/src/system/utl/Cache_Xbox.cpp)
    set_source_files_properties(${REPO_ROOT}/src/network/net/Server.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_HANDLE_LOCAL_STATIC")
    # XLSPConnection::State is declared EMPTY (XLSPConnection.h), a placeholder
    # like Metronome's OverrideEnabled, while both TUs compare it against the
    # live states 1..5; clang keeps those compares (no -fstrict-enums).
    set_source_files_properties(${REPO_ROOT}/src/system/utl/NetCacheMgr_Xbox.cpp
        ${REPO_ROOT}/src/system/net/XLSPConnection.cpp
        PROPERTIES COMPILE_OPTIONS "-Wno-tautological-constant-out-of-range-compare")
    # A2: the retail tables and registrars; rb3_app_gates.cpp calls them only
    # with a title update mounted (RB3_TITLE_UPDATE_DIR).
    list(APPEND _rb3_app_all ${REPO_ROOT}/src/ChecksumData_xbox.cpp)
    # A14: the joypad. platform/Joypad_Stub.cpp (every other target) never runs
    # JoypadInitCommon, polls nothing and binds no user, so rb3-app had no
    # controller and sat on splash_screen waiting for Start. rb3_app_joypad.cpp
    # runs retail's 360 lifecycle (Joypad_Xbox.cpp: JoypadInitCommon,
    # JoypadResetXboxPC(4), JoypadPollCommon -> ReadSingleJoypad ->
    # ReadSingleXinputJoypad) over the engine's native input sources -- the
    # MILO_INPUT_SCRIPT script headless, the GLFW keyboard and gamepad in a
    # window -- read through the engine's game-agnostic
    # platform/JoypadNativeSource.h (JoypadNativeSource.cpp is in
    # libmilo-engine; the engine's DC3-shaped Joypad_Native.cpp stays excluded,
    # see MILO_ENGINE_DECOMP_PLATFORM_EXCLUDE). A pad no source drives is
    # unplugged, as retail with no controller.
    # rb3_app_joypad_gate.cpp is its gate (RB3_APP_JOYPAD_GATE=1).
    list(REMOVE_ITEM _rb3_app_all ${CMAKE_SOURCE_DIR}/src/platform/Joypad_Stub.cpp)
    list(APPEND _rb3_app_all ${CMAKE_SOURCE_DIR}/src/rb3_app_joypad.cpp
        ${CMAKE_SOURCE_DIR}/src/rb3_app_joypad_gate.cpp
        ${CMAKE_SOURCE_DIR}/src/rb3_app_chartplay.cpp)
    # chartplay: RB3_APP_CHARTPLAY=1 plays pad 0's chart through real pad input. The
    # driver reads the GemPlayer's BeatMatcher, watcher and controller members, so
    # access checking is relaxed for that one driver file (no decomp TU changes).
    set_source_files_properties(${CMAKE_SOURCE_DIR}/src/rb3_app_chartplay.cpp
        PROPERTIES COMPILE_OPTIONS "-fno-access-control")
    # stubring (2026-11-23): bodies for in-scope link stubs, record
    # docs/decomp/STUBRING_RB3APP_INSCOPE_STUBS_2026-11-23.md.
    #  * rb3_app_stubring_native.cpp: the three VMX intrinsics SndAnalysis's
    #    ShiftedDotProduct uses, PlatformMgr::SwapUserPads / IsGuestOnlineID
    #    (PlatformMgr_Xbox.cpp's bodies), XRemapUserDevices and
    #    DmCaptureStackBackTrace.
    #  * bandobj/Label3d.cpp: BandInit (Band.cpp) registers Label3d as retail
    #    does (Label3d::Init); X360 extra_cflags /DRB3_SYNCPROP_LOCAL_STATIC.
    #  * midi/DisplayEvents.cpp: MidiParser's debug_draw handler.
    list(APPEND _rb3_app_all ${CMAKE_SOURCE_DIR}/src/rb3_app_stubring_native.cpp
        ${REPO_ROOT}/src/system/bandobj/Label3d.cpp
        ${REPO_ROOT}/src/system/midi/DisplayEvents.cpp)
    set_source_files_properties(${REPO_ROOT}/src/system/bandobj/Label3d.cpp
        PROPERTIES COMPILE_DEFINITIONS "RB3_SYNCPROP_LOCAL_STATIC")
    # A4: TU5 is mounted by default when <checkout>/orig/45410914/tu5-package
    # holds it (orig/ is gitignored, so a worktree may not have its own copy).
    # The MAIN checkout comes from `git rev-parse --git-common-dir`, the same
    # probe the MILO_ENGINE_PATH resolver above uses; the source tree is the
    # fallback. Only this one TU sees the paths. Resolution and the opt-out
    # (RB3_TITLE_UPDATE_DIR=none) are in rb3_app_native_glue.cpp.
    set(_rb3_app_main_checkout "")
    execute_process(COMMAND git rev-parse --git-common-dir
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        OUTPUT_VARIABLE _rb3_app_gitcommon OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET RESULT_VARIABLE _rb3_app_git_rc)
    if(_rb3_app_git_rc EQUAL 0 AND _rb3_app_gitcommon)
        if(NOT IS_ABSOLUTE "${_rb3_app_gitcommon}")
            set(_rb3_app_gitcommon "${CMAKE_SOURCE_DIR}/${_rb3_app_gitcommon}")
        endif()
        get_filename_component(_rb3_app_main_checkout "${_rb3_app_gitcommon}/.." ABSOLUTE)
    endif()
    get_filename_component(_rb3_app_source_checkout "${REPO_ROOT}" ABSOLUTE)
    message(STATUS "rb3-app: title-update probe roots: main checkout "
        "'${_rb3_app_main_checkout}', source tree '${_rb3_app_source_checkout}'")
    set_property(SOURCE ${CMAKE_SOURCE_DIR}/src/rb3_app_native_glue.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS
        "RB3_APP_MAIN_CHECKOUT=\"${_rb3_app_main_checkout}\""
        "RB3_APP_SOURCE_CHECKOUT=\"${_rb3_app_source_checkout}\"")
    # A1: native/src/main_app.cpp drives App::App (data dir, headless, bounded);
    # src/Main.cpp is retail's main (App::Run, the frame loop: A2).
    list(REMOVE_ITEM _rb3_app_all ${REPO_ROOT}/src/Main.cpp)
    list(APPEND _rb3_app_all ${CMAKE_SOURCE_DIR}/src/main_app.cpp
        ${CMAKE_SOURCE_DIR}/src/rb3_app_playtest.cpp
        ${CMAKE_SOURCE_DIR}/src/rb3_app_gates.cpp
        ${CMAKE_SOURCE_DIR}/src/rb3_app_determinism.cpp
        ${CMAKE_SOURCE_DIR}/src/rb3_app_mic_native.cpp)
    if(EMSCRIPTEN)
        # rb3x-web: the browser-only boot steps (async WebGPU device before App).
        list(APPEND _rb3_app_all ${CMAKE_SOURCE_DIR}/src/rb3_app_web.cpp
            ${CMAKE_SOURCE_DIR}/src/rb3x_web_stem_receiver.cpp
            # The movie system hands out WebMovieImpl on the web
            # (rb3_app_native_glue.cpp); the engine keeps its body out of
            # libmilo-engine.a (dc3 compiles its own), so rb3-app compiles it.
            ${MILO_ENGINE_PATH}/src/platform/WebMovieImpl.cpp)
    endif()
    rb3_add_executable(rb3-app ${_rb3_app_all})
    list(APPEND MILO_TARGETS rb3-app)
    # RB3_NATIVE_PRESENCEMGR: the real PresenceMgr.cpp is linked (App::App calls
    # ThePresenceMgr.Init()), so GamePanel.cpp's native SetSongID stub is off.
    # RB3_NATIVE_AUDITION: AuditionMgr.cpp and AuditionSessionPanel.cpp are
    # linked, so MetaPanel::Init registers AuditionSessionPanel as retail does
    # (rb3-render compiles MetaPanel.cpp without them and keeps skipping it).
    # RB3_NATIVE_PROFILEPICTURE: ProfilePicture_Xbox.cpp is linked, so
    # ProfilePicture.cpp's state machine (Update/Poll/Succeed/Fail) is compiled
    # (other native targets compile that TU without the Xbox half).
    # RB3_NATIVE_SYSTEM_NET_MGRS: NetCacheMgr_Xbox.cpp is linked, so the native
    # SystemInit runs retail's NetCacheMgrInit and ThePlatformMgr.Init (System.cpp).
    # RB3_NATIVE_APP: this target runs the real App::Init, which constructs
    # TheNet (session, searcher, sync store, TheServer), TheGameMicManager and
    # TheSaveLoadMgr, and links GamePanel.cpp (TheGamePanel). Game-layer TUs that
    # the headless harnesses (rb3-score*, rb3-vocal*, rb3-harmony, rb3-render) also
    # compile run their retail subscriptions to those objects only here
    # (lane skipped, docs/decomp/NATIVE_SKIPPED_RETAIL_BLOCKS_2026-11-22.md).
    # RB3_NATIVE_HAS_BEATMATCHER (gemwalk): RB3_APP_SOURCES links
    # beatmatch/BeatMatcher.cpp, and GemPlayer's ctor hands its BeatMatcher to
    # SongData::AddBeatMatcher, so SongData.cpp must compile its BeatMatcher
    # loops (PostLoad / AddTrack / dynamic add) here; without the define the
    # first guitar or drum player hits AddBeatMatcher's MILO_FAIL.
    target_compile_definitions(rb3-app PRIVATE RB3_ENGINE_RENDER=1 RB3_NATIVE_PRESENCEMGR
        RB3_NATIVE_AUDITION RB3_NATIVE_PROFILEPICTURE RB3_NATIVE_SYSTEM_NET_MGRS
        RB3_NATIVE_APP RB3_NATIVE_HAS_BEATMATCHER)
    target_include_directories(rb3-app PRIVATE ${REPO_ROOT}/src/system/speex/include)
    target_link_libraries(rb3-app PRIVATE milo-engine ZLIB::ZLIB)
    get_target_property(_rb3_xma_decoder milo-engine MILO_ENGINE_XMA_DECODER)
    if(_rb3_xma_decoder)
        # Waypoint.cpp hosts SampleData.cpp through the retail scatter includes.
        # Only the app target that links the native XMA decoder needs this define.
        set_property(SOURCE ${REPO_ROOT}/src/system/char/Waypoint.cpp APPEND
            PROPERTY COMPILE_DEFINITIONS "$<$<STREQUAL:$<TARGET_PROPERTY:NAME>,rb3-app>:HX_FFMPEG=1>")
    endif()
    # These wrappers handle symbol interning, the bounded App::Run loop,
    # deterministic test runs and the boot gates.
    file(STRINGS ${CMAKE_SOURCE_DIR}/src/rb3_app_gates.txt _rb3_app_gate_syms)
    set(_rb3_app_wrap_syms _ZN6Symbol4InitEv _Z10SystemPollb _Z8SeedRandi
        _ZNSt6chrono3_V212steady_clock3nowEv
        _Z10ThreadCallPFivEPFviE _Z10ThreadCallP14ThreadCallback
        _Z14ThreadCallPollv _Z13DataInitFuncsv ${_rb3_app_gate_syms})
    if(APPLE)
        target_sources(rb3-app PRIVATE src/rb3_app_packed_content.cpp)
        target_link_libraries(rb3-app PRIVATE sqlite3)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Packed DLC (an STFS container plus tools/rb3_dlc_import.py's index),
        # read through fopencookie; File_Native/AsyncFile_Native gate on __linux__.
        find_package(SQLite3 REQUIRED)
        target_sources(rb3-app PRIVATE src/rb3_app_packed_content.cpp)
        target_link_libraries(rb3-app PRIVATE SQLite::SQLite3)
    endif()
    if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # Remote DLC packs streamed from tools/rb3_dlc/dlc_server.py (opt-in at
        # run time with RB3_DLC_URL). The system libcurl: macOS ships it in the
        # SDK, Linux distros as libcurl. Without it rb3-app builds as before.
        find_package(CURL QUIET)
        if(CURL_FOUND)
            target_sources(rb3-app PRIVATE src/rb3_app_remote_dlc.cpp)
            target_link_libraries(rb3-app PRIVATE CURL::libcurl)
            target_compile_definitions(rb3-app PRIVATE RB3_REMOTE_DLC=1)
        else()
            message(STATUS "rb3-app: libcurl not found, remote DLC (RB3_DLC_URL) compiled out")
        endif()
    endif()
    if(APPLE)
        # ld64 has no --wrap. Redirect rb3-app's undefined references
        # after compilation, including the libc++ spelling of steady_clock.
        list(TRANSFORM _rb3_app_wrap_syms REPLACE
            "^_ZNSt6chrono3_V212steady_clock3nowEv$"
            "_ZNSt6chrono3_V212steady_clock3nowEv=_ZNSt3__16chrono12steady_clock3nowEv")
        set(_rb3_app_wrap_tool "${REPO_ROOT}/tools/rb3_app_macho_wrap.py")
        set_property(TARGET rb3-app PROPERTY CXX_COMPILER_LAUNCHER
            "${Python3_EXECUTABLE};${_rb3_app_wrap_tool};${_rb3_app_wrap_syms};--")
        set_property(TARGET rb3-app APPEND PROPERTY LINK_DEPENDS "${_rb3_app_wrap_tool}")
    elseif(EMSCRIPTEN)
        # wasm-ld has --wrap; emcc picks its own linker.
        milo_engine_apply_web_target_options(rb3-app)
        target_compile_definitions(rb3-app PRIVATE HX_WEB=1)
        target_link_options(rb3-app PRIVATE -Wl,--error-limit=0
            "SHELL:-Wl,--allow-undefined" -sMAXIMUM_MEMORY=2GB)
        # rb3x_pre.js stages the disc/TU5 headers in MEMFS and sets argv/env
        # (native/web/server.py serves the data); the ark bytes come over HTTP
        # Range from ArkRead_Native.cpp. Last EXPORTED_RUNTIME_METHODS wins.
        target_link_options(rb3-app PRIVATE
            "SHELL:--pre-js ${CMAKE_SOURCE_DIR}/web/rb3x_pre.js"
            -lidbfs.js  # /content (saves) persists in IndexedDB
            -sEXPORTED_RUNTIME_METHODS=[\"ccall\",\"cwrap\",\"FS\",\"ENV\",\"addRunDependency\",\"removeRunDependency\"])
        set_property(TARGET rb3-app APPEND PROPERTY LINK_DEPENDS "${CMAKE_SOURCE_DIR}/web/rb3x_pre.js")
        # RB3X_WEB_RELEASE: the served build (scripts/web/build.sh --release), as
        # rb3's RB3_WEB_RELEASE: no DWARF (-g0; the name section stays, so a CPU
        # profile and a CDP stack still show real frames), no JS ASSERTIONS and no
        # stack-overflow instrumentation. The engine helper's -g2/-sASSERTIONS=1/
        # -sSTACK_OVERFLOW_CHECK=2 come earlier on the link line; the last wins.
        # Link-only: the objects are the same as the debug build's (both -O3).
        option(RB3X_WEB_RELEASE "rb3-app web: release link (-g0, no ASSERTIONS)" OFF)
        if(RB3X_WEB_RELEASE)
            target_link_options(rb3-app PRIVATE -g0 --profiling-funcs
                -sASSERTIONS=0 -sSTACK_OVERFLOW_CHECK=0)
        endif()
        foreach(_g IN LISTS _rb3_app_wrap_syms)
            target_link_options(rb3-app PRIVATE -Wl,--wrap=${_g})
        endforeach()
    else()
        target_link_options(rb3-app PRIVATE -fuse-ld=lld -Wl,--error-limit=0)
        foreach(_g IN LISTS _rb3_app_wrap_syms)
            target_link_options(rb3-app PRIVATE -Wl,--wrap=${_g})
        endforeach()
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${CMAKE_SOURCE_DIR}/src/rb3_app_gates.txt)
endif()
foreach(_t IN LISTS MILO_TARGETS)
target_compile_options(${_t} PRIVATE ${MS_COMPAT_FLAGS} ${ATOMIC_COMPAT_FLAGS} ${DECOMP_FLAGS}
    -ffunction-sections -fdata-sections)
# --gc-sections, for the same reason rb3-score2/3/4 use it: 162 newly-compiled
# TUs reference a great deal of code that the LOAD path never reaches (render
# methods, editor/EditMode paths, gesture/dance/flow/synth neighbours pulled in
# through scatter-includes). Without GC every one of those references has to be
# satisfied by a stub, and every stub is a place where real behaviour can be
# silently replaced by a no-op. Letting the linker drop the unreachable code
# instead means the stub list below is only what the load path ACTUALLY touches
# -- which is the difference between a stub list you can audit and one you
# cannot.
target_link_options(${_t} PRIVATE ${RB3_DEAD_STRIP})

# --- -Werror opt-in exemptions, with the triage that earned each one ---------
# The DECOMP_WARNINGS policy at the top of this file was MEASURED to produce
# zero diagnostics -- across the 251 TUs that were in the build AT THE TIME.
# rb3-milo adds 162 TUs that measurement never covered, and four of them trip an
# opt-in. That is the policy working, not the policy being wrong: each site
# below is a real finding. But three of the four are inside MATCHED bodies,
# where "fixing" it is a match A/B with its own objdiff evidence -- not
# something X2 gets to do on the way past. So they are exempted PER TU, with the
# verdict recorded, and listed in docs/plans/x2-object-graph-load-2026-08-01.md
# as owed work. The policy stays fully armed everywhere else, including on the
# other 158 new TUs.
#
# The ONE that was fixed instead of exempted is char/Character.cpp's
# `drawMode == 4`: see char/Character.h's kCharDrawShadow -- a missing
# enumerator meant clang folded the shadow dispatch to false, so character
# shadows were dead natively. Adding the enumerator is provably codegen-neutral
# for X360, so it did not need an exemption.
# NB the exemption goes on rndobj/Console.cpp, not on MultiMesh.cpp: Console.cpp
# unconditionally scatter-includes rndobj/MultiMesh.cpp, so ScatterIncludes
# prunes MultiMesh from standalone compilation and the diagnostic is emitted
# from Console's TU. (It was on MultiMesh.cpp until Console.cpp came off the
# exclude list -- a nice illustration that scatter-includes move diagnostics as
# well as symbols.)
set_source_files_properties(${REPO_ROOT}/src/system/rndobj/Console.cpp
    TARGET_DIRECTORY ${_t} PROPERTIES COMPILE_OPTIONS "-Wno-self-assign")
#   MultiMesh.cpp:363  `proxy = proxy;` -- a no-op store, almost certainly a
#   decomp device to pin the variable's storage. Harmless (proxy is initialized
#   to nullptr at :354). ⚠ BUT the loop above it assigns `proxy = sit->first`
#   on EVERY iteration and only breaks on a match, so after a full non-matching
#   scan `proxy` holds the LAST pool entry rather than null -- and the
#   `if (!proxy)` at :364 then does not fire. That is a separate, real logic
#   defect; it is off the load path (EditMode-only collision picking) and is
#   recorded for triage, not patched here.

set_source_files_properties(${REPO_ROOT}/src/system/rndobj/Mat_NG.cpp
    TARGET_DIRECTORY ${_t} PROPERTIES
    COMPILE_OPTIONS "-Wno-tautological-constant-out-of-range-compare")
#   Mat_NG.cpp:145  `cur == 6` where cur is RndRenderState::ClampMode -- and
#   rnddx9/RenderState.h:16 declares `enum ClampMode {};`, i.e. EMPTY. It is a
#   placeholder in the DX9 backend header, so EVERY comparison and every
#   `(ClampMode)N` cast in the tree is trivially out of range. NOT a real dead
#   branch (unlike the Character one) -- an artifact of a stub enum in a
#   directory the port replaces wholesale. Fix belongs with rnddx9, or vanishes
#   when X3 swaps in the engine's render state.

set_source_files_properties(
    ${REPO_ROOT}/src/system/rndobj/Text.cpp
    ${REPO_ROOT}/src/system/char/CharClipDisplay.cpp
    TARGET_DIRECTORY ${_t} PROPERTIES
    COMPILE_OPTIONS "-Wno-sometimes-uninitialized")
set_source_files_properties(${REPO_ROOT}/src/system/rndobj/Font.cpp
    TARGET_DIRECTORY ${_t} PROPERTIES COMPILE_OPTIONS "-Wno-uninitialized")
#   Font.cpp:341-355  RndFont::Load's rev<4 branch declares `float w, h;` and
#   then SHADOWS them with `int w, h;` inside the nested `if (d.rev < 2)`. Only
#   the shadowing pair is ever written, so on the rev==2/3 path the OUTER w/h
#   are read uninitialized at :354-355 to divide the bitmap dimensions. Reads
#   like the same transcription artifact as CharClipDisplay: retail almost
#   certainly had one pair of variables. rev<4 fonts do not appear in these
#   assets, so it is reported rather than patched -- fixing it is a match A/B.
#   Text.cpp:245  `int fixedLength;` is only assigned when rev > 0xB, but is
#   read unconditionally three lines later (two MILO_ASSERTs and
#   `mFixedLength = fixedLength`). For a rev in (8, 0xB] RndText::Load stores
#   garbage. Plausibly FAITHFUL -- retail's own Load has the same shape -- so it
#   wants the retail-bytes triage before anyone touches it. Not hit by these assets
#   (rev is far newer).
#   CharClipDisplay.cpp:201  worse, and probably NOT faithful: the function
#   declares `RndTransformable *data` TWICE, once at :213 and once at :219, and
#   `goto drawIKData` at :214 jumps into the second one's scope PAST its
#   initializer. On the goto path the `data` read at :222 is uninitialized.
#   That reads like a transcription artifact of a single outer-scope variable in
#   retail. Off the load path (an editor/debug display draw), but it is a live
#   uninitialized pointer read the moment anything calls it.
target_compile_definitions(${_t} PRIVATE HX_NATIVE=1 MILO_DEBUG=1 _DEBUG=1)
target_include_directories(${_t} SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_include_directories(${_t} PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${REPO_ROOT}/src
    ${REPO_ROOT}/src/system
    # NOT because band3/ or network/ code is compiled here -- none is. Two fork
    # TUs scatter-include a band3 TU (char/CharBonesMeshes.cpp:213 <-
    # bandtrack/GemManager.cpp, ui/UIList.cpp:1084 <- bandtrack/GemTrack.cpp),
    # and those includees resolve their own headers through these roots.
    ${REPO_ROOT}/src/band3
    ${REPO_ROOT}/src/network
    ${MILO_ENGINE_PATH}/src)   # header-only: platform/NativeSettings.h
target_link_libraries(${_t} PRIVATE Threads::Threads ZLIB::ZLIB)
endforeach()

else()
    message(WARNING
        "[X2] no milo-native-engine at ${MILO_ENGINE_PATH} — skipping rb3-milo. "
        "rndobj/Cam.cpp includes its header-only platform/NativeSettings.h under "
        "#ifdef HX_NATIVE. Other targets are unaffected.")
endif()
