// Unit test of the ALE libretro core (libretro/README.md): its pieces, and its entry points
// behind a fake frontend. Needs no ROM: loads fail cleanly (no ROM, a path that doesn't exist,
// a file of no supported game) and the process goes on, where ALE's loadROM would exit.
// With ALE_LIBRETRO_TEST_ROM set to a supported ROM, it also plays that game: determinism
// through savestates, reset, the synthetic region, the grayscale palette and the options.
//
//   cmake -B build -DBUILD_PYTHON_LIB=OFF -DBUILD_LIBRETRO_CORE=ON -DBUILD_LIBRETRO_TESTS=ON
//   cmake --build build && ctest --test-dir build --output-on-failure

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "ale/emucore/Deserializer.hxx"
#include "ale/emucore/Serializer.hxx"
#include "ale_libretro.hpp"
#include "libretro.h"
#include "version.hpp"

extern "C" {
unsigned retro_api_version(void);
void retro_set_environment(retro_environment_t);
void retro_set_video_refresh(retro_video_refresh_t);
void retro_set_audio_sample_batch(retro_audio_sample_batch_t);
void retro_set_input_poll(retro_input_poll_t);
void retro_set_input_state(retro_input_state_t);
void retro_init(void);
void retro_deinit(void);
void retro_get_system_info(retro_system_info*);
void retro_get_system_av_info(retro_system_av_info*);
void retro_reset(void);
void retro_run(void);
size_t retro_serialize_size(void);
bool retro_serialize(void*, size_t);
bool retro_unserialize(const void*, size_t);
bool retro_load_game(const retro_game_info*);
void retro_unload_game(void);
void* retro_get_memory_data(unsigned);
size_t retro_get_memory_size(unsigned);
}

namespace fs = std::filesystem;
using namespace ale_libretro;

static int failures = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      failures++;                                                         \
    }                                                                     \
  } while (0)

// The fake frontend.
static std::map<std::string, std::string> declared;  // SET_VARIABLES: key -> "desc; a|b"
static std::map<std::string, std::string> options;   // GET_VARIABLE answers
static std::vector<retro_memory_descriptor> mapped;
static bool accept_format = true;
static unsigned buttons = 0;  // held RetroPad buttons, by id bit
static std::vector<uint32_t> last_frame;
static unsigned last_width = 0, last_height = 0;
static size_t audio_frames = 0;

static bool environment(unsigned cmd, void* data) {
  switch (cmd) {
    case RETRO_ENVIRONMENT_SET_VARIABLES:
      for (auto* v = static_cast<const retro_variable*>(data); v->key != nullptr; v++) {
        declared[v->key] = v->value;
      }
      return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
      auto* v = static_cast<retro_variable*>(data);
      auto it = options.find(v->key);
      v->value = it == options.end() ? nullptr : it->second.c_str();
      return it != options.end();
    }
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      return accept_format &&
             *static_cast<retro_pixel_format*>(data) == RETRO_PIXEL_FORMAT_XRGB8888;
    case RETRO_ENVIRONMENT_SET_MEMORY_MAPS: {
      auto* map = static_cast<const retro_memory_map*>(data);
      mapped.assign(map->descriptors, map->descriptors + map->num_descriptors);
      return true;
    }
    default:
      return false;
  }
}

static void video(const void* data, unsigned width, unsigned height, size_t pitch) {
  last_width = width;
  last_height = height;
  last_frame.resize(static_cast<size_t>(width) * height);
  for (unsigned y = 0; y < height; y++) {
    std::memcpy(&last_frame[static_cast<size_t>(y) * width],
                static_cast<const uint8_t*>(data) + y * pitch, width * sizeof(uint32_t));
  }
}
static size_t audio(const int16_t*, size_t frames) {
  audio_frames += frames;
  return frames;
}
static void poll() {}
static int16_t input(unsigned port, unsigned device, unsigned, unsigned id) {
  return port == 0 && device == RETRO_DEVICE_JOYPAD && ((buttons >> id) & 1) ? 1 : 0;
}

static fs::path temp_file(const char* name, const std::vector<uint8_t>& bytes) {
  fs::path path = fs::temp_directory_path() / name;
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
  return path;
}

// Windows refuses to remove a file something still holds open; a leftover temp file is fine.
static void remove_quietly(const fs::path& path) {
  std::error_code ec;
  fs::remove(path, ec);
}

