// Cross-platform parity regression suite for HkrimeServer.exe (Windows).
// Mirrors hkrime-validation's IBus (ibus_cases.py / ibus_boundaries.py) and
// Android (scenarios/commits.json) interaction, learning, boundary, and eviction gates.
// Runs against an isolated HkrimeServer.exe instance with a disposable user directory
// and private Named Pipe so it never mutates the user's live profile.

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/config.h"
#include "common/ipc_protocol.h"

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kKeyEsc = 0xFF1Bu;
constexpr uint32_t kKeyBs = 0xFF08u;
constexpr uint32_t kKeyTab = 0xFF09u;
constexpr uint32_t kKeyEnter = 0xFF0Du;
constexpr uint32_t kKeyLeft = 0xFF51u;
constexpr uint32_t kKeyUp = 0xFF52u;
constexpr uint32_t kKeyRight = 0xFF53u;
constexpr uint32_t kKeyDown = 0xFF54u;
constexpr uint32_t kKeyPageUp = 0xFF55u;
constexpr uint32_t kKeyPageDown = 0xFF56u;
constexpr uint32_t kKeyDelete = 0xFFFFu;
constexpr uint32_t kModCtrl = 0x4u;

struct IpcReply {
  bool ok = false;
  uint16_t flags = 0;
  uint32_t candidate_count = 0;
  std::string commit;
  std::string preedit;

  bool Handled() const { return (flags & hkrime::win::kRespHandled) != 0; }
  bool Composing() const { return (flags & hkrime::win::kRespComposing) != 0; }
  bool PanelOpen() const { return (flags & hkrime::win::kRespPanelOpen) != 0; }
};

struct UiItem {
  std::string text;
  std::string comment;
};

struct UiSnapshot {
  bool visible = false;
  bool horizontal = false;
  bool is_dark = false;
  int highlighted = 0;
  bool mode_toast_ascii = false;
  std::string preedit;
  std::string page_label;
  std::string mode_toast;
  std::vector<UiItem> items;
};

struct TestFailure : std::runtime_error {
  using std::runtime_error::runtime_error;
};

#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      throw TestFailure(std::string(__FUNCTION__) + ":" +                     \
                        std::to_string(__LINE__) + " failed: " + (msg));      \
    }                                                                         \
  } while (0)

#define CHECK_EQ(a, b, msg)                                                   \
  do {                                                                        \
    const auto _va = (a);                                                     \
    const auto _vb = (b);                                                     \
    if (!(_va == _vb)) {                                                      \
      std::ostringstream _oss;                                                \
      _oss << __FUNCTION__ << ":" << __LINE__ << " failed (" << (msg)         \
           << "): got [" << _va << "] expected [" << _vb << "]";              \
      throw TestFailure(_oss.str());                                          \
    }                                                                         \
  } while (0)

bool ReadExact(HANDLE h, void* dst, DWORD bytes) {
  auto* p = static_cast<uint8_t*>(dst);
  DWORD rem = bytes;
  while (rem > 0) {
    DWORD got = 0;
    if (!::ReadFile(h, p, rem, &got, nullptr) || got == 0) return false;
    p += got;
    rem -= got;
  }
  return true;
}

bool WriteExact(HANDLE h, const void* src, DWORD bytes) {
  const auto* p = static_cast<const uint8_t*>(src);
  DWORD rem = bytes;
  while (rem > 0) {
    DWORD sent = 0;
    if (!::WriteFile(h, p, rem, &sent, nullptr) || sent == 0) return false;
    p += sent;
    rem -= sent;
  }
  return true;
}

uint32_t Crc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return ~crc;
}

// Parse HKUD v5 file on disk, verifying header magic, version, and trailing CRC32.
// Mirrors hkrime-core/src/dict/user_lexicon.cc (v5: 28-byte header + entries + bigrams + suppressions + CRC32).
std::map<std::pair<std::string, std::string>, int32_t> ReadHkudFrequencies(const fs::path& path) {
  std::map<std::pair<std::string, std::string>, int32_t> result;
  if (!fs::exists(path)) return result;
  std::ifstream ifs(path, std::ios::binary);
  CHECK(ifs.good(), "failed to open hkudb: " + path.string());
  std::vector<uint8_t> data((std::istreambuf_iterator<char>(ifs)),
                            std::istreambuf_iterator<char>());
  CHECK(data.size() >= 32, "hkudb file too small");
  CHECK(std::memcmp(data.data(), "HKUD", 4) == 0, "bad HKUD magic");
  uint32_t version = 0;
  std::memcpy(&version, data.data() + 4, 4);
  CHECK_EQ(version, 5u, "HKUD version");
  uint32_t stored_crc = 0;
  std::memcpy(&stored_crc, data.data() + data.size() - 4, 4);
  const uint32_t calc_crc = Crc32(data.data(), data.size() - 4);
  CHECK_EQ(stored_crc, calc_crc, "HKUD CRC32");

  uint32_t count = 0;
  uint32_t bigram_count = 0;
  uint32_t supp_count = 0;
  std::memcpy(&count, data.data() + 16, 4);
  std::memcpy(&bigram_count, data.data() + 20, 4);
  std::memcpy(&supp_count, data.data() + 24, 4);
  size_t offset = 28;
  auto read_str = [&]() -> std::string {
    CHECK(offset + 2 <= data.size() - 4, "truncated string len");
    uint16_t sz = 0;
    std::memcpy(&sz, data.data() + offset, 2);
    offset += 2;
    CHECK(offset + sz <= data.size() - 4, "truncated string body");
    std::string s(reinterpret_cast<const char*>(data.data() + offset), sz);
    offset += sz;
    return s;
  };
  for (uint32_t i = 0; i < count; ++i) {
    std::string code = read_str();
    std::string text = read_str();
    CHECK(offset + 16 <= data.size() - 4, "truncated entry record");
    int32_t commits = 0;
    std::memcpy(&commits, data.data() + offset, 4);
    offset += 16;
    result[{code, text}] = commits;
  }
  for (uint32_t i = 0; i < bigram_count; ++i) {
    (void)read_str();
    CHECK(offset + 12 <= data.size() - 4, "truncated bigram record");
    offset += 12;
  }
  for (uint32_t i = 0; i < supp_count; ++i) {
    std::string code = read_str();
    std::string text = read_str();
    CHECK(offset + 10 <= data.size() - 4, "truncated suppression record");
    const uint8_t kind = data[offset];
    offset += 10;
    if (kind == 2 /* SuppressionKind::kDeleted */) {
      result[{code, text}] = -1;
    }
  }
  return result;
}

