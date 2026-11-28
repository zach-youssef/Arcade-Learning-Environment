// ALE (the Arcade Learning Environment) as a libretro core: one retro_run is one emulated
// Atari 2600 frame, through ALE's own act(), so rewards, lives and game over are ALE's.
// README.md beside this file describes the core; ale_libretro.hpp the pieces it is built from.
//
// This program is free software; you can redistribute it and/or modify it under the terms of
// the GNU General Public License version 2 as published by the Free Software Foundation, as
// ALE is (LICENSE.md).

#include "ale_libretro.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "ale/ale_interface.hpp"
#include "ale/common/Log.hpp"
#include "ale/emucore/Deserializer.hxx"
#include "libretro.h"
#include "version.hpp"

namespace ale_libretro {

ale::Action joypad_action(bool up, bool down, bool left, bool right, bool fire) {
  if (up && down) up = down = false;
  if (left && right) left = right = false;
  // Index: vertical (0 none, 1 up, 2 down) * 3 + horizontal (0 none, 1 right, 2 left).
  static const ale::Action kNoFire[9] = {
      ale::PLAYER_A_NOOP,      ale::PLAYER_A_RIGHT,     ale::PLAYER_A_LEFT,
      ale::PLAYER_A_UP,        ale::PLAYER_A_UPRIGHT,   ale::PLAYER_A_UPLEFT,
      ale::PLAYER_A_DOWN,      ale::PLAYER_A_DOWNRIGHT, ale::PLAYER_A_DOWNLEFT};
  static const ale::Action kFire[9] = {
      ale::PLAYER_A_FIRE,          ale::PLAYER_A_RIGHTFIRE,     ale::PLAYER_A_LEFTFIRE,
      ale::PLAYER_A_UPFIRE,        ale::PLAYER_A_UPRIGHTFIRE,   ale::PLAYER_A_UPLEFTFIRE,
      ale::PLAYER_A_DOWNFIRE,      ale::PLAYER_A_DOWNRIGHTFIRE, ale::PLAYER_A_DOWNLEFTFIRE};
  const int vertical = up ? 1 : down ? 2 : 0;
  const int horizontal = right ? 1 : left ? 2 : 0;
  return (fire ? kFire : kNoFire)[vertical * 3 + horizontal];
}

namespace {

void put_le(uint8_t* out, uint64_t value, size_t bytes) {
  for (size_t i = 0; i < bytes; i++) out[i] = static_cast<uint8_t>(value >> (8 * i));
}

uint64_t get_le(const uint8_t* in, size_t bytes) {
  uint64_t value = 0;
  for (size_t i = 0; i < bytes; i++) value |= static_cast<uint64_t>(in[i]) << (8 * i);
  return value;
}

}  // namespace

void write_region(uint8_t* region, int64_t score, int lives, bool game_over,
                  int episode_frame, int frame) {
  std::memset(region, 0, kRegionSize);
  const int64_t clamped = std::clamp<int64_t>(score, INT32_MIN, INT32_MAX);
  put_le(region + kScoreOffset, static_cast<uint32_t>(static_cast<int32_t>(clamped)), 4);
  put_le(region + kLivesOffset, static_cast<uint32_t>(std::max(lives, 0)), 4);
  region[kGameOverOffset] = game_over ? 1 : 0;
  put_le(region + kEpisodeFrameOffset, static_cast<uint32_t>(std::max(episode_frame, 0)), 4);
  put_le(region + kFrameOffset, static_cast<uint32_t>(std::max(frame, 0)), 4);
}

uint64_t state_hash(const std::string& ale_state) {
  uint64_t hash = 14695981039346656037ull;
  for (unsigned char c : ale_state) hash = (hash ^ c) * 1099511628211ull;
  return hash;
}

namespace {

// The hash covers the header before it (so a damaged score is caught too) and ALE's state.
uint64_t envelope_hash(const uint8_t* header, const std::string& ale_state) {
  return state_hash(std::string(reinterpret_cast<const char*>(header), kHashAt) + ale_state);
}

}  // namespace

bool pack_state(void* out, size_t size, const std::string& md5, int64_t score,
                const std::string& ale_state) {
  if (out == nullptr || md5.size() != kMd5Size || size < kStateHeader ||
      ale_state.size() > size - kStateHeader || ale_state.size() > UINT32_MAX) {
    return false;
  }
  auto* bytes = static_cast<uint8_t*>(out);
  std::memset(bytes, 0, size);
  std::memcpy(bytes, "GALE", 4);
  put_le(bytes + kVersionAt, kStateVersion, 4);
  std::memcpy(bytes + kMd5At, md5.data(), kMd5Size);
  put_le(bytes + kScoreAt, static_cast<uint64_t>(score), 8);
  put_le(bytes + kLengthAt, ale_state.size(), 4);
  put_le(bytes + kHashAt, envelope_hash(bytes, ale_state), 8);
  std::memcpy(bytes + kStateHeader, ale_state.data(), ale_state.size());
  return true;
}

bool unpack_state(const void* in, size_t size, const std::string& md5, int64_t& score,
                  std::string& ale_state, std::string& error) {
  if (in == nullptr || size < kStateHeader) {
    error = "not an ALE core savestate (shorter than its header)";
    return false;
  }
  const auto* bytes = static_cast<const uint8_t*>(in);
  if (std::memcmp(bytes, "GALE", 4) != 0) {
    error = "not an ALE core savestate";
    return false;
  }
  const uint64_t version = get_le(bytes + kVersionAt, 4);
  if (version != kStateVersion) {
    error = "an ALE core savestate of version " + std::to_string(version) + ", not " +
            std::to_string(kStateVersion);
    return false;
  }
  const std::string state_md5(reinterpret_cast<const char*>(bytes + kMd5At), kMd5Size);
  if (state_md5 != md5) {
    error = "a savestate of another cartridge (MD5 " + state_md5 + ", this one's is " + md5 + ")";
    return false;
  }
  const uint64_t length = get_le(bytes + kLengthAt, 4);
  if (length == 0 || length > size - kStateHeader) {
    error = "a truncated savestate (" + std::to_string(length) + " bytes of state in " +
            std::to_string(size - kStateHeader) + ")";
    return false;
  }
  std::string state(reinterpret_cast<const char*>(bytes + kStateHeader), length);
  if (envelope_hash(bytes, state) != get_le(bytes + kHashAt, 8)) {
    error = "a damaged savestate (its hash doesn't match its header and " +
            std::to_string(length) + " bytes of state)";
    return false;
  }
  score = static_cast<int64_t>(get_le(bytes + kScoreAt, 8));
  ale_state = std::move(state);
  return true;
}

std::optional<std::string> check_rom(const char* path, std::string& error) {
  if (path == nullptr || *path == '\0') {
    error = "no ROM: the ALE core needs an Atari 2600 ROM file";
    return std::nullopt;
  }
  try {
    const std::filesystem::path rom(path);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(rom, ec)) {
      error = std::string("ROM file not found: ") + path;
      return std::nullopt;
    }
    auto name = ale::ALEInterface::isSupportedROM(rom);
    if (!name) {
      error = std::string("not a ROM ALE supports (its MD5 is in no game's table): ") + path;
    }
    return name;
  } catch (const std::exception& e) {
    error = std::string("can't read ROM file ") + path + ": " + e.what();
    return std::nullopt;
  } catch (...) {
    error = std::string("can't read ROM file ") + path;
    return std::nullopt;
  }
}

