# The Linux build (the linux-gcc presets) before the loader, the HLE and the GPU layer have their Linux parts:
# it builds the libraries that are platform-neutral already, and larp_unit with their tests. Included at the end
# of CMakeLists.txt; nothing here applies to a Windows build (CMakeLists.txt stops on any other system).
#
# larp_loader, larp_hle and larp_gpu stay defined, so the lists above need no Linux branch, but are left out of
# `all`, and so is every target that links one of them. A later step that ports one of them takes it off
# kLinuxPending and adds its tests to kLinuxTestDirs.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  return()
endif()

set(kLinuxPending larp_loader larp_hle larp_gpu)
# The test folders (tests/unit/<dir>/) whose library builds on Linux.
set(kLinuxTestDirs core formats pe game pipeline shader)
# Tests in those folders whose code under test is still in a Windows-only source (`*_win.cpp`).
set(kCallsWindowsCode
  tests/unit/game/prompts_test.cpp)
# The libraries larp_unit links on Linux.
set(kLinuxTestLibs larp_core larp_pe larp_formats larp_game larp_pipeline larp_shader Zydis)

set_target_properties(${kLinuxPending} PROPERTIES EXCLUDE_FROM_ALL ON)

# Every other target that links a pending library waits with it.
get_property(_larp_targets DIRECTORY ${PROJECT_SOURCE_DIR} PROPERTY BUILDSYSTEM_TARGETS)
foreach(_target IN LISTS _larp_targets)
  if(_target STREQUAL "larp_unit" OR _target IN_LIST kLinuxPending)
    continue()
  endif()
  get_target_property(_type ${_target} TYPE)
  if(_type STREQUAL "INTERFACE_LIBRARY" OR _type STREQUAL "UTILITY")
    continue()
  endif()
  get_target_property(_libs ${_target} LINK_LIBRARIES)
  if(NOT _libs)
    continue()
  endif()
  foreach(_pending IN LISTS kLinuxPending)
    if(_pending IN_LIST _libs)
      set_target_properties(${_target} PROPERTIES EXCLUDE_FROM_ALL ON)
      break()
    endif()
  endforeach()
endforeach()

# Tests whose program waits too (refdiff links the loader, the HLE and the GPU layer): ctest shows them as
# disabled, not failed.
get_property(_larp_tests DIRECTORY ${PROJECT_SOURCE_DIR} PROPERTY TESTS)
foreach(_test IN LISTS _larp_tests)
  if(_test MATCHES "^refdiff_")
    set_tests_properties(${_test} PROPERTIES DISABLED ON)
  endif()
endforeach()

if(NOT TARGET larp_unit)
  return()
endif()

# larp_unit: tests/unit/main.cpp and the tests of kLinuxTestDirs; their helpers in those folders come along.
get_target_property(_sources larp_unit SOURCES)
set(_kept)
foreach(_source IN LISTS _sources)
  set(_keep OFF)
  if(_source STREQUAL "tests/unit/main.cpp")
    set(_keep ON)
  endif()
  foreach(_dir IN LISTS kLinuxTestDirs)
    if(_source MATCHES "^tests/unit/${_dir}/")
      set(_keep ON)
    endif()
  endforeach()
  if(_keep AND NOT _source IN_LIST kCallsWindowsCode)
    list(APPEND _kept ${_source})
  endif()
endforeach()
set_property(TARGET larp_unit PROPERTY SOURCES ${_kept})
set_property(TARGET larp_unit PROPERTY LINK_LIBRARIES ${kLinuxTestLibs})

# platform_linux.cpp's own cases, and its write watch tests once more with the signal way the kernel's watch would
# otherwise take the place of.
target_sources(larp_unit PRIVATE tests/unit/core/platform_linux_test.cpp)
add_test(NAME larp_unit_write_watch_mprotect COMMAND larp_unit vm_write_watch)
set_tests_properties(larp_unit_write_watch_mprotect PROPERTIES ENVIRONMENT "LARP_WRITE_WATCH=mprotect")

# relocate.cpp's search and move, linked and run while larp_loader itself still waits.
target_sources(larp_unit PRIVATE src/loader/relocate.cpp tests/unit/loader/relocate_test.cpp)