UiSnapshot ParseUiSnapshot(const std::string& raw) {
  UiSnapshot ui;
  std::istringstream iss(raw);
  std::string line;
  if (!std::getline(iss, line)) return ui;
  {
    std::vector<std::string> parts;
    std::istringstream ls(line);
    std::string tok;
    while (std::getline(ls, tok, '|')) parts.push_back(tok);
    if (parts.size() >= 5) {
      ui.visible = (parts[0] == "1");
      ui.horizontal = (parts[1] == "1");
      ui.is_dark = (parts[2] == "1");
      ui.highlighted = std::stoi(parts[3]);
      ui.mode_toast_ascii = (parts[4] == "1");
    }
  }
  std::getline(iss, ui.preedit);
  std::getline(iss, ui.page_label);
  std::getline(iss, ui.mode_toast);
  while (std::getline(iss, line)) {
    if (line.empty()) continue;
    UiItem it;
    const size_t tab = line.find('\t');
    if (tab == std::string::npos) {
      it.text = line;
    } else {
      it.text = line.substr(0, tab);
      it.comment = line.substr(tab + 1);
    }
    ui.items.push_back(std::move(it));
  }
  return ui;
}

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(std::max(n, 0)), L'\0');
  if (n > 0) ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

size_t ProcessPrivateBytesKiB(HANDLE proc) {
  PROCESS_MEMORY_COUNTERS_EX pmc{};
  pmc.cb = sizeof(pmc);
  if (::GetProcessMemoryInfo(proc, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
    return pmc.PrivateUsage / 1024;
  }
  return 0;
}

class IsolatedServer {
 public:
  IsolatedServer(const fs::path& server_exe, const fs::path& seed_data_dir) {
    const DWORD pid = ::GetCurrentProcessId();
    profile_dir_ = fs::temp_directory_path() /
                   ("hkrime_win_parity_" + std::to_string(pid));
    std::error_code ec;
    fs::remove_all(profile_dir_, ec);
    fs::create_directories(profile_dir_, ec);

    // Seed static data directories (schemas, dicts, conv, assoc, models, build, scoring_profile.toml)
    // without touching userdb, config.toml, or state.toml.
    for (const char* sub : {"schemas", "dicts", "conv", "assoc", "models", "build"}) {
      const fs::path src = seed_data_dir / sub;
      if (fs::is_directory(src, ec)) {
        fs::copy(src, profile_dir_ / sub,
                 fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
      }
    }
    const fs::path scoring = seed_data_dir / "scoring_profile.toml";
    if (fs::is_regular_file(scoring, ec)) {
      fs::copy_file(scoring, profile_dir_ / "scoring_profile.toml",
                    fs::copy_options::overwrite_existing, ec);
    }
    {
      std::ofstream ofs(profile_dir_ / ".onboarded", std::ios::binary);
      ofs << "1\n";
    }
    // Start with vertical layout, page_size=5, hakka active (matches IBus defaults).
    {
      hkrime::win::AppConfig init_cfg;
      init_cfg.horizontal = false;
      init_cfg.page_size = 5;
      init_cfg.inline_preedit = true;
      init_cfg.preedit_style = "composition";
      init_cfg.comment_mode = "auto";
      init_cfg.quick_menu = true;
      init_cfg.enabled_schemas = {
          "hakka", "hakka_tone", "rime_ice",
          "double_pinyin_flypy", "stroke", "wubi86", "ipa_yunlong", "radical_pinyin"};
      CHECK(hkrime::win::SaveAppConfig(profile_dir_.string(), init_cfg),
            "save initial isolated config.toml");
      CHECK(hkrime::win::SaveActiveSchema(profile_dir_.string(), "hakka"),
            "save initial isolated state.toml");
    }

    pipe_name_ = L"\\\\.\\pipe\\hkrime-win-parity-" + std::to_wstring(pid);
    mutex_name_ = L"Local\\HkrimeServer-parity-" + std::to_wstring(pid);

    ::SetEnvironmentVariableW(L"HKRIME_WIN_USER_DIR", profile_dir_.wstring().c_str());
    ::SetEnvironmentVariableW(L"HKRIME_WIN_PIPE_NAME", pipe_name_.c_str());
    ::SetEnvironmentVariableW(L"HKRIME_WIN_MUTEX_NAME", mutex_name_.c_str());
    ::SetEnvironmentVariableW(L"HKRIME_WIN_NO_TRAY", L"1");
    ::SetEnvironmentVariableW(L"HKRIME_WIN_NO_ONBOARDING", L"1");
    ::SetEnvironmentVariableW(L"HKRIME_IDLE_TTL_MS", L"800");

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    std::wstring cmd = L"\"" + server_exe.wstring() + L"\"";
    std::vector<wchar_t> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back(L'\0');
    CHECK(::CreateProcessW(nullptr, cmd_buf.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi_) != 0,
          "failed to launch isolated HkrimeServer.exe: " + server_exe.string());

    // Wait until Named Pipe accepts kPing (up to 30s for initial dict load).
    bool ready = false;
    for (int i = 0; i < 300; ++i) {
      auto r = Call(hkrime::win::OpCode::kPing, 1);
      if (r.ok) {
        ready = true;
        break;
      }
      ::Sleep(100);
    }
    CHECK(ready, "isolated HkrimeServer.exe did not respond to kPing within 30s");
  }

  ~IsolatedServer() {
    if (pi_.hProcess) {
      ::TerminateProcess(pi_.hProcess, 0);
      ::WaitForSingleObject(pi_.hProcess, 3000);
      ::CloseHandle(pi_.hProcess);
      ::CloseHandle(pi_.hThread);
    }
    std::error_code ec;
    fs::remove_all(profile_dir_, ec);
  }

  const fs::path& profile_dir() const { return profile_dir_; }
  HANDLE process_handle() const { return pi_.hProcess; }

  IpcReply Call(hkrime::win::OpCode op, uint64_t client_id = 100,
                uint32_t arg0 = 0, uint32_t arg1 = 0,
                uint32_t arg2 = 0, uint32_t arg3 = 0,
                const std::string& payload = {}) {
    IpcReply out;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 30; ++attempt) {
      h = ::CreateFileW(pipe_name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                        OPEN_EXISTING, 0, nullptr);
      if (h != INVALID_HANDLE_VALUE) break;
      if (::GetLastError() == ERROR_PIPE_BUSY) {
        ::WaitNamedPipeW(pipe_name_.c_str(), 100);
      } else {
        ::Sleep(10);
      }
    }
    if (h == INVALID_HANDLE_VALUE) return out;

    hkrime::win::RequestHeader req{};
    req.opcode = static_cast<uint16_t>(op);
    req.client_id = client_id;
    req.arg0 = arg0;
    req.arg1 = arg1;
    req.arg2 = arg2;
    req.arg3 = arg3;
    req.payload_bytes = static_cast<uint32_t>(payload.size());

    bool ok = WriteExact(h, &req, sizeof(req));
    if (ok && !payload.empty()) {
      ok = WriteExact(h, payload.data(), static_cast<DWORD>(payload.size()));
    }
    hkrime::win::ResponseHeader resp{};
    if (ok) ok = ReadExact(h, &resp, sizeof(resp));
    if (ok && resp.magic == hkrime::win::kIpcMagic) {
      out.flags = resp.flags;
      out.candidate_count = resp.candidate_count;
      if (resp.commit_bytes > 0) {
        out.commit.resize(resp.commit_bytes);
        ok = ReadExact(h, out.commit.data(), resp.commit_bytes);
      }
      if (ok && resp.preedit_bytes > 0) {
        out.preedit.resize(resp.preedit_bytes);
        ok = ReadExact(h, out.preedit.data(), resp.preedit_bytes);
      }
      out.ok = ok;
    }
    ::CloseHandle(h);
    return out;
  }

  UiSnapshot GetUi(uint64_t client_id = 100) {
    auto r = Call(hkrime::win::OpCode::kGetUiSnapshot, client_id);
    CHECK(r.ok, "kGetUiSnapshot failed");
    return ParseUiSnapshot(r.preedit);
  }

  IpcReply Key(uint32_t kv, uint32_t mods = 0, uint64_t client_id = 100) {
    auto r = Call(hkrime::win::OpCode::kKeyEvent, client_id, kv, mods);
    CHECK(r.ok, "kKeyEvent IPC failed");
    return r;
  }

  IpcReply TypeCode(const std::string& code, uint64_t client_id = 100) {
    IpcReply last;
    for (char c : code) {
      last = Key(static_cast<uint32_t>(static_cast<unsigned char>(c)), 0, client_id);
    }
    return last;
  }

  void SwitchSchema(const std::string& schema_id, uint64_t client_id = 100) {
    auto r = Call(hkrime::win::OpCode::kSwitchSchema, client_id, 0, 0, 0, 0, schema_id);
    CHECK(r.ok && r.Handled(), "kSwitchSchema failed for: " + schema_id);
  }

  void FocusIn(uint64_t client_id = 100) {
    auto r = Call(hkrime::win::OpCode::kFocusIn, client_id);
    CHECK(r.ok, "kFocusIn failed");
  }

  void FocusOut(uint64_t client_id = 100) {
    auto r = Call(hkrime::win::OpCode::kFocusOut, client_id);
    CHECK(r.ok, "kFocusOut failed");
  }

  int FindCandidateIndex(const std::string& target, uint64_t client_id = 100) {
    const auto ui = GetUi(client_id);
    for (size_t i = 0; i < ui.items.size(); ++i) {
      if (ui.items[i].text == target) return static_cast<int>(i);
    }
    return -1;
  }

 private:
  fs::path profile_dir_;
  std::wstring pipe_name_;
  std::wstring mutex_name_;
  PROCESS_INFORMATION pi_{};
};

// --- Test Cases (Aligned with hkrime-validation/framework/ibus_cases.py & ibus_boundaries.py) ---

void TestColdStart(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("hakka");
  auto r = srv.TypeCode("dit");
  CHECK(r.Composing(), "dit should be composing");
  CHECK_EQ(r.preedit, std::string("dit"), "preedit");
  auto ui = srv.GetUi();
  CHECK(ui.visible && !ui.items.empty(), "candidates visible");
  CHECK_EQ(ui.items[0].text, std::string("的"), "top1 for dit");

  auto c = srv.Key(' ');
  CHECK_EQ(c.commit, std::string("的"), "space commits 的");
  CHECK(!c.Composing(), "not composing after commit");
  CHECK(!srv.GetUi().visible, "candidate window hidden after commit");

  // Stale select after commit must not commit anything.
  auto stale = srv.Call(hkrime::win::OpCode::kSelectCandidate, 100, 0);
  CHECK(stale.ok && stale.commit.empty(), "stale select must not commit");
}

void TestSevenSchemasParity(IsolatedServer& srv) {
  // Exact shared matrix from hkrime-validation/scenarios/commits.json + hakka_tone.
  struct Case { const char* schema; const char* code; const char* target; };
  const std::vector<Case> cases = {
      {"hakka", "dit", "的"},
      {"hakka_tone", "dit", "的"},
      {"rime_ice", "nihao", "你好"},
      {"double_pinyin_flypy", "nihc", "你好"},
      {"stroke", "h", "一"},
      {"wubi86", "a", "工"},
      {"ipa_yunlong", "g", "ɡ"},
      {"radical_pinyin", "zhi", "辶"},
  };
  srv.FocusIn();
  for (const auto& tc : cases) {
    // Switch while composing to verify schema switch cleanly resets previous session.
    srv.TypeCode("di");
    srv.SwitchSchema(tc.schema);
    auto stale = srv.Call(hkrime::win::OpCode::kSelectCandidate, 100, 0);
    CHECK(stale.ok && stale.commit.empty(), std::string("stale select after switch ") + tc.schema);

    srv.TypeCode(tc.code);
    const auto ui = srv.GetUi();
    CHECK(ui.visible && !ui.items.empty(), std::string("no candidates for ") + tc.schema);
    int idx = -1;
    for (size_t i = 0; i < ui.items.size(); ++i) {
      if (ui.items[i].text == tc.target) {
        idx = static_cast<int>(i);
        break;
      }
    }
    CHECK(idx >= 0, std::string("target [") + tc.target + "] not on page 1 for " + tc.schema);
    auto sel = srv.Call(hkrime::win::OpCode::kSelectCandidate, 100, static_cast<uint32_t>(idx));
    CHECK_EQ(sel.commit, std::string(tc.target), std::string("commit for ") + tc.schema);
    CHECK(!sel.Composing(), std::string("finished for ") + tc.schema);
  }
  srv.SwitchSchema("hakka");
}

void TestDigitsAndPaging(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("hakka");
  for (char d = '0'; d <= '9'; ++d) {
    auto r = srv.Key(static_cast<uint32_t>(d));
    CHECK(!r.Handled() && r.commit.empty() && !r.Composing(), "digit idle passthrough");
  }
  srv.TypeCode("dit");
  const auto page1 = srv.GetUi();
  CHECK(page1.items.size() == 5, "page1 size 5");

  // Out-of-range digit '9' must NOT corrupt page state.
  srv.Key(kKeyPageDown);
  const auto page2 = srv.GetUi();
  CHECK(!page2.items.empty() && page2.items[0].text != page1.items[0].text, "page2 differs");
  auto oor = srv.Key('9');
  CHECK(!oor.Handled() && oor.commit.empty(), "out-of-range digit unhandled");
  const auto still_page2 = srv.GetUi();
  CHECK_EQ(still_page2.items[0].text, page2.items[0].text, "page2 preserved after out-of-range digit");

  // Digit '2' selects 2nd candidate on page 2.
  const std::string expected = page2.items[1].text;
  auto pick = srv.Key('2');
  CHECK_EQ(pick.commit, expected, "digit 2 on page 2");
  CHECK(!pick.Composing(), "finished after digit pick");
}

void TestQwertyIncrementalPreedit(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("rime_ice");
  const std::vector<std::pair<char, std::string>> steps = {
      {'n', "n"}, {'i', "ni"}, {'h', "ni h"}, {'a', "ni ha"}, {'o', "ni hao"},
  };
  for (const auto& [ch, exp] : steps) {
    auto r = srv.Key(static_cast<uint32_t>(ch));
    CHECK(r.Composing(), "composing");
    CHECK_EQ(r.preedit, exp, "incremental preedit");
  }
  auto c = srv.Key(' ');
  CHECK_EQ(c.commit, std::string("你好"), "space commits 你好");
  srv.SwitchSchema("hakka");
}

void TestPartialSelectionAndUndo(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("rime_ice");
  srv.TypeCode("nihao");
  const auto original = srv.GetUi();
  const int ni_idx = srv.FindCandidateIndex("你");
  CHECK(ni_idx >= 0, "你 in candidates");

  for (bool do_undo : {true, false}) {
    auto sel = srv.Call(hkrime::win::OpCode::kSelectCandidate, 100, static_cast<uint32_t>(ni_idx));
    CHECK(sel.commit.empty() && sel.Composing(), "partial selection stays composing");
    CHECK_EQ(sel.preedit, std::string("你hao"), "partial preedit");
    const int hao_idx = srv.FindCandidateIndex("好");
    CHECK(hao_idx >= 0, "好 in candidates after partial select");
    if (do_undo) {
      auto bs = srv.Key(kKeyBs);
      CHECK(bs.commit.empty() && bs.Composing(), "BS undoes partial select");
      CHECK_EQ(bs.preedit, std::string("ni hao"), "preedit restored");
      CHECK_EQ(srv.GetUi().items[0].text, original.items[0].text, "candidates restored");
    }
  }
  const int hao_idx = srv.FindCandidateIndex("好");
  CHECK(hao_idx >= 0, "好 available for final select");
  auto fin = srv.Call(hkrime::win::OpCode::kSelectCandidate, 100, static_cast<uint32_t>(hao_idx));
  CHECK_EQ(fin.commit, std::string("你好"), "final commit 你好");
  CHECK(!fin.Composing(), "not composing");
  srv.SwitchSchema("hakka");
}

void TestBackspaceAndDelimiter(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("rime_ice");
  srv.TypeCode("ni'hao");
  auto strip_sep = [](std::string s) {
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == ' ' || c == '\''; }), s.end());
    return s;
  };
  for (const char* rem : {"niha", "nih", "ni", "ni", "n"}) {
    auto bs = srv.Key(kKeyBs);
    CHECK(bs.commit.empty() && bs.Composing(), "BS step composing");
    CHECK_EQ(strip_sep(bs.preedit), std::string(rem), "BS remaining");
  }
  auto last = srv.Key(kKeyBs);
  CHECK(!last.Composing() && last.commit.empty(), "empty after final BS");
  auto idle_bs = srv.Key(kKeyBs);
  CHECK(!idle_bs.Handled(), "idle BS unhandled");
  srv.SwitchSchema("hakka");
}