bool parse_choice(const char* value, std::optional<unsigned>& out) {
  if (value == nullptr || std::strcmp(value, "default") == 0) {
    out.reset();
    return true;
  }
  if (*value == '\0') return false;
  unsigned number = 0;
  for (const char* p = value; *p != '\0'; p++) {
    if (*p < '0' || *p > '9' || number > 100000) return false;
    number = number * 10 + static_cast<unsigned>(*p - '0');
  }
  out = number;
  return true;
}

}  // namespace ale_libretro

using namespace ale_libretro;

namespace {

// libretro callbacks carry no user pointer, so the core's state is process-global, as in
// every libretro core: one instance per process.
retro_environment_t environ_cb;
retro_video_refresh_t video_cb;
retro_audio_sample_batch_t audio_batch_cb;
retro_input_poll_t input_poll_cb;
retro_input_state_t input_state_cb;
retro_log_printf_t log_cb;

struct Game {
  std::unique_ptr<ale::ALEInterface> ale;
  bool gray = false;
  unsigned width = 0, height = 0;
  unsigned fps = 60;
  bool pal = false;
  uint32_t palette[256] = {};  // ALE palette index -> XRGB8888 (or gray as r=g=b)
  std::vector<uint32_t> frame;
  std::vector<int16_t> silence;  // one frame of silent stereo audio
  std::string md5;  // the cartridge's, for the savestate envelope
  int64_t score = 0;
  uint8_t region[kRegionSize] = {};
  size_t state_size = 0;
  // A savestate failed part-way through ALE's restore and so did putting the state from
  // before back. The game stays allocated, so the memory maps the frontend holds stay valid,
  // but does nothing until it is unloaded.
  bool broken = false;
};
std::unique_ptr<Game> game;

bool playable() { return game && !game->broken; }

constexpr unsigned kSampleRate = 48000;

void log(retro_log_level level, const char* format, ...) {
  char message[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(message, sizeof message, format, args);
  va_end(args);
  if (log_cb != nullptr) {
    log_cb(level, "[ALE] %s\n", message);
  } else {
    std::fprintf(stderr, "[ALE] %s\n", message);
  }
}

// Option values: "default" (the game's own), then every number a game could use. Legacy
// options must list their values; a value the game doesn't have fails the load.
std::string choices(const char* description, unsigned count) {
  std::string value = std::string(description) + "; default";
  for (unsigned i = 0; i < count; i++) value += "|" + std::to_string(i);
  return value;
}
const std::string mode_choices = choices("Game mode (ALE setMode)", 256);
const std::string difficulty_choices = choices("Difficulty (ALE setDifficulty)", 4);

const char* get_variable(const char* key) {
  retro_variable var = {key, nullptr};
  if (environ_cb != nullptr && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var)) {
    return var.value;
  }
  return nullptr;
}

void update_region() {
  write_region(game->region, game->score, game->ale->lives(), game->ale->game_over(false),
               game->ale->getEpisodeFrameNumber(), game->ale->getFrameNumber());
}

void draw() {
  const ale::ALEScreen& screen = game->ale->getScreen();
  const ale::pixel_t* pixels = screen.getArray();
  const size_t count = game->frame.size();
  for (size_t i = 0; i < count; i++) game->frame[i] = game->palette[pixels[i]];
  video_cb(game->frame.data(), game->width, game->height, game->width * sizeof(uint32_t));
}

bool load(const retro_game_info* info) {
  std::string error;
  const auto rom = check_rom(info != nullptr ? info->path : nullptr, error);
  if (!rom) {
    log(RETRO_LOG_ERROR, "%s", error.c_str());
    return false;
  }

  std::optional<unsigned> mode, difficulty;
  const char* mode_value = get_variable("ale_mode");
  const char* difficulty_value = get_variable("ale_difficulty");
  if (!parse_choice(mode_value, mode)) {
    log(RETRO_LOG_ERROR, "ale_mode must be default or a number, not %s", mode_value);
    return false;
  }
  if (!parse_choice(difficulty_value, difficulty)) {
    log(RETRO_LOG_ERROR, "ale_difficulty must be default or a number, not %s",
        difficulty_value);
    return false;
  }
  const char* gray = get_variable("ale_gray");
  const bool grayscale = gray != nullptr && std::strcmp(gray, "on") == 0;

  retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
  if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
    log(RETRO_LOG_ERROR, "the frontend refused XRGB8888");
    return false;
  }