static void test_joypad_action() {
  // ALE's numbering, by (vertical, horizontal): docs of ale.farama.org "Action Space".
  for (unsigned mask = 0; mask < 32; mask++) {
    const bool up = mask & 1, down = mask & 2, left = mask & 4, right = mask & 8,
               fire = mask & 16;
    const bool u = up && !down, d = down && !up, l = left && !right, r = right && !left;
    int expected;
    if (!u && !d && !l && !r) expected = fire ? 1 : 0;
    else if (u && !l && !r) expected = fire ? 10 : 2;
    else if (r && !u && !d) expected = fire ? 11 : 3;
    else if (l && !u && !d) expected = fire ? 12 : 4;
    else if (d && !l && !r) expected = fire ? 13 : 5;
    else if (u && r) expected = fire ? 14 : 6;
    else if (u && l) expected = fire ? 15 : 7;
    else if (d && r) expected = fire ? 16 : 8;
    else expected = fire ? 17 : 9;  // down-left
    CHECK(joypad_action(up, down, left, right, fire) == expected);
  }
}

static void test_region() {
  uint8_t region[kRegionSize];
  std::memset(region, 0xAA, sizeof region);
  write_region(region, -2, 3, true, 0x01020304, 7);
  const uint8_t score[8] = {0xFE, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0};  // i32, then zeros
  CHECK(std::memcmp(region + kScoreOffset, score, 8) == 0);
  CHECK(region[kLivesOffset] == 3 && region[kLivesOffset + 1] == 0);
  CHECK(region[kGameOverOffset] == 1);
  CHECK(region[13] == 0 && region[14] == 0 && region[15] == 0);
  CHECK(region[kEpisodeFrameOffset] == 4 && region[kEpisodeFrameOffset + 3] == 1);
  CHECK(region[kFrameOffset] == 7);
  for (size_t i = 24; i < kRegionSize; i++) CHECK(region[i] == 0);
  write_region(region, 0, -1, false, 0, 0);
  CHECK(region[kLivesOffset] == 0 && region[kGameOverOffset] == 0);
  // Scores past i32 saturate.
  int32_t saturated;
  write_region(region, int64_t{1} << 40, 0, false, 0, 0);
  std::memcpy(&saturated, region + kScoreOffset, 4);
  CHECK(saturated == INT32_MAX && region[4] == 0);
  write_region(region, -(int64_t{1} << 40), 0, false, 0, 0);
  std::memcpy(&saturated, region + kScoreOffset, 4);
  CHECK(saturated == INT32_MIN && region[7] == 0);
}

static void test_state_envelope() {
  const std::string md5 = "0123456789abcdef0123456789abcdef";
  const std::string other = "f0e1d2c3b4a5968778695a4b3c2d1e0f";
  std::vector<uint8_t> buffer(kStateHeader + 10 + 5, 0xCC);
  const std::string state("0123456789");
  CHECK(pack_state(buffer.data(), buffer.size(), md5, -123456789012LL, state));
  CHECK(std::memcmp(buffer.data(), "GALE", 4) == 0);
  CHECK(buffer[kVersionAt] == kStateVersion);
  CHECK(std::memcmp(buffer.data() + kMd5At, md5.data(), kMd5Size) == 0);
  CHECK(buffer[kLengthAt] == 10);
  CHECK(buffer[buffer.size() - 1] == 0);  // padded with zeros
  int64_t score = 0;
  std::string back, error;
  CHECK(unpack_state(buffer.data(), buffer.size(), md5, score, back, error));
  CHECK(score == -123456789012LL && back == state);
  CHECK(!pack_state(buffer.data(), kStateHeader + 9, md5, 0, state));  // doesn't fit
  CHECK(!pack_state(buffer.data(), buffer.size(), "abc", 0, state));   // not an MD5
  auto refused = [&](const std::vector<uint8_t>& bytes, size_t size, const std::string& want,
                     const char* reason) {
    error.clear();
    const bool ok = unpack_state(bytes.data(), size, want, score, back, error);
    if (ok || error.find(reason) == std::string::npos) {
      std::fprintf(stderr, "expected a refusal with \"%s\", got \"%s\"\n", reason, error.c_str());
      return false;
    }
    return true;
  };
  // Another cartridge's state is refused before ALE reads it.
  CHECK(refused(buffer, buffer.size(), other, "another cartridge"));
  CHECK(refused(buffer, kStateHeader + 9, md5, "truncated"));
  CHECK(refused(buffer, 3, md5, "shorter than its header"));
  std::vector<uint8_t> bad = buffer;
  bad[0] = 'X';
  CHECK(refused(bad, bad.size(), md5, "not an ALE core savestate"));
  bad = buffer;
  bad[kVersionAt] = 1;  // the envelope before the MD5
  CHECK(refused(bad, bad.size(), md5, "version 1"));
  bad = buffer;
  bad[kLengthAt] = 0;
  CHECK(refused(bad, bad.size(), md5, "truncated"));
  bad = buffer;
  bad[kLengthAt] = 9;  // cut short, the bytes still there
  CHECK(refused(bad, bad.size(), md5, "damaged"));
  bad = buffer;
  bad[kStateHeader + 3] ^= 0x10;
  CHECK(refused(bad, bad.size(), md5, "damaged"));
  bad = buffer;
  bad[kHashAt] ^= 1;
  CHECK(refused(bad, bad.size(), md5, "damaged"));
  bad = buffer;
  bad[kScoreAt] ^= 1;  // the hash covers the header too
  CHECK(refused(bad, bad.size(), md5, "damaged"));
  CHECK(state_hash("") == 14695981039346656037ull);
  CHECK(state_hash("a") == 0xaf63dc4c8601ec8cull);  // FNV-1a's published test vector
  bad = buffer;
  bad[kLengthAt + 3] = 0x80;  // 2 GiB of state
  CHECK(refused(bad, bad.size(), md5, "truncated"));
  std::vector<uint8_t> zeros(64, 0);
  CHECK(refused(zeros, zeros.size(), md5, "not an ALE core savestate"));
  CHECK(!unpack_state(nullptr, 100, md5, score, back, error));
}

