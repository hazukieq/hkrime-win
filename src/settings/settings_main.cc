#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <WebView2.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/config.h"
#include "common/ipc_protocol.h"
#include "common/model_downloader.h"
#include "common/schema_meta.h"

namespace {

constexpr int kIdrSettingsHtml = 101;
constexpr UINT kWmPostJson = WM_APP + 50;
constexpr UINT kWmWorkerDone = WM_APP + 51;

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

std::string ResolveUserDir() {
  return hkrime::win::ResolveUserDataDir();
}

std::wstring ResolveWebViewDataDir() {
  wchar_t* local = nullptr;
  std::wstring base;
  if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) && local) {
    base = local;
    ::CoTaskMemFree(local);
  } else {
    wchar_t buf[MAX_PATH] = {};
    ::GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    base = buf;
  }
  const std::filesystem::path dir = std::filesystem::path(base) / L"hkrime" / L"WebView2";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  return dir.wstring();
}

std::string HexColor(uint32_t rgb) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "#%06x", rgb & 0xFFFFFFu);
  return buf;
}

std::string JsonEsc(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char u[8];
          std::snprintf(u, sizeof(u), "\\u%04x", c);
          out += u;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  return out;
}

std::string JsonStr(const std::string& s) { return "\"" + JsonEsc(s) + "\""; }
std::string JsonStrW(const std::wstring& w) { return JsonStr(WideToUtf8(w)); }

std::wstring FormatSize(uintmax_t bytes) {
  wchar_t buf[64];
  if (bytes >= 1024ull * 1024ull) {
    ::swprintf_s(buf, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024ull) {
    ::swprintf_s(buf, L"%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    ::swprintf_s(buf, L"%llu B", static_cast<unsigned long long>(bytes));
  }
  return buf;
}

// Minimal JSON DOM for parsing WebView2 postMessage payloads.
struct JVal {
  enum Kind { kNull, kBool, kNum, kStr, kArr, kObj } kind = kNull;
  bool b = false;
  double num = 0.0;
  std::string str;
  std::vector<JVal> arr;
  std::vector<std::pair<std::string, JVal>> obj;

  const JVal* Find(const char* k) const {
    if (kind != kObj) return nullptr;
    for (const auto& kv : obj) {
      if (kv.first == k) return &kv.second;
    }
    return nullptr;
  }
};

class JParser {
 public:
  explicit JParser(const std::string& s) : s_(s) {}
  bool Parse(JVal* out) {
    Skip();
    return Val(out);
  }

 private:
  void Skip() {
    while (i_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[i_]))) ++i_;
  }
  bool Str(std::string* out) {
    if (i_ >= s_.size() || s_[i_] != '"') return false;
    ++i_;
    out->clear();
    while (i_ < s_.size()) {
      char c = s_[i_++];
      if (c == '"') return true;
      if (c == '\\' && i_ < s_.size()) {
        char e = s_[i_++];
        switch (e) {
          case '"': out->push_back('"'); break;
          case '\\': out->push_back('\\'); break;
          case '/': out->push_back('/'); break;
          case 'n': out->push_back('\n'); break;
          case 'r': out->push_back('\r'); break;
          case 't': out->push_back('\t'); break;
          case 'u': {
            if (i_ + 4 <= s_.size()) {
              unsigned int cp = 0;
              for (int k = 0; k < 4; ++k) {
                char h = s_[i_++];
                cp <<= 4;
                if (h >= '0' && h <= '9') cp |= (h - '0');
                else if (h >= 'a' && h <= 'f') cp |= (h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp |= (h - 'A' + 10);
              }
              if (cp < 0x80) {
                out->push_back(static_cast<char>(cp));
              } else if (cp < 0x800) {
                out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
                out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
              } else {
                out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
                out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
              }
            }
            break;
          }
          default: out->push_back(e); break;
        }
      } else {
        out->push_back(c);
      }
    }
    return false;
  }
  bool Val(JVal* out) {
    Skip();
    if (i_ >= s_.size()) return false;
    char c = s_[i_];
    if (c == '{') {
      ++i_;
      out->kind = JVal::kObj;
      Skip();
      if (i_ < s_.size() && s_[i_] == '}') { ++i_; return true; }
      for (;;) {
        Skip();
        std::string k;
        if (!Str(&k)) return false;
        Skip();
        if (i_ >= s_.size() || s_[i_] != ':') return false;
        ++i_;
        JVal v;
        if (!Val(&v)) return false;
        out->obj.emplace_back(std::move(k), std::move(v));
        Skip();
        if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
        if (i_ < s_.size() && s_[i_] == '}') { ++i_; return true; }
        return false;
      }
    }
    if (c == '[') {
      ++i_;
      out->kind = JVal::kArr;
      Skip();
      if (i_ < s_.size() && s_[i_] == ']') { ++i_; return true; }
      for (;;) {
        JVal v;
        if (!Val(&v)) return false;
        out->arr.push_back(std::move(v));
        Skip();
        if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
        if (i_ < s_.size() && s_[i_] == ']') { ++i_; return true; }
        return false;
      }
    }
    if (c == '"') {
      out->kind = JVal::kStr;
      return Str(&out->str);
    }
    if (s_.compare(i_, 4, "true") == 0) { i_ += 4; out->kind = JVal::kBool; out->b = true; return true; }
    if (s_.compare(i_, 5, "false") == 0) { i_ += 5; out->kind = JVal::kBool; out->b = false; return true; }
    if (s_.compare(i_, 4, "null") == 0) { i_ += 4; out->kind = JVal::kNull; return true; }
    if (c == '-' || (c >= '0' && c <= '9')) {
      size_t start = i_;
      if (s_[i_] == '-') ++i_;
      while (i_ < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[i_])) ||
                                s_[i_] == '.' || s_[i_] == 'e' || s_[i_] == 'E' ||
                                s_[i_] == '+' || s_[i_] == '-')) {
        ++i_;
      }
      out->kind = JVal::kNum;
      out->num = std::strtod(s_.substr(start, i_ - start).c_str(), nullptr);
      return true;
    }
    return false;
  }
  const std::string& s_;
  size_t i_ = 0;
};

bool SendServerIpc(hkrime::win::OpCode op, uint32_t a0 = 0) {
  DWORD sid = 0;
  ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
  const std::wstring name = std::wstring(hkrime::win::kPipeNamePrefix) + std::to_wstring(sid);
  HANDLE pipe = ::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, 0, nullptr);
  if (pipe == INVALID_HANDLE_VALUE) return false;
  hkrime::win::RequestHeader req{};
  req.opcode = static_cast<uint16_t>(op);
  req.client_id = static_cast<uint64_t>(::GetCurrentProcessId());
  req.arg0 = a0;
  DWORD written = 0;
  bool ok = ::WriteFile(pipe, &req, sizeof(req), &written, nullptr) && written == sizeof(req);
  if (ok) {
    hkrime::win::ResponseHeader resp{};
    DWORD got = 0;
    ok = ::ReadFile(pipe, &resp, sizeof(resp), &got, nullptr) && got == sizeof(resp);
  }
  ::CloseHandle(pipe);
  return ok;
}