  auto next = std::make_unique<Game>();
  next->ale = std::make_unique<ale::ALEInterface>();
  ale::ALEInterface& ale = *next->ale;
  // Settings that would change what a frame is, fixed so the core is deterministic: one
  // emulated frame per act, no sticky actions (a frontend adds its own), a fixed seed (ALE's
  // RNG only draws sticky actions, but it is in every savestate), no colour averaging, and no
  // truncation (a frontend ends episodes itself).
  ale.setInt("random_seed", 0);
  ale.setFloat("repeat_action_probability", 0.0f);
  ale.setInt("frame_skip", 1);
  ale.setBool("color_averaging", false);
  ale.setInt("max_num_frames_per_episode", 0);
  ale.setBool("truncate_on_loss_of_life", false);
  ale.loadROM(info->path);

  if (mode) {
    const ale::ModeVect modes = ale.getAvailableModes();
    if (std::find(modes.begin(), modes.end(), *mode) == modes.end()) {
      std::string list;
      for (auto m : modes) list += " " + std::to_string(m);
      log(RETRO_LOG_ERROR, "%s has no mode %u; its modes:%s", rom->c_str(), *mode, list.c_str());
      return false;
    }
    ale.setMode(*mode);
  }
  if (difficulty) {
    const ale::DifficultyVect difficulties = ale.getAvailableDifficulties();
    if (std::find(difficulties.begin(), difficulties.end(), *difficulty) ==
        difficulties.end()) {
      std::string list;
      for (auto d : difficulties) list += " " + std::to_string(d);
      log(RETRO_LOG_ERROR, "%s has no difficulty %u; its difficulties:%s", rom->c_str(),
          *difficulty, list.c_str());
      return false;
    }
    ale.setDifficulty(*difficulty);
  }
  // The mode and difficulty apply on a reset (loadROM's came before them).
  ale.reset_game();

