// The libretro core's pieces that don't need a host: the joypad-to-action map, the synthetic
// memory region, the savestate envelope, the ROM check and option parsing. ale_libretro.cpp
// builds the core from them; tests/test_ale_libretro.cpp tests them and the core's entry
// points. See README.md beside this file.
#ifndef ALE_LIBRETRO_HPP
#define ALE_LIBRETRO_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "ale/common/Constants.h"

namespace ale_libretro {

// The synthetic memory region, registered in the memory map at kRegionAddress (outside the
// 6507's 13-bit address space, so it can't overlap a real address). Little-endian.
constexpr uint64_t kRegionAddress = 0x10000;
constexpr size_t kRegionSize = 32;
constexpr size_t kScoreOffset = 0;          // i32: the sum of ALE's rewards since the reset
                                            // (saturated at the i32 limits)
constexpr size_t kLivesOffset = 8;          // u32: ALE's lives() (0 when negative)
constexpr size_t kGameOverOffset = 12;      // u8: 1 once ALE's game_over(false), else 0
constexpr size_t kEpisodeFrameOffset = 16;  // u32: ALE's getEpisodeFrameNumber()
constexpr size_t kFrameOffset = 20;         // u32: ALE's getFrameNumber() (since the load)
// Bytes 4-7, 13-15 and 24-31 are zero.

// System RAM (the 128 bytes at $80-$FF) is also mapped at its own address.
constexpr uint64_t kRamAddress = 0x80;

// The ALE action for a joypad: d-pad plus fire (RetroPad B). Opposite directions held together
// cancel, as on a joystick that can't point both ways.
ale::Action joypad_action(bool up, bool down, bool left, bool right, bool fire);

// Writes the region's bytes.
void write_region(uint8_t* region, int64_t score, int lives, bool game_over,
                  int episode_frame, int frame);

// Savestate envelope: "GALE", u32 version, the cartridge's MD5 (32 lowercase hex characters),
// i64 score, u64 hash (state_hash of the 48 header bytes before it and ALE's state), u32
// length, ALE's serialized state, then zeros up to the state size the core reports. ALE
// checks a state's MD5 too late (it reads on into the wrong game's state, then throws) and has
// no check of its own bytes (a truncated or garbled state can load), so the envelope refuses
// another game's state and a damaged one before ALE sees it.
constexpr size_t kMd5Size = 32;
constexpr size_t kStateHeader = 60;
constexpr uint32_t kStateVersion = 2;
constexpr size_t kVersionAt = 4, kMd5At = 8, kScoreAt = 40, kHashAt = 48, kLengthAt = 56;
static_assert(kLengthAt + 4 == kStateHeader, "the header ends with the length");
// Room left for ALE's serialized state to grow past its size at load (it holds ints and
// strings whose length is fixed for a game, so it shouldn't, but a host needs one size).
constexpr size_t kStateSlack = 256;
// 64-bit FNV-1a: the envelope's hash, which catches damage, not tampering.
uint64_t state_hash(const std::string& ale_state);
// False if `md5` isn't kMd5Size characters or the state doesn't fit `size`.
bool pack_state(void* out, size_t size, const std::string& md5, int64_t score,
                const std::string& ale_state);
// False, with the reason in `error`, for a buffer that isn't an envelope of this version, is
// truncated or damaged (its hash doesn't match), or holds the state of a cartridge other than
// `md5`'s.
bool unpack_state(const void* in, size_t size, const std::string& md5, int64_t& score,
                  std::string& ale_state, std::string& error);

// The ALE game name for a ROM file, or nullopt with the reason in `error`: no path, a file
// that doesn't exist or can't be read, or one whose MD5 isn't a supported game's. ALE's
// loadROM calls std::exit on all of those, so the core checks first.
std::optional<std::string> check_rom(const char* path, std::string& error);

// A mode or difficulty option: "default" (the game's own) is nullopt, a number its value. False
// for anything else.
bool parse_choice(const char* value, std::optional<unsigned>& out);

}  // namespace ale_libretro

#endif  // ALE_LIBRETRO_HPP
