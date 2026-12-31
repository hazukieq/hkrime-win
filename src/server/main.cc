#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "common/candidate_policy.h"
#include "common/clipboard_store.h"
#include "common/config.h"
#include "common/ipc_protocol.h"
#include "common/model_downloader.h"
#include "common/symbol_repo.h"
#include "hkrime/core_c_api.h"
#include "server/candidate_window.h"
#include "server/footer_plugin.h"
#include "server/handwriting_window.h"
#include "server/pipe_security.h"
#include "server/tool_panel_window.h"

namespace {

constexpr wchar_t kTrayWndClass[] = L"HkrimeServerTrayHost";
constexpr UINT kTrayIconId = 1;
constexpr uint32_t kMaxSnapshotCandidates = 64u;
constexpr size_t kMaxCodeLength = 48u;

std::mutex g_log_mu;
std::string g_log_dir;

void WriteServerLogLine(int level, const char* tag, const char* msg) {
  std::lock_guard<std::mutex> lk(g_log_mu);
  if (g_log_dir.empty()) return;
  SYSTEMTIME st{};
  ::GetLocalTime(&st);
  char fname[64];
  std::snprintf(fname, sizeof(fname), "hkrime-win-%04u%02u%02u.log",
                static_cast<unsigned>(st.wYear),
                static_cast<unsigned>(st.wMonth),
                static_cast<unsigned>(st.wDay));
  const std::filesystem::path log_path = std::filesystem::path(g_log_dir) / fname;
  std::ofstream out(log_path, std::ios::app);
  if (!out.is_open()) return;
  const char lvl = (level <= 0) ? 'D' : (level == 1) ? 'I' : (level == 2) ? 'W' : 'E';
  char ts[32];
  std::snprintf(ts, sizeof(ts), "%02u:%02u:%02u.%03u",
                static_cast<unsigned>(st.wHour),
                static_cast<unsigned>(st.wMinute),
                static_cast<unsigned>(st.wSecond),
                static_cast<unsigned>(st.wMilliseconds));
  out << ts << " [" << lvl << "/" << (tag ? tag : "win") << "] "
      << (msg ? msg : "") << "\n";
}

void InitServerFileLogger(const std::string& user_dir) {
  std::error_code ec;
  const std::filesystem::path logs_dir = std::filesystem::path(user_dir) / "logs";
  std::filesystem::create_directories(logs_dir, ec);
  {
    std::lock_guard<std::mutex> lk(g_log_mu);
    g_log_dir = logs_dir.string();
  }
  hk_set_log_level(1);  // Info and above
  hk_set_log_callback(WriteServerLogLine);
  WriteServerLogLine(1, "win", "HkrimeServer starting");
}

enum TrayMenuId : UINT {
  kMenuToggleAscii = 2000,
  kMenuOpenSettings = 2001,
  kMenuOpenDir = 2002,
  kMenuDeploy = 2003,
  kMenuExit = 2004,
  kMenuHandwriting = 2005,
  kMenuSymbols = 2006,
  kMenuClipboard = 2007,
  kMenuSync = 2008,
  kMenuUninstall = 2009,
  kMenuSchemaBase = 2100,
};

constexpr UINT kWmOpenToolPanel = WM_APP + 122;
constexpr UINT kWmScheduleCommitFallback = WM_APP + 123;
constexpr UINT kWmOpenOnboarding = WM_APP + 124;
constexpr UINT kWmUpdateTrayMode = WM_APP + 125;
constexpr UINT kWmTrayNotify = WM_APP + 126;
constexpr UINT kWmScheduleIdleTrim = WM_APP + 127;
constexpr UINT kWmSetTrayVisible = WM_APP + 128;
constexpr UINT_PTR kTimerCommitFallback = 2;
constexpr UINT kCommitFallbackDelayMs = 80;
constexpr UINT_PTR kTimerTrayRetry = 3;
constexpr UINT kTrayRetryDelayMs = 1500;
constexpr UINT_PTR kTimerIdleTrim = 4;

enum class MenuTab : int {
  kSchema = 0,
  kSwitch = 1,
  kTheme = 2,
  kGuide = 3,
};

std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return {};
  int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::string WideToUtf8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string s(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                        s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring BuildSessionPipeName() {
  wchar_t env_buf[256] = {};
  const DWORD n = ::GetEnvironmentVariableW(L"HKRIME_WIN_PIPE_NAME", env_buf,
                                            static_cast<DWORD>(std::size(env_buf)));
  if (n > 0 && n < std::size(env_buf)) {
    return std::wstring(env_buf, n);
  }
  DWORD sid = 0;
  ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
  return std::wstring(hkrime::win::kPipeNamePrefix) + std::to_wstring(sid);
}

bool EnvFlagEnabled(const wchar_t* name) {
  wchar_t buf[16] = {};
  const DWORD n = ::GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
  return n > 0 && buf[0] != L'0';
}

std::string ResolveUserDir() {
  return hkrime::win::ResolveUserDataDir();
}

bool ReadExact(HANDLE pipe, void* dst, DWORD bytes) {
  auto* p = static_cast<uint8_t*>(dst);
  DWORD rem = bytes;
  while (rem > 0) {
    DWORD got = 0;
    if (!::ReadFile(pipe, p, rem, &got, nullptr) || got == 0) return false;
    p += got;
    rem -= got;
  }
  return true;
}

bool WriteExact(HANDLE pipe, const void* src, DWORD bytes) {
  const auto* p = static_cast<const uint8_t*>(src);
  DWORD rem = bytes;
  while (rem > 0) {
    DWORD sent = 0;
    if (!::WriteFile(pipe, p, rem, &sent, nullptr) || sent == 0) return false;
    p += sent;
    rem -= sent;
  }
  return true;
}

int64_t NowMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

struct MenuSchemaRow {
  std::string id;
  std::wstring name;
  bool enabled = false;
  bool current = false;
};

std::vector<MenuSchemaRow> GetMenuSchemaRows(HkEngine* engine, const hkrime::win::AppConfig& cfg) {
  std::vector<MenuSchemaRow> rows;
  if (!engine) return rows;
  const uint32_t n = hk_engine_schema_count(engine);
  for (uint32_t i = 0; i < n; ++i) {
    const char* sid = hk_engine_schema_id(engine, i);
    if (!sid || !*sid) continue;
    if (hk_engine_schema_desktop_support(engine, i) == HK_DESKTOP_UNSUPPORTED) continue;
    const char* sname = hk_engine_schema_name(engine, i);
    MenuSchemaRow r;
    r.id = sid;
    r.name = (sname && *sname) ? Utf8ToWide(sname) : Utf8ToWide(sid);
    r.enabled = std::find(cfg.enabled_schemas.begin(), cfg.enabled_schemas.end(), r.id) !=
                cfg.enabled_schemas.end();
    r.current = (cfg.active_schema == r.id);
    rows.push_back(std::move(r));
  }
  std::sort(rows.begin(), rows.end(), [](const MenuSchemaRow& a, const MenuSchemaRow& b) {
    return a.id < b.id;
  });
  return rows;
}

std::vector<std::pair<std::string, std::wstring>> GetMenuThemeRows(const std::string& user_dir) {
  hkrime::win::ReloadUserThemes(user_dir);
  std::vector<std::pair<std::string, std::wstring>> rows;
  for (const auto& opt : hkrime::win::GetAllThemeOptions()) {
    if (opt.id == "system") continue;
    rows.emplace_back(opt.id, opt.name);
  }
  return rows;
}

const std::vector<std::pair<std::wstring, std::wstring>>& GetMenuGuideRows() {
  static const std::vector<std::pair<std::wstring, std::wstring>> kGuide = {
      {L"桌面端恒为物理键盘外设模式（仅 26 键及 physic 方案）", L"仅26键"},
      {L"单击切换中 / 英文", L"Shift"},
      {L"数字选词；空格/回车上屏高亮词", L"1-9 / Space"},
      {L"横排 ←/→ 选词、↑/↓ 翻页；竖排 ↑/↓ 选词、←/→ 翻页；- / = 翻页", L"←→ / ↑↓"},
      {L"符号与表情（[ ] / - = 切分类，方向键选）", L"Ctrl+Shift+,"},
      {L"剪切板历史（↑↓ / 1-9 贴，P 置顶，Del 删）", L"Ctrl+Shift+."},
      {L"手写输入（画布 + 候选，Backspace 撤销）", L"Ctrl+Shift+;"},
      {L"设置菜单（←→ / [ ] 切页，Space 启停）", L"Ctrl+Shift+?"},
      {L"完整说明：打开 HKRIME 设置", L"设置"},
  };
  return kGuide;
}

std::wstring CommentModeLabel(const std::string& mode) {
  if (mode == "off") return L"完全关闭";
  if (mode == "show") return L"始终显示";
  return L"超长自动隐藏";
}

std::wstring TradLabel(bool traditional) {
  return traditional ? L"✓ 繁体输出（当前繁体）" : L"○ 繁体输出（当前简体）";
}

std::wstring InlineModeLabel(const hkrime::win::AppConfig& cfg) {
  if (!cfg.inline_preedit) return L"不显示";
  return cfg.preedit_style == "composition" ? L"拼音" : L"首选词";
}

std::wstring PredictModeLabel(const std::string& mode) {
  if (mode == "auto") return L"自动弹窗";
  if (mode == "tab") return L"Tab 触发";
  return L"关闭";
}

struct HwCandidateView {
  std::wstring text;
  std::wstring reading;
};

struct ServerState {
  std::mutex mu;
  std::string user_dir;
  HkEngine* engine = nullptr;
  HkSession* sess = nullptr;
  hkrime::win::AppConfig cfg;
  bool private_mode = false;
  bool ascii_mode = false;
  bool client_immersive = false;
  uint64_t active_client_id = 0;
  int64_t last_commit_ms = 0;

  uint32_t page = 0;
  uint32_t cursor_in_page = 0;
  bool last_composing = false;
  uint32_t last_total_cands = 0;
  bool last_has_more = false;
  RECT last_caret{200, 200, 202, 224};

  // Extended current-page dynamic candidate insertion & RFC-0003 async footer plugin state.
  uint64_t plugin_gen = 0;
  bool plugin_pending = false;
  std::string plugin_badge;
  std::string plugin_text;
  std::string plugin_commit_text;
  std::vector<std::string> plugin_suggestions;
  uint32_t ext_normal_shown = 0;
  uint32_t ext_shown = 0;

  // Post-commit Smart Compose popup state (active only when predict_mode == "auto").
  bool predict_active = false;
  std::vector<std::string> predict_items;
  uint32_t predict_cursor = 0;

  hkrime::win::PanelKind active_panel = hkrime::win::PanelKind::kNone;

  // Android external mode panel state.
  std::vector<hkrime::win::SymbolCategory> symbol_cats;
  int sym_cat = 0;
  int panel_cursor = 0;
  int menu_tab = static_cast<int>(MenuTab::kSchema);
  bool menu_busy = false;
  std::wstring menu_busy_hint;
  std::unique_ptr<hkrime::win::ClipboardStore> clipboard;

  // Desktop handwriting pad (aligned with ibus-hkrime).
  HkHandwriting* hw = nullptr;
  hkrime::win::HandwritingWindow* hw_win = nullptr;
  std::vector<HwCandidateView> hw_cands;
  int hw_cands_seq = 0;
  std::string pending_hw_commit;
  int64_t pending_hw_commit_ms = 0;
  std::atomic<int> hw_workers{0};
  std::atomic<bool> async_deploy_running{false};
  UINT wm_commit_ready = 0;
  HWND last_target_helper_hwnd = nullptr;
  DWORD last_target_pid = 0;

  std::mutex ui_mu;
  hkrime::win::CandidateUiState pending_ui;
  HWND ui_hwnd = nullptr;
  HWND host_hwnd = nullptr;
  HINSTANCE hinst = nullptr;
  std::mutex notify_mu;
  std::wstring notify_title;
  std::wstring notify_body;
  bool notify_is_error = false;
  UINT wm_settings_refresh = 0;
};

void NotifySettingsRefresh(ServerState& st) {
  if (st.wm_settings_refresh == 0) return;
  if (HWND h = ::FindWindowW(hkrime::win::kSettingsWndClassName, nullptr)) {
    ::PostMessageW(h, st.wm_settings_refresh, 0, 0);
  }
}

void EnsureHwModelLocked(ServerState& st) {
  if (st.hw) return;
  const std::filesystem::path model =
      std::filesystem::path(st.user_dir) / "models" / "hkhw.bin";
  std::error_code ec;
  if (!std::filesystem::is_regular_file(model, ec)) return;
  st.hw = hk_hw_open(model.string().c_str());
}

void StartHandwritingRecognition(
    ServerState& st, std::vector<std::vector<hkrime::win::HandwritingPoint>> strokes,
    int seq) {
  st.hw_workers.fetch_add(1);
  std::thread([&st, strokes = std::move(strokes), seq]() {
    std::vector<std::wstring> texts;
    std::vector<std::wstring> readings;
    {
      std::lock_guard<std::mutex> lk(st.mu);
      if (!strokes.empty()) {
        EnsureHwModelLocked(st);
        const bool latest = st.hw_win && st.hw_win->CurrentSeq() == seq;
        if (st.hw && latest) {
          std::vector<float> xy;
          std::vector<uint32_t> lens;
          for (const auto& s : strokes) {
            if (s.empty()) continue;
            lens.push_back(static_cast<uint32_t>(s.size()));
            for (const auto& p : s) {
              xy.push_back(p.x);
              xy.push_back(p.y);
            }
          }
          if (!lens.empty()) {
            HkHwCandidate cands[9]{};
            const uint32_t got = hk_hw_recognize_with_session(
                st.hw, st.sess, xy.data(), lens.data(),
                static_cast<uint32_t>(lens.size()), 9, cands);
            if (st.hw_win && st.hw_win->CurrentSeq() == seq) {
              st.hw_cands.clear();
              st.hw_cands_seq = seq;
              for (uint32_t i = 0; i < got; ++i) {
                const char* text = cands[i].text ? cands[i].text : "";
                if (!*text) continue;
                HwCandidateView view;
                view.text = Utf8ToWide(text);
                if (st.sess) {
                  const char* reading = hk_session_query_text_reading(st.sess, text);
                  if (reading && *reading) view.reading = Utf8ToWide(reading);
                }
                st.hw_cands.push_back(view);
                texts.push_back(std::move(view.text));
                readings.push_back(std::move(view.reading));
              }
            }
          }
        }
      }
    }
    if (st.hw_win && st.hw_win->CurrentSeq() == seq) {
      st.hw_win->PostCandidates(seq, std::move(texts), std::move(readings));
    }
    st.hw_workers.fetch_sub(1);
  }).detach();
}

bool IsNonInputShellWindow(HWND hwnd) {
  if (!hwnd || !::IsWindow(hwnd)) return true;
  DWORD pid = 0;
  ::GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0 || pid == ::GetCurrentProcessId()) return true;
  wchar_t cls[64] = {};
  ::GetClassNameW(hwnd, cls, 64);
  static constexpr const wchar_t* kSkip[] = {
      L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
      L"Progman",       L"WorkerW",
  };
  for (const wchar_t* s : kSkip) {
    if (::wcscmp(cls, s) == 0) return true;
  }
  return false;
}

void SendUnicodeFallback(const std::wstring& text) {
  if (text.empty()) return;
  std::vector<INPUT> inputs;
  inputs.reserve(text.size() * 2);
  for (size_t i = 0; i < text.size(); ++i) {
    const wchar_t ch = text[i];
    if (ch == L'\r' || ch == L'\n') {
      if (ch == L'\r' && i + 1 < text.size() && text[i + 1] == L'\n') ++i;
      INPUT down{};
      down.type = INPUT_KEYBOARD;
      down.ki.wVk = VK_RETURN;
      INPUT up = down;
      up.ki.dwFlags = KEYEVENTF_KEYUP;
      inputs.push_back(down);
      inputs.push_back(up);
      continue;
    }
    INPUT down{};
    down.type = INPUT_KEYBOARD;
    down.ki.wScan = static_cast<WORD>(ch);
    down.ki.dwFlags = KEYEVENTF_UNICODE;
    INPUT up = down;
    up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    inputs.push_back(down);
    inputs.push_back(up);
  }
  if (!inputs.empty()) {
    ::SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
  }
}

void RememberTargetHelperLocked(ServerState& st, uint64_t client_pid, uint32_t helper_u32) {
  if (helper_u32 == 0) return;
  if (client_pid == static_cast<uint64_t>(::GetCurrentProcessId())) return;
  HWND h = reinterpret_cast<HWND>(static_cast<uintptr_t>(helper_u32));
  if (!::IsWindow(h)) return;
  st.last_target_helper_hwnd = h;
  st.last_target_pid = static_cast<DWORD>(client_pid);
}

void QueuePendingCommit(ServerState& st, const std::wstring& text) {
  const std::string utf8 = WideToUtf8(text);
  if (utf8.empty()) return;
  HWND target_helper = nullptr;
  UINT wm_ready = 0;
  HWND host = nullptr;
  {
    std::lock_guard<std::mutex> lk(st.mu);
    if (st.pending_hw_commit.size() + utf8.size() > 4096) return;
    st.pending_hw_commit += utf8;
    st.pending_hw_commit_ms = NowMs();
    target_helper = st.last_target_helper_hwnd;
    wm_ready = st.wm_commit_ready;
    host = st.host_hwnd;
  }
  if (target_helper && wm_ready != 0 && ::IsWindow(target_helper)) {
    ::PostMessageW(target_helper, wm_ready, 0, 0);
  }
  if (host) {
    ::PostMessageW(host, kWmScheduleCommitFallback, 0, 0);
  }
}

std::string SerializeUiSnapshot(const hkrime::win::CandidateUiState& ui) {
  auto sanitize = [](const std::wstring& ws) -> std::string {
    std::string s = WideToUtf8(ws);
    for (char& c : s) {
      if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    return s;
  };
  std::string out;
  out.reserve(512);
  out += (ui.visible ? "1|" : "0|");
  out += (ui.horizontal ? "1|" : "0|");
  out += (ui.palette.is_dark ? "1|" : "0|");
  out += std::to_string(ui.highlighted);
  out += (ui.mode_toast_ascii ? "|1\n" : "|0\n");
  out += sanitize(ui.preedit) + "\n";
  out += sanitize(ui.page_label) + "\n";
  out += sanitize(ui.mode_toast) + "\n";
  for (const auto& it : ui.items) {
    out += sanitize(it.text);
    if (!it.comment.empty()) {
      out.push_back('\t');
      out += sanitize(it.comment);
    }
    out.push_back('\n');
  }
  return out;
}

void PostTrayNotification(ServerState& st, const std::wstring& title,
                          const std::wstring& body, bool is_error = false) {
  {
    std::lock_guard<std::mutex> lk(st.notify_mu);
    st.notify_title = title;
    st.notify_body = body;
    st.notify_is_error = is_error;
  }
  if (st.host_hwnd) {
    ::PostMessageW(st.host_hwnd, kWmTrayNotify, 0, 0);
  }
}

void PostUiUpdate(ServerState& st, const hkrime::win::CandidateUiState& ui) {
  const bool immersive = st.client_immersive;
  {
    std::lock_guard<std::mutex> lk(st.ui_mu);
    st.pending_ui = ui;
  }
  if (st.ui_hwnd) {
    if (immersive) {
      // Immersive/AppContainer hosts (e.g. Windows Search SearchApp/SearchHost)
      // render an in-process popup in their own Z-order band via kGetUiSnapshot.
      ::ShowWindow(st.ui_hwnd, SW_HIDE);
    } else {
      ::PostMessageW(st.ui_hwnd, hkrime::win::kWmUpdateCandidateUi, 0, 0);
    }
  }
}

int SymbolColumnsForItems(const std::vector<hkrime::win::SymbolItem>& items) {
  size_t max_len = 0;
  // Android HardwareSymbolOverlay computes spanCount from items.take(24) only.
  const size_t sample = std::min<size_t>(items.size(), 24u);
  for (size_t i = 0; i < sample; ++i) {
    max_len = std::max(max_len, items[i].text.size());
  }
  if (max_len >= 5) return 3;
  if (max_len >= 3) return 4;
  return 7;
}

std::vector<hkrime::win::ClipboardEntry> CurrentClipboardEntries(ServerState& st) {
  if (!st.clipboard) return {};
  return st.clipboard->Entries();
}

int MenuRowCount(ServerState& st) {
  switch (static_cast<MenuTab>(st.menu_tab)) {
    case MenuTab::kSchema: return static_cast<int>(GetMenuSchemaRows(st.engine, st.cfg).size());
    case MenuTab::kSwitch: return 9;
    case MenuTab::kTheme: return static_cast<int>(GetMenuThemeRows(st.user_dir).size());
    case MenuTab::kGuide: return static_cast<int>(GetMenuGuideRows().size());
  }
  return 0;
}

void ClearPluginStateLocked(ServerState& st) {
  ++st.plugin_gen;
  st.plugin_pending = false;
  st.plugin_badge.clear();
  st.plugin_text.clear();
  st.plugin_commit_text.clear();
  st.plugin_suggestions.clear();
  st.ext_normal_shown = 0;
  st.ext_shown = 0;
}

void ClearPredictStateLocked(ServerState& st) {
  st.predict_active = false;
  st.predict_items.clear();
  st.predict_cursor = 0;
}

hkrime::win::CandidateUiState BuildPredictUi(ServerState& st) {
  hkrime::win::CandidateUiState ui;
  if (!st.predict_active || st.predict_items.empty()) return ui;
  ui.visible = true;
  ui.panel = hkrime::win::PanelKind::kNone;
  ui.horizontal = st.cfg.horizontal;
  ui.comment_mode = st.cfg.comment_mode;
  ui.palette = hkrime::win::ResolveThemePalette(st.cfg.color_scheme, st.cfg.color_mode);
  ui.caret_rect = st.last_caret;
  ui.preedit = L"续词联想";
  ui.footer_hint = L"1-9 / Space 选词 · Tab / 方向键切换 · Backspace / Esc 关闭";
  for (const auto& s : st.predict_items) {
    hkrime::win::CandidateDisplayItem item;
    item.text = Utf8ToWide(s);
    item.badge = L"联想";
    ui.items.push_back(std::move(item));
  }
  st.predict_cursor = std::min<uint32_t>(
      st.predict_cursor, static_cast<uint32_t>(st.predict_items.size() - 1));
  ui.highlighted = static_cast<int>(st.predict_cursor);
  return ui;
}

bool TryTriggerAutoPredictLocked(ServerState& st, uint32_t page_size,
                                 hkrime::win::CandidateUiState* out_ui) {
  ClearPredictStateLocked(st);
  if (!st.sess || st.cfg.predict_mode != "auto" || st.private_mode) return false;
  if ((hk_session_get_flags(st.sess) & HK_FLAG_PREDICT) == 0) return false;
  const char* items[5] = {};
  const uint32_t max_n = std::clamp<uint32_t>(page_size, 1u, 5u);
  const uint32_t n = hk_session_predict(st.sess, items, max_n);
  if (n == 0) return false;
  st.predict_active = true;
  st.predict_cursor = 0;
  for (uint32_t i = 0; i < n; ++i) {
    if (items[i] && *items[i]) st.predict_items.emplace_back(items[i]);
  }
  if (st.predict_items.empty()) {
    st.predict_active = false;
    return false;
  }
  if (out_ui) *out_ui = BuildPredictUi(st);
  return true;
}

hkrime::win::CandidateUiState BuildComposingUiLocked(ServerState& st,
                                                     const HkSnapshot* snap,
                                                     uint32_t page_size,
                                                     std::string* out_preedit) {
  hkrime::win::CandidateUiState ui;
  st.ext_normal_shown = 0;
  st.ext_shown = 0;
  if (!snap) return ui;

  const std::string raw_pre = snap->preedit ? snap->preedit : "";
  const bool now_composing = !raw_pre.empty() || snap->num_candidates > 0;
  if (!now_composing) return ui;

  const auto slice = hkrime::win::policy::SlicePage(
      snap->num_candidates, page_size, st.page, st.cursor_in_page, snap->has_more);
  const uint32_t normal_shown =
      (slice.end_exclusive > slice.start_index) ? (slice.end_exclusive - slice.start_index) : 0u;
  const uint32_t avail_ext =
      (!st.plugin_suggestions.empty() && normal_shown < 9u)
          ? std::min<uint32_t>(static_cast<uint32_t>(st.plugin_suggestions.size()), 9u - normal_shown)
          : 0u;
  st.ext_normal_shown = normal_shown;
  st.ext_shown = avail_ext;
  const uint32_t total_slots = normal_shown + avail_ext;
  const uint32_t clamped_cursor =
      total_slots > 0 ? std::min<uint32_t>(st.cursor_in_page, total_slots - 1) : 0u;
  st.cursor_in_page = clamped_cursor;

  const uint32_t active_idx =
      (normal_shown > 0)
          ? (slice.start_index + (clamped_cursor < normal_shown ? clamped_cursor : 0u))
          : 0u;
  const char* active_comp_pre =
      (snap->num_candidates > 0) ? hk_session_candidate_preedit(st.sess, active_idx, false) : nullptr;
  const std::string display_comp_pre =
      (active_comp_pre && *active_comp_pre) ? active_comp_pre : raw_pre;

  if (out_preedit && st.cfg.inline_preedit) {
    if (st.cfg.preedit_style == "preview" && snap->num_candidates > 0) {
      if (avail_ext > 0 && clamped_cursor >= normal_shown) {
        *out_preedit = st.plugin_suggestions[clamped_cursor - normal_shown];
      } else {
        const char* active_prev_pre = hk_session_candidate_preedit(st.sess, active_idx, true);
        *out_preedit = (active_prev_pre && *active_prev_pre)
                           ? active_prev_pre
                           : (snap->candidates[0].display_text ? snap->candidates[0].display_text
                                                               : raw_pre);
      }
    } else {
      *out_preedit = display_comp_pre;
    }
  }

  ui.visible = (st.active_panel == hkrime::win::PanelKind::kNone);
  ui.panel = hkrime::win::PanelKind::kNone;
  ui.horizontal = st.cfg.horizontal;
  ui.comment_mode = st.cfg.comment_mode;
  ui.palette = hkrime::win::ResolveThemePalette(st.cfg.color_scheme, st.cfg.color_mode);
  ui.preedit = Utf8ToWide(display_comp_pre);
  ui.caret_rect = st.last_caret;

  if (st.plugin_pending) {
    ui.footer_hint = L"插件查询中…";
  } else if (!st.plugin_text.empty()) {
    std::string hint;
    if (!st.plugin_badge.empty()) hint = "[" + st.plugin_badge + "] ";
    hint += st.plugin_text;
    ui.footer_hint = Utf8ToWide(hint);
  } else if (snap->num_candidates > 0) {
    const char* active_gloss = hk_session_candidate_gloss(st.sess, active_idx);
    if (active_gloss && *active_gloss) {
      ui.footer_hint = Utf8ToWide(active_gloss);
    }
  }

  const uint32_t page_count =
      snap->num_candidates == 0 ? 1 : (snap->num_candidates + page_size - 1) / page_size;
  if (page_count > 1) {
    ui.page_label = L"‹ " + std::to_wstring(slice.page_no + 1) + L"/" +
                    std::to_wstring(page_count) + L" ›";
  }

  for (uint32_t i = slice.start_index; i < slice.end_exclusive; ++i) {
    hkrime::win::CandidateDisplayItem item;
    const char* raw_disp = snap->candidates[i].display_text;
    if (raw_disp) item.text = Utf8ToWide(raw_disp);
    const char* raw_cmt = (snap->candidates[i].comment && *snap->candidates[i].comment)
                              ? snap->candidates[i].comment
                              : ((snap->candidates[i].reading && *snap->candidates[i].reading)
                                     ? snap->candidates[i].reading
                                     : nullptr);
    if (raw_cmt && (!raw_disp || std::strcmp(raw_cmt, raw_disp) != 0)) {
      item.comment = Utf8ToWide(raw_cmt);
    }
    ui.items.push_back(std::move(item));
  }
  const std::wstring ext_badge = st.plugin_badge.empty() ? L"扩展" : Utf8ToWide(st.plugin_badge);
  for (uint32_t i = 0; i < avail_ext; ++i) {
    hkrime::win::CandidateDisplayItem item;
    item.text = Utf8ToWide(st.plugin_suggestions[i]);
    item.badge = ext_badge;
    ui.items.push_back(std::move(item));
  }
  ui.highlighted = static_cast<int>(clamped_cursor);
  return ui;
}

std::wstring MenuDefaultHint(int tab) {
  switch (static_cast<MenuTab>(tab)) {
    case MenuTab::kSchema: return L"←→ / [ ] 切页 · Enter/1-9 切 · Space 启停 · Esc 关";
    case MenuTab::kSwitch: return L"←→ / [ ] 切页 · ↑↓ 选 · Enter/1-9 开关 · Esc 关";
    case MenuTab::kTheme: return L"←→ / [ ] 切页 · ↑↓ 选 · Enter/1-9 换色 · Esc 关";
    case MenuTab::kGuide: return L"←→ / [ ] 切页 · ↑↓ 浏览 · Esc 关闭";
  }
  return {};
}

hkrime::win::CandidateUiState BuildPanelUi(ServerState& st) {
  if (st.active_panel == hkrime::win::PanelKind::kHandwriting) {
    return hkrime::win::CandidateUiState{};
  }
  hkrime::win::CandidateUiState ui;
  ui.palette = hkrime::win::ResolveThemePalette(st.cfg.color_scheme, st.cfg.color_mode);
  ui.caret_rect = st.last_caret;
  ui.panel = st.active_panel;
  ui.horizontal = false;
  ui.comment_mode = st.cfg.comment_mode;
  ui.visible = true;

  if (st.active_panel == hkrime::win::PanelKind::kSymbols) {
    if (st.symbol_cats.empty()) st.symbol_cats = hkrime::win::LoadSymbolCategories(st.user_dir);
    if (st.symbol_cats.empty()) {
      ui.preedit = L"符号与表情";
      ui.footer_hint = L"暂无符号分类 · Esc 关闭";
      return ui;
    }
    st.sym_cat = std::clamp(st.sym_cat, 0, static_cast<int>(st.symbol_cats.size()) - 1);
    for (const auto& c : st.symbol_cats) ui.tabs.push_back(c.title);
    ui.active_tab = st.sym_cat;
    const auto& cat = st.symbol_cats[st.sym_cat];
    for (const auto& it : cat.items) {
      hkrime::win::CandidateDisplayItem item;
      item.text = it.text;
      ui.items.push_back(std::move(item));
    }
    st.panel_cursor = std::clamp(st.panel_cursor, 0,
                                 std::max(0, static_cast<int>(ui.items.size()) - 1));
    ui.highlighted = st.panel_cursor;
    ui.footer_hint = L"[ ] / - = 切分类 · 方向键选 · Enter 上屏 · Esc 关闭";
  } else if (st.active_panel == hkrime::win::PanelKind::kClipboard) {
    ui.preedit = L"剪切板历史";
    const auto entries = CurrentClipboardEntries(st);
    ui.page_label = std::to_wstring(entries.size()) + L" 条";
    if (entries.empty()) {
      hkrime::win::CandidateDisplayItem item;
      item.text = L"暂无剪贴板历史";
      item.muted = true;
      ui.items.push_back(std::move(item));
      st.panel_cursor = 0;
      ui.highlighted = -1;
    } else {
      for (const auto& e : entries) {
        hkrime::win::CandidateDisplayItem item;
        item.text = e.text;
        if (e.pinned) item.badge = L"置顶";
        ui.items.push_back(std::move(item));
      }
      st.panel_cursor = std::clamp(st.panel_cursor, 0,
                                   static_cast<int>(ui.items.size()) - 1);
      ui.highlighted = st.panel_cursor;
    }
    ui.footer_hint = L"↑↓ / 1-9 粘贴 · P 置顶 · Del 删除 · Esc 关闭";
  } else if (st.active_panel == hkrime::win::PanelKind::kQuickMenu) {
    ui.preedit = L"设置菜单";
    ui.menu_badge_pill = true;
    ui.tabs = {L"方案", L"开关", L"主题", L"说明"};
    ui.active_tab = st.menu_tab;

    switch (static_cast<MenuTab>(st.menu_tab)) {
      case MenuTab::kSchema: {
        const auto rows = GetMenuSchemaRows(st.engine, st.cfg);
        for (const auto& r : rows) {
          hkrime::win::CandidateDisplayItem item;
          item.text = r.name;
          item.badge = r.current ? L"✓ 当前" : (r.enabled ? L"已启用" : L"未启用");
          item.muted = !r.enabled;
          ui.items.push_back(std::move(item));
        }
        break;
      }
      case MenuTab::kSwitch: {
        const auto add = [&](std::wstring title, std::wstring badge) {
          hkrime::win::CandidateDisplayItem item;
          item.text = std::move(title);
          item.badge = std::move(badge);
          ui.items.push_back(std::move(item));
        };
        add(TradLabel(st.cfg.traditional), L"切换");
        add(std::wstring(st.cfg.emoji ? L"✓ Emoji 联想" : L"○ Emoji 联想"), L"切换");
        add(std::wstring(st.cfg.kaomoji ? L"✓ 颜文字联想" : L"○ 颜文字联想"), L"切换");
        add(std::wstring(st.cfg.english_mix ? L"✓ 中英混输" : L"○ 中英混输"), L"切换");
        add(L"长句联想：" + PredictModeLabel(st.cfg.predict_mode), L"切换");
        add(std::wstring(L"候选窗排列：") + (st.cfg.horizontal ? L"横排" : L"竖排"), L"切换");
        add(L"每页候选数：" + std::to_wstring(st.cfg.page_size) + L" 个", L"+1");
        add(L"候选拼音提示：" + CommentModeLabel(st.cfg.comment_mode), L"切换");
        add(L"输入框内显示：" + InlineModeLabel(st.cfg), L"切换");
        break;
      }
      case MenuTab::kTheme: {
        const auto rows = GetMenuThemeRows(st.user_dir);
        for (const auto& [id, name] : rows) {
          hkrime::win::CandidateDisplayItem item;
          item.text = name;
          item.badge = (st.cfg.color_scheme == id) ? L"✓ 当前" : L"";
          ui.items.push_back(std::move(item));
        }
        break;
      }
      case MenuTab::kGuide: {
        for (const auto& [title, badge] : GetMenuGuideRows()) {
          hkrime::win::CandidateDisplayItem item;
          item.text = title;
          item.badge = badge;
          ui.items.push_back(std::move(item));
        }
        break;
      }
    }
    st.panel_cursor = std::clamp(st.panel_cursor, 0,
                                 std::max(0, static_cast<int>(ui.items.size()) - 1));
    ui.highlighted = st.panel_cursor;
    ui.footer_hint = !st.menu_busy_hint.empty() ? st.menu_busy_hint : MenuDefaultHint(st.menu_tab);
  }
  return ui;
}

void SaveConfigLocked(ServerState& st) {
  hkrime::win::SaveAppConfig(st.user_dir, st.cfg);
}

void ApplyRuntimeConfigLocked(ServerState& st) {
  if (st.sess) {
    hkrime::win::ApplyConfigToSession(st.sess, st.cfg, st.cfg.active_schema, st.private_mode);
  }
}

void RecreateSessionLocked(ServerState& st, const std::string& schema_id) {
  if (st.sess) {
    hk_session_destroy(st.sess);
    st.sess = nullptr;
  }
  st.sess = hk_session_create(st.engine, schema_id.empty() ? nullptr : schema_id.c_str());
  if (!st.sess) st.sess = hk_session_create(st.engine, nullptr);
  if (st.sess) {
    hkrime::win::ApplyConfigToSession(st.sess, st.cfg, st.cfg.active_schema, st.private_mode);
  }
  st.page = 0;
  st.cursor_in_page = 0;
  st.last_composing = false;
  st.last_total_cands = 0;
  st.last_has_more = false;
  st.last_commit_ms = 0;
}

void TriggerAsyncDeployAndSwitch(ServerState& st, const std::string& target_schema) {
  if (st.async_deploy_running.exchange(true)) return;
  PostTrayNotification(st, L"HKRIME 方案部署", L"正在后台编译新方案词库，完成后自动切换…", false);
  std::thread([&st, target_schema]() {
    bool ok = false;
    {
      std::lock_guard<std::mutex> lk(st.mu);
      if (st.engine) {
        if (st.sess) {
          hk_session_destroy(st.sess);
          st.sess = nullptr;
        }
        ok = hk_engine_deploy(st.engine, false);
        st.cfg = hkrime::win::LoadAppConfig(st.user_dir, st.engine);
        if (!target_schema.empty()) st.cfg.active_schema = target_schema;
        RecreateSessionLocked(st, st.cfg.active_schema);
        if (ok && st.sess) {
          hkrime::win::SaveActiveSchema(st.user_dir, st.cfg.active_schema);
        }
      }
    }
    st.async_deploy_running.store(false);
    NotifySettingsRefresh(st);
    PostTrayNotification(st, L"HKRIME 方案部署",
                         ok ? L"方案词库编译完成，已自动切换"
                            : L"方案词库编译失败，请检查方案文件",
                         !ok);
  }).detach();
}

bool SelectSchemaOrAsyncDeployLocked(ServerState& st, const std::string& schema_id) {
  if (schema_id.empty()) return false;
  if (st.sess && hk_session_select_schema(st.sess, schema_id.c_str())) {
    st.cfg.active_schema = schema_id;
    ApplyRuntimeConfigLocked(st);
    hkrime::win::SaveActiveSchema(st.user_dir, schema_id);
    st.last_commit_ms = 0;
    HkTrimResult tr{};
    hk_engine_trim_idle(st.engine, false, &tr);
    if (st.host_hwnd) {
      ::PostMessageW(st.host_hwnd, kWmScheduleIdleTrim,
                     static_cast<WPARAM>(std::min<uint64_t>(tr.next_trim_delay_ms, 0x7FFFFFFFu)),
                     0);
    }
    return true;
  }
  // Newly added schema whose .hkdict is not built yet: compile asynchronously
  // without freezing the TSF client UI thread.
  st.cfg.active_schema = schema_id;
  hkrime::win::SaveActiveSchema(st.user_dir, schema_id);
  TriggerAsyncDeployAndSwitch(st, schema_id);
  return false;
}

void ToggleSchemaEnable(ServerState& st, const std::string& schema_id, bool enable,
                        bool switch_after) {
  // Caller holds st.mu.
  // All installed schemas are already indexed in st.engine on startup/deploy;
  // toggling enabled_schemas only updates config/session state in O(1) with zero deploy stall.
  auto& ids = st.cfg.enabled_schemas;
  auto it = std::find(ids.begin(), ids.end(), schema_id);
  if (enable) {
    if (it == ids.end()) ids.push_back(schema_id);
  } else {
    if (it == ids.end()) return;
    if (ids.size() <= 1) {
      st.menu_busy_hint = L"至少保留一个已启用的外设方案";
      return;
    }
    ids.erase(std::remove(ids.begin(), ids.end(), schema_id), ids.end());
  }

  std::string target_schema = st.cfg.active_schema;
  if (enable && switch_after) {
    target_schema = schema_id;
  } else if (!ids.empty() &&
             std::find(ids.begin(), ids.end(), target_schema) == ids.end()) {
    target_schema = ids.front();
  }

  SaveConfigLocked(st);
  if (target_schema != st.cfg.active_schema && !target_schema.empty()) {
    SelectSchemaOrAsyncDeployLocked(st, target_schema);
  }

  st.menu_busy = false;
  st.menu_busy_hint.clear();
  if (enable && switch_after) {
    st.active_panel = hkrime::win::PanelKind::kNone;
  }
  NotifySettingsRefresh(st);
}

void CycleSwitchRow(ServerState& st, int row) {
  switch (row) {
    case 0: st.cfg.traditional = !st.cfg.traditional; break;
    case 1: st.cfg.emoji = !st.cfg.emoji; break;
    case 2: st.cfg.kaomoji = !st.cfg.kaomoji; break;
    case 3: st.cfg.english_mix = !st.cfg.english_mix; break;
    case 4:
      if (st.cfg.predict_mode == "off") st.cfg.predict_mode = "tab";
      else if (st.cfg.predict_mode == "tab") st.cfg.predict_mode = "auto";
      else st.cfg.predict_mode = "off";
      if (st.cfg.predict_mode != "auto") ClearPredictStateLocked(st);
      break;
    case 5: st.cfg.horizontal = !st.cfg.horizontal; break;
    case 6:
      st.cfg.page_size = (std::clamp(st.cfg.page_size, 3, 9) >= 9)
                             ? 3
                             : std::clamp(st.cfg.page_size, 3, 9) + 1;
      st.page = 0;
      st.cursor_in_page = 0;
      break;
    case 7:
      if (st.cfg.comment_mode == "auto") st.cfg.comment_mode = "off";
      else if (st.cfg.comment_mode == "off") st.cfg.comment_mode = "show";
      else st.cfg.comment_mode = "auto";
      break;
    case 8: {
      int idx = 0;
      if (!st.cfg.inline_preedit) idx = 2;
      else if (st.cfg.preedit_style == "composition") idx = 1;
      idx = (idx + 1) % 3;
      if (idx == 0) { st.cfg.inline_preedit = true; st.cfg.preedit_style = "preview"; }
      else if (idx == 1) { st.cfg.inline_preedit = true; st.cfg.preedit_style = "composition"; }
      else { st.cfg.inline_preedit = false; }
      break;
    }
    default: break;
  }
  SaveConfigLocked(st);
  ApplyRuntimeConfigLocked(st);
  NotifySettingsRefresh(st);
}

bool HandlePanelKey(ServerState& st, uint32_t kv, uint32_t mods, std::string* out_commit) {
  if (st.menu_busy) return true;
  st.menu_busy_hint.clear();
  if (kv == 0xFF1Bu /* Esc */) {
    st.active_panel = hkrime::win::PanelKind::kNone;
    return true;
  }

  if (st.active_panel == hkrime::win::PanelKind::kHandwriting) {
    if (kv == 0xFF08u /* Backspace */) {
      if (st.hw_win) st.hw_win->QueueUndo();
      return true;
    }
    int pick = -1;
    if (kv == ' ' || kv == 0xFF0Du) pick = 0;
    else if (kv >= '1' && kv <= '9') pick = static_cast<int>(kv - '1');
    if (st.hw_win && st.hw_cands_seq != st.hw_win->CurrentSeq()) {
      return true;
    }
    if (pick >= 0 && pick < static_cast<int>(st.hw_cands.size())) {
      *out_commit = WideToUtf8(st.hw_cands[pick].text);
      st.hw_cands.clear();
      if (st.hw_win) st.hw_win->QueueClear();
    }
    return true;
  }

  if (st.active_panel == hkrime::win::PanelKind::kSymbols) {
    if (st.symbol_cats.empty()) {
      st.symbol_cats = hkrime::win::LoadSymbolCategories(st.user_dir);
    }
    if (st.symbol_cats.empty()) return true;
    const int cat_count = static_cast<int>(st.symbol_cats.size());
    int delta = 0;
    if ((kv == 0xFF09 && (mods & 1u)) || kv == '[' || kv == '-' || kv == 0xFF55u) delta = -1;
    if ((kv == 0xFF09 && !(mods & 1u)) || kv == ']' || kv == '=' || kv == 0xFF56u) delta = 1;
    if (delta != 0) {
      st.sym_cat = (st.sym_cat + delta + cat_count) % cat_count;
      st.panel_cursor = 0;
      return true;
    }
    const auto& items = st.symbol_cats[st.sym_cat].items;
    const int total = static_cast<int>(items.size());
    if (total == 0) return true;
    const int cols = SymbolColumnsForItems(items);
    if (kv == 0xFF53u /* Right */) { st.panel_cursor = std::min(total - 1, st.panel_cursor + 1); return true; }
    if (kv == 0xFF51u /* Left */) { st.panel_cursor = std::max(0, st.panel_cursor - 1); return true; }
    if (kv == 0xFF54u /* Down */) { st.panel_cursor = std::min(total - 1, st.panel_cursor + cols); return true; }
    if (kv == 0xFF52u /* Up */) { st.panel_cursor = std::max(0, st.panel_cursor - cols); return true; }
    int pick = -1;
    if (kv == ' ' || kv == 0xFF0Du) pick = st.panel_cursor;
    else if (kv >= '1' && kv <= '9') pick = static_cast<int>(kv - '1');
    if (pick >= 0 && pick < total) {
      *out_commit = WideToUtf8(items[pick].text);
      st.active_panel = hkrime::win::PanelKind::kNone;
    }
    return true;
  }

  if (st.active_panel == hkrime::win::PanelKind::kClipboard) {
    auto entries = CurrentClipboardEntries(st);
    if (entries.empty()) return true;
    const int total = static_cast<int>(entries.size());
    st.panel_cursor = std::clamp(st.panel_cursor, 0, total - 1);
    if (kv == 0xFF54u /* Down */ || (kv == 0xFF09 && !(mods & 1u)) || kv == ']') {
      st.panel_cursor = std::min(total - 1, st.panel_cursor + 1);
      return true;
    }
    if (kv == 0xFF52u /* Up */ || (kv == 0xFF09 && (mods & 1u)) || kv == '[') {
      st.panel_cursor = std::max(0, st.panel_cursor - 1);
      return true;
    }
    if (kv == 'p' || kv == 'P') {
      st.clipboard->TogglePin(entries[st.panel_cursor].id);
      st.panel_cursor = std::clamp(st.panel_cursor, 0,
                                   std::max(0, static_cast<int>(CurrentClipboardEntries(st).size()) - 1));
      return true;
    }
    if (kv == 0xFFFFu /* Delete */ || kv == 0xFF08u /* Backspace */) {
      st.clipboard->Delete(entries[st.panel_cursor].id);
      st.panel_cursor = std::clamp(st.panel_cursor, 0,
                                   std::max(0, static_cast<int>(CurrentClipboardEntries(st).size()) - 1));
      return true;
    }
    int pick = -1;
    if (kv == ' ' || kv == 0xFF0Du) pick = st.panel_cursor;
    else if (kv >= '1' && kv <= '9') pick = static_cast<int>(kv - '1');
    if (pick >= 0 && pick < total) {
      *out_commit = WideToUtf8(entries[pick].text);
      st.active_panel = hkrime::win::PanelKind::kNone;
    }
    return true;
  }

  if (st.active_panel == hkrime::win::PanelKind::kQuickMenu) {
    const uint32_t left_kv = kv;
    const bool tab_prev =
        (kv == 0xFF09 && (mods & 1u)) || kv == 0xFF51u || left_kv == '[' ||
        kv == 0xFF55u;
    const bool tab_next =
        (kv == 0xFF09 && !(mods & 1u)) || kv == 0xFF53u || kv == ']' || kv == 0xFF56u;
    if (tab_prev || tab_next) {
      st.menu_tab = (st.menu_tab + (tab_next ? 1 : -1) + 4) % 4;
      st.panel_cursor = 0;
      return true;
    }
    const int row_count = MenuRowCount(st);
    if (kv == 0xFF54u /* Down */) {
      if (row_count > 0) st.panel_cursor = std::min(row_count - 1, st.panel_cursor + 1);
      return true;
    }
    if (kv == 0xFF52u /* Up */) {
      if (row_count > 0) st.panel_cursor = std::max(0, st.panel_cursor - 1);
      return true;
    }
    const bool is_enter = (kv == 0xFF0Du);
    const bool is_space = (kv == ' ');
    const bool is_digit = (kv >= '1' && kv <= '9');
    if (is_enter || is_space || is_digit) {
      int pick = -1;
      if (is_digit) pick = static_cast<int>(kv - '1');
      else pick = st.panel_cursor;
      if (pick < 0 || pick >= row_count) return true;
      switch (static_cast<MenuTab>(st.menu_tab)) {
        case MenuTab::kSchema: {
          const auto rows = GetMenuSchemaRows(st.engine, st.cfg);
          if (pick >= static_cast<int>(rows.size())) return true;
          const auto& r = rows[pick];
          if (is_space) {
            if (r.enabled) {
              int enabled_count = 0;
              for (const auto& x : rows) if (x.enabled) ++enabled_count;
              if (enabled_count <= 1) {
                st.menu_busy_hint = L"至少保留一个已启用的外设方案";
                return true;
              }
            }
            ToggleSchemaEnable(st, r.id, !r.enabled, false);
          } else {
            if (r.enabled) {
              SelectSchemaOrAsyncDeployLocked(st, r.id);
              st.active_panel = hkrime::win::PanelKind::kNone;
              NotifySettingsRefresh(st);
            } else {
              ToggleSchemaEnable(st, r.id, true, true);
            }
          }
          return true;
        }
        case MenuTab::kSwitch:
          CycleSwitchRow(st, pick);
          return true;
        case MenuTab::kTheme: {
          const auto rows = GetMenuThemeRows(st.user_dir);
          if (pick >= static_cast<int>(rows.size())) return true;
          st.cfg.color_scheme = rows[pick].first;
          SaveConfigLocked(st);
          NotifySettingsRefresh(st);
          return true;
        }
        case MenuTab::kGuide: {
          const auto& guide = GetMenuGuideRows();
          if (pick == static_cast<int>(guide.size()) - 1 && st.host_hwnd) {
            ::PostMessageW(st.host_hwnd, hkrime::win::kWmOpenSettings, 0, 0);
            st.active_panel = hkrime::win::PanelKind::kNone;
          }
          return true;
        }
      }
    }
    return true;
  }
  return false;
}

void HandleClient(HANDLE pipe, ServerState& st) {
  hkrime::win::RequestHeader req{};
  while (ReadExact(pipe, &req, sizeof(req))) {
    if (req.magic != hkrime::win::kIpcMagic || req.version != hkrime::win::kIpcVersion) {
      break;
    }
    std::string payload;
    if (req.payload_bytes > 0) {
      if (req.payload_bytes > 65536u) break;
      payload.resize(req.payload_bytes);
      if (!ReadExact(pipe, payload.data(), req.payload_bytes)) break;
    }

    hkrime::win::ResponseHeader resp{};
    std::string commit_text;
    std::string preedit;
    bool handled = false;
    bool panel_open = false;
    bool skip_ui_update = false;
    hkrime::win::CandidateUiState ui;

    {
      std::lock_guard<std::mutex> lk(st.mu);
      const auto op = static_cast<hkrime::win::OpCode>(req.opcode);
      const uint32_t page_size = static_cast<uint32_t>(std::clamp(st.cfg.page_size, 3, 9));

      if (op == hkrime::win::OpCode::kPing) {
        handled = true;
      } else if (op == hkrime::win::OpCode::kSyncNow) {
        st.cfg = hkrime::win::LoadAppConfig(st.user_dir, st.engine);
        if (!st.cfg.sync_dir.empty()) {
          std::string dev = st.cfg.device_id;
          if (dev.empty()) {
            char comp[128] = {};
            DWORD sz = sizeof(comp);
            dev = ::GetComputerNameA(comp, &sz) ? (std::string("win-") + comp) : "win";
          }
          handled = hk_engine_sync_dir(st.engine, st.cfg.sync_dir.c_str(), dev.c_str());
          PostTrayNotification(st, L"HKRIME 词库同步",
                               handled ? L"个人词库与同步目录已合并完成"
                                       : L"同步失败，请检查同步目录权限",
                               !handled);
        } else {
          handled = hk_engine_flush(st.engine);
          PostTrayNotification(st, L"HKRIME 词库同步",
                               handled ? L"已保存本地用户词库（尚未配置跨设备同步目录）"
                                       : L"保存本地用户词库失败",
                               !handled);
        }
      } else if (op == hkrime::win::OpCode::kReloadConfig) {
        const std::string prev_schema = st.cfg.active_schema;
        st.cfg = hkrime::win::LoadAppConfig(st.user_dir, st.engine);
        if (st.sess && !st.cfg.active_schema.empty() && st.cfg.active_schema != prev_schema) {
          SelectSchemaOrAsyncDeployLocked(st, st.cfg.active_schema);
        }
        ApplyRuntimeConfigLocked(st);
        if (st.active_panel == hkrime::win::PanelKind::kQuickMenu) {
          ui = BuildPanelUi(st);
          panel_open = true;
        } else {
          std::lock_guard<std::mutex> ulk(st.ui_mu);
          if (st.pending_ui.visible) {
            st.pending_ui.palette =
                hkrime::win::ResolveThemePalette(st.cfg.color_scheme, st.cfg.color_mode);
            st.pending_ui.horizontal = st.cfg.horizontal;
            st.pending_ui.comment_mode = st.cfg.comment_mode;
            if (st.ui_hwnd) ::PostMessageW(st.ui_hwnd, hkrime::win::kWmUpdateCandidateUi, 0, 0);
          }
        }
        handled = true;
      } else if (op == hkrime::win::OpCode::kDeploy) {
        const bool full = (req.arg0 != 0);
        PostTrayNotification(st, L"HKRIME 部署", L"正在重新编译词典与方案…");
        if (st.sess) {
          hk_session_destroy(st.sess);
          st.sess = nullptr;
        }
        const bool ok = hk_engine_deploy(st.engine, full);
        st.cfg = hkrime::win::LoadAppConfig(st.user_dir, st.engine);
        RecreateSessionLocked(st, st.cfg.active_schema);
        NotifySettingsRefresh(st);
        PostTrayNotification(st, L"HKRIME 部署",
                             ok ? L"方案与词典部署完成" : L"部署失败，请检查方案或词典格式",
                             !ok);
        handled = ok;
      } else if (op == hkrime::win::OpCode::kSetAsciiMode) {
        st.ascii_mode = (req.arg0 != 0);
        if (st.host_hwnd) {
          ::PostMessageW(st.host_hwnd, kWmUpdateTrayMode, st.ascii_mode ? 1 : 0, 0);
        }
        handled = true;
      } else if (op == hkrime::win::OpCode::kGetUiSnapshot) {
        std::lock_guard<std::mutex> ulk(st.ui_mu);
        preedit = SerializeUiSnapshot(st.pending_ui);
        handled = true;
      } else if (op == hkrime::win::OpCode::kUpdateCaret) {
        const LONG cx = static_cast<LONG>(static_cast<int32_t>(req.arg0));
        const LONG cy = static_cast<LONG>(static_cast<int32_t>(req.arg1));
        const LONG cw = static_cast<LONG>(std::clamp<uint32_t>(req.arg2, 1u, 4096u));
        const LONG ch = static_cast<LONG>(std::clamp<uint32_t>(req.arg3, 1u, 4096u));
        const RECT next_caret{cx, cy, cx + cw, cy + ch};
        const bool caret_changed =
            (next_caret.left != st.last_caret.left || next_caret.top != st.last_caret.top ||
             next_caret.right != st.last_caret.right || next_caret.bottom != st.last_caret.bottom);
        st.last_caret = next_caret;
        if (caret_changed) {
          std::lock_guard<std::mutex> ulk(st.ui_mu);
          if (st.pending_ui.visible) {
            st.pending_ui.caret_rect = st.last_caret;
            if (st.ui_hwnd) {
              ::PostMessageW(st.ui_hwnd, hkrime::win::kWmUpdateCandidateUi, 0, 0);
            }
          }
        }
        handled = true;
      } else if (op == hkrime::win::OpCode::kOpenPanel) {
        RememberTargetHelperLocked(st, req.client_id, req.arg1);
        const auto kind = static_cast<hkrime::win::PanelKind>(req.arg0);
        if (kind == hkrime::win::PanelKind::kSettings) {
          st.active_panel = hkrime::win::PanelKind::kNone;
          if (st.host_hwnd) ::PostMessageW(st.host_hwnd, hkrime::win::kWmOpenSettings, 0, 0);
        } else if (kind == hkrime::win::PanelKind::kHandwriting ||
                   kind == hkrime::win::PanelKind::kSymbols ||
                   kind == hkrime::win::PanelKind::kClipboard) {
          if (st.active_panel != hkrime::win::PanelKind::kNone) {
            st.active_panel = hkrime::win::PanelKind::kNone;
          }
          if (st.host_hwnd) {
            ::PostMessageW(st.host_hwnd, kWmOpenToolPanel, static_cast<WPARAM>(kind), 1);
          }
        } else if (st.active_panel == kind) {
          st.active_panel = hkrime::win::PanelKind::kNone;
        } else if (kind == hkrime::win::PanelKind::kQuickMenu && !st.cfg.quick_menu) {
          handled = false;
          panel_open = false;
          ui = hkrime::win::CandidateUiState{};
          break;
        } else {
          if (st.sess) hk_session_reset(st.sess);
          st.page = 0;
          st.cursor_in_page = 0;
          st.last_composing = false;
          st.last_total_cands = 0;
          st.last_has_more = false;
          st.active_panel = kind;
          st.panel_cursor = 0;
          if (kind == hkrime::win::PanelKind::kQuickMenu) {
            st.menu_tab = static_cast<int>(MenuTab::kSchema);
          }
        }
        handled = true;
        panel_open = (st.active_panel != hkrime::win::PanelKind::kNone);
        ui = panel_open ? BuildPanelUi(st) : hkrime::win::CandidateUiState{};
      } else if (op == hkrime::win::OpCode::kPollPendingPanel) {
        RememberTargetHelperLocked(st, req.client_id, req.arg1);
        handled = true;
        panel_open = (st.active_panel != hkrime::win::PanelKind::kNone);
        if (!st.pending_hw_commit.empty()) {
          const int64_t age = NowMs() - st.pending_hw_commit_ms;
          if (st.private_mode || age < 0 || age > 60000) {
            st.pending_hw_commit.clear();
          } else if (req.arg0 != 0) {
            if (st.sess) {
              if (st.last_composing) {
                hk_session_reset(st.sess);
                st.page = 0;
                st.cursor_in_page = 0;
                st.last_composing = false;
                st.last_total_cands = 0;
                st.last_has_more = false;
              }
              hk_session_editor_boundary(st.sess);
            }
            commit_text = std::move(st.pending_hw_commit);
            st.pending_hw_commit.clear();
          }
        }
      } else if (st.sess) {
        if (op == hkrime::win::OpCode::kFocusOut) {
          const bool deactivating = (req.arg0 != 0);
          // Ignore stale FocusOut from a previously blurred client after another client focused,
          // unless this is an explicit TSF Deactivate() (user switched away to another IME).
          const bool is_stale = (!deactivating && req.client_id != 0 && st.active_client_id != 0 &&
                                 req.client_id != st.active_client_id);
          if (is_stale) {
            skip_ui_update = true;
          } else {
            hk_session_reset(st.sess);
            hk_session_editor_boundary(st.sess);
            st.active_client_id = 0;
            st.active_panel = hkrime::win::PanelKind::kNone;
            ClearPluginStateLocked(st);
            ClearPredictStateLocked(st);
            st.page = 0;
            st.cursor_in_page = 0;
            st.last_composing = false;
            st.last_total_cands = 0;
            st.last_has_more = false;
            st.last_commit_ms = 0;
            if (deactivating && st.host_hwnd) {
              ::PostMessageW(st.host_hwnd, kWmSetTrayVisible, 0, 0);
            }
            HkResourceStats rs{};
            if (hk_engine_resource_stats(st.engine, &rs) && st.host_hwnd) {
              ::PostMessageW(st.host_hwnd, kWmScheduleIdleTrim,
                             static_cast<WPARAM>(std::min<uint64_t>(rs.next_trim_delay_ms, 0x7FFFFFFFu)),
                             0);
            }
          }
          handled = true;
        } else if (op == hkrime::win::OpCode::kFocusIn) {
          if (req.client_id != 0 && st.active_client_id != 0 &&
              req.client_id != st.active_client_id) {
            hk_session_reset(st.sess);
            hk_session_editor_boundary(st.sess);
            st.active_panel = hkrime::win::PanelKind::kNone;
            ClearPluginStateLocked(st);
            ClearPredictStateLocked(st);
            st.page = 0;
            st.cursor_in_page = 0;
            st.last_composing = false;
            st.last_total_cands = 0;
            st.last_has_more = false;
            st.last_commit_ms = 0;
          }
          if (req.client_id != 0) st.active_client_id = req.client_id;
          RememberTargetHelperLocked(st, req.client_id, req.arg0);
          st.client_immersive = (req.arg1 != 0);
          if (st.host_hwnd) {
            ::PostMessageW(st.host_hwnd, kWmSetTrayVisible, 1, 0);
          }
          handled = true;
        } else if (op == hkrime::win::OpCode::kKeyEvent &&
                   st.active_panel != hkrime::win::PanelKind::kNone) {
          handled = HandlePanelKey(st, req.arg0, req.arg1, &commit_text);
          panel_open = (st.active_panel != hkrime::win::PanelKind::kNone);
          ui = panel_open ? BuildPanelUi(st) : hkrime::win::CandidateUiState{};
        } else {
          // Reuse cached composing/candidate count from the previous snapshot instead of
          // taking a redundant pre-key hk_session_snapshot(64) on every single keystroke.
          const bool composing = st.last_composing;
          const uint32_t total_cands = st.last_total_cands;

          bool handled_ext_or_predict = false;
          if (op == hkrime::win::OpCode::kSelectCandidate) {
            ClearPluginStateLocked(st);
            ClearPredictStateLocked(st);
            handled = hk_session_select_candidate(st.sess, req.arg0);
            st.page = 0;
            st.cursor_in_page = 0;
          } else if (op == hkrime::win::OpCode::kSwitchSchema) {
            ClearPluginStateLocked(st);
            ClearPredictStateLocked(st);
            if (!payload.empty()) {
              if (hk_session_select_schema(st.sess, payload.c_str())) {
                st.cfg.active_schema = payload;
                ApplyRuntimeConfigLocked(st);
                hkrime::win::SaveActiveSchema(st.user_dir, payload);
                NotifySettingsRefresh(st);
                handled = true;
              }
            } else if (!st.cfg.enabled_schemas.empty()) {
              auto it = std::find(st.cfg.enabled_schemas.begin(), st.cfg.enabled_schemas.end(),
                                  st.cfg.active_schema);
              const size_t next = (it == st.cfg.enabled_schemas.end())
                                      ? 0
                                      : (static_cast<size_t>(it - st.cfg.enabled_schemas.begin()) + 1) %
                                            st.cfg.enabled_schemas.size();
              const std::string& sid = st.cfg.enabled_schemas[next];
              if (hk_session_select_schema(st.sess, sid.c_str())) {
                st.cfg.active_schema = sid;
                ApplyRuntimeConfigLocked(st);
                hkrime::win::SaveActiveSchema(st.user_dir, sid);
                NotifySettingsRefresh(st);
                handled = true;
              }
            }
            if (handled) {
              st.last_commit_ms = 0;
              HkTrimResult tr{};
              hk_engine_trim_idle(st.engine, false, &tr);
              if (st.host_hwnd) {
                ::PostMessageW(st.host_hwnd, kWmScheduleIdleTrim,
                               static_cast<WPARAM>(std::min<uint64_t>(tr.next_trim_delay_ms, 0x7FFFFFFFu)),
                               0);
              }
            }
            st.page = 0;
            st.cursor_in_page = 0;
          } else if (op == hkrime::win::OpCode::kKeyEvent) {
            const uint32_t kv = req.arg0;
            const uint32_t mods = req.arg1;
            const bool is_horiz = st.cfg.horizontal;

            // 1. Post-commit Smart Compose popup (active only when predict_mode == "auto").
            if (!composing && st.predict_active && !st.predict_items.empty()) {
              const uint32_t n_pred = static_cast<uint32_t>(st.predict_items.size());
              if (kv == 0xFF1Bu /* Esc */ || kv == 0xFF08u /* Backspace */) {
                ClearPredictStateLocked(st);
                ui = hkrime::win::CandidateUiState{};
                handled = true;
                handled_ext_or_predict = true;
              } else if (mods == 0 &&
                         ((is_horiz && kv == 0xFF53u) || (!is_horiz && kv == 0xFF54u) ||
                          kv == 0xFF09u /* Tab */)) {
                st.predict_cursor = (st.predict_cursor + 1u) % n_pred;
                ui = BuildPredictUi(st);
                panel_open = true;
                handled = true;
                handled_ext_or_predict = true;
              } else if (mods == 0 &&
                         ((is_horiz && kv == 0xFF51u) || (!is_horiz && kv == 0xFF52u))) {
                st.predict_cursor = (st.predict_cursor + n_pred - 1u) % n_pred;
                ui = BuildPredictUi(st);
                panel_open = true;
                handled = true;
                handled_ext_or_predict = true;
              } else if (mods == 0 &&
                         (kv == ' ' || kv == 0xFF0Du ||
                          (kv >= '1' && kv <= '9' && (kv - '1') < n_pred))) {
                const uint32_t pick =
                    (kv >= '1' && kv <= '9') ? (kv - '1') : std::min(st.predict_cursor, n_pred - 1u);
                commit_text = st.predict_items[pick];
                st.last_commit_ms = NowMs();
                ClearPredictStateLocked(st);
                if (TryTriggerAutoPredictLocked(st, page_size, &ui)) {
                  panel_open = true;
                } else {
                  ui = hkrime::win::CandidateUiState{};
                }
                handled = true;
                handled_ext_or_predict = true;
              } else {
                // Any other key dismisses predict popup and falls through to normal typing.
                ClearPredictStateLocked(st);
              }
            }

            if (!handled_ext_or_predict) {
            // Aligned with Android & IBus: immediate Backspace after a commit atomically
            // rolls back userdb, context, and neural cache, while passing BS to the editor.
            if (!composing && kv == 0xFF08u && st.last_commit_ms > 0) {
              hk_session_undo_last_commit(st.sess);
              st.last_commit_ms = 0;
              handled = false;
            } else {
            if (!composing && kv != 0xFF08u) {
              st.last_commit_ms = 0;
            }
            const auto slice = hkrime::win::policy::SlicePage(
                total_cands, page_size, st.page, st.cursor_in_page, st.last_has_more);

            const bool awaiting_tone = hk_session_is_awaiting_tone(st.sess);
            const bool is_delete_candidate = composing && kv == 0xFFFFu && (mods & 0x5u);
            const bool is_digit = composing && !awaiting_tone && kv >= '1' && kv <= '9' && mods == 0;
            const bool is_space = composing && !awaiting_tone && kv == ' ';
            const bool is_enter = composing && !awaiting_tone && kv == 0xFF0Du && mods == 0;
            const bool next_page = composing && !awaiting_tone &&
                                   (kv == '=' || kv == ']' || kv == 0xFF56u ||
                                    (is_horiz ? kv == 0xFF54u : kv == 0xFF53u));
            const bool minus_for_paging = (kv == '-' && !hk_session_uses_key(st.sess, '-'));
            const bool prev_page = composing && !awaiting_tone &&
                                   (minus_for_paging || kv == '[' || kv == 0xFF55u ||
                                    (is_horiz ? kv == 0xFF52u : kv == 0xFF51u));
            const bool next_cand = composing &&
                                   (is_horiz ? kv == 0xFF53u : kv == 0xFF54u);
            const bool prev_cand = composing &&
                                   (is_horiz ? kv == 0xFF51u : kv == 0xFF52u);

            // Check built-in Smart Compose (predict_mode == "tab") or RFC-0003 Footer Plugin trigger.
            bool trigger_handled = false;
            if (composing && !awaiting_tone && mods == 0 && kv == 0xFF09u /* Tab */ &&
                st.cfg.predict_mode == "tab") {
              const uint32_t norm_idx =
                  slice.start_index +
                  (st.ext_shown > 0 && st.cursor_in_page >= st.ext_normal_shown ? 0u : st.cursor_in_page);
              if (const HkSnapshot* cur = hk_session_snapshot(st.sess, norm_idx + 1)) {
                if (norm_idx < cur->num_candidates && cur->candidates[norm_idx].raw_text &&
                    cur->candidates[norm_idx].raw_text[0]) {
                  const char* base_text = cur->candidates[norm_idx].raw_text;
                  bool has_non_ascii = false;
                  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(base_text);
                       *p; ++p) {
                    if (*p >= 0x80) { has_non_ascii = true; break; }
                  }
                  if (has_non_ascii) {
                    const char* items[4] = {};
                    const uint32_t n = hk_session_predict_for_text(st.sess, base_text, items, 3);
                    if (n > 0) {
                      st.plugin_pending = false;
                      st.plugin_badge = "联想";
                      st.plugin_text.clear();
                      st.plugin_commit_text.clear();
                      st.plugin_suggestions.clear();
                      for (uint32_t i = 0; i < n && st.plugin_suggestions.size() < hkrime::win::kFooterPluginMaxSuggestions; ++i) {
                        if (items[i] && *items[i]) {
                          st.plugin_suggestions.push_back(std::string(base_text) + items[i]);
                        }
                      }
                      if (!st.plugin_suggestions.empty()) {
                        handled = true;
                        trigger_handled = true;
                      }
                    }
                  }
                }
              }
            }

            const bool is_plugin_trigger =
                composing && !awaiting_tone && mods == 0 && st.cfg.footer_plugin.enabled &&
                ((st.cfg.footer_plugin.trigger_key == "f2" && kv == 0xFFBFu) ||
                 (st.cfg.footer_plugin.trigger_key != "f2" && kv == 0xFF09u));
            if (!trigger_handled && is_plugin_trigger) {
              const uint32_t norm_idx =
                  slice.start_index +
                  (st.ext_shown > 0 && st.cursor_in_page >= st.ext_normal_shown ? 0u : st.cursor_in_page);
              if (const HkSnapshot* cur = hk_session_snapshot(st.sess, norm_idx + 1)) {
                if (norm_idx < cur->num_candidates) {
                  const HkCandidate& c = cur->candidates[norm_idx];
                  HkCandidateContext ctx{};
                  ctx.schema_id = cur->schema_id ? cur->schema_id : st.cfg.active_schema.c_str();
                  ctx.raw_input = cur->raw_input ? cur->raw_input : "";
                  ctx.preedit = cur->preedit ? cur->preedit : "";
                  ctx.preceding_text = "";
                  ctx.candidate_index = norm_idx;
                  ctx.raw_text = c.raw_text ? c.raw_text : "";
                  ctx.display_text = c.display_text ? c.display_text : "";
                  ctx.reading = c.reading ? c.reading : "";

                  const uint64_t gen = ++st.plugin_gen;
                  st.plugin_pending = true;
                  st.plugin_text.clear();
                  st.plugin_suggestions.clear();
                  ServerState* st_ptr = &st;
                  hkrime::win::QueryFooterPluginAsync(
                      st.cfg.footer_plugin.endpoint, st.cfg.footer_plugin.timeout_ms, gen, ctx,
                      [st_ptr, page_size](hkrime::win::FooterPluginResult res) {
                        hkrime::win::CandidateUiState async_ui;
                        bool should_post = false;
                        {
                          std::lock_guard<std::mutex> lk(st_ptr->mu);
                          if (res.generation != st_ptr->plugin_gen || !st_ptr->last_composing ||
                              !st_ptr->sess) {
                            return;
                          }
                          st_ptr->plugin_pending = false;
                          if (res.ok) {
                            st_ptr->plugin_badge = std::move(res.badge);
                            st_ptr->plugin_text = std::move(res.text);
                            st_ptr->plugin_commit_text =
                                st_ptr->cfg.footer_plugin.allow_commit ? std::move(res.commit_text)
                                                                       : std::string{};
                            st_ptr->plugin_suggestions = std::move(res.suggestions);
                            if (st_ptr->plugin_suggestions.empty() &&
                                !st_ptr->plugin_commit_text.empty()) {
                              st_ptr->plugin_suggestions.push_back(st_ptr->plugin_commit_text);
                            }
                          }
                          if (const HkSnapshot* s2 =
                                  hk_session_snapshot(st_ptr->sess, kMaxSnapshotCandidates)) {
                            async_ui = BuildComposingUiLocked(*st_ptr, s2, page_size, nullptr);
                            should_post = true;
                          }
                        }
                        if (should_post) PostUiUpdate(*st_ptr, async_ui);
                      });
                  handled = true;
                  trigger_handled = true;
                }
              }
            }

            if (trigger_handled) {
              // Handled above; snapshot rebuild below renders updated Extended/footer UI.
            } else if (is_delete_candidate) {
              ClearPluginStateLocked(st);
              if (const HkSnapshot* cur = hk_session_snapshot(st.sess, kMaxSnapshotCandidates)) {
                const uint32_t idx = slice.page_no * page_size + slice.highlighted_slot;
                if (idx < cur->num_candidates) {
                  const HkCandidate& c = cur->candidates[idx];
                  if (c.reading && c.raw_text) {
                    hk_session_delete_candidate(st.sess, c.reading, c.raw_text);
                  }
                }
              }
              st.page = 0;
              st.cursor_in_page = 0;
              handled = true;
            } else if (is_digit) {
              const uint32_t slot = kv - '1';
              if (st.ext_shown > 0 && slot >= st.ext_normal_shown &&
                  slot < st.ext_normal_shown + st.ext_shown) {
                commit_text = st.plugin_suggestions[slot - st.ext_normal_shown];
                st.last_commit_ms = NowMs();
                hk_session_reset(st.sess);
                ClearPluginStateLocked(st);
                st.page = 0;
                st.cursor_in_page = 0;
                handled = true;
              } else {
                const uint32_t pick = slice.page_no * page_size + slot;
                if (slot < page_size && pick < total_cands) {
                  ClearPluginStateLocked(st);
                  handled = hk_session_select_candidate(st.sess, pick);
                  st.page = 0;
                  st.cursor_in_page = 0;
                }
              }
            } else if (is_space || (is_enter && st.ext_shown > 0 &&
                                    st.cursor_in_page >= st.ext_normal_shown &&
                                    st.cursor_in_page < st.ext_normal_shown + st.ext_shown)) {
              if (st.ext_shown > 0 && st.cursor_in_page >= st.ext_normal_shown &&
                  st.cursor_in_page < st.ext_normal_shown + st.ext_shown) {
                commit_text = st.plugin_suggestions[st.cursor_in_page - st.ext_normal_shown];
                st.last_commit_ms = NowMs();
                hk_session_reset(st.sess);
                ClearPluginStateLocked(st);
                st.page = 0;
                st.cursor_in_page = 0;
                handled = true;
              } else if (total_cands > 0) {
                const uint32_t pick = slice.page_no * page_size + slice.highlighted_slot;
                ClearPluginStateLocked(st);
                handled = hk_session_select_candidate(st.sess, pick);
                st.page = 0;
                st.cursor_in_page = 0;
              }
            } else if (next_cand || prev_cand) {
              if (st.ext_shown > 0) {
                const uint32_t total_slots = st.ext_normal_shown + st.ext_shown;
                if (total_slots > 0) {
                  st.cursor_in_page = prev_cand
                                          ? (st.cursor_in_page + total_slots - 1u) % total_slots
                                          : (st.cursor_in_page + 1u) % total_slots;
                }
              } else if (total_cands > 0) {
                const auto moved = hkrime::win::policy::MoveHighlight(
                    total_cands, page_size, slice.page_no, slice.highlighted_slot,
                    prev_cand ? -1 : 1);
                st.page = moved.first;
                st.cursor_in_page = moved.second;
              }
              handled = true;
            } else if (next_page) {
              ClearPluginStateLocked(st);
              st.page = hkrime::win::policy::NextPage(total_cands, page_size, slice.page_no);
              st.cursor_in_page = 0;
              handled = true;
            } else if (prev_page) {
              ClearPluginStateLocked(st);
              st.page = hkrime::win::policy::PrevPage(slice.page_no);
              st.cursor_in_page = 0;
              handled = true;
            } else {
              // Aligned with Android & IBus MAX_CODE_LENGTH (48).
              bool at_limit = false;
              if (composing && ((kv >= 'a' && kv <= 'z') || kv == '\'') && !(mods & 0x3u)) {
                if (const HkSnapshot* cur = hk_session_snapshot(st.sess, 1)) {
                  const char* raw = cur->raw_input ? cur->raw_input : "";
                  if (std::strlen(raw) >= kMaxCodeLength) {
                    at_limit = true;
                    handled = true;
                  }
                }
              }
              if (!at_limit) {
                ClearPluginStateLocked(st);
                handled = hk_session_key_event(st.sess, kv, mods);
                if (!handled && !composing && !(mods & 0xEu) &&
                    kv >= 0x21u && kv <= 0x7Eu &&
                    !std::isalnum(static_cast<unsigned char>(kv))) {
                  // Windows TSF OnTestKeyDown already claimed ASCII punctuation keys
                  // before knowing whether the active schema maps them (e.g. latin-script
                  // english_us keeps ASCII punctuation verbatim). Commit directly so TSF
                  // never drops the key.
                  commit_text.assign(1, static_cast<char>(kv));
                  handled = true;
                }
                st.page = 0;
                st.cursor_in_page = 0;
              }
            }
            }
            }
          }

          if (!handled_ext_or_predict) {
          if (const HkSnapshot* snap = hk_session_snapshot(st.sess, kMaxSnapshotCandidates)) {
            if (snap->commit_text && snap->commit_text[0] && commit_text.empty()) {
              commit_text = snap->commit_text;
              st.last_commit_ms = NowMs();
            }
            const std::string raw_pre = snap->preedit ? snap->preedit : "";
            const bool now_composing = !raw_pre.empty() || snap->num_candidates > 0;
            st.last_composing = now_composing;
            st.last_total_cands = snap->num_candidates;
            st.last_has_more = snap->has_more != 0;
            if (now_composing) resp.flags |= hkrime::win::kRespComposing;
            resp.candidate_count = snap->num_candidates;

            if (now_composing) {
              ui = BuildComposingUiLocked(st, snap, page_size, &preedit);
            } else {
              ClearPluginStateLocked(st);
              if (!commit_text.empty() && TryTriggerAutoPredictLocked(st, page_size, &ui)) {
                panel_open = true;
              } else {
                ui = hkrime::win::CandidateUiState{};
              }
            }
          }
          }
        }
      }
    }

    const auto op = static_cast<hkrime::win::OpCode>(req.opcode);
    if (!skip_ui_update && op != hkrime::win::OpCode::kPing && op != hkrime::win::OpCode::kUpdateCaret &&
        op != hkrime::win::OpCode::kPollPendingPanel &&
        op != hkrime::win::OpCode::kReloadConfig &&
        op != hkrime::win::OpCode::kSyncNow &&
        op != hkrime::win::OpCode::kDeploy &&
        op != hkrime::win::OpCode::kGetUiSnapshot) {
      if (op != hkrime::win::OpCode::kSetAsciiMode || ui.visible) {
        PostUiUpdate(st, ui);
      }
    } else if (op == hkrime::win::OpCode::kReloadConfig && panel_open) {
      PostUiUpdate(st, ui);
    }
    if (handled) resp.flags |= hkrime::win::kRespHandled;
    if (panel_open) resp.flags |= hkrime::win::kRespPanelOpen;
    resp.commit_bytes = static_cast<uint32_t>(commit_text.size());
    resp.preedit_bytes = static_cast<uint32_t>(preedit.size());

    if (!WriteExact(pipe, &resp, sizeof(resp))) break;
    if (!commit_text.empty() && !WriteExact(pipe, commit_text.data(), resp.commit_bytes)) break;
    if (!preedit.empty() && !WriteExact(pipe, preedit.data(), resp.preedit_bytes)) break;
  }
}

void PipeServerThread(ServerState* st) {
  hkrime::win::AppContainerPipeSecurity sec;
  const std::wstring pipe_name = BuildSessionPipeName();

  for (;;) {
    HANDLE pipe = ::CreateNamedPipeW(
        pipe_name.c_str(),
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        65536,
        65536,
        0,
        sec.get());
    if (pipe == INVALID_HANDLE_VALUE) {
      ::Sleep(200);
      continue;
    }
    const BOOL connected =
        ::ConnectNamedPipe(pipe, nullptr) || ::GetLastError() == ERROR_PIPE_CONNECTED;
    if (connected) {
      std::thread([pipe, st]() {
        HandleClient(pipe, *st);
        ::FlushFileBuffers(pipe);
        ::DisconnectNamedPipe(pipe);
        ::CloseHandle(pipe);
      }).detach();
    } else {
      ::CloseHandle(pipe);
    }
  }
}

struct HostContext {
  HINSTANCE hinst = nullptr;
  ServerState* st = nullptr;
  hkrime::win::HandwritingWindow* handwriting = nullptr;
  hkrime::win::ToolPanelWindow* symbols_window = nullptr;
  hkrime::win::ToolPanelWindow* clipboard_window = nullptr;
  HWND last_non_hkrime_fg = nullptr;
  NOTIFYICONDATAW nid{};
  HICON icon_zh = nullptr;
  HICON icon_en = nullptr;
  UINT wm_taskbar_created = 0;
  bool tray_added = false;
  bool tray_wanted = true;
  bool no_tray = false;
  std::vector<std::string> tray_schema_ids;
};

HICON CreateModeTrayIcon(bool ascii) {
  const int cx = std::max(16, ::GetSystemMetrics(SM_CXSMICON));
  const int cy = std::max(16, ::GetSystemMetrics(SM_CYSMICON));
  BITMAPV5HEADER bi{};
  bi.bV5Size = sizeof(bi);
  bi.bV5Width = cx;
  bi.bV5Height = -cy;
  bi.bV5Planes = 1;
  bi.bV5BitCount = 32;
  bi.bV5Compression = BI_BITFIELDS;
  bi.bV5RedMask = 0x00FF0000;
  bi.bV5GreenMask = 0x0000FF00;
  bi.bV5BlueMask = 0x000000FF;
  bi.bV5AlphaMask = 0xFF000000;

  void* bits = nullptr;
  HDC screen = ::GetDC(nullptr);
  HBITMAP color_bmp = ::CreateDIBSection(screen, reinterpret_cast<BITMAPINFO*>(&bi),
                                         DIB_RGB_COLORS, &bits, nullptr, 0);
  HBITMAP mask_bmp = ::CreateBitmap(cx, cy, 1, 1, nullptr);
  if (!color_bmp || !mask_bmp || !bits) {
    if (color_bmp) ::DeleteObject(color_bmp);
    if (mask_bmp) ::DeleteObject(mask_bmp);
    if (screen) ::ReleaseDC(nullptr, screen);
    return nullptr;
  }

  HDC mem = ::CreateCompatibleDC(screen);
  HGDIOBJ old_bmp = ::SelectObject(mem, color_bmp);
  const COLORREF bg = ascii ? RGB(95, 99, 104) : RGB(27, 138, 76);
  HBRUSH br = ::CreateSolidBrush(bg);
  HPEN pen = ::CreatePen(PS_SOLID, 1, bg);
  HGDIOBJ old_br = ::SelectObject(mem, br);
  HGDIOBJ old_pen = ::SelectObject(mem, pen);
  ::RoundRect(mem, 0, 0, cx, cy, std::max(4, cx / 4), std::max(4, cy / 4));
  ::SelectObject(mem, old_br);
  ::SelectObject(mem, old_pen);
  ::DeleteObject(br);
  ::DeleteObject(pen);

  HFONT font = ::CreateFontW(-static_cast<int>(cy * 0.72), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
  HGDIOBJ old_font = ::SelectObject(mem, font);
  ::SetBkMode(mem, TRANSPARENT);
  ::SetTextColor(mem, RGB(255, 255, 255));
  RECT rc{0, 0, cx, cy};
  const wchar_t* glyph = ascii ? L"英" : L"中";
  ::DrawTextW(mem, glyph, 1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  ::SelectObject(mem, old_font);
  ::DeleteObject(font);
  ::SelectObject(mem, old_bmp);
  ::DeleteDC(mem);
  if (screen) ::ReleaseDC(nullptr, screen);

  auto* px = static_cast<uint32_t*>(bits);
  for (int i = 0; i < cx * cy; ++i) {
    if ((px[i] & 0x00FFFFFFu) != 0) px[i] |= 0xFF000000u;
  }

  ICONINFO ii{};
  ii.fIcon = TRUE;
  ii.hbmColor = color_bmp;
  ii.hbmMask = mask_bmp;
  HICON icon = ::CreateIconIndirect(&ii);
  ::DeleteObject(color_bmp);
  ::DeleteObject(mask_bmp);
  return icon;
}

bool EnsureTrayIcon(HostContext* ctx, HWND hwnd) {
  if (!ctx || !hwnd || ctx->no_tray || !ctx->tray_wanted) return false;
  if (!ctx->icon_zh) ctx->icon_zh = CreateModeTrayIcon(false);
  if (!ctx->icon_en) ctx->icon_en = CreateModeTrayIcon(true);
  bool ascii = false;
  if (ctx->st) {
    std::lock_guard<std::mutex> lk(ctx->st->mu);
    ascii = ctx->st->ascii_mode;
  }
  ctx->nid.hIcon = ascii ? ctx->icon_en : ctx->icon_zh;
  if (!ctx->nid.hIcon) {
    const int cx = ::GetSystemMetrics(SM_CXSMICON);
    const int cy = ::GetSystemMetrics(SM_CYSMICON);
    ctx->nid.hIcon = static_cast<HICON>(::LoadImageW(
        ctx->hinst, MAKEINTRESOURCEW(1), IMAGE_ICON, cx, cy, LR_SHARED));
    if (!ctx->nid.hIcon) {
      ctx->nid.hIcon = ::LoadIconW(ctx->hinst, MAKEINTRESOURCEW(1));
    }
  }
  ctx->nid.cbSize = sizeof(ctx->nid);
  ctx->nid.hWnd = hwnd;
  ctx->nid.uID = kTrayIconId;
  ctx->nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  ctx->nid.uCallbackMessage = hkrime::win::kWmTrayIcon;
  ::wcsncpy_s(ctx->nid.szTip,
              ascii ? L"HKRIME 客语输入法（英文 · 点击打开设置）"
                    : L"HKRIME 客语输入法（中文 · 点击打开设置）",
              _TRUNCATE);

  if (ctx->tray_added && ::Shell_NotifyIconW(NIM_MODIFY, &ctx->nid) != FALSE) {
    ::KillTimer(hwnd, kTimerTrayRetry);
    return true;
  }
  // Clear any stale slot left behind by an abrupt restart before adding.
  ::Shell_NotifyIconW(NIM_DELETE, &ctx->nid);
  if (::Shell_NotifyIconW(NIM_ADD, &ctx->nid) != FALSE) {
    ctx->tray_added = true;
    ::KillTimer(hwnd, kTimerTrayRetry);
    return true;
  }
  ctx->tray_added = false;
  ::SetTimer(hwnd, kTimerTrayRetry, kTrayRetryDelayMs, nullptr);
  return false;
}

void RemoveTrayIcon(HostContext* ctx, HWND hwnd) {
  if (!ctx || !hwnd) return;
  ::KillTimer(hwnd, kTimerTrayRetry);
  if (ctx->tray_added) {
    ::Shell_NotifyIconW(NIM_DELETE, &ctx->nid);
    ctx->tray_added = false;
  }
}

void ShowToolWindow(HostContext* ctx, hkrime::win::PanelKind kind, bool toggle = false) {
  if (!ctx || !ctx->st) return;
  if (toggle) {
    if (kind == hkrime::win::PanelKind::kHandwriting && ctx->handwriting &&
        ctx->handwriting->visible()) {
      ctx->handwriting->Hide();
      return;
    }
    if (kind == hkrime::win::PanelKind::kSymbols && ctx->symbols_window &&
        ctx->symbols_window->visible()) {
      ctx->symbols_window->Hide();
      return;
    }
    if (kind == hkrime::win::PanelKind::kClipboard && ctx->clipboard_window &&
        ctx->clipboard_window->visible()) {
      ctx->clipboard_window->Hide();
      return;
    }
  }
  ServerState& st = *ctx->st;
  hkrime::win::ThemePalette palette =
      hkrime::win::ResolveThemePalette("default", "auto");
  bool dark = false;
  bool model_ready = false;
  bool close_popup = false;
  std::string user_dir;
  {
    std::lock_guard<std::mutex> lk(st.mu);
    palette = hkrime::win::ResolveThemePalette(st.cfg.color_scheme, st.cfg.color_mode);
    dark = palette.is_dark;
    user_dir = st.user_dir;
    if (st.active_panel != hkrime::win::PanelKind::kNone) {
      st.active_panel = hkrime::win::PanelKind::kNone;
      close_popup = true;
    }
    if (kind == hkrime::win::PanelKind::kHandwriting) {
      EnsureHwModelLocked(st);
      model_ready = st.hw != nullptr;
    }
  }
  if (close_popup) PostUiUpdate(st, hkrime::win::CandidateUiState{});
  if (kind == hkrime::win::PanelKind::kHandwriting && ctx->handwriting) {
    ctx->handwriting->Show(palette, dark, model_ready);
  } else if (kind == hkrime::win::PanelKind::kSymbols && ctx->symbols_window) {
    ctx->symbols_window->Show(user_dir, palette, dark);
  } else if (kind == hkrime::win::PanelKind::kClipboard && ctx->clipboard_window) {
    ctx->clipboard_window->Show(user_dir, palette, dark);
  }
}

void OpenSettingsDialog(HostContext* ctx, int initial_page = -1) {
  if (!ctx || !ctx->st) return;
  if (HWND existing = ::FindWindowW(hkrime::win::kSettingsWndClassName, nullptr)) {
    if (::IsIconic(existing)) ::ShowWindow(existing, SW_RESTORE);
    ::SetForegroundWindow(existing);
    if (ctx->st->wm_settings_refresh != 0) {
      ::PostMessageW(existing, ctx->st->wm_settings_refresh,
                     initial_page >= 0 ? static_cast<WPARAM>(initial_page + 1) : 0, 0);
    }
    return;
  }
  wchar_t exe_buf[MAX_PATH] = {};
  if (::GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) == 0) return;
  const std::filesystem::path settings_exe =
      std::filesystem::path(exe_buf).parent_path() / L"HkrimeSettings.exe";
  std::wstring cmd = L"\"" + settings_exe.wstring() + L"\"";
  if (initial_page >= 0) {
    cmd += L" --page " + std::to_wstring(initial_page);
  }
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
  cmd_mut.push_back(L'\0');
  if (::CreateProcessW(settings_exe.c_str(), cmd_mut.data(), nullptr, nullptr, FALSE, 0,
                       nullptr, nullptr, &si, &pi)) {
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
  }
}

LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* ctx = reinterpret_cast<HostContext*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    ctx = static_cast<HostContext*>(cs->lpCreateParams);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ctx));
    return TRUE;
  }
  if (!ctx) return ::DefWindowProcW(hwnd, msg, wp, lp);

  if (ctx->wm_taskbar_created != 0 && msg == ctx->wm_taskbar_created) {
    ctx->tray_added = false;
    EnsureTrayIcon(ctx, hwnd);
    return 0;
  }

  switch (msg) {
    case WM_CLIPBOARDUPDATE: {
      if (::OpenClipboard(hwnd)) {
        HANDLE h = ::GetClipboardData(CF_UNICODETEXT);
        if (h) {
          if (const auto* w = static_cast<const wchar_t*>(::GlobalLock(h))) {
            {
              std::lock_guard<std::mutex> lk(ctx->st->mu);
              if (ctx->st->clipboard) ctx->st->clipboard->Record(w, NowMs());
            }
            ::GlobalUnlock(h);
          }
        }
        ::CloseClipboard();
      }
      if (ctx->clipboard_window && ctx->clipboard_window->visible()) {
        std::vector<hkrime::win::ClipboardEntry> entries;
        {
          std::lock_guard<std::mutex> lk(ctx->st->mu);
          if (ctx->st->clipboard) entries = ctx->st->clipboard->Entries();
        }
        ctx->clipboard_window->SetClipboardEntries(std::move(entries));
      }
      return 0;
    }
    case hkrime::win::kWmOpenSettings:
      OpenSettingsDialog(ctx, -1);
      return 0;
    case kWmOpenOnboarding:
      OpenSettingsDialog(ctx, 4);
      return 0;
    case kWmOpenToolPanel:
      ShowToolWindow(ctx, static_cast<hkrime::win::PanelKind>(wp), lp != 0);
      return 0;
    case kWmScheduleCommitFallback:
      ::SetTimer(hwnd, kTimerCommitFallback, kCommitFallbackDelayMs, nullptr);
      return 0;
    case kWmSetTrayVisible:
      ctx->tray_wanted = (wp != 0);
      if (ctx->tray_wanted && !ctx->no_tray) {
        EnsureTrayIcon(ctx, hwnd);
      } else {
        RemoveTrayIcon(ctx, hwnd);
      }
      return 0;
    case kWmUpdateTrayMode:
      if (ctx->tray_wanted && !ctx->no_tray) {
        EnsureTrayIcon(ctx, hwnd);
      }
      return 0;
    case kWmTrayNotify: {
      std::wstring title, body;
      bool is_err = false;
      {
        std::lock_guard<std::mutex> lk(ctx->st->notify_mu);
        title = ctx->st->notify_title;
        body = ctx->st->notify_body;
        is_err = ctx->st->notify_is_error;
      }
      if (!ctx->tray_added) EnsureTrayIcon(ctx, hwnd);
      if (ctx->tray_added && !body.empty()) {
        NOTIFYICONDATAW info = ctx->nid;
        info.uFlags = NIF_INFO;
        info.dwInfoFlags = (is_err ? NIIF_ERROR : NIIF_INFO) | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
        ::wcsncpy_s(info.szInfoTitle, title.empty() ? L"HKRIME 客语输入法" : title.c_str(), _TRUNCATE);
        ::wcsncpy_s(info.szInfo, body.c_str(), _TRUNCATE);
        ::Shell_NotifyIconW(NIM_MODIFY, &info);
      }
      return 0;
    }
    case kWmScheduleIdleTrim: {
      ::KillTimer(hwnd, kTimerIdleTrim);
      const UINT delay = static_cast<UINT>(wp);
      if (delay > 0) {
        ::SetTimer(hwnd, kTimerIdleTrim, delay, nullptr);
      }
      return 0;
    }
    case WM_TIMER:
      if (wp == kTimerIdleTrim) {
        ::KillTimer(hwnd, kTimerIdleTrim);
        uint64_t next_delay = 0;
        {
          std::lock_guard<std::mutex> lk(ctx->st->mu);
          if (ctx->st->engine) {
            HkTrimResult tr{};
            hk_engine_trim_idle(ctx->st->engine, false, &tr);
            next_delay = tr.next_trim_delay_ms;
          }
        }
        if (next_delay > 0) {
          ::SetTimer(hwnd, kTimerIdleTrim,
                     static_cast<UINT>(std::min<uint64_t>(next_delay, 0x7FFFFFFFu)), nullptr);
        }
        return 0;
      }
      if (wp == kTimerTrayRetry) {
        EnsureTrayIcon(ctx, hwnd);
        return 0;
      }
      if (wp == kTimerCommitFallback) {
        ::KillTimer(hwnd, kTimerCommitFallback);
        const HWND fg = ::GetForegroundWindow();
        if (!IsNonInputShellWindow(fg)) {
          std::string leftover;
          {
            std::lock_guard<std::mutex> lk(ctx->st->mu);
            if (!ctx->st->pending_hw_commit.empty()) {
              leftover = std::move(ctx->st->pending_hw_commit);
              ctx->st->pending_hw_commit.clear();
            }
          }
          if (!leftover.empty()) {
            SendUnicodeFallback(Utf8ToWide(leftover));
          }
        }
        return 0;
      }
      return ::DefWindowProcW(hwnd, msg, wp, lp);
    case hkrime::win::kWmCandidateAction: {
      // Reserved for candidate-window tab click / wheel actions.
      return 0;
    }
    case hkrime::win::kWmTrayIcon: {
      if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
        OpenSettingsDialog(ctx);
      } else if (lp == WM_RBUTTONUP) {
        HWND prev_fg = ::GetForegroundWindow();
        if (!IsNonInputShellWindow(prev_fg)) {
          ctx->last_non_hkrime_fg = prev_fg;
        }
        HMENU menu = ::CreatePopupMenu();
        HMENU schema_menu = ::CreatePopupMenu();
        ctx->tray_schema_ids.clear();
        {
          std::lock_guard<std::mutex> lk(ctx->st->mu);
          const auto rows = GetMenuSchemaRows(ctx->st->engine, ctx->st->cfg);
          UINT idx = 0;
          UINT checked_id = 0;
          for (const auto& r : rows) {
            if (!r.enabled && !r.current) continue;
            ctx->tray_schema_ids.push_back(r.id);
            const UINT item_id = kMenuSchemaBase + idx;
            ::AppendMenuW(schema_menu, MF_STRING, item_id, r.name.c_str());
            if (r.current) checked_id = item_id;
            ++idx;
          }
          if (idx > 0 && checked_id != 0) {
            ::CheckMenuRadioItem(schema_menu, kMenuSchemaBase, kMenuSchemaBase + idx - 1,
                                 checked_id, MF_BYCOMMAND);
          }
        }
        bool is_ascii_now = false;
        {
          std::lock_guard<std::mutex> lk(ctx->st->mu);
          is_ascii_now = ctx->st->ascii_mode;
        }
        ::AppendMenuW(menu, MF_STRING, kMenuToggleAscii,
                      is_ascii_now ? L"当前：英文（切换为中文）\tShift"
                                   : L"当前：中文（切换为英文）\tShift");
        ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (!ctx->tray_schema_ids.empty()) {
          ::AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(schema_menu), L"切换方案");
          ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        } else {
          ::DestroyMenu(schema_menu);
        }
        ::AppendMenuW(menu, MF_STRING, kMenuHandwriting, L"手写输入\tCtrl+Shift+;");
        ::AppendMenuW(menu, MF_STRING, kMenuSymbols, L"符号与表情\tCtrl+Shift+,");
        ::AppendMenuW(menu, MF_STRING, kMenuClipboard, L"剪切板历史\tCtrl+Shift+.");
        ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        ::AppendMenuW(menu, MF_STRING, kMenuOpenSettings, L"HKRIME 设置…");
        ::AppendMenuW(menu, MF_STRING, kMenuOpenDir, L"打开配置目录");
        ::AppendMenuW(menu, MF_STRING, kMenuSync, L"同步词库");
        ::AppendMenuW(menu, MF_STRING, kMenuDeploy, L"重新部署词典");
        ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        {
          wchar_t exe_buf[MAX_PATH] = {};
          if (::GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
            const std::filesystem::path unins =
                std::filesystem::path(exe_buf).parent_path() / L"unins000.exe";
            std::error_code ec;
            if (std::filesystem::is_regular_file(unins, ec)) {
              ::AppendMenuW(menu, MF_STRING, kMenuUninstall, L"卸载 HKRIME…");
            }
          }
        }
        ::AppendMenuW(menu, MF_STRING, kMenuExit, L"退出 HKRIME 后台服务");
        POINT pt{};
        ::GetCursorPos(&pt);
        ::SetForegroundWindow(hwnd);
        ::TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        ::DestroyMenu(menu);
      }
      return 0;
    }
    case WM_COMMAND: {
      const UINT id = LOWORD(wp);
      if (id == kMenuToggleAscii) {
        {
          std::lock_guard<std::mutex> lk(ctx->st->mu);
          ctx->st->ascii_mode = !ctx->st->ascii_mode;
        }
        EnsureTrayIcon(ctx, hwnd);
        return 0;
      }
      if (id >= kMenuSchemaBase &&
          id < kMenuSchemaBase + static_cast<UINT>(ctx->tray_schema_ids.size())) {
        const std::string sid = ctx->tray_schema_ids[id - kMenuSchemaBase];
        {
          std::lock_guard<std::mutex> lk(ctx->st->mu);
          if (ctx->st->cfg.active_schema != sid) {
            ctx->st->cfg.active_schema = sid;
            SaveConfigLocked(*ctx->st);
            if (!ctx->st->sess || !hk_session_select_schema(ctx->st->sess, sid.c_str())) {
              RecreateSessionLocked(*ctx->st, sid);
            } else {
              ApplyRuntimeConfigLocked(*ctx->st);
              ctx->st->page = 0;
              ctx->st->cursor_in_page = 0;
            }
          }
        }
        NotifySettingsRefresh(*ctx->st);
        return 0;
      }
      if (id == kMenuHandwriting || id == kMenuSymbols || id == kMenuClipboard) {
        if (ctx->last_non_hkrime_fg && ::IsWindow(ctx->last_non_hkrime_fg) &&
            ::IsWindowVisible(ctx->last_non_hkrime_fg)) {
          ::SetForegroundWindow(ctx->last_non_hkrime_fg);
        }
        const auto kind = (id == kMenuHandwriting) ? hkrime::win::PanelKind::kHandwriting
                        : (id == kMenuSymbols)     ? hkrime::win::PanelKind::kSymbols
                                                   : hkrime::win::PanelKind::kClipboard;
        ShowToolWindow(ctx, kind, false);
        return 0;
      } else if (id == kMenuOpenSettings) {
        OpenSettingsDialog(ctx);
      } else if (id == kMenuOpenDir) {
        std::wstring dir = Utf8ToWide(ctx->st->user_dir);
        ::ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      } else if (id == kMenuSync) {
        ServerState* st_ptr = ctx->st;
        std::thread([st_ptr]() {
          std::lock_guard<std::mutex> lk(st_ptr->mu);
          st_ptr->cfg = hkrime::win::LoadAppConfig(st_ptr->user_dir, st_ptr->engine);
          if (!st_ptr->cfg.sync_dir.empty()) {
            PostTrayNotification(*st_ptr, L"HKRIME 词库同步", L"正在同步用户词库…");
            std::string dev = st_ptr->cfg.device_id;
            if (dev.empty()) {
              char comp[128] = {};
              DWORD sz = sizeof(comp);
              dev = ::GetComputerNameA(comp, &sz) ? (std::string("win-") + comp) : "win";
            }
            const bool ok = hk_engine_sync_dir(st_ptr->engine, st_ptr->cfg.sync_dir.c_str(), dev.c_str());
            PostTrayNotification(*st_ptr, L"HKRIME 词库同步",
                                 ok ? L"个人词库与同步目录已合并完成"
                                    : L"同步失败，请检查同步目录权限",
                                 !ok);
          } else {
            const bool ok = hk_engine_flush(st_ptr->engine);
            PostTrayNotification(*st_ptr, L"HKRIME 词库同步",
                                 ok ? L"已保存本地用户词库（尚未配置跨设备同步目录）"
                                    : L"保存本地用户词库失败",
                                 !ok);
          }
        }).detach();
      } else if (id == kMenuDeploy) {
        ServerState* st_ptr = ctx->st;
        std::thread([st_ptr]() {
          bool ok = false;
          PostTrayNotification(*st_ptr, L"HKRIME 部署", L"正在重新编译词典与方案…");
          {
            std::lock_guard<std::mutex> lk(st_ptr->mu);
            if (st_ptr->sess) {
              hk_session_destroy(st_ptr->sess);
              st_ptr->sess = nullptr;
            }
            ok = hk_engine_deploy(st_ptr->engine, true);
            st_ptr->cfg = hkrime::win::LoadAppConfig(st_ptr->user_dir, st_ptr->engine);
            RecreateSessionLocked(*st_ptr, st_ptr->cfg.active_schema);
          }
          NotifySettingsRefresh(*st_ptr);
          PostTrayNotification(*st_ptr, L"HKRIME 部署",
                               ok ? L"方案与词典部署完成" : L"部署失败，请检查方案或词典格式",
                               !ok);
        }).detach();
      } else if (id == kMenuUninstall) {
        wchar_t exe_buf[MAX_PATH] = {};
        if (::GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0) {
          const std::filesystem::path unins =
              std::filesystem::path(exe_buf).parent_path() / L"unins000.exe";
          std::error_code ec;
          if (std::filesystem::is_regular_file(unins, ec)) {
            ::ShellExecuteW(hwnd, L"runas", unins.c_str(), nullptr,
                            unins.parent_path().c_str(), SW_SHOWNORMAL);
          }
        }
      } else if (id == kMenuExit) {
        ::PostQuitMessage(0);
      }
      return 0;
    }
    default:
      return ::DefWindowProcW(hwnd, msg, wp, lp);
  }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR cmdline, int) {
  const std::wstring cmd_w = cmdline ? std::wstring(cmdline) : std::wstring();
  const bool want_settings = (cmd_w.find(L"--settings") != std::wstring::npos);
  const bool want_onboarding = (cmd_w.find(L"--onboarding") != std::wstring::npos);

  DWORD sid = 0;
  ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
  std::wstring mtx_name = L"Local\\HkrimeServer-s" + std::to_wstring(sid);
  {
    wchar_t env_mtx[256] = {};
    const DWORD mn = ::GetEnvironmentVariableW(L"HKRIME_WIN_MUTEX_NAME", env_mtx,
                                               static_cast<DWORD>(std::size(env_mtx)));
    if (mn > 0 && mn < std::size(env_mtx)) {
      mtx_name.assign(env_mtx, mn);
    }
  }
  const bool no_tray = EnvFlagEnabled(L"HKRIME_WIN_NO_TRAY");
  const bool no_onboarding = EnvFlagEnabled(L"HKRIME_WIN_NO_ONBOARDING");
  HANDLE mtx = ::CreateMutexW(nullptr, TRUE, mtx_name.c_str());
  if (!mtx || ::GetLastError() == ERROR_ALREADY_EXISTS) {
    if (want_onboarding || want_settings) {
      if (HWND existing = ::FindWindowW(kTrayWndClass, nullptr)) {
        ::PostMessageW(existing,
                       want_onboarding ? kWmOpenOnboarding : hkrime::win::kWmOpenSettings,
                       0, 0);
      }
    }
    if (mtx) ::CloseHandle(mtx);
    return 0;
  }

  ServerState st;
  st.hinst = hinst;
  st.wm_commit_ready = ::RegisterWindowMessageW(hkrime::win::kCommitReadyMessageName);
  st.wm_settings_refresh = ::RegisterWindowMessageW(hkrime::win::kSettingsRefreshMessageName);
  st.user_dir = ResolveUserDir();
  InitServerFileLogger(st.user_dir);

  // First-run bootstrap: if user data directory has no schemas yet, copy bundled data/ next to exe.
  bool first_run_needed = false;
  {
    std::error_code ec;
    const std::filesystem::path hakka_schema =
        std::filesystem::path(st.user_dir) / "schemas" / "hakka.toml";
    const std::filesystem::path onboarded_flag =
        std::filesystem::path(st.user_dir) / ".onboarded";
    if (!std::filesystem::is_regular_file(hakka_schema, ec)) {
      hkrime::win::InstallBundledDataToUserDir(st.user_dir);
      first_run_needed = true;
    } else if (!std::filesystem::is_regular_file(onboarded_flag, ec)) {
      const bool has_zh_klm = std::filesystem::is_regular_file(
          std::filesystem::path(st.user_dir) / "models" / "zh-hans.klm", ec);
      if (!has_zh_klm || !hkrime::win::IsTsfRegistered()) {
        first_run_needed = true;
      }
    }
  }

  st.engine = hk_engine_create(st.user_dir.c_str(), st.user_dir.c_str());
  if (!st.engine) {
    ::CloseHandle(mtx);
    return 1;
  }
  // Fast lazy startup aligned with hkrime-ibus & Android: open pre-compiled dictionaries
  // on demand for the active schema (~30ms) instead of eagerly loading all 9 schemas +
  // KenLM models before the Named Pipe comes online. Fall back to full deploy on first run.
  st.cfg = hkrime::win::LoadAppConfig(st.user_dir, nullptr);
  if (!hk_engine_open_prepared(st.engine, st.cfg.active_schema.c_str())) {
    hk_engine_deploy(st.engine, false);
  }
  st.cfg = hkrime::win::LoadAppConfig(st.user_dir, st.engine);
  st.sess = hk_session_create(st.engine, st.cfg.active_schema.c_str());
  if (!st.sess) st.sess = hk_session_create(st.engine, nullptr);
  hkrime::win::ApplyConfigToSession(st.sess, st.cfg, st.cfg.active_schema, st.private_mode);
  st.symbol_cats = hkrime::win::LoadSymbolCategories(st.user_dir);
  st.clipboard = std::make_unique<hkrime::win::ClipboardStore>(
      (std::filesystem::path(st.user_dir) / "clipboard_history.tsv").string());
  st.clipboard->Load();

  hkrime::win::CandidateWindow cand_win;
  cand_win.Create(hinst);
  st.ui_hwnd = cand_win.hwnd();

  hkrime::win::HandwritingWindow hw_win;
  hw_win.Create(hinst);
  {
    hkrime::win::HandwritingCallbacks cb;
    cb.recognize = [&st](const std::vector<std::vector<hkrime::win::HandwritingPoint>>& strokes,
                         int seq) { StartHandwritingRecognition(st, strokes, seq); };
    cb.commit = [&st](const std::wstring& text) { QueuePendingCommit(st, text); };
    cb.closed = []() {};
    hw_win.SetCallbacks(std::move(cb));
  }
  st.hw_win = &hw_win;

  hkrime::win::ToolPanelWindow symbols_win(hkrime::win::ToolPanelMode::kSymbols);
  symbols_win.Create(hinst, L"符号与表情");
  {
    hkrime::win::ToolPanelCallbacks cb;
    cb.commit = [&st](const std::wstring& text) { QueuePendingCommit(st, text); };
    cb.closed = []() {};
    symbols_win.SetCallbacks(std::move(cb));
  }

  hkrime::win::ToolPanelWindow clipboard_win(hkrime::win::ToolPanelMode::kClipboard);
  clipboard_win.Create(hinst, L"剪切板历史");
  {
    hkrime::win::ToolPanelCallbacks cb;
    cb.commit = [&st](const std::wstring& text) { QueuePendingCommit(st, text); };
    cb.clipboard_entries = [&st]() {
      std::lock_guard<std::mutex> lk(st.mu);
      if (!st.clipboard) return std::vector<hkrime::win::ClipboardEntry>{};
      return st.clipboard->Entries();
    };
    cb.clipboard_toggle_pin = [&st](int64_t id) {
      std::lock_guard<std::mutex> lk(st.mu);
      if (st.clipboard) st.clipboard->TogglePin(id);
    };
    cb.clipboard_remove = [&st](int64_t id) {
      std::lock_guard<std::mutex> lk(st.mu);
      if (st.clipboard) st.clipboard->Delete(id);
    };
    cb.closed = []() {};
    clipboard_win.SetCallbacks(std::move(cb));
  }

  HostContext host_ctx;
  host_ctx.hinst = hinst;
  host_ctx.st = &st;
  host_ctx.handwriting = &hw_win;
  host_ctx.symbols_window = &symbols_win;
  host_ctx.clipboard_window = &clipboard_win;
  host_ctx.no_tray = no_tray;
  host_ctx.tray_wanted = !no_tray;
  host_ctx.wm_taskbar_created = ::RegisterWindowMessageW(L"TaskbarCreated");

  WNDCLASSEXW hwc{};
  hwc.cbSize = sizeof(hwc);
  hwc.lpfnWndProc = &HostWndProc;
  hwc.hInstance = hinst;
  hwc.lpszClassName = kTrayWndClass;
  ::RegisterClassExW(&hwc);

  HWND host_hwnd = ::CreateWindowExW(
      0, kTrayWndClass, L"HKRIME Host", 0, 0, 0, 0, 0, nullptr, nullptr, hinst, &host_ctx);
  st.host_hwnd = host_hwnd;

  if (host_hwnd) {
    if (!no_tray) {
      ::AddClipboardFormatListener(host_hwnd);
      if (host_ctx.wm_taskbar_created != 0) {
        ::ChangeWindowMessageFilterEx(host_hwnd, host_ctx.wm_taskbar_created, MSGFLT_ALLOW, nullptr);
      }
      EnsureTrayIcon(&host_ctx, host_hwnd);
    }
    if (!no_onboarding && (want_onboarding || (!want_settings && first_run_needed))) {
      std::error_code ec;
      const std::filesystem::path onboarded_flag =
          std::filesystem::path(st.user_dir) / ".onboarded";
      if (!std::filesystem::is_regular_file(onboarded_flag, ec)) {
        FILE* fp = ::_wfopen(onboarded_flag.c_str(), L"wb");
        if (fp) { ::fputs("1\n", fp); ::fclose(fp); }
      }
      ::PostMessageW(host_hwnd, kWmOpenOnboarding, 0, 0);
    } else if (want_settings) {
      ::PostMessageW(host_hwnd, hkrime::win::kWmOpenSettings, 0, 0);
    }
  }

  std::thread pipe_thread(PipeServerThread, &st);
  pipe_thread.detach();

  MSG msg{};
  while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
    if (msg.message == hkrime::win::kWmUpdateCandidateUi) {
      hkrime::win::CandidateUiState snapshot;
      {
        std::lock_guard<std::mutex> lk(st.ui_mu);
        snapshot = st.pending_ui;
      }
      cand_win.ApplyState(snapshot);
      continue;
    }
    ::TranslateMessage(&msg);
    ::DispatchMessageW(&msg);
  }

  if (host_ctx.tray_added) ::Shell_NotifyIconW(NIM_DELETE, &host_ctx.nid);
  if (host_ctx.icon_zh) ::DestroyIcon(host_ctx.icon_zh);
  if (host_ctx.icon_en) ::DestroyIcon(host_ctx.icon_en);
  while (st.hw_workers.load() > 0) ::Sleep(10);
  if (st.hw) {
    hk_hw_close(st.hw);
    st.hw = nullptr;
  }
  hw_win.Destroy();
  symbols_win.Destroy();
  clipboard_win.Destroy();
  if (host_hwnd) {
    ::RemoveClipboardFormatListener(host_hwnd);
    ::DestroyWindow(host_hwnd);
  }
  cand_win.Destroy();
  if (st.sess) hk_session_destroy(st.sess);
  hk_engine_flush(st.engine);
  hk_engine_destroy(st.engine);
  ::CloseHandle(mtx);
  return 0;
}