  next->gray = grayscale;
  next->width = static_cast<unsigned>(ale.getScreen().width());
  next->height = static_cast<unsigned>(ale.getScreen().height());
  next->frame.assign(static_cast<size_t>(next->width) * next->height, 0);
  const std::string tv = ale.theOSystem->console().getFormat();
  next->pal = tv.rfind("PAL", 0) == 0 || tv.rfind("SECAM", 0) == 0;
  next->fps = ale.theOSystem->console().getFrameRate();
  if (next->fps == 0) next->fps = next->pal ? 50 : 60;
  next->md5 = ale.theOSystem->console().properties().get(ale::stella::Cartridge_MD5);
  if (next->md5.size() != kMd5Size) {
    log(RETRO_LOG_ERROR, "%s: ALE reports a cartridge MD5 of %zu characters", rom->c_str(),
        next->md5.size());
    return false;
  }
  next->silence.assign(2 * (kSampleRate / next->fps), 0);

  uint8_t indices[256];
  for (int i = 0; i < 256; i++) indices[i] = static_cast<uint8_t>(i);
  if (grayscale) {
    uint8_t levels[256];
    ale.theOSystem->colourPalette().applyPaletteGrayscale(levels, indices, 256);
    for (int i = 0; i < 256; i++) next->palette[i] = levels[i] * 0x010101u;
  } else {
    uint8_t rgb[3 * 256];
    ale.theOSystem->colourPalette().applyPaletteRGB(rgb, indices, 256);
    for (int i = 0; i < 256; i++) {
      next->palette[i] = (uint32_t{rgb[3 * i]} << 16) | (uint32_t{rgb[3 * i + 1]} << 8) |
                         uint32_t{rgb[3 * i + 2]};
    }
  }

  next->score = 0;
  game = std::move(next);
  update_region();
  // ALE's state has a fixed size per game (its serializer writes ints as 4 bytes), so the size
  // reported stays put for the game; the slack is a margin, not expected growth.
  game->state_size = kStateHeader + game->ale->cloneSystemState().serialize().size() + kStateSlack;