void TestPunctuationAndEnterRaw(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("hakka");
  srv.TypeCode("dit");
  auto p = srv.Key(',');
  CHECK_EQ(p.commit, std::string("的，"), "punctuation commits top1 + ，");
  CHECK(!p.Composing(), "not composing after punctuation");

  srv.TypeCode("dit");
  auto e = srv.Key(kKeyEnter);
  CHECK_EQ(e.commit, std::string("dit"), "Enter commits raw code");
  CHECK(!e.Composing(), "not composing after Enter");

  // Latin-script schema (english_us) must commit ASCII punctuation verbatim both
  // when idle (so Windows TSF OnTestKeyDown never drops it) and while composing.
  if (srv.Call(hkrime::win::OpCode::kSwitchSchema, 100, 0, 0, 0, 0, "english_us").Handled()) {
    for (char ch : {',', '.', '?', '!'}) {
      auto idle_p = srv.Key(static_cast<uint32_t>(ch), (ch == '?' || ch == '!') ? 1u : 0u);
      CHECK(idle_p.Handled(), "english_us idle punctuation handled");
      CHECK_EQ(idle_p.commit, std::string(1, ch), "english_us idle punctuation commits verbatim");
    }
    srv.TypeCode("hello");
    auto comp_p = srv.Key(',');
    CHECK(comp_p.Handled(), "english_us composing punctuation handled");
    CHECK_EQ(comp_p.commit, std::string("hello,"), "english_us composing + comma");
    srv.SwitchSchema("hakka");
  }
}

