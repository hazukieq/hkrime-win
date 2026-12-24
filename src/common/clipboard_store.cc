#include "common/clipboard_store.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace hkrime::win {
namespace {

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::string WideToUtf8(const std::wstring& s) {
  if (s.empty()) return {};
  int n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), n, nullptr, nullptr);
  return out;
}

std::string EscapeField(const std::wstring& text) {
  const std::string utf8 = WideToUtf8(text);
  std::string out;
  out.reserve(utf8.size() + 8);
  for (char c : utf8) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\t': out += "\\t"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

std::wstring UnescapeField(const std::string& s) {
  std::string utf8;
  utf8.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      const char n = s[++i];
      if (n == 't') utf8.push_back('\t');
      else if (n == 'n') utf8.push_back('\n');
      else if (n == 'r') utf8.push_back('\r');
      else utf8.push_back(n);
    } else {
      utf8.push_back(s[i]);
    }
  }
  return Utf8ToWide(utf8);
}

bool IsBlank(const std::wstring& s) {
  for (wchar_t c : s) {
    if (c != L' ' && c != L'\t' && c != L'\r' && c != L'\n' && c != 0x3000) return false;
  }
  return true;
}

}  // namespace

ClipboardStore::ClipboardStore(std::string file_path) : file_path_(std::move(file_path)) {}

void ClipboardStore::Load() {
  items_.clear();
  next_id_ = 1;
  std::ifstream ifs(file_path_, std::ios::binary);
  if (!ifs) return;
  std::string line;
  while (std::getline(ifs, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    std::vector<std::string> fields;
    std::string cur;
    for (char c : line) {
      if (c == '\t') {
        fields.push_back(cur);
        cur.clear();
      } else {
        cur.push_back(c);
      }
    }
    fields.push_back(cur);
    if (fields.size() < 4) continue;
    ClipboardEntry e;
    try {
      e.id = std::stoll(fields[0]);
      e.pinned = fields[1] == "1";
      e.timestamp = std::stoll(fields[2]);
    } catch (...) {
      continue;
    }
    e.text = UnescapeField(fields[3]);
    next_id_ = std::max(next_id_, e.id + 1);
    items_.push_back(std::move(e));
  }
  TrimUnpinnedLocked();
}

void ClipboardStore::Save() const {
  std::error_code ec;
  const std::filesystem::path target(file_path_);
  if (target.has_parent_path()) {
    std::filesystem::create_directories(target.parent_path(), ec);
  }
  const std::filesystem::path tmp = target.string() + ".tmp";
  std::ostringstream os;
  for (const auto& e : items_) {
    os << e.id << '\t' << (e.pinned ? '1' : '0') << '\t' << e.timestamp << '\t'
       << EscapeField(e.text) << '\n';
  }
  const std::string data = os.str();
  {
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) return;
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!ofs.good()) return;
  }
  ::MoveFileExW(tmp.c_str(), target.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

std::vector<ClipboardEntry> ClipboardStore::Entries() const {
  std::vector<ClipboardEntry> out = items_;
  std::sort(out.begin(), out.end(), [](const ClipboardEntry& a, const ClipboardEntry& b) {
    if (a.pinned != b.pinned) return a.pinned > b.pinned;
    if (a.timestamp != b.timestamp) return a.timestamp > b.timestamp;
    return a.id > b.id;
  });
  return out;
}

bool ClipboardStore::HasUnpinned() const {
  return std::any_of(items_.begin(), items_.end(), [](const ClipboardEntry& e) { return !e.pinned; });
}

void ClipboardStore::TrimUnpinnedLocked() {
  // Keep newest unpinned entries; pinned entries are never evicted.
  std::vector<const ClipboardEntry*> unpinned;
  for (const auto& e : items_) {
    if (!e.pinned) unpinned.push_back(&e);
  }
  if (unpinned.size() <= kMaxUnpinned) return;
  std::sort(unpinned.begin(), unpinned.end(),
            [](const ClipboardEntry* a, const ClipboardEntry* b) {
              if (a->timestamp != b->timestamp) return a->timestamp < b->timestamp;
              return a->id < b->id;
            });
  const size_t remove_count = unpinned.size() - kMaxUnpinned;
  std::vector<int64_t> remove_ids;
  for (size_t i = 0; i < remove_count; ++i) remove_ids.push_back(unpinned[i]->id);
  items_.erase(std::remove_if(items_.begin(), items_.end(),
                              [&](const ClipboardEntry& e) {
                                if (e.pinned) return false;
                                return std::find(remove_ids.begin(), remove_ids.end(), e.id) !=
                                       remove_ids.end();
                              }),
               items_.end());
}

bool ClipboardStore::Record(const std::wstring& raw_text, int64_t now_ms) {
  if (raw_text.empty() || IsBlank(raw_text)) return false;
  if (raw_text.size() > 65536) return false;

  auto it = std::find_if(items_.begin(), items_.end(),
                         [&](const ClipboardEntry& e) { return e.text == raw_text; });
  if (it != items_.end()) {
    it->timestamp = now_ms;
  } else {
    ClipboardEntry e;
    e.id = next_id_++;
    e.text = raw_text;
    e.pinned = false;
    e.timestamp = now_ms;
    items_.push_back(std::move(e));
  }
  TrimUnpinnedLocked();
  Save();
  return true;
}

bool ClipboardStore::TogglePin(int64_t id) {
  for (auto& e : items_) {
    if (e.id == id) {
      e.pinned = !e.pinned;
      TrimUnpinnedLocked();
      Save();
      return true;
    }
  }
  return false;
}

bool ClipboardStore::Delete(int64_t id) {
  auto it = std::find_if(items_.begin(), items_.end(),
                         [&](const ClipboardEntry& e) { return e.id == id; });
  if (it == items_.end()) return false;
  items_.erase(it);
  Save();
  return true;
}

bool ClipboardStore::ClearUnpinned() {
  const size_t before = items_.size();
  items_.erase(std::remove_if(items_.begin(), items_.end(),
                              [](const ClipboardEntry& e) { return !e.pinned; }),
               items_.end());
  if (items_.size() == before) return false;
  Save();
  return true;
}

}  // namespace hkrime::win