  retro_memory_descriptor descriptors[2] = {};
  descriptors[0].flags = RETRO_MEMDESC_CONST;
  descriptors[0].ptr = const_cast<uint8_t*>(game->ale->getRAM().array());
  descriptors[0].start = kRamAddress;
  descriptors[0].len = game->ale->getRAM().size();
  descriptors[1].flags = RETRO_MEMDESC_CONST;
  descriptors[1].ptr = game->region;
  descriptors[1].start = kRegionAddress;
  descriptors[1].len = kRegionSize;
  retro_memory_map map = {descriptors, 2};
  environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &map);

  log(RETRO_LOG_INFO, "loaded %s (%s, %u fps)", rom->c_str(), tv.c_str(), game->fps);
  return true;
}

// Runs an entry point's body, so no exception crosses the C ABI (where it would abort the
// host): logs it and returns `failure`. Stella's serializer throws const char*, not
// std::exception.
template <class F, class R>
R guarded(const char* what, R failure, F&& body) {
  try {
    return body();
  } catch (const std::exception& e) {
    log(RETRO_LOG_ERROR, "%s failed: %s", what, e.what());
  } catch (const char* e) {
    log(RETRO_LOG_ERROR, "%s failed: %s", what, e);
  } catch (...) {
    log(RETRO_LOG_ERROR, "%s failed", what);
  }
  return failure;
}

template <class F>
void guarded(const char* what, F&& body) {
  guarded(what, 0, [&] {
    body();
    return 0;
  });
}

bool unserialize(const void* data, size_t size) {
  int64_t score = 0;
  std::string state, error;
  if (!unpack_state(data, size, game->md5, score, state, error)) {
    log(RETRO_LOG_ERROR, "refused the savestate: %s", error.c_str());
    return false;
  }
  // ALEState::load asserts its emulator state isn't empty: refuse one that is.
  const bool empty = guarded("reading the savestate", true, [&] {
    ale::stella::Deserializer fields(state);
    for (int i = 0; i < 6; i++) fields.getInt();  // paddles, frames, mode, difficulty
    return fields.getString().empty();
  });
  if (empty) {
    log(RETRO_LOG_ERROR, "refused the savestate: it holds no emulator state");
    return false;
  }
  // A state can still fail part-way through ALE's restore (a corrupted one), with the
  // emulator part-overwritten: put back the state from before, so a refused savestate
  // changes nothing.
  const ale::ALEState backup = game->ale->cloneSystemState();
  const bool restored = guarded("unserialize", false, [&] {
    game->ale->restoreSystemState(ale::ALEState(state));
    return true;
  });
  if (!restored) {
    const bool recovered = guarded("restoring the state from before the savestate", false, [&] {
      game->ale->restoreSystemState(backup);
      return true;
    });
    if (!recovered) {
      log(RETRO_LOG_ERROR, "the game's state is broken: it does nothing until it is unloaded");
      game->broken = true;
    }
    return false;
  }
  game->score = score;
  update_region();
  return true;
}

}  // namespace

extern "C" {

RETRO_API unsigned retro_api_version(void) { return RETRO_API_VERSION; }

RETRO_API void retro_set_environment(retro_environment_t cb) {
  environ_cb = cb;
  retro_log_callback logging = {};
  log_cb = cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging) ? logging.log : nullptr;
  static const retro_variable variables[] = {
      {"ale_mode", mode_choices.c_str()},
      {"ale_difficulty", difficulty_choices.c_str()},
      {"ale_gray", "Grayscale (ALE's grayscale palette as r=g=b); off|on"},
      {nullptr, nullptr},
  };
  cb(RETRO_ENVIRONMENT_SET_VARIABLES, const_cast<retro_variable*>(variables));
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
RETRO_API void retro_set_audio_sample(retro_audio_sample_t) {}
RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) {
  audio_batch_cb = cb;
}
RETRO_API void retro_set_input_poll(retro_input_poll_t cb) { input_poll_cb = cb; }
RETRO_API void retro_set_input_state(retro_input_state_t cb) { input_state_cb = cb; }

RETRO_API void retro_init(void) {
  // ALE logs to stderr; keep its info lines (the banner, the seed) out of the host's output.
  guarded("init", [] { ale::Logger::setMode(ale::Logger::Warning); });
}

RETRO_API void retro_deinit(void) {
  guarded("deinit", [] { game.reset(); });
}