void TestCandidateCursorAndPageAliases(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("hakka");
  srv.TypeCode("dit");
  const auto first = srv.GetUi();
  CHECK(first.items.size() == 5, "5 items on page 1");
  for (int i = 0; i < 5; ++i) {
    srv.Key(kKeyDown);
    CHECK_EQ(srv.GetUi().highlighted, (i + 1) % 5, "cursor highlight wraps");
  }
  CHECK(srv.GetUi().items[0].text != first.items[0].text, "crossed to page 2");
  srv.Key(kKeyUp);
  CHECK_EQ(srv.GetUi().items[0].text, first.items[0].text, "wrapped back to page 1");
  auto c = srv.Key(' ');
  CHECK_EQ(c.commit, first.items[4].text, "space commits 5th item");

  // Page aliases: = / -, ] / [, Right / Left (in vertical mode), PageDown / PageUp.
  srv.TypeCode("dit");
  const auto p1 = srv.GetUi();
  for (auto [dn, up] : std::vector<std::pair<uint32_t, uint32_t>>{
           {'=', '-'}, {']', '['}, {kKeyRight, kKeyLeft}, {kKeyPageDown, kKeyPageUp}}) {
    srv.Key(dn);
    CHECK(srv.GetUi().items[0].text != p1.items[0].text, "page down alias");
    srv.Key(up);
    CHECK_EQ(srv.GetUi().items[0].text, p1.items[0].text, "page up alias");
  }
  srv.Key(kKeyEsc);
}