int ComputeDesktopSupport(const hkrime::win::SchemaMeta& meta) {
  if (meta.layouts.empty()) return 2;
  std::wstring lower = meta.layouts;
  for (auto& ch : lower) ch = static_cast<wchar_t>(::towlower(ch));
  if (lower.find(L"qwerty") != std::wstring::npos ||
      lower.find(L"physic") != std::wstring::npos) {
    return 2;
  }
  if (lower.find(L"26") != std::wstring::npos) return 2;
  return 0;
}

std::string BuildStateJson(const std::string& user_dir, int target_page) {
  hkrime::win::ReloadUserThemes(user_dir);
  const auto cfg = hkrime::win::LoadAppConfig(user_dir, nullptr);
  const bool sys_dark = hkrime::win::IsWindowsDarkMode();
  const auto pal = hkrime::win::ResolveThemePalette(cfg.color_scheme, cfg.color_mode);

  // Enumerate schemas directly from schemas/*.toml in stable alphabetical order.
  struct SchemaItem {
    hkrime::win::SchemaMeta meta;
    int support = 2;
    bool enabled = false;
    bool active = false;
  };
  std::vector<SchemaItem> schemas;
  std::error_code ec;
  const std::filesystem::path schemas_dir = std::filesystem::path(user_dir) / "schemas";
  if (std::filesystem::is_directory(schemas_dir, ec)) {
    for (const auto& entry : std::filesystem::directory_iterator(schemas_dir, ec)) {
      if (!entry.is_regular_file(ec)) continue;
      if (entry.path().extension() != ".toml") continue;
      SchemaItem it;
      it.meta = hkrime::win::LoadSchemaMeta(entry.path().string());
      if (it.meta.id.empty()) it.meta.id = entry.path().stem().string();
      if (it.meta.name.empty()) it.meta.name = Utf8ToWide(it.meta.id);
      it.support = ComputeDesktopSupport(it.meta);
      it.enabled = std::find(cfg.enabled_schemas.begin(), cfg.enabled_schemas.end(), it.meta.id) !=
                   cfg.enabled_schemas.end();
      it.active = (cfg.active_schema == it.meta.id);
      schemas.push_back(std::move(it));
    }
  }
  std::sort(schemas.begin(), schemas.end(), [](const SchemaItem& a, const SchemaItem& b) {
    if ((a.support == 0) != (b.support == 0)) return (a.support != 0) > (b.support != 0);
    return a.meta.id < b.meta.id;
  });

  // Enumerate models (for both count and 常规页「本地资源」popover).
  struct ModelItem {
    std::string id;
    std::wstring title;
    std::wstring size;
  };
  std::vector<ModelItem> models_list;
  const std::filesystem::path models_dir = std::filesystem::path(user_dir) / "models";
  if (std::filesystem::is_directory(models_dir, ec)) {
    std::vector<std::filesystem::path> mpaths;
    for (const auto& entry : std::filesystem::directory_iterator(models_dir, ec)) {
      if (!entry.is_regular_file(ec)) continue;
      const auto fname = entry.path().filename().string();
      if (fname.size() >= 5 && fname.compare(fname.size() - 5, 5, ".part") == 0) continue;
      const auto sz = std::filesystem::file_size(entry.path(), ec);
      if (ec || sz == 0) continue;
      mpaths.push_back(entry.path());
    }
    std::sort(mpaths.begin(), mpaths.end());
    for (const auto& mp : mpaths) {
      const std::string fname = mp.filename().string();
      std::wstring title = Utf8ToWide(fname);
      if (fname == "zh-hans.klm") title = L"通用汉语文法模型";
      else if (fname == "zh-hans_tlm.bin") title = L"通用汉语神经模型";
      else if (fname == "zh-hans_predict.bin") title = L"长句联想模型";
      else if (fname == "hkhw.bin") title = L"手写识别模型";
      const auto sz = std::filesystem::file_size(mp, ec);
      models_list.push_back({fname, std::move(title), FormatSize(sz)});
    }
  }
  const int model_count = static_cast<int>(models_list.size());

  const bool schemas_ok =
      std::filesystem::is_regular_file(schemas_dir / "hakka.toml", ec) &&
      std::filesystem::is_regular_file(schemas_dir / "rime_ice.toml", ec);
  const bool tsf_ok = hkrime::win::IsTsfRegistered();

  std::ostringstream os;
  os << "{\"type\":\"state\",\"page\":" << target_page << ",\"state\":{";
  os << "\"sys_dark\":" << (sys_dark ? "true" : "false") << ",";
  os << "\"user_dir\":" << JsonStr(user_dir) << ",";
  os << "\"is_custom_user_dir\":"
     << (user_dir != hkrime::win::DefaultUserDataDir() ? "true" : "false") << ",";
  os << "\"model_count\":" << model_count << ",";
  os << "\"models_list\":[";
  for (size_t i = 0; i < models_list.size(); ++i) {
    if (i) os << ",";
    os << "{\"id\":" << JsonStr(models_list[i].id)
       << ",\"title\":" << JsonStrW(models_list[i].title)
       << ",\"size\":" << JsonStrW(models_list[i].size) << "}";
  }
  os << "],";

  // Config
  os << "\"config\":{";
  os << "\"traditional\":" << (cfg.traditional ? "true" : "false") << ",";
  os << "\"emoji\":" << (cfg.emoji ? "true" : "false") << ",";
  os << "\"kaomoji\":" << (cfg.kaomoji ? "true" : "false") << ",";
  os << "\"custom_phrase\":" << (cfg.custom_phrase ? "true" : "false") << ",";
  os << "\"english_mix\":" << (cfg.english_mix ? "true" : "false") << ",";
  os << "\"predict_mode\":" << JsonStr(cfg.predict_mode) << ",";
  os << "\"auto_space\":" << (cfg.auto_space ? "true" : "false") << ",";
  os << "\"show_tone\":" << (cfg.show_tone ? "true" : "false") << ",";
  os << "\"tone_display_mode\":" << JsonStr(cfg.tone_display_mode) << ",";
  os << "\"tone_trigger\":" << JsonStr(cfg.tone_trigger) << ",";
  os << "\"quick_menu\":" << (cfg.quick_menu ? "true" : "false") << ",";
  os << "\"grammar\":" << (cfg.grammar ? "true" : "false") << ",";
  os << "\"neural_lm\":" << (cfg.neural_lm ? "true" : "false") << ",";
  os << "\"fuzzy_mn\":" << (cfg.fuzzy_mn ? "true" : "false") << ",";
  os << "\"fuzzy_pt\":" << (cfg.fuzzy_pt ? "true" : "false") << ",";
  os << "\"fuzzy_nng\":" << (cfg.fuzzy_nng ? "true" : "false") << ",";
  os << "\"typo_corrections\":" << (cfg.typo_corrections ? "true" : "false") << ",";
  os << "\"custom_fuzzy_rules\":" << JsonStr(cfg.custom_fuzzy_rules) << ",";
  os << "\"sync_dir\":" << JsonStr(cfg.sync_dir) << ",";
  os << "\"device_id\":" << JsonStr(cfg.device_id) << ",";
  os << "\"color_scheme\":" << JsonStr(cfg.color_scheme) << ",";
  os << "\"color_mode\":" << JsonStr(cfg.color_mode) << ",";
  os << "\"horizontal\":" << (cfg.horizontal ? "true" : "false") << ",";
  os << "\"page_size\":" << cfg.page_size << ",";
  os << "\"inline_preedit\":" << (cfg.inline_preedit ? "true" : "false") << ",";
  os << "\"preedit_style\":" << JsonStr(cfg.preedit_style) << ",";
  os << "\"comment_mode\":" << JsonStr(cfg.comment_mode) << ",";
  os << "\"active_schema\":" << JsonStr(cfg.active_schema) << ",";
  os << "\"enabled_schemas\":[";
  for (size_t i = 0; i < cfg.enabled_schemas.size(); ++i) {
    if (i) os << ",";
    os << JsonStr(cfg.enabled_schemas[i]);
  }
  os << "],\"schemas\":{";
  bool first_ov = true;
  for (const auto& [sid, sp] : cfg.schemas) {
    if (!first_ov) os << ",";
    first_ov = false;
    os << JsonStr(sid) << ":{";
    bool first_k = true;
    auto kv_bool = [&](const char* k, const std::optional<bool>& v) {
      if (!v.has_value()) return;
      if (!first_k) os << ",";
      first_k = false;
      os << "\"" << k << "\":" << (*v ? "true" : "false");
    };
    kv_bool("grammar", sp.grammar);
    kv_bool("auto_select", sp.auto_select);
    kv_bool("completion", sp.completion);
    kv_bool("auto_space", sp.auto_space);
    kv_bool("fuzzy_mn", sp.fuzzy_mn);
    kv_bool("fuzzy_pt", sp.fuzzy_pt);
    kv_bool("fuzzy_nng", sp.fuzzy_nng);
    kv_bool("typo_corrections", sp.typo_corrections);
    if (sp.custom_fuzzy_rules.has_value()) {
      if (!first_k) os << ",";
      first_k = false;
      os << "\"custom_fuzzy_rules\":" << JsonStr(*sp.custom_fuzzy_rules);
    }
    if (sp.max_code_length.has_value()) {
      if (!first_k) os << ",";
      first_k = false;
      os << "\"max_code_length\":" << *sp.max_code_length;
    }
    if (sp.tone_display_mode.has_value()) {
      if (!first_k) os << ",";
      first_k = false;
      os << "\"tone_display_mode\":" << JsonStr(*sp.tone_display_mode);
    }
    if (sp.tone_trigger.has_value()) {
      if (!first_k) os << ",";
      first_k = false;
      os << "\"tone_trigger\":" << JsonStr(*sp.tone_trigger);
    }
    if (sp.gloss_mode.has_value()) {
      if (!first_k) os << ",";
      first_k = false;
      os << "\"gloss_mode\":" << JsonStr(*sp.gloss_mode);
    }
    os << "}";
  }
  os << "}},";

  // Active palette
  os << "\"palette\":{";
  os << "\"bg\":" << JsonStr(HexColor(pal.bg)) << ",";
  os << "\"border\":" << JsonStr(HexColor(pal.border)) << ",";
  os << "\"text\":" << JsonStr(HexColor(pal.text)) << ",";
  os << "\"preedit\":" << JsonStr(HexColor(pal.preedit)) << ",";
  os << "\"accent\":" << JsonStr(HexColor(pal.accent)) << ",";
  os << "\"selected_bg\":" << JsonStr(HexColor(pal.selected_bg)) << ",";
  os << "\"selected_text\":" << JsonStr(HexColor(pal.selected_text));
  os << "},";

  // Schemas
  os << "\"schemas\":[";
  for (size_t i = 0; i < schemas.size(); ++i) {
    if (i) os << ",";
    const auto& s = schemas[i];
    const char* kind_str = "unknown";
    if (s.meta.kind == hkrime::win::SchemaKind::kPhonetic) kind_str = "phonetic";
    else if (s.meta.kind == hkrime::win::SchemaKind::kDoublePinyin) kind_str = "double_pinyin";
    else if (s.meta.kind == hkrime::win::SchemaKind::kTable) kind_str = "table";
    auto write_wvec = [&](const char* key, const std::vector<std::wstring>& vec) {
      os << "\"" << key << "\":[";
      for (size_t j = 0; j < vec.size(); ++j) {
        if (j) os << ",";
        os << JsonStrW(vec[j]);
      }
      os << "],";
    };
    os << "{";
    os << "\"id\":" << JsonStr(s.meta.id) << ",";
    os << "\"name\":" << JsonStrW(s.meta.name) << ",";
    os << "\"version\":" << JsonStrW(s.meta.version) << ",";
    os << "\"author\":" << JsonStrW(s.meta.author) << ",";
    os << "\"description\":" << JsonStrW(s.meta.description) << ",";
    os << "\"kind\":" << JsonStr(kind_str) << ",";
    os << "\"kind_label\":" << JsonStrW(s.meta.kind_label) << ",";
    os << "\"layouts\":" << JsonStrW(s.meta.layouts) << ",";
    os << "\"dictionary\":" << JsonStrW(s.meta.dictionary) << ",";
    os << "\"script\":" << JsonStrW(s.meta.script) << ",";
    os << "\"support_note\":" << JsonStrW(s.meta.support_note) << ",";
    os << "\"has_table\":" << (s.meta.has_table ? "true" : "false") << ",";
    os << "\"has_tones\":" << (s.meta.has_tones ? "true" : "false") << ",";
    os << "\"has_gloss\":" << (s.meta.has_gloss ? "true" : "false") << ",";
    os << "\"has_phonology\":" << (s.meta.has_phonology ? "true" : "false") << ",";
    os << "\"has_transliteration\":" << (s.meta.has_transliteration ? "true" : "false") << ",";
    os << "\"has_grammar_model\":" << (s.meta.has_grammar_model ? "true" : "false") << ",";
    os << "\"table_auto_select\":" << (s.meta.table_auto_select ? "true" : "false") << ",";
    os << "\"table_completion\":" << (s.meta.table_completion ? "true" : "false") << ",";
    os << "\"table_auto_space\":" << (s.meta.table_auto_space ? "true" : "false") << ",";
    os << "\"table_max_code_length\":" << s.meta.table_max_code_length << ",";
    write_wvec("table_guide_tokens", s.meta.table_guide_tokens);
    write_wvec("double_pinyin_initials", s.meta.double_pinyin_initials);
    write_wvec("phonology_multigraph_initials", s.meta.phonology_multigraph_initials);
    write_wvec("phonology_codas", s.meta.phonology_codas);
    write_wvec("phonology_suffix_only", s.meta.phonology_suffix_only);
    os << "\"support_level\":" << s.support << ",";
    os << "\"enabled\":" << (s.enabled ? "true" : "false") << ",";
    os << "\"active\":" << (s.active ? "true" : "false");
    os << "}";
  }
  os << "],";

  // Themes
  const auto themes = hkrime::win::GetAllThemeOptions();
  os << "\"themes\":[";
  for (size_t i = 0; i < themes.size(); ++i) {
    if (i) os << ",";
    const auto tp = hkrime::win::ResolveThemePalette(themes[i].id, cfg.color_mode);
    os << "{";
    os << "\"id\":" << JsonStr(themes[i].id) << ",";
    os << "\"name\":" << JsonStrW(themes[i].name) << ",";
    os << "\"bg\":" << JsonStr(HexColor(tp.bg)) << ",";
    os << "\"border\":" << JsonStr(HexColor(tp.border)) << ",";
    os << "\"text\":" << JsonStr(HexColor(tp.text)) << ",";
    os << "\"accent\":" << JsonStr(HexColor(tp.accent));
    os << "}";
  }
  os << "],";

  // Onboarding
  os << "\"onboarding\":{\"schemas_ok\":" << (schemas_ok ? "true" : "false")
     << ",\"tsf_ok\":" << (tsf_ok ? "true" : "false") << ",\"models\":[";
  const int public_model_count = static_cast<int>(std::size(hkrime::win::kPublicModels));
  for (int i = 0; i < public_model_count; ++i) {
    if (i) os << ",";
    const auto& spec = hkrime::win::kPublicModels[i];
    const auto mp = spec.installed_marker
                        ? (std::filesystem::path(user_dir) / spec.installed_marker)
                        : (models_dir / spec.filename);
    const bool inst = std::filesystem::is_regular_file(mp, ec);
    const std::wstring sz_str = inst ? FormatSize(std::filesystem::file_size(mp, ec)) : L"";
    os << "{";
    os << "\"title\":" << JsonStrW(spec.title) << ",";
    os << "\"size_label\":" << JsonStrW(spec.size_label) << ",";
    os << "\"installed\":" << (inst ? "true" : "false") << ",";
    os << "\"installed_size\":" << JsonStrW(sz_str);
    os << "}";
  }
  os << "]}}}";
  return os.str();
}

