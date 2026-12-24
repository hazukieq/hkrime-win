#pragma once

#include <cstdint>

namespace hkrime::win {

// Per-session Named Pipe name (formatted with WTS session ID at runtime).
inline constexpr wchar_t kPipeNamePrefix[] = L"\\\\.\\pipe\\hkrime-win-s";

inline constexpr uint32_t kIpcMagic = 0x484B5749u;  // "HKWI"
inline constexpr uint16_t kIpcVersion = 1;

enum class OpCode : uint16_t {
  kPing = 1,
  kFocusIn = 2,
  kFocusOut = 3,
  kKeyEvent = 4,
  kSelectCandidate = 5,
  kSwitchSchema = 6,
  kUpdateCaret = 7,
  kDeploy = 8,
};

#pragma pack(push, 1)
struct RequestHeader {
  uint32_t magic = kIpcMagic;
  uint16_t version = kIpcVersion;
  uint16_t opcode = 0;
  uint64_t client_id = 0;
  uint32_t arg0 = 0;       // keyval / cand_index / caret_x
  uint32_t arg1 = 0;       // modifiers / caret_y
  uint32_t arg2 = 0;       // caret_w
  uint32_t arg3 = 0;       // caret_h
  uint32_t payload_bytes = 0;
};

struct ResponseHeader {
  uint32_t magic = kIpcMagic;
  uint16_t version = kIpcVersion;
  uint16_t flags = 0;      // bit 0: handled, bit 1: composing
  uint32_t commit_bytes = 0;
  uint32_t preedit_bytes = 0;
  uint32_t candidate_count = 0;
};
#pragma pack(pop)

inline constexpr uint16_t kRespHandled = 1u << 0;
inline constexpr uint16_t kRespComposing = 1u << 1;

}  // namespace hkrime::win