static void test_parse_choice() {
  std::optional<unsigned> value = 5u;
  CHECK(parse_choice("default", value) && !value);
  CHECK(parse_choice(nullptr, value) && !value);
  CHECK(parse_choice("0", value) && value == 0u);
  CHECK(parse_choice("17", value) && value == 17u);
  CHECK(!parse_choice("", value));
  CHECK(!parse_choice("-1", value));
  CHECK(!parse_choice("2x", value));
  CHECK(!parse_choice("99999999999", value));
}

static void test_check_rom() {
  std::string error;
  CHECK(!check_rom(nullptr, error) && error.find("no ROM") != std::string::npos);
  CHECK(!check_rom("", error) && error.find("no ROM") != std::string::npos);
  const std::string missing = (fs::temp_directory_path() / "ale-libretro-no-such.bin").string();
  CHECK(!check_rom(missing.c_str(), error) && error.find("not found") != std::string::npos);
  const std::string dir = fs::temp_directory_path().string();
  CHECK(!check_rom(dir.c_str(), error) && error.find("not found") != std::string::npos);
  std::vector<uint8_t> junk(4096);
  for (size_t i = 0; i < junk.size(); i++) junk[i] = static_cast<uint8_t>(i * 7 + 3);
  // A supported game's stem with the wrong MD5 is refused too.
  for (const char* name : {"ale-libretro-unknown.bin", "breakout.bin"}) {
    const fs::path path = temp_file(name, junk);
    CHECK(!check_rom(path.string().c_str(), error) &&
          error.find("MD5") != std::string::npos);
    remove_quietly(path);
  }
}

static void setup_frontend() {
  retro_set_environment(environment);
  retro_set_video_refresh(video);
  retro_set_audio_sample_batch(audio);
  retro_set_input_poll(poll);
  retro_set_input_state(input);
}

static void test_entry_points_without_a_game() {
  CHECK(retro_api_version() == RETRO_API_VERSION);
  setup_frontend();
  CHECK(declared.count("ale_mode") && declared.count("ale_difficulty") &&
        declared.count("ale_gray"));
  CHECK(declared["ale_mode"].find("; default|0|1|") != std::string::npos);
  CHECK(declared["ale_difficulty"].find("; default|0|1|2|3") != std::string::npos);
  CHECK(declared["ale_gray"].find("; off|on") != std::string::npos);
  retro_init();

  retro_system_info info;
  retro_get_system_info(&info);
  CHECK(std::strcmp(info.library_name, "ALE") == 0);
  CHECK(std::strcmp(info.library_version, ALE_VERSION " " ALE_LIBRETRO_COMMIT) == 0);
  CHECK(std::strlen(ALE_LIBRETRO_COMMIT) == 7 || std::strcmp(ALE_LIBRETRO_COMMIT, "unknown") == 0);
  CHECK(info.need_fullpath);

  // No game, a path that doesn't exist and an unknown ROM all fail, and the process goes on.
  CHECK(!retro_load_game(nullptr));
  retro_game_info game = {};
  CHECK(!retro_load_game(&game));
  game.path = "/nonexistent/synthetic/path/pong.bin";
  CHECK(!retro_load_game(&game));
  std::vector<uint8_t> junk(2048, 0x5A);
  const fs::path unknown = temp_file("ale-libretro-unknown.a26", junk);
  const std::string unknown_path = unknown.string();  // path::c_str() is wchar_t on Windows
  game.path = unknown_path.c_str();
  CHECK(!retro_load_game(&game));
  remove_quietly(unknown);

  CHECK(retro_serialize_size() == 0);
  uint8_t byte = 0;
  CHECK(!retro_serialize(&byte, 1));
  CHECK(!retro_unserialize(&byte, 1));
  CHECK(retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM) == nullptr);
  CHECK(retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM) == 0);
  last_width = 0;
  retro_run();  // no game: no frame
  retro_reset();
  CHECK(last_width == 0);
  retro_unload_game();
  retro_deinit();
}