void ApplyConfigFromJson(const std::string& user_dir, const JVal& jc) {
  auto cfg = hkrime::win::LoadAppConfig(user_dir, nullptr);
  auto rd_bool = [&](const char* k, bool* dst) {
    if (const auto* v = jc.Find(k); v && v->kind == JVal::kBool) *dst = v->b;
  };
  auto rd_str = [&](const char* k, std::string* dst) {
    if (const auto* v = jc.Find(k); v && v->kind == JVal::kStr) *dst = v->str;
  };
  rd_bool("traditional", &cfg.traditional);
  rd_bool("emoji", &cfg.emoji);
  rd_bool("kaomoji", &cfg.kaomoji);
  rd_bool("custom_phrase", &cfg.custom_phrase);
  rd_bool("english_mix", &cfg.english_mix);
  if (const auto* pm = jc.Find("predict_mode"); pm && pm->kind == JVal::kStr &&
      (pm->str == "off" || pm->str == "tab" || pm->str == "auto")) {
    cfg.predict_mode = pm->str;
  }
  rd_bool("auto_space", &cfg.auto_space);
  rd_bool("show_tone", &cfg.show_tone);
  rd_str("tone_display_mode", &cfg.tone_display_mode);
  rd_str("tone_trigger", &cfg.tone_trigger);
  rd_bool("quick_menu", &cfg.quick_menu);
  rd_bool("grammar", &cfg.grammar);
  rd_bool("neural_lm", &cfg.neural_lm);
  rd_bool("fuzzy_mn", &cfg.fuzzy_mn);
  rd_bool("fuzzy_pt", &cfg.fuzzy_pt);
  rd_bool("fuzzy_nng", &cfg.fuzzy_nng);
  rd_bool("typo_corrections", &cfg.typo_corrections);
  rd_str("custom_fuzzy_rules", &cfg.custom_fuzzy_rules);
  if (const auto* sv = jc.Find("sync_dir"); sv && sv->kind == JVal::kStr) {
    cfg.sync_dir = sv->str;
  }
  if (const auto* dv = jc.Find("device_id"); dv && dv->kind == JVal::kStr) {
    cfg.device_id = dv->str;
  }
  rd_bool("horizontal", &cfg.horizontal);
  rd_bool("inline_preedit", &cfg.inline_preedit);
  rd_str("color_scheme", &cfg.color_scheme);
  rd_str("color_mode", &cfg.color_mode);
  rd_str("preedit_style", &cfg.preedit_style);
  rd_str("comment_mode", &cfg.comment_mode);
  rd_str("active_schema", &cfg.active_schema);
  if (const auto* ps = jc.Find("page_size"); ps && ps->kind == JVal::kNum) {
    cfg.page_size = std::clamp(static_cast<int>(ps->num), 3, 9);
  }
  if (const auto* arr = jc.Find("enabled_schemas"); arr && arr->kind == JVal::kArr) {
    cfg.enabled_schemas.clear();
    for (const auto& el : arr->arr) {
      if (el.kind == JVal::kStr && !el.str.empty()) cfg.enabled_schemas.push_back(el.str);
    }
  }
  if (const auto* ovs = jc.Find("schemas"); ovs && ovs->kind == JVal::kObj) {
    cfg.schemas.clear();
    for (const auto& [sid, obj] : ovs->obj) {
      if (obj.kind != JVal::kObj) continue;
      hkrime::win::SchemaPrefs sp;
      if (const auto* v = obj.Find("grammar"); v && v->kind == JVal::kBool) sp.grammar = v->b;
      if (const auto* v = obj.Find("auto_select"); v && v->kind == JVal::kBool) sp.auto_select = v->b;
      if (const auto* v = obj.Find("completion"); v && v->kind == JVal::kBool) sp.completion = v->b;
      if (const auto* v = obj.Find("auto_space"); v && v->kind == JVal::kBool) sp.auto_space = v->b;
      if (const auto* v = obj.Find("fuzzy_mn"); v && v->kind == JVal::kBool) sp.fuzzy_mn = v->b;
      if (const auto* v = obj.Find("fuzzy_pt"); v && v->kind == JVal::kBool) sp.fuzzy_pt = v->b;
      if (const auto* v = obj.Find("fuzzy_nng"); v && v->kind == JVal::kBool) sp.fuzzy_nng = v->b;
      if (const auto* v = obj.Find("typo_corrections"); v && v->kind == JVal::kBool) sp.typo_corrections = v->b;
      if (const auto* v = obj.Find("custom_fuzzy_rules"); v && v->kind == JVal::kStr) {
        sp.custom_fuzzy_rules = v->str;
      }
      if (const auto* v = obj.Find("max_code_length"); v && v->kind == JVal::kNum) {
        sp.max_code_length = static_cast<int>(v->num);
      }
      if (const auto* v = obj.Find("tone_display_mode"); v && v->kind == JVal::kStr) {
        sp.tone_display_mode = v->str;
      }
      if (const auto* v = obj.Find("tone_trigger"); v && v->kind == JVal::kStr) {
        sp.tone_trigger = v->str;
      }
      if (const auto* v = obj.Find("gloss_mode"); v && v->kind == JVal::kStr) {
        sp.gloss_mode = v->str;
      }
      cfg.schemas[sid] = sp;
    }
  }
  if (!cfg.enabled_schemas.empty() &&
      std::find(cfg.enabled_schemas.begin(), cfg.enabled_schemas.end(), cfg.active_schema) ==
          cfg.enabled_schemas.end()) {
    cfg.active_schema = cfg.enabled_schemas.front();
  }
  hkrime::win::SaveAppConfig(user_dir, cfg);
  if (!cfg.active_schema.empty()) hkrime::win::SaveActiveSchema(user_dir, cfg.active_schema);
  SendServerIpc(hkrime::win::OpCode::kReloadConfig);
}

