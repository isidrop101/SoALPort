# Skies of Arcadia Legends -- native 64-bit Linux build on Aurora.  How to build: README.md.
#
# Separate from the decompilation's own (matching) build.  Without FETCHCONTENT_SOURCE_DIR_AURORA / _MUSYX, CMake clones the pinned
# commits below into the build folder; with them it uses your clones and warns when they are at another commit.
cmake_minimum_required(VERSION 3.25)
project(soa_port LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if (NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "the SoA port is 64-bit only")
endif ()
if (NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
  message(WARNING "game C is checked with clang (port/tools/hostcheck.py); other compilers are untested")
endif ()

# The decompilation: $SOAL_DECOMP, else next to this repository.  $SOAL_TOOLS, optional: the tables of the tracker.  Both can stand in
# local.env; port/tools/soapaths.py follows the same rules.
set(SOA_PORT ${CMAKE_CURRENT_SOURCE_DIR})
if (EXISTS ${SOA_PORT}/../local.env)
  file(STRINGS ${SOA_PORT}/../local.env _lines REGEX "^[A-Z_]+=")
  foreach (_l IN LISTS _lines)
    string(REGEX MATCH "^([A-Z_]+)=(.*)$" _ "${_l}")
    if (NOT DEFINED ENV{${CMAKE_MATCH_1}})
      set(ENV{${CMAKE_MATCH_1}} "${CMAKE_MATCH_2}")
    endif ()
  endforeach ()
endif ()
set(_decomp "$ENV{SOAL_DECOMP}")
set(_tools "$ENV{SOAL_TOOLS}")
if (NOT _decomp)
  set(_decomp ${SOA_PORT}/../../SoALDecomp)
endif ()
get_filename_component(SOA_DECOMP "${_decomp}" REALPATH)   # the decomp itself
get_filename_component(SOA_ROOT "${SOA_PORT}/../.patched" ABSOLUTE)   # the same with port/patches/ on it (port/tools/patches.py)
if (NOT EXISTS ${SOA_DECOMP}/configure.py)
  message(FATAL_ERROR "soa: no decompilation at ${SOA_DECOMP}: clone it there or set SOAL_DECOMP")
endif ()
set(ENV{SOAL_DECOMP} ${SOA_DECOMP})
if (_tools AND EXISTS ${_tools}/docs/data)
  get_filename_component(SOA_TOOLS "${_tools}" REALPATH)
  set(ENV{SOAL_TOOLS} ${SOA_TOOLS})
else ()
  set(SOA_TOOLS "")
  message(STATUS "soa: no $SOAL_TOOLS: the collectible tracker and the loot list are left out")
endif ()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
# One build folder = one version of the game.  The tools read it from the environment (port/tools/soapaths.py).
set(SOA_VERSION GEAE8P CACHE STRING "GEAE8P (America), GEAJ8P (Japan) or GEAP8P (Europe)")
set_property(CACHE SOA_VERSION PROPERTY STRINGS GEAE8P GEAJ8P GEAP8P)
set(ENV{SOA_VERSION} ${SOA_VERSION})
set(SOA_PY ${CMAKE_COMMAND} -E env SOA_VERSION=${SOA_VERSION} SOAL_DECOMP=${SOA_DECOMP} SOAL_TOOLS=${SOA_TOOLS} ${Python3_EXECUTABLE})   # for the commands that run at build time

# ---- pinned dependencies  ------------------------------------------------------
set(SOA_AURORA_COMMIT 3227d76c60e1e782ca576610bce61c9e7744d8be)
set(SOA_MUSYX_COMMIT  dc56c921528821209a8b53029114e5443435f40d)
# Signalsmith Stretch (MIT, header-only) + its Linear dependency (MIT), the time-stretch of "Speed up, keep pitch";
# only compiled into port/sdk/audio_stretch.cpp.  Stretch's own CMakeLists fetches Linear 0.6.4 unless the target exists: declared
# here at the same commit so both are pinned.  FETCHCONTENT_SOURCE_DIR_SIGNALSMITH-STRETCH / -LINEAR reuse local clones.
set(SOA_STRETCH_COMMIT a670068d9aeb64913331d5cc29337b19a457a7df)
set(SOA_LINEAR_COMMIT  de55e6a50ffcf6f8f43f649692d94691c7025151)
include(FetchContent)
FetchContent_Declare(aurora
  GIT_REPOSITORY https://github.com/encounter/aurora.git
  GIT_TAG ${SOA_AURORA_COMMIT}
  GIT_SHALLOW FALSE)
FetchContent_Declare(musyx
  GIT_REPOSITORY https://github.com/AxioDL/musyx.git
  GIT_TAG ${SOA_MUSYX_COMMIT}
  GIT_SHALLOW FALSE)

FetchContent_Declare(signalsmith-linear
  GIT_REPOSITORY https://github.com/Signalsmith-Audio/linear.git
  GIT_TAG ${SOA_LINEAR_COMMIT}
  GIT_SHALLOW FALSE)
FetchContent_Declare(signalsmith-stretch
  GIT_REPOSITORY https://github.com/Signalsmith-Audio/signalsmith-stretch.git
  GIT_TAG ${SOA_STRETCH_COMMIT}
  GIT_SHALLOW FALSE)

set(AURORA_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
set(AURORA_ENABLE_RMLUI OFF CACHE BOOL "" FORCE)
set(SDL_X11_XTEST ON CACHE BOOL "")        # needs the headers of libXtst
set(MUSYX_ENABLE_SDL ON CACHE BOOL "" FORCE)       # hw_pc_sdl.c: render thread -> SDL3 stream
set(MUSYX_ENABLE_DEBUGGER ON CACHE BOOL "" FORCE)  # OFF does not link upstream (unguarded calls)
FetchContent_MakeAvailable(aurora musyx signalsmith-linear signalsmith-stretch)

foreach (pair aurora:AURORA musyx:MUSYX signalsmith-linear:LINEAR signalsmith-stretch:STRETCH)
  string(REPLACE ":" ";" pair ${pair})
  list(GET pair 0 dep)
  list(GET pair 1 DEP)
  execute_process(COMMAND git -C "${${dep}_SOURCE_DIR}" rev-parse HEAD
    OUTPUT_VARIABLE _head OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if (NOT _head STREQUAL SOA_${DEP}_COMMIT)
    message(WARNING "${dep} at '${_head}', pinned ${SOA_${DEP}_COMMIT}")
  endif ()
endforeach ()

# ---- the port's patches on the decomp ----------------------------------------
execute_process(COMMAND ${Python3_EXECUTABLE} ${SOA_PORT}/tools/patches.py check RESULT_VARIABLE _rc)
if (NOT _rc EQUAL 0)
  message(FATAL_ERROR "soa: port/patches/ does not fit the decomp (see above)")
endif ()
file(GLOB_RECURSE _patches CONFIGURE_DEPENDS RELATIVE ${SOA_PORT}/patches ${SOA_PORT}/patches/*.patch)
foreach (_p ${_patches})
  string(REGEX REPLACE "\\.patch$" "" _f ${_p})
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SOA_PORT}/patches/${_p} ${SOA_DECOMP}/${_f})
endforeach ()

# ---- the game + Ninja C (the code-only build's list) ------------------------
execute_process(COMMAND ${Python3_EXECUTABLE} ${SOA_PORT}/tools/srclist.py ${CMAKE_BINARY_DIR}/sources.cmake COMMAND_ERROR_IS_FATAL ANY)
include(${CMAKE_BINARY_DIR}/sources.cmake)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${SOA_ROOT}/configure.py ${SOA_PORT}/tools/srclist.py ${SOA_PORT}/tools/portsrc.py)

# Files that host clang rejects are skipped; their functions become abort-on-call
# stubs at link.  Re-run cmake to refresh.
option(SOA_SKIP_BROKEN "skip game TUs that fail port/tools/hostcheck.py" ON)
set(SOA_BROKEN_LIST ${CMAKE_BINARY_DIR}/hostcheck_failing.txt)
# In-game text is never in the repository: <file>_text.inc comes from your main.dol (dol_text.py of the decomp), into the directory
# the decomp's ninja writes too (portsrc.game_cflags has it).  Before hostcheck, which would skip a file whose header is missing.
file(GLOB _text_specs CONFIGURE_DEPENDS ${SOA_DECOMP}/config/${SOA_VERSION}/text/*.txt)
foreach (_spec ${_text_specs})
  get_filename_component(_tu ${_spec} NAME_WE)
  execute_process(COMMAND ${Python3_EXECUTABLE} ${SOA_DECOMP}/tools/gamedata/dol_text.py ${_spec}
      ${SOA_DECOMP}/build/${SOA_VERSION}/include/${_tu}_text.inc --dol ${SOA_DECOMP}/orig/${SOA_VERSION}/sys/main.dol RESULT_VARIABLE _rc)
  if (NOT _rc EQUAL 0)
    message(FATAL_ERROR "soa: dol_text.py failed on ${_spec} (needs orig/${SOA_VERSION}/sys/main.dol)")
  endif ()
endforeach ()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_text_specs} ${SOA_DECOMP}/tools/gamedata/dol_text.py)
# Same for the data tables: the repository has their description, dol_data.py writes the rows from your main.dol.
execute_process(COMMAND ${Python3_EXECUTABLE} ${SOA_DECOMP}/tools/gamedata/dol_data.py files OUTPUT_VARIABLE _data_files)
string(REGEX REPLACE "\n+" ";" _data_files "${_data_files}")
list(REMOVE_ITEM _data_files "")
list(TRANSFORM _data_files PREPEND ${SOA_DECOMP}/)
file(GLOB _data_headers CONFIGURE_DEPENDS ${SOA_DECOMP}/include/*/data/*.h)
# 4 at a time: one after the other they take most of the configure step
file(WRITE ${CMAKE_BINARY_DIR}/data_files.txt "")
foreach (_data ${_data_files})
  file(APPEND ${CMAKE_BINARY_DIR}/data_files.txt "${_data}\n")
endforeach ()
execute_process(COMMAND xargs -P4 -d "\\n" -I{} ${Python3_EXECUTABLE} ${SOA_DECOMP}/tools/gamedata/dol_data.py gen {} ${SOA_DECOMP}/build/${SOA_VERSION}/include
    --version ${SOA_VERSION} --dol ${SOA_DECOMP}/orig/${SOA_VERSION}/sys/main.dol
  INPUT_FILE ${CMAKE_BINARY_DIR}/data_files.txt RESULT_VARIABLE _rc)
if (NOT _rc EQUAL 0)
  message(FATAL_ERROR "soa: dol_data.py failed (needs orig/${SOA_VERSION}/sys/main.dol)")
endif ()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_data_files} ${_data_headers} ${SOA_DECOMP}/tools/gamedata/dol_data.py)

# Hooked functions called from their own file: these files are compiled as generated copies that call the hook (--wrap does not reach there).
execute_process(COMMAND ${Python3_EXECUTABLE} ${SOA_PORT}/tools/wraproute.py gen ${CMAKE_CURRENT_BINARY_DIR}/routed
  OUTPUT_VARIABLE _routed OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _rc)
if (NOT _rc EQUAL 0)
  message(FATAL_ERROR "soa: port/tools/wraproute.py failed (port/cmake/routes.txt)")
endif ()
string(REPLACE "\n" ";" _routed "${_routed}")
foreach (_r ${_routed})
  string(REPLACE "\t" ";" _r "${_r}")
  list(GET _r 0 _src)
  if (_src MATCHES "^port/")
    set(_src ${SOA_PORT}/../${_src})
    get_filename_component(_src ${_src} ABSOLUTE)
  else ()
    set(_src ${SOA_ROOT}/${_src})
  endif ()
  list(GET _r 1 _dst)
  if (NOT _src IN_LIST SOA_GAME_SOURCES)
    message(FATAL_ERROR "soa: routes.txt: ${_src} is not in the source list")
  endif ()
  list(TRANSFORM SOA_GAME_SOURCES REPLACE "^${_src}$" "${_dst}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_src})
endforeach ()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/routes.txt ${CMAKE_CURRENT_SOURCE_DIR}/tools/wraproute.py)

set(SOA_SKIPPED "")
if (SOA_SKIP_BROKEN)
  execute_process(COMMAND ${Python3_EXECUTABLE} ${SOA_PORT}/tools/hostcheck.py -j 4
      --clang ${CMAKE_C_COMPILER} --failing ${SOA_BROKEN_LIST}
    RESULT_VARIABLE _rc)
  if (_rc EQUAL 0)
    file(STRINGS ${SOA_BROKEN_LIST} _broken)
    foreach (f ${_broken})
      list(REMOVE_ITEM SOA_GAME_SOURCES ${SOA_ROOT}/${f})   # a file of the decomp, or an override of port/
      string(REGEX REPLACE "^port/" "" _own ${f})
      list(REMOVE_ITEM SOA_GAME_SOURCES ${SOA_PORT}/${_own})
      list(APPEND SOA_SKIPPED ${f})
    endforeach ()
  endif ()
endif ()
list(LENGTH SOA_GAME_SOURCES _n)
list(LENGTH SOA_SKIPPED _s)
message(STATUS "soa: ${_n} game/Ninja TUs, ${_s} skipped (host compile errors)")

add_library(soa_game STATIC ${SOA_GAME_SOURCES})
target_compile_options(soa_game PRIVATE ${SOA_GAME_CFLAGS})
# port/gameview: PC-only game files compiled with the game's flags + headers: accessors, so port/sdk can read
# game structures without copying their host offsets, and the host fixes that need the game's types (texheap.c, sbai.c).
file(GLOB SOA_GAMEVIEW_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/gameview/*.c)
target_sources(soa_game PRIVATE ${SOA_GAMEVIEW_SOURCES})
# port/qol: the options that change how the game plays, off until the Esc menu turns them on (port/qol/README.md).
# qol/game = game files (like gameview), qol/host = host code (like sdk).
file(GLOB SOA_QOL_GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/qol/game/*.c)
target_sources(soa_game PRIVATE ${SOA_QOL_GAME_SOURCES})

# ---- region C replacement: adapters + hand-written gaps ---------------------
file(GLOB SOA_SDK_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sdk/*.c
     ${CMAKE_CURRENT_SOURCE_DIR}/sdk/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/qol/host/*.c ${CMAKE_CURRENT_SOURCE_DIR}/qol/host/*.cpp)
add_library(soa_sdk OBJECT ${SOA_SDK_SOURCES})
# the 4-byte pointer slots (port/include/hooks/nj_ptr.h); no vectorizer: port/tools/portsrc.py game_cflags
target_compile_options(soa_sdk PRIVATE $<$<COMPILE_LANGUAGE:C>:-fms-extensions> $<$<COMPILE_LANGUAGE:C>:-fno-vectorize>
                       $<$<COMPILE_LANGUAGE:C>:-fno-slp-vectorize>)
# port/sdk sees AURORA's dolphin headers (it adapts to them), never the decomp's.
target_link_libraries(soa_sdk PUBLIC aurora::core aurora::os aurora::gx aurora::vi
  aurora::pad aurora::si aurora::mtx aurora::dvd aurora::card musyx signalsmith-stretch)
string(SUBSTRING ${SOA_VERSION} 0 4 _code)
target_compile_definitions(soa_sdk PRIVATE TARGET_PC=1 SOA_VERSION="${SOA_VERSION}" SOA_VERSION_CODE="${_code}"
  SOA_VERSION_JP=$<STREQUAL:${SOA_VERSION},GEAJ8P> SOA_VERSION_EU=$<STREQUAL:${SOA_VERSION},GEAP8P>)
target_include_directories(soa_sdk PRIVATE ${aurora_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/sdk)

set(SOA_LIBS aurora::core aurora::os aurora::gx aurora::vi aurora::pad
  aurora::si aurora::mtx aurora::dvd aurora::card musyx)

# ---- initialised data (port/tools/data2c.py) -------------------------------
# From your main.dol + the decomp's split of it (build/${SOA_VERSION}/config.json and
# asm/ must exist: run `ninja` in the decomp first).  Build folder only: game data is
# never committed.  Emitted at BUILD time, after musyx: labels that musyx
# defines itself are passed as --external-defs and skipped.  The file NAMES are
# learned at configure time (a dry emit); re-run cmake if the split changes.
set(SOA_DATA2C "${SOA_PORT}/tools/data2c.py" CACHE FILEPATH "DATA2C generator")
set(SOA_DOL "${SOA_ROOT}/orig/${SOA_VERSION}/sys/main.dol" CACHE FILEPATH "the user's main.dol")
set(SOA_DATA_DIR ${CMAKE_BINARY_DIR}/data)
set(SOA_DATA_C "")
if (EXISTS ${SOA_DATA2C} AND EXISTS ${SOA_DOL} AND EXISTS ${SOA_ROOT}/build/${SOA_VERSION}/config.json)
  set(_probe ${CMAKE_BINARY_DIR}/data.probe)
  file(REMOVE_RECURSE ${_probe})
  execute_process(COMMAND ${Python3_EXECUTABLE} ${SOA_DATA2C} emit --dol ${SOA_DOL}
      --out ${_probe} --target pc --root ${SOA_ROOT}
      --aurora-include ${aurora_SOURCE_DIR}/include
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
  string(STRIP "${_out}" _out)
  message(STATUS "soa: (probe) ${_out}")
  if (_rc EQUAL 0)
    file(GLOB _names RELATIVE ${_probe} ${_probe}/d2c_*.c)
    foreach (f ${_names})
      list(APPEND SOA_DATA_C ${SOA_DATA_DIR}/${f})
    endforeach ()
  else ()
    message(WARNING "data2c failed (rc ${_rc}); all data falls back to gen_stubs' zero placeholders")
  endif ()
  file(REMOVE_RECURSE ${_probe})
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SOA_DATA2C} ${SOA_DOL})
else ()
  message(WARNING "soa: no data2c/DOL/dtk split -- all data is zero-filled placeholders (gen_stubs)")
endif ()
if (SOA_DATA_C)
  set(_ext ${CMAKE_BINARY_DIR}/gen/musyx_defs.txt)
  add_custom_command(OUTPUT ${SOA_DATA_C} ${SOA_DATA_DIR}/d2c_types.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/gen
    # + Aurora's GX library: a GX data label with the SDK's name (GXNtsc480IntDf) is Aurora's own object on
    # the PC, not a second copy from main.dol.
    # GX only: skipping a label Aurora's OS library defines pulls its OSAlloc object into the
    # link, which then clashes with the game's own heap code (src/game/sys/sys_os_heap.c).
    COMMAND sh -c "out=\"$1\"; shift; for a in \"$@\"; do nm --defined-only -j -g \"$a\"; done | grep -v ':$' | sort -u > \"$out\"" sh
            ${_ext} $<TARGET_FILE:musyx> $<TARGET_FILE:aurora::gx>
    COMMAND ${SOA_PY} ${SOA_DATA2C} emit --dol ${SOA_DOL} --out ${SOA_DATA_DIR}
            --target pc --root ${SOA_ROOT} --external-defs ${_ext}
            --aurora-include ${aurora_SOURCE_DIR}/include
    # a unit whose every label is external is not written: keep ninja's outputs whole
    COMMAND ${CMAKE_COMMAND} -E touch ${SOA_DATA_C}
    DEPENDS musyx aurora::gx ${SOA_DATA2C} ${SOA_DOL} ${SOA_ROOT}/build/${SOA_VERSION}/config.json
            ${SOA_PORT}/data/d2c_hand.h ${SOA_PORT}/data/types.tsv ${SOA_PORT}/data/types.GEAJ8P.tsv ${SOA_PORT}/data/types.GEAP8P.tsv
    COMMENT "data2c: initialised data from main.dol (musyx/Aurora-GX-owned labels skipped)"
    VERBATIM)
endif ()
if (SOA_DATA_C)
  add_library(soa_data OBJECT ${SOA_DATA_C})
  target_compile_options(soa_data PRIVATE -std=gnu11 -fno-common -fno-builtin -w)
  set(SOA_DATA_OBJS $<TARGET_OBJECTS:soa_data>)
else ()
  add_library(soa_data INTERFACE)
  set(SOA_DATA_OBJS "")
endif ()

# ---- generated abort-on-call stubs + zero data for whatever is still missing -
# gen_stubs.py reads the undefined symbols of soa_game, subtracts everything the
# other libraries (and libc/libm) define, and writes weak definitions.
set(SOA_STUBS_C ${CMAKE_BINARY_DIR}/gen/soa_stubs.c)
add_custom_command(OUTPUT ${SOA_STUBS_C}
  COMMAND ${SOA_PY} ${SOA_PORT}/tools/gen_stubs.py
    --out ${SOA_STUBS_C}
    --game $<TARGET_FILE:soa_game> ${SOA_DATA_OBJS}
    --lib $<TARGET_OBJECTS:soa_sdk> $<TARGET_FILE:musyx>
      $<TARGET_FILE:aurora_core> $<TARGET_FILE:aurora_os> $<TARGET_FILE:aurora_gx>
      $<TARGET_FILE:aurora_vi> $<TARGET_FILE:aurora_pad> $<TARGET_FILE:aurora_si>
      $<TARGET_FILE:aurora_mtx> $<TARGET_FILE:aurora_dvd> $<TARGET_FILE:aurora_card>
  DEPENDS soa_game soa_sdk soa_data musyx ${SOA_PORT}/tools/gen_stubs.py
          ${SOA_ROOT}/config/${SOA_VERSION}/symbols.txt
  COMMENT "gen_stubs.py: abort-on-call stubs for unresolved game symbols"
  COMMAND_EXPAND_LISTS VERBATIM)

# ---- the tables of the collectible tracker and the loot list (port/tools/trackgen.py), empty without $SOAL_TOOLS -
set(SOA_TRACKER_C ${CMAKE_BINARY_DIR}/gen/tracker_data.c)
set(_trk "")
if (SOA_TOOLS)
  foreach (_f docs/data/zones.json docs/data/chests.tsv docs/data/moonfish.tsv docs/data/chams.tsv docs/data/area_loot.tsv
              docs/data/discoveries.tsv docs/data/guide.json notes/discovery_gates.tsv notes/discovery_gate_flags.tsv)
    list(APPEND _trk ${SOA_TOOLS}/${_f})
  endforeach ()
endif ()
add_custom_command(OUTPUT ${SOA_TRACKER_C}
  COMMAND ${SOA_PY} ${SOA_PORT}/tools/trackgen.py --out ${SOA_TRACKER_C}
  DEPENDS ${SOA_PORT}/tools/trackgen.py ${_trk}
  COMMENT "trackgen.py: tables of the tracker and the loot list"
  VERBATIM)

add_executable(soa ${SOA_STUBS_C} ${SOA_TRACKER_C} $<TARGET_OBJECTS:soa_sdk> ${SOA_DATA_OBJS})
target_include_directories(soa PRIVATE ${aurora_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/sdk)
target_link_libraries(soa PRIVATE soa_game ${SOA_LIBS} m)
target_link_options(soa PRIVATE -rdynamic)
# --wrap hooks of the PORT (port/sdk, port/gameview): host adapters and fixes, always in effect.
# The first ones: port/sdk/audio_pc.c (the SDL3 stream around sndInit, the DVD read callbacks under the "interrupts
# disabled" lock, the byte order of the streamer's ADPCM coefficients).
set(SOA_PORT_WRAPS gfxDrawTexture2D gfxDrawTexStrip sndInit sndQuit sndSetHooks DVDReadAsyncPrio
  sndStreamADPCMParameter sndPushGroup
  # discoveries for the tracker's compass (discovery.cpp)
  fldAct_fldHakken fldAct_fldHakken2 fldAct_fldManshipD
  # musyx `bool` returns the game reads as 32-bit (audio_pc.c SOA_BOOL_WRAP)
  sndPopGroup sndSeqGetValid sndSeqSetMidiCtrl
  sndStreamActivate sndAuxCallbackPrepareReverbHI
  sndAuxCallbackShutdownReverbHI sndAuxCallbackUpdateSettingsReverbHI
  sndAuxCallbackPrepareChorus sndAuxCallbackShutdownChorus
  # the Esc menu's Music / Effects / Voice volumes (audio_pc.c)
  sndSeqVolume sndStreamMixParameterEx
  # the "only the BGM" speed mode answers "finished" to the game's sound waits
  sndStreamBusy
  # PADStatus is 12 bytes in the game, 16 in Aurora (pad_input.c)
  PADRead PADClampCircle
  # DVD calls go through shadow objects (dvd_shadow.c)
  DVDConvertPathToEntrynum DVDOpen DVDFastOpen DVDClose DVDGetCommandBlockStatus
  DVDCancel DVDGetTransferredSize
  # btlCalcDamage kind 0 (uninitialised data in the original) + battle test hooks: btl_pc.c
  btlCalcDamage btlEffCmdDispatch btlFpCmdDispatch btlAiDecide BattleGetEnemyRecord btlStatusRoll
  # the encounter roll's test hooks + the encounter options (encounter.c)
  fldEncountRoll
  # gameview/texheap.c: texture buffers past the 6 MB heap; gameview/sbai.c: the .tec AI table byte swap
  resHeapAllocClear resDescFree sbAiLoadScript
  # gameview/fldobjguard.c (B034): a registry file with a broken header is skipped and logged, not searched;
  # gameview/btlgridguard.c (B099): a fighter off the battle grid
  fldObjFindNoInFile btlGridRestamp
  # gameview/mempoison.c: SOA_MEM_POISON=1 fills every freed game block with 0xDB (stale reads fault at once)
  memFreeBlock OSFreeToHeap
  # Space fast mode advances waiting message windows (fasttext.c)
  fldTextStepWait
  # the player ship's actor runs states 2 / 3 / 0xFF and its geff verb 0 through gameview/fldshipsteer.c's
  # copies, which call movespeed's wraps (the callers are in the same file, where --wrap does not reach)
  fldAct_fldShip sbGeffVerbSet
  # the window task is swapped for gameview/textwin.c's trampoline, which calls the wait step's wrap (its
  # caller fldTextTask is in the same file)
  fldTextOpen
  # the encounter transition draws the screen capture through the chunk path: u/v correction (the patch of mdl_tex_record.c)
  GXSetTexCoordGen2
  # widescreen (widescreen.c): a W x 480 frame buffer, the 640 picture centred, full-screen views Hor+
  VIConfigure GXSetViewport GXSetScissor GXSetTexCopySrc GXSetProjection GXLoadPosMtxImm GXSetCurrentMtx GXSetVtxDesc
  GXCallDisplayList GXClearVtxDesc GXPosition3f32 GXPosition2f32 njCnkClipModel GXBegin GXCopyTex
  GXLoadTexObj GXSetTexCopyDst GXSetTevOrder GXSetNumTevStages
  GXEnd GXPosition1x16 GXNormal3f32 GXNormal1x16 GXColor1u32 GXColor1x16 GXTexCoord2f32 GXTexCoord2s16 GXTexCoord1x16
  GXParam1f32 GXParam1u32 GXParam1u16 GXParam1u8
  # HUD at the screen edges: the battle HUD tasks (trampolines at registration), the field minimap
  tasSetTask fldAct_kmap
  # the world map: text tagged with its HUD piece, the place-name plate's wide clamp, the screen filter stretched, the
  # START menu's full-width capture; the script's full-screen sprites (their edges out to the sides)
  sysTextFlush sysTextDrawNode XformProject fldPlaceNameUpdate fldAct_fldSfilter fldQmenuDim effSprite2DDraw
  # the screen wave (underwater, B046): its capture and strip cover the whole width (widescreen.c)
  fldAct_effRender effWaveDraw
  # display lists: the scissor / projection the wraps emit while one records never reach the GPU
  GXBeginDisplayList GXEndDisplayList
  # frame interpolation (interp.cpp): Aurora's FIFO decoder aurora::gx::fifo::process (records / replays the game's GX
  # stream; called from Aurora's fifo.cpp, so the wrap catches it) and the game's end of frame (vi_frame.c)
  _ZN6aurora2gx4fifo7processEPKhj GXCopyDisp)
# --wrap hooks of port/qol: each one falls through to the real function while its option is off (qol.h).
set(SOA_QOL_WRAPS
  # loot: the Loot booster (qol/game/loot.c)
  btlEffCmdIssue btlBattleInitStep btlVictoryStep sbAiSettleTurn
  # movespeed: the gameplay speed multipliers (qol/game/movespeed.c)
  fldPlUpdate fldShipMove fldPlShadowDraw fldPlSlopeStep fldPlMdlDrawShadow fldGndMove fldGndCanStand fldShipGndProbe)
# port/sdk/narrowret.c (GENERATED, port/tools/abicheck.py --gen): functions that return 8 / 16 bits while a caller in another
# file reads 32: the thunk returns the extension the GC callee leaves in r3
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/sdk/narrowret.c SOA_NARROWRET_LINES REGEX "__wrap_")
set(SOA_NARROWRET_WRAPS "")
foreach (l IN LISTS SOA_NARROWRET_LINES)
  if (l MATCHES "__wrap_([A-Za-z0-9_]+)")
    list(APPEND SOA_NARROWRET_WRAPS ${CMAKE_MATCH_1})
  endif ()
endforeach ()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sdk/narrowret.c)
foreach (w ${SOA_PORT_WRAPS} ${SOA_NARROWRET_WRAPS} ${SOA_QOL_WRAPS})
  target_link_options(soa PRIVATE -Wl,--wrap=${w})
endforeach ()
if (NOT "src/game/sys/main.c" IN_LIST SOA_SKIPPED)
  target_link_options(soa PRIVATE -Wl,-u,soa_game_main)
endif ()