// With a real ROM (not in CI): plays the game through the entry points.
static const uint8_t* region_bytes() {
  for (const auto& d : mapped) {
    if (d.start == kRegionAddress) return static_cast<const uint8_t*>(d.ptr);
  }
  return nullptr;
}

static int32_t region_score() {
  int32_t score;
  std::memcpy(&score, region_bytes() + kScoreOffset, 4);  // little-endian hosts only
  return score;
}

static uint64_t frame_hash() {
  uint64_t hash = 1469598103934665603ull;
  for (uint32_t pixel : last_frame) hash = (hash ^ pixel) * 1099511628211ull;
  return hash;
}

static unsigned script(int frame) {
  // Fire, then sweep left and right with fire on every other stretch.
  const unsigned fire = 1u << RETRO_DEVICE_ID_JOYPAD_B;
  const unsigned dir = (frame / 40) % 2 ? 1u << RETRO_DEVICE_ID_JOYPAD_LEFT
                                         : 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
  return dir | ((frame / 10) % 2 ? fire : 0);
}

static std::vector<uint64_t> play(int from, int frames) {
  std::vector<uint64_t> trace;
  for (int f = from; f < from + frames; f++) {
    buttons = script(f);
    retro_run();
    trace.push_back(frame_hash());
    trace.push_back(static_cast<uint32_t>(region_score()));
    const uint8_t* ram = static_cast<const uint8_t*>(retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM));
    uint64_t ram_hash = 0;
    for (int i = 0; i < 128; i++) ram_hash = ram_hash * 31 + ram[i];
    trace.push_back(ram_hash);
  }
  return trace;
}