std::wstring LoadEmbeddedHtml(HINSTANCE hinst) {
  HRSRC res = ::FindResourceW(hinst, MAKEINTRESOURCEW(kIdrSettingsHtml), RT_RCDATA);
  if (!res) return L"<h1>Missing settings_ui.html resource</h1>";
  HGLOBAL hmem = ::LoadResource(hinst, res);
  if (!hmem) return {};
  const DWORD sz = ::SizeofResource(hinst, res);
  const char* data = static_cast<const char*>(::LockResource(hmem));
  if (!data || sz == 0) return {};
  return Utf8ToWide(std::string(data, sz));
}

// Minimal COM callback template for WebView2 without requiring WRL/WIL.
template <typename Interface, typename A1, typename A2, typename Fn>
class Callback final : public Interface {
 public:
  explicit Callback(Fn fn) : fn_(std::move(fn)) {}
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_INVALIDARG;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(Interface))) {
      *ppv = static_cast<Interface*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
  STDMETHODIMP_(ULONG) Release() override {
    ULONG r = --ref_;
    if (r == 0) delete this;
    return r;
  }
  STDMETHODIMP Invoke(A1 a1, A2 a2) override {
    return fn_(a1, a2);
  }

 private:
  std::atomic<ULONG> ref_{1};
  Fn fn_;
};

