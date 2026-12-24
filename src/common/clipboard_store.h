#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hkrime::win {

struct ClipboardEntry {
  int64_t id = 0;
  std::wstring text;
  bool pinned = false;
  int64_t timestamp = 0;
};

// Persistent clipboard history aligned with Android ClipboardStore semantics:
// pinned first, then newest first; unpinned capped at 60; duplicate copy raises entry
// while preserving its pinned state.
class ClipboardStore {
 public:
  explicit ClipboardStore(std::string file_path);
  void Load();
  void Save() const;

  bool Record(const std::wstring& raw_text, int64_t now_ms);
  bool TogglePin(int64_t id);
  bool Delete(int64_t id);
  bool ClearUnpinned();
  std::vector<ClipboardEntry> Entries() const;
  bool HasUnpinned() const;

  static constexpr size_t kMaxUnpinned = 60;

 private:
  void TrimUnpinnedLocked();
  std::string file_path_;
  std::vector<ClipboardEntry> items_;
  int64_t next_id_ = 1;
};

}  // namespace hkrime::win