static void test_with_rom(const char* rom) {
  std::printf("playing %s\n", rom);
  options.clear();
  setup_frontend();
  retro_init();
  retro_game_info game = {};
  game.path = rom;

  // A mode no game has fails the load.
  options["ale_mode"] = "255";
  CHECK(!retro_load_game(&game));
  options["ale_mode"] = "default";
  options["ale_difficulty"] = "default";
  options["ale_gray"] = "off";
  accept_format = false;
  CHECK(!retro_load_game(&game));
  accept_format = true;

  CHECK(retro_load_game(&game));
  retro_system_av_info av;
  retro_get_system_av_info(&av);
  CHECK(av.geometry.base_width == 160 && av.geometry.base_height == 210);
  CHECK(retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM) == 128);
  CHECK(mapped.size() == 2 && region_bytes() != nullptr);
  CHECK(region_score() == 0);
  const size_t size = retro_serialize_size();
  CHECK(size > kStateHeader);

  audio_frames = 0;
  const std::vector<uint64_t> warmup = play(0, 200);
  CHECK(last_width == 160 && last_height == 210);
  CHECK(audio_frames == 200 * 800);
  std::vector<uint8_t> state(size);
  CHECK(retro_serialize(state.data(), state.size()));
  const int32_t score_at_state = region_score();
  uint32_t frame_at_state;
  std::memcpy(&frame_at_state, region_bytes() + kFrameOffset, 4);
  CHECK(frame_at_state == 200 + 0);  // act frames since load (the reset's frames don't count)

  const std::vector<uint64_t> first = play(200, 600);
  CHECK(retro_unserialize(state.data(), state.size()));
  CHECK(region_score() == score_at_state);
  const std::vector<uint64_t> second = play(200, 600);
  CHECK(first == second);
  std::printf("score after 800 frames: %d\n", region_score());

  // Savestates the core must refuse, each leaving the game as it was (the same score, then the
  // same 200 frames as a clean restore): another cartridge's (its MD5 changed; ALE itself would
  // read on into the wrong game's state and throw through the C ABI), this game's cut short or
  // garbled (the envelope's hash), one whose emulator state is empty (ALEState::load asserts),
  // and ones whose emulator state is cut short with the hash forged to match. Those reach
  // ALE's System::loadState and fail part-way through, with the emulator part-overwritten (by
  // the state at frame 200, so the overwritten part differs): the core puts the state from
  // before back. A garbled state with a forged hash can load: the
  // hash catches damage, not tampering.
  std::vector<uint8_t> at800(size);
  CHECK(retro_serialize(at800.data(), at800.size()));
  const int32_t score_at_800 = region_score();
  const std::vector<uint64_t> reference = play(800, 200);
  uint32_t length;
  std::memcpy(&length, at800.data() + kLengthAt, 4);
  uint32_t length_at_200;
  std::memcpy(&length_at_200, state.data() + kLengthAt, 4);
  const std::string at200(reinterpret_cast<const char*>(state.data() + kStateHeader),
                          length_at_200);
  const std::string md5(reinterpret_cast<const char*>(at800.data() + kMd5At), kMd5Size);
  // ALEState::serialize's layout: six ints, the emulator's state, two ints.
  auto with_emulator_state = [&](size_t keep) {
    ale::stella::Deserializer in(at200);
    int ints[6];
    for (int& v : ints) v = in.getInt();
    const std::string emulator = in.getString();
    const int paddle_min = in.getInt(), paddle_max = in.getInt();
    ale::stella::Serializer out;
    for (int v : ints) out.putInt(v);
    out.putString(emulator.substr(0, keep));
    out.putInt(paddle_min);
    out.putInt(paddle_max);
    std::vector<uint8_t> forged(size);
    CHECK(pack_state(forged.data(), forged.size(), md5, 0, out.get_str()));
    return std::pair{forged, emulator.size()};
  };
  std::vector<std::vector<uint8_t>> refusals;
  std::vector<uint8_t> bad = at800;
  bad[kMd5At] ^= 1;
  refusals.push_back(bad);
  for (uint32_t cut : {length / 2, length - 1, 1u}) {
    bad = at800;
    std::memcpy(bad.data() + kLengthAt, &cut, 4);
    refusals.push_back(bad);
  }
  bad = at800;
  for (size_t i = 0; i < 4; i++) bad[kStateHeader + i] ^= 0xFF;  // ALE's first length field
  refusals.push_back(bad);
  const size_t emulator_size = with_emulator_state(0).second;
  for (size_t keep : {size_t{0}, size_t{40}, emulator_size / 4, emulator_size / 2}) {
    refusals.push_back(with_emulator_state(keep).first);
  }
  for (const std::vector<uint8_t>& refused : refusals) {
    CHECK(retro_unserialize(at800.data(), at800.size()));
    CHECK(!retro_unserialize(refused.data(), refused.size()));
    CHECK(region_score() == score_at_800);
    CHECK(play(800, 200) == reference);
  }

  retro_reset();
  CHECK(region_score() == 0);
  uint32_t episode_frame;
  std::memcpy(&episode_frame, region_bytes() + kEpisodeFrameOffset, 4);
  CHECK(episode_frame < 200);
  retro_unload_game();

  // A fresh load replays the same frames: the core keeps nothing between loads.
  CHECK(retro_load_game(&game));
  CHECK(play(0, 200) == warmup);
  retro_unload_game();

  // Grayscale: r = g = b.
  options["ale_gray"] = "on";
  CHECK(retro_load_game(&game));
  play(0, 50);
  bool gray = true;
  for (uint32_t p : last_frame) gray &= ((p >> 16) & 0xFF) == (p & 0xFF) && ((p >> 8) & 0xFF) == (p & 0xFF);
  CHECK(gray);
  retro_unload_game();
  retro_deinit();
}

int main() {
  test_joypad_action();
  test_region();
  test_state_envelope();
  test_parse_choice();
  test_check_rom();
  test_entry_points_without_a_game();
  if (const char* rom = std::getenv("ALE_LIBRETRO_TEST_ROM"); rom != nullptr && *rom != '\0') {
    test_with_rom(rom);
  } else {
    std::printf("ALE_LIBRETRO_TEST_ROM not set: skipped the tests that play a game\n");
  }
  if (failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", failures);
    return 1;
  }
  std::printf("all checks passed\n");
  return 0;
}
