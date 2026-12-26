#pragma once

#include <cstdint>

namespace hkrime::win {

// Per-session Named Pipe name (formatted with WTS session ID at runtime).
inline constexpr wchar_t kPipeNamePrefix[] = L"\\\\.\\pipe\\hkrime-win-s";
// Cross-process window message posted by HkrimeServer to wake the active TSF
// helper window immediately when a floating tool panel queues commit text.
inline constexpr wchar_t kCommitReadyMessageName[] = L"HkrimeTsfCommitReady";
// Cross-process window message posted by HkrimeServer to tell standalone
// HkrimeSettings.exe to refresh its live state from disk/server.
inline constexpr wchar_t kSettingsRefreshMessageName[] = L"HkrimeSettingsRefresh";
inline constexpr wchar_t kSettingsWndClassName[] = L"HkrimeSettingsWebView";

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
  kOpenPanel = 9,     // arg0: PanelKind (1=Symbols, 2=Clipboard, 3=QuickMenu, 4=Settings)
  kSetAsciiMode = 10, // arg0: 0=Chinese, 1=ASCII
  kPollPendingPanel = 11,  // drains the queued handwriting commit (server -> TSF push)
  kReloadConfig = 12,      // reloads config.toml + state.toml in O(1) without deploy
  kSyncNow = 13,           // runs hk_engine_sync_dir (or flush if sync_dir is empty)
  kGetUiSnapshot = 14,     // returns serialized candidate/toast UI for in-process Immersive/Search popup
};

enum class PanelKind : uint32_t {
  kNone = 0,
  kSymbols = 1,
  kClipboard = 2,
  kQuickMenu = 3,
  kSettings = 4,
  kHandwriting = 5,
};

#pragma pack(push, 1)
struct RequestHeader {
  uint32_t magic = kIpcMagic;
  uint16_t version = kIpcVersion;
  uint16_t opcode = 0;
  uint64_t client_id = 0;
  uint32_t arg0 = 0;       // keyval / cand_index / caret_x / panel_kind
  uint32_t arg1 = 0;       // modifiers / caret_y
  uint32_t arg2 = 0;       // caret_w
  uint32_t arg3 = 0;       // caret_h
  uint32_t payload_bytes = 0;
};

struct ResponseHeader {
  uint32_t magic = kIpcMagic;
  uint16_t version = kIpcVersion;
  uint16_t flags = 0;      // bit 0: handled, bit 1: composing, bit 2: panel_open
  uint32_t commit_bytes = 0;
  uint32_t preedit_bytes = 0;
  uint32_t candidate_count = 0;
};
#pragma pack(pop)

inline constexpr uint16_t kRespHandled = 1u << 0;
inline constexpr uint16_t kRespComposing = 1u << 1;
inline constexpr uint16_t kRespPanelOpen = 1u << 2;

}  // namespace hkrime::win