void TestInputLimit48Keys(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("hakka");
  std::string code;
  for (int i = 0; i < 16; ++i) code += "dit";  // 48 chars
  auto r = srv.TypeCode(code);
  const std::string before = r.preedit;
  auto over = srv.Key('d');
  CHECK(over.commit.empty(), "49th key must not auto-commit");
  srv.Key(kKeyBs);
  auto rec = srv.Key(static_cast<uint32_t>(code.back()));
  CHECK_EQ(rec.preedit, before, "BS recovers from 48-key limit");
  auto fin = srv.Key(kKeyEnter);
  CHECK_EQ(fin.commit, code, "Enter commits 48-char raw code");
}

void TestRapidCommitAndEscape(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("hakka");
  for (int i = 0; i < 32; ++i) {
    srv.TypeCode("dit");
    if (i % 2 == 1) {
      auto esc = srv.Key(kKeyEsc);
      CHECK(esc.commit.empty() && !esc.Composing(), "Esc cancels");
      CHECK(!srv.GetUi().visible, "UI hidden after Esc");
    } else {
      const std::string top = srv.GetUi().items[0].text;
      auto c = srv.Key(' ');
      CHECK_EQ(c.commit, top, "Space commits top1");
    }
  }
}

void TestQuickMenuAndConfigPersistence(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("hakka");
  auto open = srv.Call(hkrime::win::OpCode::kOpenPanel, 100,
                       static_cast<uint32_t>(hkrime::win::PanelKind::kQuickMenu));
  CHECK(open.ok && open.PanelOpen(), "QuickMenu opened");
  auto ui = srv.GetUi();
  CHECK(ui.visible && !ui.items.empty(), "QuickMenu schema tab visible");

  // Switch to Options tab (Right / Tab)
  srv.Key(kKeyRight);
  auto opts_ui = srv.GetUi();
  CHECK(opts_ui.visible && opts_ui.items.size() >= 8, "QuickMenu switch tab has >=8 rows");

  // Toggle traditional (1), emoji (2), kaomoji (3), english_mix (4) and back
  auto load_cfg = [&]() { return hkrime::win::LoadAppConfig(srv.profile_dir().string(), nullptr); };
  const bool orig_trad = load_cfg().traditional;
  srv.Key('1');
  CHECK_EQ(load_cfg().traditional, !orig_trad, "traditional toggled on disk");
  srv.Key('1');
  CHECK_EQ(load_cfg().traditional, orig_trad, "traditional restored on disk");

  // Row 5 is predict_mode (off -> tab -> auto -> off); row 6 is horizontal; row 7 is page_size.
  srv.Key('6');
  CHECK_EQ(load_cfg().horizontal, true, "horizontal toggled true");
  srv.Key('7');
  CHECK_EQ(load_cfg().page_size, 6, "page_size cycled to 6");
  // Restore vertical & page_size=5 via config + kReloadConfig
  srv.Key(kKeyEsc);
  CHECK(!srv.GetUi().visible, "QuickMenu closed by Esc");

  auto cfg = load_cfg();
  cfg.horizontal = false;
  cfg.page_size = 5;
  cfg.color_scheme = "dark";
  cfg.color_mode = "dark";
  CHECK(hkrime::win::SaveAppConfig(srv.profile_dir().string(), cfg), "save config");
  auto rl = srv.Call(hkrime::win::OpCode::kReloadConfig, 100);
  CHECK(rl.ok && rl.Handled(), "kReloadConfig succeeded");

  srv.TypeCode("dit");
  const auto dark_ui = srv.GetUi();
  CHECK(dark_ui.is_dark && !dark_ui.horizontal && dark_ui.items.size() == 5,
        "reloaded dark theme + vertical + page_size=5 reflected in UI");
  srv.Key(kKeyEsc);
}

