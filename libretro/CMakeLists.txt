# The libretro core (README.md here). Built with -DBUILD_LIBRETRO_CORE=ON and
# -DBUILD_PYTHON_LIB=OFF; it links the C++ library statically.

# src/ale builds its objects with IPO (LTO) outside sanitizer and RelWithDebInfo builds;
# GCC's LTO objects carry no machine code, so the core's link must use LTO as well.
if(NOT ENABLE_SANITIZER AND NOT CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED TRUE)
set(CMAKE_CXX_EXTENSIONS FALSE)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN TRUE)

# library_version is "<ALE version> <commit>", the commit abbreviated to 7 characters whatever
# the clone's core.abbrev. (ALE's own ALE_VERSION_GIT_SHA runs git before project(), from the
# build directory, so it is "unknown" for an out-of-tree build.)
find_package(Git QUIET)
if(GIT_FOUND)
  execute_process(
    COMMAND ${GIT_EXECUTABLE} rev-parse --short=7 HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE ALE_LIBRETRO_COMMIT
    ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
endif()
if(NOT ALE_LIBRETRO_COMMIT)
  set(ALE_LIBRETRO_COMMIT unknown)
endif()
message(STATUS "libretro core version: ${ALE_DEFAULT_VERSION} ${ALE_LIBRETRO_COMMIT}")

# The shim's code, shared by the core and its test.
add_library(ale-libretro-shim STATIC ale_libretro.cpp)
target_compile_definitions(ale-libretro-shim PUBLIC ALE_LIBRETRO_COMMIT="${ALE_LIBRETRO_COMMIT}")
target_include_directories(ale-libretro-shim
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src ${PROJECT_BINARY_DIR}/src/ale)
target_link_libraries(ale-libretro-shim PUBLIC ale-lib)
target_compile_options(ale-libretro-shim PRIVATE
  "$<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra>")

# <name>_libretro.<dylib|so|dll>, the file name frontends look for: only the retro_* entry
# points are exported, and on Windows the C and C++ runtimes are linked in.
add_library(ale_libretro SHARED ale_libretro.cpp)
target_link_libraries(ale_libretro PRIVATE ale-lib)
target_compile_definitions(ale_libretro PRIVATE ALE_LIBRETRO_COMMIT="${ALE_LIBRETRO_COMMIT}")
target_include_directories(ale_libretro
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src ${PROJECT_BINARY_DIR}/src/ale)
set_target_properties(ale_libretro PROPERTIES PREFIX "")
# The C++ library's symbols aren't marked hidden, so a list keeps them out of the exports.
if(APPLE)
  target_link_options(ale_libretro PRIVATE
    "LINKER:-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/exports.txt")
elseif(WIN32)
  # dllexport (RETRO_API) already limits the exports.
  target_link_options(ale_libretro PRIVATE -static)
else()
  target_link_options(ale_libretro PRIVATE
    "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map")
endif()
set_property(TARGET ale_libretro APPEND PROPERTY LINK_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/exports.txt ${CMAKE_CURRENT_SOURCE_DIR}/exports.map)

if(BUILD_LIBRETRO_TESTS)
  add_executable(test_ale_libretro tests/test_ale_libretro.cpp)
  target_link_libraries(test_ale_libretro PRIVATE ale-libretro-shim)
  add_test(NAME ale_libretro COMMAND test_ale_libretro)
endif()
