# =============================================================================
# Hellbender (1996) - static recompilation host, 32-bit, on pcrecomp
#
#   py -3 tools/catalog.py && py -3 run_lift.py     # -> src/recomp/gen/
#   build.cmd                 # vcvarsall amd64_x86 + Ninja -> build/hellbender.exe (runtime/native32)
#
# The toolkit is ../pcrecomp on its main branch, or -DPCRECOMP=<checkout>.
# =============================================================================
cmake_minimum_required(VERSION 3.20)
# The C runtime linked in: a test VM has no 32-bit VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(hellbender C)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "the host must be 32-bit: build.cmd (vcvarsall amd64_x86)")
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
if(NOT MSVC)
  message(FATAL_ERROR "runtime/native32 is MSVC x86 inline assembly (MSVC or clang-cl)")
endif()

set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout (its main branch)")
if(NOT EXISTS "${PCRECOMP}/cmake/pcrecomp_gen.cmake")
  message(FATAL_ERROR "no pcrecomp at ${PCRECOMP}: git clone https://github.com/sp00nznet/pcrecomp next to this folder, or -DPCRECOMP=<checkout>")
endif()
include(${PCRECOMP}/cmake/pcrecomp_gen.cmake)

add_executable(hellbender
  src/runtime/host.c
  src/runtime/pad.c
  src/runtime/sound.c
  ${PCRECOMP}/runtime/native32/native32.c
  ${PCRECOMP}/runtime/native32/modules32.c
  ${PCRECOMP}/runtime/recomp32/image_loader.c
  ${PCRECOMP}/runtime/recomp32/recomp_trace.c
)
# The generated C at /Od (-DPCRECOMP_GEN_OPT=ON for /O2).
pcrecomp_gen_sources(hellbender)
# The window: the shared presenter (Direct3D 11, F10, F11, hellbender-recomp.ini, the pad).
include(${PCRECOMP}/cmake/pcrecomp_present.cmake)
pcrecomp_present(hellbender)
target_include_directories(hellbender PRIVATE
  src/runtime src/recomp/gen ${PCRECOMP}/runtime ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32)
target_compile_definitions(hellbender PRIVATE RECOMP_RETADDR=0u _CRT_SECURE_NO_WARNINGS
                                              RECOMP_FLAT_MEMORY RECOMP_LOCAL_REGS)
# Linked high and not relocatable, so the guest's 0x00400000.. range is free.
# /NXCOMPAT: a native call into guest code faults, and that fault is the
# callback trampoline.
target_link_options(hellbender PRIVATE /BASE:0x60000000 /FIXED:NO /DYNAMICBASE:NO
                                       /NXCOMPAT /LARGEADDRESSAWARE /STACK:0x40000
                                       /MANIFESTUAC:NO)
set_source_files_properties(src/runtime/host.c src/runtime/pad.c src/runtime/sound.c PROPERTIES COMPILE_OPTIONS "/W3")
target_link_libraries(hellbender PRIVATE user32 gdi32 kernel32 winmm advapi32 comdlg32 dbghelp)

option(HELLBENDER_TRACE "record a ring buffer of lifted function entries" OFF)
if(HELLBENDER_TRACE)
  target_compile_definitions(hellbender PRIVATE RECOMP_TRACE=1)
endif()