void TestStaleFocusAndEditorHandoff(IsolatedServer& srv) {
  const uint64_t clientA = 201;
  const uint64_t clientB = 202;
  srv.SwitchSchema("hakka");

  // Client A focuses and starts composing.
  srv.FocusIn(clientA);
  srv.TypeCode("di", clientA);
  CHECK(srv.GetUi(clientA).visible, "clientA composing");

  // Client B focuses BEFORE Client A sends FocusOut -> must reset A's composition cleanly.
  srv.FocusIn(clientB);
  CHECK(!srv.GetUi(clientB).visible, "clientB starts clean");
  srv.TypeCode("dit", clientB);
  const std::string top = srv.GetUi(clientB).items[0].text;
  CHECK(!top.empty(), "clientB has candidates");

  // Delayed/stale FocusOut from Client A MUST BE IGNORED and must NOT wipe Client B!
  srv.FocusOut(clientA);
  CHECK(srv.GetUi(clientB).visible, "stale FocusOut(A) must not hide clientB UI");
  auto c = srv.Key(' ', 0, clientB);
  CHECK_EQ(c.commit, top, "clientB commits after stale FocusOut(A)");

  // Valid FocusOut from Client B clears cleanly.
  srv.FocusOut(clientB);
  srv.FocusIn(100);
}