template <typename Interface, typename A1, typename A2, typename Fn>
Interface* MakeCallback(Fn&& fn) {
  return new Callback<Interface, A1, A2, std::decay_t<Fn>>(std::forward<Fn>(fn));
}

struct AppState {
  HINSTANCE hinst = nullptr;
  HWND hwnd = nullptr;
  UINT wm_refresh = 0;
  std::string user_dir;
  int initial_page = 0;
  ICoreWebView2Controller* controller = nullptr;
  ICoreWebView2* webview = nullptr;
  std::atomic<bool> busy{false};
  std::atomic<bool> cancel{false};

  void PostJson(const std::string& json) {
    if (!hwnd) return;
    auto* copy = new std::wstring(Utf8ToWide(json));
    if (!::PostMessageW(hwnd, kWmPostJson, 0, reinterpret_cast<LPARAM>(copy))) {
      delete copy;
    }
  }

  void PostToast(const std::wstring& msg) {
    PostJson("{\"type\":\"toast\",\"text\":" + JsonStrW(msg) + "}");
  }

  void PostProgress(const std::wstring& status, float progress) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", progress);
    PostJson("{\"type\":\"progress\",\"status\":" + JsonStrW(status) +
             ",\"progress\":" + buf + "}");
  }

  void UpdateTitleBarTheme() {
    if (!hwnd) return;
    const auto cfg = hkrime::win::LoadAppConfig(user_dir, nullptr);
    const BOOL dark = (cfg.color_mode == "dark" ||
                       (cfg.color_mode == "auto" && hkrime::win::IsWindowsDarkMode()))
                          ? TRUE
                          : FALSE;
    ::DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
  }

  void HandleWebMessage(const std::string& raw_json) {
    JVal root;
    JParser parser(raw_json);
    if (!parser.Parse(&root) || root.kind != JVal::kObj) return;
    const auto* act = root.Find("action");
    if (!act || act->kind != JVal::kStr) return;
    const std::string& a = act->str;

    if (a == "ready") {
      int open_page = initial_page;
      if (open_page < 0) {
        std::ifstream ifs(std::filesystem::path(Utf8ToWide(user_dir)) / L"setup_state.json",
                          std::ios::binary);
        if (ifs) {
          std::string s((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
          JVal st;
          JParser sp(s);
          if (sp.Parse(&st) && st.kind == JVal::kObj) {
            if (const auto* lp = st.Find("last_page"); lp && lp->kind == JVal::kNum) {
              const int p = static_cast<int>(lp->num);
              if (p >= 0 && p <= 5) open_page = p;
            }
          }
        }
      }
      PostJson(BuildStateJson(user_dir, open_page));
      initial_page = -1;
      return;
    }
    if (a == "saveLastPage") {
      if (const auto* pv = root.Find("page"); pv && pv->kind == JVal::kNum) {
        const int p = static_cast<int>(pv->num);
        if (p >= 0 && p <= 5) {
          std::error_code ec;
          const std::filesystem::path dir(Utf8ToWide(user_dir));
          std::filesystem::create_directories(dir, ec);
          std::ofstream ofs(dir / L"setup_state.json", std::ios::binary | std::ios::trunc);
          if (ofs) ofs << "{\"last_page\":" << p << "}\n";
        }
      }
      return;
    }
    if (a == "saveConfig") {
      if (const auto* jc = root.Find("config"); jc && jc->kind == JVal::kObj) {
        ApplyConfigFromJson(user_dir, *jc);
        UpdateTitleBarTheme();
        PostJson(BuildStateJson(user_dir, -1));
      }
      return;
    }
    if (a == "openDir") {
      ::ShellExecuteW(hwnd, L"open", Utf8ToWide(user_dir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      return;
    }
    if (a == "openUrl") {
      if (const auto* uv = root.Find("url"); uv && uv->kind == JVal::kStr &&
          uv->str.rfind("https://", 0) == 0) {
        ::ShellExecuteW(hwnd, L"open", Utf8ToWide(uv->str).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      }
      return;
    }
    if (a == "chooseUserDir" || a == "resetUserDir") {
      std::string target;
      bool is_reset = (a == "resetUserDir");
      if (!is_reset) {
        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                         IID_PPV_ARGS(&dlg))) && dlg) {
          DWORD opts = 0;
          if (SUCCEEDED(dlg->GetOptions(&opts))) {
            dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
          }
          dlg->SetTitle(L"选择 HKRIME 用户配置目录");
          if (SUCCEEDED(dlg->Show(hwnd))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
              PWSTR psz = nullptr;
              if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
                target = WideToUtf8(psz);
                ::CoTaskMemFree(psz);
              }
              item->Release();
            }
          }
          dlg->Release();
        }
        if (target.empty()) return;
      } else {
        target = hkrime::win::DefaultUserDataDir();
      }
      if (target != user_dir) {
        std::error_code ec;
        const std::filesystem::path old_p(Utf8ToWide(user_dir));
        const std::filesystem::path new_p(Utf8ToWide(target));
        std::filesystem::create_directories(new_p, ec);
        if (!std::filesystem::exists(new_p / L"schemas", ec)) {
          for (const wchar_t* item : {L"schemas", L"dicts", L"conv", L"assoc", L"models",
                                      L"userdb", L"themes", L"config.toml", L"state.toml",
                                      L"scoring_profile.toml"}) {
            const auto src = old_p / item;
            const auto dst = new_p / item;
            if (!std::filesystem::exists(src, ec) || std::filesystem::exists(dst, ec)) continue;
            std::filesystem::copy(src, dst,
                                  std::filesystem::copy_options::recursive |
                                      std::filesystem::copy_options::skip_existing,
                                  ec);
          }
        }
        const bool to_default = is_reset || (target == hkrime::win::DefaultUserDataDir());
        if (hkrime::win::SetCustomUserDataDir(to_default ? "" : target)) {
          user_dir = target;
          PostJson(BuildStateJson(user_dir, -1));
          PostToast(L"已更新配置目录，重启 HKRIME 后台服务后生效");
        } else {
          PostToast(L"写入配置目录失败");
        }
      }
      return;
    }
    if (a == "chooseSyncDir") {
      IFileOpenDialog* dlg = nullptr;
      if (SUCCEEDED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dlg))) && dlg) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->GetOptions(&opts))) {
          dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        dlg->SetTitle(L"选择跨设备同步目录");
        if (SUCCEEDED(dlg->Show(hwnd))) {
          IShellItem* item = nullptr;
          if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR psz = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
              auto cfg = hkrime::win::LoadAppConfig(user_dir, nullptr);
              cfg.sync_dir = WideToUtf8(psz);
              if (cfg.device_id.empty()) {
                char comp[128] = {};
                DWORD sz = sizeof(comp);
                cfg.device_id = ::GetComputerNameA(comp, &sz)
                    ? (std::string("win-") + comp) : "win";
              }
              hkrime::win::SaveAppConfig(user_dir, cfg);
              SendServerIpc(hkrime::win::OpCode::kReloadConfig);
              ::CoTaskMemFree(psz);
              PostJson(BuildStateJson(user_dir, -1));
              PostToast(L"已更新同步目录");
            }
            item->Release();
          }
        }
        dlg->Release();
      }
      return;
    }
    if (a == "syncNow") {
      const auto cfg = hkrime::win::LoadAppConfig(user_dir, nullptr);
      if (cfg.sync_dir.empty()) {
        PostToast(L"请先选择同步目录");
        return;
      }
      std::thread([this]() {
        const bool ok = SendServerIpc(hkrime::win::OpCode::kSyncNow);
        PostToast(ok ? L"跨设备词库同步完成" : L"同步失败，请检查 HKRIME 后台服务与目录权限");
      }).detach();
      return;
    }
    if (a == "openThemesDir") {
      const auto p = std::filesystem::path(user_dir) / "themes";
      std::error_code ec;
      std::filesystem::create_directories(p, ec);
      ::ShellExecuteW(hwnd, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      return;
    }
    if (a == "openModelsDir") {
      const auto p = std::filesystem::path(user_dir) / "models";
      std::error_code ec;
      std::filesystem::create_directories(p, ec);
      ::ShellExecuteW(hwnd, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      return;
    }
    if (a == "refreshThemes") {
      PostJson(BuildStateJson(user_dir, -1));
      PostToast(L"主题列表已刷新");
      return;
    }
    if (a == "deploy") {
      if (busy.exchange(true)) return;
      const bool full = root.Find("full") && root.Find("full")->b;
      PostToast(full ? L"正在重新部署词典…" : L"正在刷新方案…");
      std::thread([this, full]() {
        SendServerIpc(hkrime::win::OpCode::kDeploy, full ? 1u : 0u);
        busy.store(false);
        PostJson(BuildStateJson(user_dir, -1));
        PostToast(L"方案列表已刷新");
      }).detach();
      return;
    }
    if (a == "installSchemas") {
      if (busy.exchange(true)) return;
      PostProgress(L"正在安装内置输入方案与词典…", 0.3f);
      std::thread([this]() {
        std::wstring err;
        const bool ok = hkrime::win::InstallBundledDataToUserDir(user_dir, &err);
        if (ok) {
          PostProgress(L"正在部署词典索引…", 0.8f);
          SendServerIpc(hkrime::win::OpCode::kDeploy, 0u);
        }
        busy.store(false);
        PostProgress(L"", 0.0f);
        PostJson(BuildStateJson(user_dir, -1));
        PostToast(ok ? L"输入方案已安装并重新部署" : (err.empty() ? L"安装方案失败" : err));
      }).detach();
      return;
    }
    if (a == "registerTsf") {
      if (busy.load()) return;
      wchar_t exe_buf[MAX_PATH] = {};
      if (::GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) == 0) return;
      const auto dll = std::filesystem::path(exe_buf).parent_path() / L"HkrimeTsf.dll";
      std::error_code ec;
      if (!std::filesystem::is_regular_file(dll, ec)) {
        PostToast(L"未找到 HkrimeTsf.dll");
        return;
      }
      const std::wstring params = L"/s \"" + dll.wstring() + L"\"";
      SHELLEXECUTEINFOW sei{};
      sei.cbSize = sizeof(sei);
      sei.fMask = SEE_MASK_NOCLOSEPROCESS;
      sei.hwnd = hwnd;
      sei.lpVerb = L"runas";
      sei.lpFile = L"regsvr32.exe";
      sei.lpParameters = params.c_str();
      sei.nShow = SW_HIDE;
      if (::ShellExecuteExW(&sei)) {
        if (sei.hProcess) {
          ::WaitForSingleObject(sei.hProcess, 8000);
          ::CloseHandle(sei.hProcess);
        }
        PostJson(BuildStateJson(user_dir, -1));
        PostToast(hkrime::win::IsTsfRegistered() ? L"TSF 输入法服务已注册" : L"TSF 注册未完成");
      } else {
        PostToast(L"已取消管理员授权");
      }
      return;
    }
    if (a == "downloadModel") {
      if (busy.exchange(true)) return;
      cancel.store(false);
      int idx = -1;
      if (const auto* iv = root.Find("index"); iv && iv->kind == JVal::kNum) {
        idx = static_cast<int>(iv->num);
      }
      const int model_count = static_cast<int>(std::size(hkrime::win::kPublicModels));
      std::vector<int> targets;
      if (idx >= 0 && idx < model_count) {
        targets.push_back(idx);
      } else {
        std::error_code ec;
        for (int i = 0; i < model_count; ++i) {
          const auto& spec = hkrime::win::kPublicModels[i];
          const auto p = spec.installed_marker
                             ? (std::filesystem::path(user_dir) / spec.installed_marker)
                             : (std::filesystem::path(user_dir) / "models" / spec.filename);
          if (!std::filesystem::is_regular_file(p, ec)) targets.push_back(i);
        }
        if (targets.empty()) {
          for (int i = 0; i < model_count; ++i) targets.push_back(i);
        }
      }
      PostProgress(L"正在准备下载语言模型…", 0.05f);
      std::thread([this, targets = std::move(targets)]() {
        bool all_ok = true;
        int ok_cnt = 0;
        std::wstring last_err;
        for (size_t k = 0; k < targets.size(); ++k) {
          if (cancel.load()) { all_ok = false; last_err = L"下载已取消"; break; }
          const auto& spec = hkrime::win::kPublicModels[targets[k]];
          const auto dest = spec.is_zip_pack
                                ? (std::filesystem::path(user_dir) / (std::string(".tmp-") + spec.filename))
                                : (std::filesystem::path(user_dir) / "models" / spec.filename);
          PostProgress(std::wstring(L"正在下载 ") + spec.title + L" (" + spec.size_label + L")…",
                       static_cast<float>(k) / static_cast<float>(targets.size()));
          ULONGLONG last_tick = 0;
          const auto res = hkrime::win::DownloadAndVerifyFile(
              spec.url, dest.wstring(), spec.sha256,
              [this, k, &targets, &spec, &last_tick](float frac, uint64_t rec, uint64_t tot) {
                const ULONGLONG now = ::GetTickCount64();
                if (now - last_tick >= 120 || frac >= 0.999f) {
                  last_tick = now;
                  const float overall =
                      (static_cast<float>(k) + frac) / static_cast<float>(targets.size());
                  std::wstring st = std::wstring(L"正在下载 ") + spec.title + L" · " +
                                    FormatSize(rec) + (tot > 0 ? (L" / " + FormatSize(tot)) : L"");
                  PostProgress(st, overall);
                }
              },
              &cancel);
          if (res.ok) {
            if (spec.is_zip_pack) {
              PostProgress(std::wstring(L"正在解压 ") + spec.title + L"…", 0.92f);
              std::wstring cmd = L"tar.exe -xf \"" + dest.wstring() + L"\" -C \"" +
                                 Utf8ToWide(user_dir) + L"\"";
              STARTUPINFOW si{};
              si.cb = sizeof(si);
              si.dwFlags = STARTF_USESHOWWINDOW;
              si.wShowWindow = SW_HIDE;
              PROCESS_INFORMATION pi{};
              bool extract_ok = false;
              if (::CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                ::WaitForSingleObject(pi.hProcess, 60000);
                DWORD exit_code = 1;
                ::GetExitCodeProcess(pi.hProcess, &exit_code);
                ::CloseHandle(pi.hProcess);
                ::CloseHandle(pi.hThread);
                extract_ok = (exit_code == 0);
              }
              std::error_code rm_ec;
              std::filesystem::remove(dest, rm_ec);
              if (!extract_ok) {
                all_ok = false;
                last_err = L"解压日语方案包失败";
                break;
              }
            }
            ++ok_cnt;
          } else {
            all_ok = false;
            last_err = res.error;
            break;
          }
        }
        if (ok_cnt > 0) SendServerIpc(hkrime::win::OpCode::kDeploy, 0u);
        busy.store(false);
        PostProgress(L"", 0.0f);
        PostJson(BuildStateJson(user_dir, -1));
        if (all_ok) PostToast(L"模型下载并校验完成，已自动部署");
        else PostToast(last_err.empty() ? L"模型下载失败" : last_err);
      }).detach();
    }
  }
};

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* app = reinterpret_cast<AppState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_NCCREATE) {
    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    app = static_cast<AppState*>(cs->lpCreateParams);
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    return TRUE;
  }
  if (!app) return ::DefWindowProcW(hwnd, msg, wp, lp);

  if (app->wm_refresh != 0 && msg == app->wm_refresh) {
    const int page = (wp > 0) ? static_cast<int>(wp - 1) : -1;
    app->UpdateTitleBarTheme();
    app->PostJson(BuildStateJson(app->user_dir, page));
    return 0;
  }
  switch (msg) {
    case WM_SIZE:
      if (app->controller) {
        RECT rc{};
        ::GetClientRect(hwnd, &rc);
        app->controller->put_Bounds(rc);
      }
      return 0;
    case WM_GETMINMAXINFO: {
      auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
      const UINT dpi = ::GetDpiForWindow(hwnd);
      const float s = static_cast<float>(dpi ? dpi : 96) / 96.0f;
      mmi->ptMinTrackSize.x = static_cast<LONG>(760.0f * s);
      mmi->ptMinTrackSize.y = static_cast<LONG>(560.0f * s);
      return 0;
    }
    case WM_SETTINGCHANGE:
      app->UpdateTitleBarTheme();
      app->PostJson(BuildStateJson(app->user_dir, -1));
      return 0;
    case kWmPostJson: {
      auto* json_w = reinterpret_cast<std::wstring*>(lp);
      if (json_w) {
        if (app->webview) app->webview->PostWebMessageAsJson(json_w->c_str());
        delete json_w;
      }
      return 0;
    }
    case WM_DESTROY:
      app->cancel.store(true);
      if (app->controller) {
        app->controller->Close();
        app->controller->Release();
        app->controller = nullptr;
      }
      if (app->webview) {
        app->webview->Release();
        app->webview = nullptr;
      }
      ::PostQuitMessage(0);
      return 0;
    default:
      return ::DefWindowProcW(hwnd, msg, wp, lp);
  }
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, PWSTR cmdline, int) {
  int initial_page = 0;
  if (cmdline) {
    const std::wstring cmd(cmdline);
    const size_t p = cmd.find(L"--page");
    if (p != std::wstring::npos) {
      initial_page = std::clamp(::_wtoi(cmd.c_str() + p + 6), 0, 5);
    } else if (cmd.find(L"--onboarding") != std::wstring::npos) {
      initial_page = 4;
    }
  }

  DWORD sid = 0;
  ::ProcessIdToSessionId(::GetCurrentProcessId(), &sid);
  const std::wstring mtx_name = L"Local\\HkrimeSettings-s" + std::to_wstring(sid);
  HANDLE mtx = ::CreateMutexW(nullptr, TRUE, mtx_name.c_str());
  const UINT wm_refresh = ::RegisterWindowMessageW(hkrime::win::kSettingsRefreshMessageName);
  if (!mtx || ::GetLastError() == ERROR_ALREADY_EXISTS) {
    if (HWND existing = ::FindWindowW(hkrime::win::kSettingsWndClassName, nullptr)) {
      if (::IsIconic(existing)) ::ShowWindow(existing, SW_RESTORE);
      ::SetForegroundWindow(existing);
      if (wm_refresh != 0) {
        ::PostMessageW(existing, wm_refresh, static_cast<WPARAM>(initial_page + 1), 0);
      }
    }
    if (mtx) ::CloseHandle(mtx);
    return 0;
  }

  ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  AppState app;
  app.hinst = hinst;
  app.wm_refresh = wm_refresh;
  app.user_dir = ResolveUserDir();
  app.initial_page = initial_page;

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &WndProc;
  wc.hInstance = hinst;
  wc.hIcon = ::LoadIconW(hinst, MAKEINTRESOURCEW(1));
  wc.hIconSm = wc.hIcon;
  wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  wc.lpszClassName = hkrime::win::kSettingsWndClassName;
  ::RegisterClassExW(&wc);

  const UINT sys_dpi = ::GetDpiForSystem();
  const float scale = static_cast<float>(sys_dpi ? sys_dpi : 96) / 96.0f;
  const int win_w = static_cast<int>(860.0f * scale);
  const int win_h = static_cast<int>(690.0f * scale);
  POINT cur{};
  ::GetCursorPos(&cur);
  HMONITOR mon = ::MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  int wx = 100, wy = 80;
  if (::GetMonitorInfoW(mon, &mi)) {
    wx = mi.rcWork.left + std::max<LONG>(0, (mi.rcWork.right - mi.rcWork.left - win_w) / 2);
    wy = mi.rcWork.top + std::max<LONG>(0, (mi.rcWork.bottom - mi.rcWork.top - win_h) / 2);
  }

  app.hwnd = ::CreateWindowExW(
      WS_EX_APPWINDOW, hkrime::win::kSettingsWndClassName, L"hkrime 输入法首选项",
      WS_OVERLAPPEDWINDOW, wx, wy, win_w, win_h, nullptr, nullptr, hinst, &app);
  if (!app.hwnd) {
    ::CoUninitialize();
    ::CloseHandle(mtx);
    return 1;
  }

  app.UpdateTitleBarTheme();
  ::ShowWindow(app.hwnd, SW_SHOW);
  ::UpdateWindow(app.hwnd);

  const std::wstring wv_dir = ResolveWebViewDataDir();
  auto* env_cb = MakeCallback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                              HRESULT, ICoreWebView2Environment*>(
      [&app](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
        if (FAILED(hr) || !env || !app.hwnd) return S_OK;
        auto* ctrl_cb = MakeCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                                     HRESULT, ICoreWebView2Controller*>(
            [&app](HRESULT chr, ICoreWebView2Controller* ctrl) -> HRESULT {
              if (FAILED(chr) || !ctrl || !app.hwnd) return S_OK;
              app.controller = ctrl;
              app.controller->AddRef();
              ICoreWebView2* wv = nullptr;
              if (SUCCEEDED(ctrl->get_CoreWebView2(&wv)) && wv) {
                app.webview = wv;
                ICoreWebView2Settings* st = nullptr;
                if (SUCCEEDED(wv->get_Settings(&st)) && st) {
                  st->put_AreDefaultContextMenusEnabled(FALSE);
                  st->put_AreDevToolsEnabled(FALSE);
                  st->put_IsStatusBarEnabled(FALSE);
                  st->put_IsZoomControlEnabled(FALSE);
                  st->Release();
                }
                EventRegistrationToken tok{};
                auto* msg_cb = MakeCallback<ICoreWebView2WebMessageReceivedEventHandler,
                                            ICoreWebView2*,
                                            ICoreWebView2WebMessageReceivedEventArgs*>(
                    [&app](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                      LPWSTR raw = nullptr;
                      if (SUCCEEDED(args->get_WebMessageAsJson(&raw)) && raw) {
                        const std::string utf8 = WideToUtf8(raw);
                        ::CoTaskMemFree(raw);
                        app.HandleWebMessage(utf8);
                      }
                      return S_OK;
                    });
                wv->add_WebMessageReceived(msg_cb, &tok);
                msg_cb->Release();

                RECT rc{};
                ::GetClientRect(app.hwnd, &rc);
                ctrl->put_Bounds(rc);
                ctrl->put_IsVisible(TRUE);

                const std::wstring html = LoadEmbeddedHtml(app.hinst);
                wv->NavigateToString(html.c_str());
              }
              return S_OK;
            });
        env->CreateCoreWebView2Controller(app.hwnd, ctrl_cb);
        ctrl_cb->Release();
        return S_OK;
      });
  ::CreateCoreWebView2EnvironmentWithOptions(nullptr, wv_dir.c_str(), nullptr, env_cb);
  env_cb->Release();

  MSG msg{};
  while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
    ::TranslateMessage(&msg);
    ::DispatchMessageW(&msg);
  }

  ::CoUninitialize();
  ::CloseHandle(mtx);
  return 0;
}