RETRO_API void retro_get_system_info(retro_system_info* info) {
  std::memset(info, 0, sizeof *info);
  info->library_name = "ALE";
  info->library_version = ALE_VERSION " " ALE_LIBRETRO_COMMIT;  // CMakeLists.txt
  info->valid_extensions = "bin|a26";
  info->need_fullpath = true;  // ALE loads ROMs by path only
  info->block_extract = false;
}

RETRO_API void retro_get_system_av_info(retro_system_av_info* info) {
  std::memset(info, 0, sizeof *info);
  const unsigned width = game ? game->width : 160;
  const unsigned height = game ? game->height : 210;
  info->geometry.base_width = info->geometry.max_width = width;
  info->geometry.base_height = info->geometry.max_height = height;
  info->geometry.aspect_ratio = 4.0f / 3.0f;
  info->timing.fps = game ? game->fps : 60;
  info->timing.sample_rate = kSampleRate;
}

RETRO_API void retro_set_controller_port_device(unsigned, unsigned) {}

RETRO_API void retro_reset(void) {
  if (!playable()) return;
  guarded("reset", [] {
    game->ale->reset_game();
    game->score = 0;
    update_region();
  });
}

RETRO_API void retro_run(void) {
  if (!playable()) return;
  guarded("frame", [] {
    input_poll_cb();
    auto held = [](unsigned id) { return input_state_cb(0, RETRO_DEVICE_JOYPAD, 0, id) != 0; };
    const ale::Action action =
        joypad_action(held(RETRO_DEVICE_ID_JOYPAD_UP), held(RETRO_DEVICE_ID_JOYPAD_DOWN),
                      held(RETRO_DEVICE_ID_JOYPAD_LEFT), held(RETRO_DEVICE_ID_JOYPAD_RIGHT),
                      held(RETRO_DEVICE_ID_JOYPAD_B));
    game->score += game->ale->act(action);
    update_region();
    draw();
    if (audio_batch_cb != nullptr) {
      audio_batch_cb(game->silence.data(), game->silence.size() / 2);
    }
  });
}

RETRO_API size_t retro_serialize_size(void) { return playable() ? game->state_size : 0; }

RETRO_API bool retro_serialize(void* data, size_t size) {
  if (!playable()) return false;
  return guarded("serialize", false, [&] {
    const std::string state = game->ale->cloneSystemState().serialize();
    if (size < game->state_size ||
        !pack_state(data, game->state_size, game->md5, game->score, state)) {
      log(RETRO_LOG_ERROR, "savestate of %zu bytes doesn't fit %zu", state.size(),
          std::min(size, game->state_size));
      return false;
    }
    return true;
  });
}

RETRO_API bool retro_unserialize(const void* data, size_t size) {
  if (!playable()) return false;
  return guarded("unserialize", false, [&] { return unserialize(data, size); });
}

RETRO_API void retro_cheat_reset(void) {}
RETRO_API void retro_cheat_set(unsigned, bool, const char*) {}

RETRO_API bool retro_load_game(const retro_game_info* info) {
  guarded("unload", [] { game.reset(); });  // a frontend unloads first, but don't count on it
  const bool loaded = guarded("load", false, [&] { return load(info); });
  if (!loaded) guarded("unload", [] { game.reset(); });
  return loaded;
}

RETRO_API bool retro_load_game_special(unsigned, const retro_game_info*, size_t) {
  return false;
}

RETRO_API void retro_unload_game(void) {
  guarded("unload", [] { game.reset(); });
}

RETRO_API unsigned retro_get_region(void) {
  return game && game->pal ? RETRO_REGION_PAL : RETRO_REGION_NTSC;
}

RETRO_API void* retro_get_memory_data(unsigned id) {
  if (!playable() || id != RETRO_MEMORY_SYSTEM_RAM) return nullptr;
  return const_cast<uint8_t*>(game->ale->getRAM().array());
}

RETRO_API size_t retro_get_memory_size(unsigned id) {
  if (!playable() || id != RETRO_MEMORY_SYSTEM_RAM) return 0;
  return game->ale->getRAM().size();
}

}  // extern "C"