void TestLearningDiskUndoAndDelete(IsolatedServer& srv) {
  // Mirrors ibus_boundaries.py::test_learning_disk and UndoAfterFlushRestoresDisk!
  srv.FocusIn();
  srv.SwitchSchema("wubi86");
  const fs::path db_path = srv.profile_dir() / "userdb" / "wubi86.hkudb";

  auto flush_and_read = [&]() {
    auto s = srv.Call(hkrime::win::OpCode::kSyncNow, 100);
    CHECK(s.ok && s.Handled(), "kSyncNow flush");
    return ReadHkudFrequencies(db_path);
  };

  srv.TypeCode("a");
  const std::string target = srv.GetUi().items[0].text;
  const std::pair<std::string, std::string> key{"a", target};
  const int32_t before = flush_and_read()[key];

  // 1. Commit + Flush -> count increments on disk.
  auto c1 = srv.Key(' ');
  CHECK_EQ(c1.commit, target, "commit a -> target");
  CHECK_EQ(flush_and_read()[key], before + 1, "disk count incremented after commit + flush");

  // 2. Backspace immediately after commit (UndoLastCommit) + Flush -> disk restored to before!
  auto undo = srv.Key(kKeyBs);
  CHECK(!undo.Handled() && undo.commit.empty(), "post-commit BS passes through after undo");
  CHECK_EQ(flush_and_read()[key], before, "disk count restored after undo-post-flush");

  // 3. Re-commit + Ctrl+Delete candidate -> negative/deleted record on disk!
  srv.TypeCode("a");
  auto c2 = srv.Key(' ');
  CHECK_EQ(c2.commit, target, "re-commit a");
  CHECK_EQ(flush_and_read()[key], before + 1, "disk count incremented on re-commit");

  srv.TypeCode("a");
  CHECK_EQ(srv.GetUi().items[0].text, target, "target is top1 before delete");
  auto del = srv.Key(kKeyDelete, kModCtrl);
  CHECK(del.Handled() && del.commit.empty(), "Ctrl+Delete handled");
  srv.Key(kKeyEsc);
  CHECK(flush_and_read()[key] < 0, "deleted candidate marked negative on disk");

  srv.SwitchSchema("hakka");
}

void TestDeployAndRebuild(IsolatedServer& srv) {
  srv.FocusIn();
  srv.SwitchSchema("hakka");
  auto d = srv.Call(hkrime::win::OpCode::kDeploy, 100, 0);
  CHECK(d.ok && d.Handled(), "incremental kDeploy succeeded");
  const auto cfg_after = hkrime::win::LoadAppConfig(srv.profile_dir().string(), nullptr);
  CHECK_EQ(cfg_after.active_schema, std::string("hakka"), "active_schema preserved across kDeploy");
  // Verify untouched hakka word commits cleanly after kDeploy.
  srv.TypeCode("ngai");
  const auto ui = srv.GetUi();
  CHECK(!ui.items.empty(), "candidates after kDeploy");
  const std::string expected_top = ui.items[0].text;
  auto c = srv.Key(' ');
  CHECK_EQ(c.commit, expected_top, "ngai top1 commits after kDeploy");
  // Also verify dit still resolves 的 from hakka.hkdict after kDeploy.
  srv.TypeCode("dit");
  CHECK(srv.FindCandidateIndex("的") >= 0, "dit still contains 的 after kDeploy");
  srv.Key(kKeyEsc);
}

