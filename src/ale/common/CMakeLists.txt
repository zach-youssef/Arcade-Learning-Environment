target_sources(ale
  PRIVATE
    ColourPalette.cpp
    Constants.cpp
    Log.cpp
    Palettes.hpp
    ScreenExporter.cpp
    SoundExporter.cpp
    SoundNull.cxx
    SoundRaw.cxx
    SoundSDL.cxx
    SDL2.cpp
    ScreenSDL.cpp
)

# Only SDL2.hpp's SDL_DYNLOAD shims use DynamicLoad.cpp, and it reaches for dlfcn.h on a
# MinGW build (it tests WIN32, which -std=c++17 doesn't define): leave it out without them.
if(SDL_SUPPORT AND SDL_DYNLOAD)
  target_sources(ale PRIVATE DynamicLoad.cpp)
endif()