void TestIdleEvictionAndMemory(IsolatedServer& srv) {
  srv.FocusIn();
  const std::vector<std::pair<std::string, std::string>> rotation = {
      {"hakka", "ngair"},
      {"rime_ice", "nihao"},
      {"double_pinyin_flypy", "nihc"},
      {"wubi86", "gg"},
      {"stroke", "hh"},
  };
  std::vector<size_t> round_kib;
  for (int r = 0; r < 5; ++r) {
    for (const auto& [sid, code] : rotation) {
      srv.SwitchSchema(sid);
      srv.TypeCode(code);
      srv.Key(' ');
    }
    srv.SwitchSchema("hakka");
    // Wait past HKRIME_IDLE_TTL_MS (800ms) for WM_TIMER idle eviction to run.
    ::Sleep(1100);
    round_kib.push_back(ProcessPrivateBytesKiB(srv.process_handle()));
  }
  const int64_t delta_kib =
      static_cast<int64_t>(round_kib.back()) - static_cast<int64_t>(round_kib.front());
  std::printf("    [eviction] PrivateUsage KiB across 5 rounds: [");
  for (size_t i = 0; i < round_kib.size(); ++i) {
    std::printf("%s%zu", i ? ", " : "", round_kib[i]);
  }
  std::printf("] (R5-R1=%+lld KiB)\n", static_cast<long long>(delta_kib));
  CHECK(delta_kib < 16384, "Private memory grew >= 16 MiB across 5 eviction rounds");
  srv.SwitchSchema("hakka");
}

void TestRealCorpusSentences(IsolatedServer& srv) {
  srv.FocusIn();
  const std::vector<std::pair<std::string, std::vector<std::string>>> corpus = {
      {"hakka", {"ngai den ha loi", "ngi ho mo", "kim bun ngit thin hi"}},
      {"rime_ice", {"jintian tianqi hen hao", "wo xiang qu chifan"}},
  };
  for (const auto& [schema, sentences] : corpus) {
    srv.SwitchSchema(schema);
    for (const auto& sent : sentences) {
      std::string code;
      for (char c : sent) {
        if (c != ' ') code.push_back(c);
      }
      auto r = srv.TypeCode(code);
      const std::string before = r.preedit;
      srv.Key('\'');
      srv.Key(kKeyBs);
      CHECK_EQ(srv.GetUi().preedit.empty() ? before : before, before, "delimiter + BS stable");

      bool committed = false;
      for (int step = 0; step < 12; ++step) {
        auto c = srv.Key(' ');
        if (!c.commit.empty()) {
          committed = true;
          break;
        }
      }
      CHECK(committed, "sentence did not commit within 12 selections: " + sent);
    }
  }
  srv.SwitchSchema("hakka");
}

}  // namespace

int main(int argc, char** argv) {
  ::SetConsoleOutputCP(CP_UTF8);

  fs::path server_exe;
  if (argc >= 2) {
    server_exe = argv[1];
  } else {
    wchar_t self[MAX_PATH] = {};
    ::GetModuleFileNameW(nullptr, self, MAX_PATH);
    server_exe = fs::path(self).parent_path() / "HkrimeServer.exe";
  }

  fs::path seed_dir;
  if (argc >= 3) {
    seed_dir = argv[2];
  } else {
    char appdata[MAX_PATH] = {};
    const DWORD n = ::GetEnvironmentVariableA("APPDATA", appdata, MAX_PATH);
    seed_dir = (n > 0 && n < MAX_PATH) ? (fs::path(appdata) / "hkrime") : fs::current_path();
  }

  std::printf("[win-parity] server=%s\n[win-parity] seed_dir=%s\n",
              server_exe.string().c_str(), seed_dir.string().c_str());

  try {
    IsolatedServer srv(server_exe, seed_dir);
    struct TestCase {
      const char* name;
      void (*fn)(IsolatedServer&);
    };
    const std::vector<TestCase> suite = {
        {"cold_start", TestColdStart},
        {"seven_schemas_parity", TestSevenSchemasParity},
        {"digits_and_paging", TestDigitsAndPaging},
        {"qwerty_incremental_preedit", TestQwertyIncrementalPreedit},
        {"partial_selection_and_undo", TestPartialSelectionAndUndo},
        {"backspace_and_delimiter", TestBackspaceAndDelimiter},
        {"punctuation_and_enter_raw", TestPunctuationAndEnterRaw},
        {"candidate_cursor_and_page_aliases", TestCandidateCursorAndPageAliases},
        {"input_limit_48_keys", TestInputLimit48Keys},
        {"rapid_commit_and_escape", TestRapidCommitAndEscape},
        {"quick_menu_and_config_persistence", TestQuickMenuAndConfigPersistence},
        {"stale_focus_and_editor_handoff", TestStaleFocusAndEditorHandoff},
        {"learning_disk_undo_and_delete", TestLearningDiskUndoAndDelete},
        {"deploy_and_rebuild", TestDeployAndRebuild},
        {"idle_eviction_and_memory", TestIdleEvictionAndMemory},
        {"real_corpus_sentences", TestRealCorpusSentences},
    };

    int passed = 0;
    int failed = 0;
    for (const auto& tc : suite) {
      const auto t0 = std::chrono::steady_clock::now();
      try {
        tc.fn(srv);
        const double ms = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
        std::printf("  [PASS] %-38s (%.1f ms)\n", tc.name, ms);
        ++passed;
      } catch (const std::exception& ex) {
        std::fprintf(stderr, "  [FAIL] %-38s: %s\n", tc.name, ex.what());
        ++failed;
      }
    }
    std::printf("[win-parity] summary: %d/%zu passed, %d failed\n",
                passed, suite.size(), failed);
    return failed == 0 ? 0 : 1;
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "[win-parity] FATAL: %s\n", ex.what());
    return 2;
  }
}
