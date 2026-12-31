#include "common/config.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>

#define TOML_EXCEPTIONS 0
#ifndef HKRIME_NO_CORE_ENGINE
#include "hkrime/core_c_api.h"
#endif
#include "toml.hpp"

namespace hkrime::win {
namespace {

std::wstring Utf8ToWideLocal(const std::string& s) {
  if (s.empty()) return {};
  int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring w(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

struct UserThemeRecord {
  std::string id;
  std::wstring name;
  std::string light_scheme;
  std::string dark_scheme;
  uint32_t canvas = 0xF6F7FA;
  uint32_t bar = 0xF6F7FA;
  uint32_t preedit = 0xECEEF2;
  uint32_t border = 0xD8DCE3;
  uint32_t key = 0xFFFFFF;
  uint32_t functional = 0xE6E9F0;
  uint32_t accent = 0x007AFF;
  uint32_t accent_ink = 0xFFFFFF;
  uint32_t ink = 0x141519;
  uint32_t secondary_ink = 0x727680;
};

std::mutex g_user_themes_mu;
std::vector<UserThemeRecord> g_user_themes;

bool ParseHexColor(const std::string& raw, uint32_t* out_rgb) {
  std::string s;
  for (char c : raw) {
    if (!std::isspace(static_cast<unsigned char>(c))) s.push_back(c);
  }
  if (s.empty()) return false;
  if (s[0] == '#') s.erase(0, 1);
  else if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s.erase(0, 2);
  if (s.size() == 8) s.erase(0, 2);  // strip alpha from AARRGGBB
  if (s.size() != 6) return false;
  uint32_t val = 0;
  for (char c : s) {
    val <<= 4;
    if (c >= '0' && c <= '9') val |= static_cast<uint32_t>(c - '0');
    else if (c >= 'a' && c <= 'f') val |= static_cast<uint32_t>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') val |= static_cast<uint32_t>(c - 'A' + 10);
    else return false;
  }
  *out_rgb = val;
  return true;
}

double RelativeLuminance(uint32_t rgb) {
  const double r = static_cast<double>((rgb >> 16) & 0xFF) / 255.0;
  const double g = static_cast<double>((rgb >> 8) & 0xFF) / 255.0;
  const double b = static_cast<double>(rgb & 0xFF) / 255.0;
  return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

uint32_t BlendRgb(uint32_t c1, uint32_t c2, double ratio) {
  const double inv = 1.0 - ratio;
  const auto mix = [&](int shift) -> uint32_t {
    const double v = ((c1 >> shift) & 0xFF) * inv + ((c2 >> shift) & 0xFF) * ratio;
    return static_cast<uint32_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 255));
  };
  return (mix(16) << 16) | (mix(8) << 8) | mix(0);
}

// Minimal lenient JSON parser for Android ThemeJsonLoader-compatible theme files.
struct JsonVal {
  enum Kind { kNull, kString, kObject, kOther } kind = kNull;
  std::string str;
  std::vector<std::pair<std::string, JsonVal>> obj;
  const JsonVal* Find(const std::string& k) const {
    for (const auto& kv : obj) {
      if (kv.first == k) return &kv.second;
    }
    return nullptr;
  }
};

class MiniJsonParser {
 public:
  explicit MiniJsonParser(const std::string& src) : s_(src) {}
  bool Parse(JsonVal* out) {
    SkipWs();
    return ParseValue(out);
  }

 private:
  void SkipWs() {
    while (i_ < s_.size()) {
      char c = s_[i_];
      if (std::isspace(static_cast<unsigned char>(c))) {
        ++i_;
      } else if (c == '/' && i_ + 1 < s_.size() && s_[i_ + 1] == '/') {
        i_ += 2;
        while (i_ < s_.size() && s_[i_] != '\n') ++i_;
      } else if (c == '/' && i_ + 1 < s_.size() && s_[i_ + 1] == '*') {
        i_ += 2;
        while (i_ + 1 < s_.size() && !(s_[i_] == '*' && s_[i_ + 1] == '/')) ++i_;
        if (i_ + 1 < s_.size()) i_ += 2;
      } else {
        break;
      }
    }
  }

  bool ParseString(std::string* out) {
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
          default: out->push_back(e); break;
        }
      } else {
        out->push_back(c);
      }
    }
    return false;
  }

  bool ParseObject(JsonVal* out) {
    if (i_ >= s_.size() || s_[i_] != '{') return false;
    ++i_;
    out->kind = JsonVal::kObject;
    out->obj.clear();
    for (;;) {
      SkipWs();
      if (i_ >= s_.size()) return false;
      if (s_[i_] == '}') { ++i_; return true; }
      std::string key;
      if (!ParseString(&key)) return false;
      SkipWs();
      if (i_ >= s_.size() || s_[i_] != ':') return false;
      ++i_;
      SkipWs();
      JsonVal val;
      if (!ParseValue(&val)) return false;
      out->obj.emplace_back(std::move(key), std::move(val));
      SkipWs();
      if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
      if (i_ < s_.size() && s_[i_] == '}') { ++i_; return true; }
      return false;
    }
  }

  bool SkipArray() {
    if (i_ >= s_.size() || s_[i_] != '[') return false;
    ++i_;
    for (;;) {
      SkipWs();
      if (i_ >= s_.size()) return false;
      if (s_[i_] == ']') { ++i_; return true; }
      JsonVal dummy;
      if (!ParseValue(&dummy)) return false;
      SkipWs();
      if (i_ < s_.size() && s_[i_] == ',') { ++i_; continue; }
      if (i_ < s_.size() && s_[i_] == ']') { ++i_; return true; }
      return false;
    }
  }

  bool ParseValue(JsonVal* out) {
    SkipWs();
    if (i_ >= s_.size()) return false;
    char c = s_[i_];
    if (c == '{') return ParseObject(out);
    if (c == '"') {
      out->kind = JsonVal::kString;
      return ParseString(&out->str);
    }
    if (c == '[') {
      out->kind = JsonVal::kOther;
      return SkipArray();
    }
    out->kind = JsonVal::kOther;
    while (i_ < s_.size() && !std::isspace(static_cast<unsigned char>(s_[i_])) &&
           s_[i_] != ',' && s_[i_] != '}' && s_[i_] != ']') {
      ++i_;
    }
    return true;
  }

  const std::string& s_;
  size_t i_ = 0;
};

bool ParseThemeRecord(const std::string& fallback_id, const JsonVal& obj, UserThemeRecord* out) {
  if (obj.kind != JsonVal::kObject) return false;
  UserThemeRecord r;
  if (const auto* id = obj.Find("id"); id && id->kind == JsonVal::kString && !id->str.empty()) {
    r.id = id->str;
  } else {
    r.id = fallback_id;
  }
  if (r.id.empty()) return false;
  if (const auto* nm = obj.Find("name"); nm && nm->kind == JsonVal::kString && !nm->str.empty()) {
    r.name = Utf8ToWideLocal(nm->str);
  } else {
    r.name = Utf8ToWideLocal(r.id);
  }
  if (const auto* ls = obj.Find("lightScheme"); ls && ls->kind == JsonVal::kString) {
    r.light_scheme = ls->str;
  }
  if (const auto* ds = obj.Find("darkScheme"); ds && ds->kind == JsonVal::kString) {
    r.dark_scheme = ds->str;
  }
  const JsonVal* pal = obj.Find("palette");
  const JsonVal& src = (pal && pal->kind == JsonVal::kObject) ? *pal : obj;
  auto read_color = [&](const char* k, uint32_t* dst) {
    if (const auto* v = src.Find(k); v && v->kind == JsonVal::kString) {
      ParseHexColor(v->str, dst);
    }
  };
  read_color("canvas", &r.canvas);
  r.bar = r.canvas;
  read_color("bar", &r.bar);
  read_color("preedit", &r.preedit);
  read_color("border", &r.border);
  read_color("key", &r.key);
  read_color("functional", &r.functional);
  read_color("accent", &r.accent);
  read_color("accentInk", &r.accent_ink);
  read_color("ink", &r.ink);
  read_color("secondaryInk", &r.secondary_ink);
  *out = std::move(r);
  return true;
}

void LoadThemeJsonFile(const std::filesystem::path& path,
                       std::vector<UserThemeRecord>& out,
                       std::unordered_map<std::string, size_t>& index_by_id) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs) return;
  std::ostringstream ss;
  ss << ifs.rdbuf();
  JsonVal root;
  MiniJsonParser parser(ss.str());
  if (!parser.Parse(&root) || root.kind != JsonVal::kObject) return;

  auto upsert = [&](UserThemeRecord rec) {
    auto it = index_by_id.find(rec.id);
    if (it != index_by_id.end()) {
      out[it->second] = std::move(rec);
    } else {
      index_by_id[rec.id] = out.size();
      out.push_back(std::move(rec));
    }
  };

  if (const auto* schemes = root.Find("schemes"); schemes && schemes->kind == JsonVal::kObject) {
    for (const auto& [sid, sobj] : schemes->obj) {
      UserThemeRecord rec;
      if (ParseThemeRecord(sid, sobj, &rec)) upsert(std::move(rec));
    }
  }
  if (root.Find("id") || root.Find("palette") || root.Find("canvas")) {
    UserThemeRecord rec;
    if (ParseThemeRecord(path.stem().string(), root, &rec)) upsert(std::move(rec));
  }
}

ThemePalette PaletteFromUserRecord(const UserThemeRecord& r, bool want_dark) {
  const bool rec_is_dark = RelativeLuminance(r.bar) < 0.4;
  ThemePalette p{};
  p.id = "custom";
  p.display_name = L"自定义主题";
  if (want_dark && !rec_is_dark) {
    p.is_dark = true;
    p.bg = BlendRgb(0x1E2128, r.accent, 0.08);
    p.border = BlendRgb(0x363B45, r.accent, 0.14);
    p.divider = p.border;
    p.text = 0xF5F5F7;
    p.preedit = 0x98989D;
    p.index_text = 0x98989D;
    p.comment_text = 0x98989D;
    p.accent = BlendRgb(r.accent, 0xFFFFFF, 0.18);
    p.selected_bg = p.accent;
    p.selected_text = 0xFFFFFF;
    p.selected_index = 0xE0F0FF;
    p.hover_bg = 0x353942;
    p.tab_bg = 0x2B3038;
    return p;
  }
  p.is_dark = rec_is_dark;
  p.bg = r.bar;
  p.border = r.border;
  p.divider = r.border;
  p.text = r.ink;
  p.preedit = r.secondary_ink;
  p.index_text = r.secondary_ink;
  p.comment_text = r.secondary_ink;
  p.accent = r.accent;
  p.selected_bg = r.accent;
  p.selected_text = r.accent_ink;
  p.selected_index = BlendRgb(r.accent_ink, r.accent, 0.25);
  p.hover_bg = r.functional;
  p.tab_bg = r.functional;
  return p;
}

std::string EscapeToml(const std::string& s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (c == '\\') out += "\\\\";
    else if (c == '"') out += "\\\"";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c >= 0x20) out.push_back(static_cast<char>(c));
  }
  return out;
}

toml::table ParseTomlFile(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return {};
  auto res = toml::parse_file(path.string());
  if (!res) return {};
  return std::move(res.table());
}

ThemePalette MakeLight(const char* id, const wchar_t* name,
                       uint32_t bg, uint32_t border, uint32_t text,
                       uint32_t muted, uint32_t accent) {
  ThemePalette p{};
  p.id = id;
  p.display_name = name;
  p.is_dark = false;
  p.bg = bg;
  p.border = border;
  p.divider = border;
  p.text = text;
  p.preedit = muted;
  p.index_text = muted;
  p.comment_text = muted;
  p.accent = accent;
  p.selected_bg = accent;
  p.selected_text = 0xFFFFFF;
  p.selected_index = 0xE2ECFF;
  p.hover_bg = 0xEBECEF;
  p.tab_bg = 0xE6E9F0;
  return p;
}

ThemePalette MakeDark(const char* id, const wchar_t* name,
                      uint32_t bg, uint32_t border, uint32_t muted, uint32_t accent) {
  ThemePalette p{};
  p.id = id;
  p.display_name = name;
  p.is_dark = true;
  p.bg = bg;
  p.border = border;
  p.divider = border;
  p.text = 0xF5F5F7;
  p.preedit = muted;
  p.index_text = muted;
  p.comment_text = muted;
  p.accent = accent;
  p.selected_bg = accent;
  p.selected_text = 0xFFFFFF;
  p.selected_index = 0xE0F0FF;
  p.hover_bg = 0x353942;
  p.tab_bg = 0x2B3038;
  return p;
}

}  // namespace

const std::vector<ThemeOptionInfo>& GetThemeOptions() {
  static const std::vector<ThemeOptionInfo> kOpts = {
      {"default",      L"苹果浅色",   0xF6F7FA, 0x007AFF, false},
      {"dark",         L"苹果深色",   0x232328, 0x0A84FF, false},
      {"classic",      L"暖纸护眼",   0xF6F3EC, 0x2E7D64, false},
      {"sakura",       L"樱花浅粉",   0xFEF7F9, 0xD85C84, false},
      {"matcha",       L"抹茶青绿",   0xF4F9F4, 0x3D8B55, false},
      {"classic_blue", L"经典白蓝",   0xF8FAFD, 0x1A73E8, false},
      {"github",       L"GitHub",     0xFFFFFF, 0x1F883D, false},
      {"md3",          L"MD3 主题色", 0xF6F8FC, 0x3B608F, false},
      {"system",       L"跟随系统",   0xE5E5E5, 0x3584E4, false},
  };
  return kOpts;
}

void ReloadUserThemes(const std::string& user_dir) {
  std::vector<UserThemeRecord> loaded;
  std::unordered_map<std::string, size_t> by_id;
  if (!user_dir.empty()) {
    const std::filesystem::path root(user_dir);
    std::error_code ec;
    const std::filesystem::path main_json = root / "theme.json";
    if (std::filesystem::is_regular_file(main_json, ec)) {
      LoadThemeJsonFile(main_json, loaded, by_id);
    }
    const std::filesystem::path themes_dir = root / "themes";
    if (std::filesystem::is_directory(themes_dir, ec)) {
      std::vector<std::filesystem::path> files;
      for (const auto& entry : std::filesystem::directory_iterator(themes_dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string ext = entry.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (ext == ".json") files.push_back(entry.path());
      }
      std::sort(files.begin(), files.end());
      for (const auto& f : files) LoadThemeJsonFile(f, loaded, by_id);
    }
  }
  std::lock_guard<std::mutex> lk(g_user_themes_mu);
  g_user_themes = std::move(loaded);
}

std::vector<ThemeOptionInfo> GetAllThemeOptions() {
  std::vector<ThemeOptionInfo> out = GetThemeOptions();
  std::lock_guard<std::mutex> lk(g_user_themes_mu);
  for (const auto& rec : g_user_themes) {
    bool replaced = false;
    for (auto& existing : out) {
      if (existing.id == rec.id) {
        existing.name = rec.name;
        existing.swatch_bg = rec.bar;
        existing.swatch_accent = rec.accent;
        existing.is_custom = true;
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      out.push_back({rec.id, rec.name, rec.bar, rec.accent, true});
    }
  }
  return out;
}

bool IsWindowsDarkMode() {
  static std::atomic<ULONGLONG> s_last_tick{0};
  static std::atomic<int> s_cached{-1};
  const ULONGLONG now = ::GetTickCount64();
  const int prev = s_cached.load(std::memory_order_relaxed);
  if (prev >= 0 && now - s_last_tick.load(std::memory_order_relaxed) < 2000) {
    return prev != 0;
  }
  DWORD val = 1;
  DWORD sz = sizeof(val);
  bool dark = false;
  const LONG rc = ::RegGetValueW(
      HKEY_CURRENT_USER,
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
      L"AppsUseLightTheme",
      RRF_RT_REG_DWORD,
      nullptr,
      &val,
      &sz);
  if (rc == ERROR_SUCCESS) dark = (val == 0);
  s_cached.store(dark ? 1 : 0, std::memory_order_relaxed);
  s_last_tick.store(now, std::memory_order_relaxed);
  return dark;
}

ThemePalette ResolveThemePalette(const std::string& color_scheme, const std::string& color_mode) {
  bool dark = false;
  if (color_mode == "dark") dark = true;
  else if (color_mode == "light") dark = false;
  else dark = IsWindowsDarkMode();

  const std::string id = color_scheme.empty() ? "default" : color_scheme;
  {
    std::lock_guard<std::mutex> lk(g_user_themes_mu);
    for (const auto& rec : g_user_themes) {
      if (rec.id == id) {
        if (dark && !rec.dark_scheme.empty() && rec.dark_scheme != rec.id) {
          for (const auto& drec : g_user_themes) {
            if (drec.id == rec.dark_scheme) return PaletteFromUserRecord(drec, true);
          }
        }
        return PaletteFromUserRecord(rec, dark);
      }
    }
  }
  if (id == "system") {
    return dark ? MakeDark("system", L"跟随系统", 0x20262C, 0x3A4450, 0x98989D, 0x4295F0)
                : MakeLight("system", L"跟随系统", 0xF6F7FA, 0xD8DCE3, 0x141519, 0x727680, 0x007AFF);
  }
  if (id == "dark") {
    return MakeDark("dark", L"苹果深色", 0x232328, 0x3A3A42, 0x9898A0, 0x0A84FF);
  }
  if (id == "classic") {
    return dark ? MakeDark("classic", L"暖纸护眼", 0x222A28, 0x3D4C48, 0x98989D, 0x6EC4A9)
                : MakeLight("classic", L"暖纸护眼", 0xF6F3EC, 0xD5CFC2, 0x2C2924, 0x7A7468, 0x2E7D64);
  }
  if (id == "sakura") {
    return dark ? MakeDark("sakura", L"樱花浅粉", 0x2C2124, 0x4F3B41, 0x98989D, 0xD36186)
                : MakeLight("sakura", L"樱花浅粉", 0xFEF7F9, 0xF0CFD9, 0x3A242B, 0x9E7482, 0xD85C84);
  }
  if (id == "matcha") {
    return dark ? MakeDark("matcha", L"抹茶青绿", 0x232A25, 0x3E4B42, 0x98989D, 0x74BE8B)
                : MakeLight("matcha", L"抹茶青绿", 0xF4F9F4, 0xCADBC9, 0x1F3322, 0x5F7A63, 0x3D8B55);
  }
  if (id == "classic_blue") {
    return dark ? MakeDark("classic_blue", L"经典白蓝", 0x20252C, 0x3A4350, 0x98989D, 0x4C8FE6)
                : MakeLight("classic_blue", L"经典白蓝", 0xF8FAFD, 0xDCE3EE, 0x1F1F1F, 0x5F6368, 0x1A73E8);
  }
  if (id == "github") {
    return dark ? MakeDark("github", L"GitHub", 0x202C24, 0x3A4F40, 0x98989D, 0x5ED480)
                : MakeLight("github", L"GitHub", 0xFFFFFF, 0xD0D7DE, 0x1F2328, 0x656D76, 0x1F883D);
  }
  if (id == "md3") {
    return dark ? MakeDark("md3", L"MD3 主题色", 0x22262A, 0x3E444C, 0x98989D, 0x7294C0)
                : MakeLight("md3", L"MD3 主题色", 0xF6F8FC, 0xD5DCE8, 0x1A1C20, 0x5A6170, 0x3B608F);
  }
  return dark ? MakeDark("default", L"苹果浅色", 0x20262C, 0x3A4450, 0x98989D, 0x4295F0)
              : MakeLight("default", L"苹果浅色", 0xF6F7FA, 0xD8DCE3, 0x141519, 0x727680, 0x007AFF);
}

std::string DefaultUserDataDir() {
  wchar_t buf[MAX_PATH] = {};
  DWORD n = ::GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
  std::filesystem::path base = (n > 0 && n < MAX_PATH) ? std::filesystem::path(buf)
                                                       : std::filesystem::current_path();
  std::filesystem::path dir = base / L"hkrime";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  int u8len = ::WideCharToMultiByte(CP_UTF8, 0, dir.wstring().c_str(), -1, nullptr, 0, nullptr, nullptr);
  std::string out(u8len > 1 ? u8len - 1 : 0, '\0');
  if (u8len > 1) {
    ::WideCharToMultiByte(CP_UTF8, 0, dir.wstring().c_str(), -1, out.data(), u8len, nullptr, nullptr);
  }
  return out;
}

std::string ResolveUserDataDir() {
  // Optional environment override for isolated testing (unset in normal production).
  wchar_t env_buf[MAX_PATH * 2] = {};
  const DWORD env_n = ::GetEnvironmentVariableW(L"HKRIME_WIN_USER_DIR", env_buf,
                                                static_cast<DWORD>(std::size(env_buf)));
  if (env_n > 0 && env_n < std::size(env_buf)) {
    std::filesystem::path p(env_buf);
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    const int u8len = ::WideCharToMultiByte(CP_UTF8, 0, p.wstring().c_str(), -1, nullptr, 0,
                                            nullptr, nullptr);
    std::string out(u8len > 1 ? u8len - 1 : 0, '\0');
    if (u8len > 1) {
      ::WideCharToMultiByte(CP_UTF8, 0, p.wstring().c_str(), -1, out.data(), u8len, nullptr,
                            nullptr);
    }
    if (!out.empty()) return out;
  }
  HKEY hkey = nullptr;
  if (::RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\HKRIME", 0, KEY_READ, &hkey) == ERROR_SUCCESS) {
    wchar_t wbuf[MAX_PATH * 2] = {};
    DWORD type = 0;
    DWORD cb = sizeof(wbuf);
    const LONG rc = ::RegQueryValueExW(hkey, L"UserDataDir", nullptr, &type,
                                       reinterpret_cast<BYTE*>(wbuf), &cb);
    ::RegCloseKey(hkey);
    if (rc == ERROR_SUCCESS && type == REG_SZ && wbuf[0] != L'\0') {
      std::filesystem::path p(wbuf);
      std::error_code ec;
      std::filesystem::create_directories(p, ec);
      int u8len = ::WideCharToMultiByte(CP_UTF8, 0, p.wstring().c_str(), -1, nullptr, 0, nullptr, nullptr);
      std::string out(u8len > 1 ? u8len - 1 : 0, '\0');
      if (u8len > 1) {
        ::WideCharToMultiByte(CP_UTF8, 0, p.wstring().c_str(), -1, out.data(), u8len, nullptr, nullptr);
      }
      if (!out.empty()) return out;
    }
  }
  return DefaultUserDataDir();
}

bool SetCustomUserDataDir(const std::string& dir) {
  HKEY hkey = nullptr;
  if (::RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\HKRIME", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &hkey, nullptr) != ERROR_SUCCESS) {
    return false;
  }
  bool ok = false;
  if (dir.empty()) {
    LONG rc = ::RegDeleteValueW(hkey, L"UserDataDir");
    ok = (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND);
  } else {
    int wlen = ::MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, nullptr, 0);
    std::wstring wdir(wlen > 0 ? wlen : 1, L'\0');
    if (wlen > 0) ::MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, wdir.data(), wlen);
    ok = (::RegSetValueExW(hkey, L"UserDataDir", 0, REG_SZ,
                           reinterpret_cast<const BYTE*>(wdir.c_str()),
                           static_cast<DWORD>(wdir.size() * sizeof(wchar_t))) == ERROR_SUCCESS);
  }
  ::RegCloseKey(hkey);
  return ok;
}

AppConfig LoadAppConfig(const std::string& user_dir, HkEngine* engine) {
  ReloadUserThemes(user_dir);
  AppConfig cfg;
  const std::filesystem::path dir(user_dir);
  const toml::table doc = ParseTomlFile(dir / "config.toml");

  if (const auto* per = doc["peripheral"].as_table()) {
    if (auto v = (*per)["color_scheme"].value<std::string>()) cfg.color_scheme = *v;
    if (auto v = (*per)["color_mode"].value<std::string>()) cfg.color_mode = *v;
    if (auto v = (*per)["horizontal"].value<bool>()) cfg.horizontal = *v;
    if (auto v = (*per)["page_size"].value<int64_t>()) {
      if (*v >= 3 && *v <= 9) cfg.page_size = static_cast<int>(*v);
    }
    if (auto v = (*per)["inline_preedit"].value<bool>()) cfg.inline_preedit = *v;
    if (auto v = (*per)["preedit_style"].value<std::string>()) cfg.preedit_style = *v;
    if (auto v = (*per)["comment_mode"].value<std::string>()) cfg.comment_mode = *v;
  }
  if (cfg.comment_mode != "auto" && cfg.comment_mode != "off" && cfg.comment_mode != "show") {
    cfg.comment_mode = "auto";
  }
  if (cfg.preedit_style != "composition" && cfg.preedit_style != "preview") {
    cfg.preedit_style = "composition";
  }
  if (cfg.color_mode != "auto" && cfg.color_mode != "light" && cfg.color_mode != "dark") {
    cfg.color_mode = "auto";
  }

  std::vector<std::string> installed;
  std::vector<std::string> native_installed;
#ifndef HKRIME_NO_CORE_ENGINE
  if (engine) {
    const uint32_t n = hk_engine_schema_count(engine);
    for (uint32_t i = 0; i < n; ++i) {
      const char* sid = hk_engine_schema_id(engine, i);
      if (!sid || !*sid) continue;
      const HkDesktopSupport sup = hk_engine_schema_desktop_support(engine, i);
      if (sup == HK_DESKTOP_UNSUPPORTED) continue;
      installed.emplace_back(sid);
      if (sup == HK_DESKTOP_NATIVE) native_installed.emplace_back(sid);
    }
  }
#else
  (void)engine;
#endif

  if (const auto* schemas = doc["schemas"].as_table()) {
    if (const auto* arr = (*schemas)["enabled"].as_array()) {
      for (const auto& elem : *arr) {
        if (auto sid = elem.value<std::string>(); sid && !sid->empty()) {
          if (installed.empty() ||
              std::find(installed.begin(), installed.end(), *sid) != installed.end()) {
            if (std::find(cfg.enabled_schemas.begin(), cfg.enabled_schemas.end(), *sid) ==
                cfg.enabled_schemas.end()) {
              cfg.enabled_schemas.push_back(*sid);
            }
          }
        }
      }
    }
    if (const auto* ovs = (*schemas)["overrides"].as_table()) {
      for (const auto& [key, node] : *ovs) {
        const auto* sec = node.as_table();
        if (!sec) continue;
        SchemaPrefs sp;
        if (auto v = (*sec)["grammar"].value<bool>()) sp.grammar = *v;
        if (auto v = (*sec)["max_code_length"].value<int64_t>()) {
          sp.max_code_length = static_cast<int>(*v);
        }
        if (auto v = (*sec)["auto_select"].value<bool>()) sp.auto_select = *v;
        if (auto v = (*sec)["completion"].value<bool>()) sp.completion = *v;
        if (auto v = (*sec)["auto_space"].value<bool>()) sp.auto_space = *v;
        if (auto v = (*sec)["fuzzy_mn"].value<bool>()) sp.fuzzy_mn = *v;
        if (auto v = (*sec)["fuzzy_pt"].value<bool>()) sp.fuzzy_pt = *v;
        if (auto v = (*sec)["fuzzy_nng"].value<bool>()) sp.fuzzy_nng = *v;
        if (auto v = (*sec)["typo_corrections"].value<bool>()) sp.typo_corrections = *v;
        if (auto v = (*sec)["custom_fuzzy_rules"].value<std::string>()) sp.custom_fuzzy_rules = *v;
        if (auto v = (*sec)["tone_display_mode"].value<std::string>()) sp.tone_display_mode = *v;
        if (auto v = (*sec)["tone_trigger"].value<std::string>()) sp.tone_trigger = *v;
        if (auto v = (*sec)["gloss_mode"].value<std::string>()) sp.gloss_mode = *v;
        if (sp.grammar.has_value() || sp.max_code_length.has_value() ||
            sp.auto_select.has_value() || sp.completion.has_value() ||
            sp.auto_space.has_value() || sp.fuzzy_mn.has_value() ||
            sp.fuzzy_pt.has_value() || sp.fuzzy_nng.has_value() ||
            sp.typo_corrections.has_value() || sp.custom_fuzzy_rules.has_value() ||
            sp.tone_display_mode.has_value() || sp.tone_trigger.has_value() ||
            sp.gloss_mode.has_value()) {
          cfg.schemas[std::string(key.str())] = sp;
        }
      }
    }
  }
  if (cfg.enabled_schemas.empty()) {
    cfg.enabled_schemas = native_installed.empty() ? installed : native_installed;
  }

  if (const auto* inp = doc["input"].as_table()) {
    if (auto v = (*inp)["traditional"].value<bool>()) cfg.traditional = *v;
    if (auto v = (*inp)["emoji"].value<bool>()) cfg.emoji = *v;
    if (auto v = (*inp)["kaomoji"].value<bool>()) cfg.kaomoji = *v;
    if (auto v = (*inp)["custom_phrase"].value<bool>()) cfg.custom_phrase = *v;
    if (auto v = (*inp)["english_mix"].value<bool>()) cfg.english_mix = *v;
    const bool legacy_predict = (*inp)["predict"].value<bool>().value_or(false);
    if (auto v = (*inp)["predict_mode"].value<std::string>();
        v && (*v == "off" || *v == "tab" || *v == "auto")) {
      cfg.predict_mode = *v;
    } else {
      cfg.predict_mode = legacy_predict ? "auto" : "off";
    }
    if (auto v = (*inp)["auto_space"].value<bool>()) cfg.auto_space = *v;
    if (auto v = (*inp)["show_tone"].value<bool>()) cfg.show_tone = *v;
    if (auto v = (*inp)["tone_display_mode"].value<std::string>()) cfg.tone_display_mode = *v;
    if (auto v = (*inp)["tone_trigger"].value<std::string>()) cfg.tone_trigger = *v;
    if (auto v = (*inp)["quick_menu"].value<bool>()) cfg.quick_menu = *v;
    if (auto v = (*inp)["grammar"].value<bool>()) cfg.grammar = *v;
    if (auto v = (*inp)["neural_lm"].value<bool>()) cfg.neural_lm = *v;
    if (auto v = (*inp)["fuzzy_mn"].value<bool>()) cfg.fuzzy_mn = *v;
    if (auto v = (*inp)["fuzzy_pt"].value<bool>()) cfg.fuzzy_pt = *v;
    if (auto v = (*inp)["fuzzy_nng"].value<bool>()) cfg.fuzzy_nng = *v;
    if (auto v = (*inp)["typo_corrections"].value<bool>()) cfg.typo_corrections = *v;
    if (auto v = (*inp)["custom_fuzzy_rules"].value<std::string>()) cfg.custom_fuzzy_rules = *v;
  }
  if (const auto* syn = doc["sync"].as_table()) {
    if (auto v = (*syn)["dir"].value<std::string>()) cfg.sync_dir = *v;
    if (auto v = (*syn)["device_id"].value<std::string>()) cfg.device_id = *v;
  }
  if (const auto* fp = doc["footer_plugin"].as_table()) {
    if (auto v = (*fp)["enabled"].value<bool>()) cfg.footer_plugin.enabled = *v;
    if (auto v = (*fp)["endpoint"].value<std::string>()) cfg.footer_plugin.endpoint = *v;
    if (auto v = (*fp)["trigger_key"].value<std::string>();
        v && (*v == "tab" || *v == "f2")) {
      cfg.footer_plugin.trigger_key = *v;
    }
    if (auto v = (*fp)["timeout_ms"].value<int64_t>()) {
      cfg.footer_plugin.timeout_ms = static_cast<int>(std::clamp<int64_t>(*v, 200, 10000));
    }
    if (auto v = (*fp)["allow_commit"].value<bool>()) cfg.footer_plugin.allow_commit = *v;
  }
  {
    char env_buf[512] = {};
    DWORD n = ::GetEnvironmentVariableA("HKRIME_FOOTER_PLUGIN_PIPE", env_buf, sizeof(env_buf));
    if (n > 0 && n < sizeof(env_buf)) {
      cfg.footer_plugin.enabled = true;
      cfg.footer_plugin.endpoint = std::string(env_buf, n);
    }
    n = ::GetEnvironmentVariableA("HKRIME_FOOTER_PLUGIN_ALLOW_COMMIT", env_buf, sizeof(env_buf));
    if (n > 0 && n < sizeof(env_buf)) {
      const std::string val(env_buf, n);
      if (val == "1" || val == "true") cfg.footer_plugin.allow_commit = true;
    }
  }

  const toml::table st = ParseTomlFile(dir / "state.toml");
  if (auto v = st["active_schema"].value<std::string>(); v && !v->empty()) {
    cfg.active_schema = *v;
  }
  if (!cfg.enabled_schemas.empty() &&
      std::find(cfg.enabled_schemas.begin(), cfg.enabled_schemas.end(), cfg.active_schema) ==
          cfg.enabled_schemas.end()) {
    cfg.active_schema = cfg.enabled_schemas.front();
  }
  return cfg;
}

bool SaveAppConfig(const std::string& user_dir, const AppConfig& cfg) {
  std::filesystem::path dir(user_dir);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);

  std::ostringstream os;
  os << "version = 1\n\n";

  os << "[input]\n";
  os << "traditional = " << (cfg.traditional ? "true" : "false") << "\n";
  os << "emoji = " << (cfg.emoji ? "true" : "false") << "\n";
  os << "kaomoji = " << (cfg.kaomoji ? "true" : "false") << "\n";
  os << "custom_phrase = " << (cfg.custom_phrase ? "true" : "false") << "\n";
  os << "english_mix = " << (cfg.english_mix ? "true" : "false") << "\n";
  const std::string pm = (cfg.predict_mode == "auto" || cfg.predict_mode == "tab")
                             ? cfg.predict_mode
                             : "off";
  os << "predict_mode = \"" << pm << "\"\n";
  os << "predict = " << (pm == "auto" ? "true" : "false") << "\n";
  os << "auto_space = " << (cfg.auto_space ? "true" : "false") << "\n";
  os << "show_tone = " << (cfg.show_tone ? "true" : "false") << "\n";
  if (!cfg.tone_display_mode.empty()) {
    os << "tone_display_mode = \"" << EscapeToml(cfg.tone_display_mode) << "\"\n";
  }
  if (!cfg.tone_trigger.empty()) {
    os << "tone_trigger = \"" << EscapeToml(cfg.tone_trigger) << "\"\n";
  }
  os << "quick_menu = " << (cfg.quick_menu ? "true" : "false") << "\n";
  os << "grammar = " << (cfg.grammar ? "true" : "false") << "\n";
  os << "neural_lm = " << (cfg.neural_lm ? "true" : "false") << "\n";
  os << "fuzzy_mn = " << (cfg.fuzzy_mn ? "true" : "false") << "\n";
  os << "fuzzy_pt = " << (cfg.fuzzy_pt ? "true" : "false") << "\n";
  os << "fuzzy_nng = " << (cfg.fuzzy_nng ? "true" : "false") << "\n";
  os << "typo_corrections = " << (cfg.typo_corrections ? "true" : "false") << "\n";
  if (!cfg.custom_fuzzy_rules.empty()) {
    os << "custom_fuzzy_rules = \"" << EscapeToml(cfg.custom_fuzzy_rules) << "\"\n";
  }
  if (!cfg.sync_dir.empty() || !cfg.device_id.empty()) {
    os << "\n[sync]\n";
    os << "dir = \"" << EscapeToml(cfg.sync_dir) << "\"\n";
    if (!cfg.device_id.empty()) {
      os << "device_id = \"" << EscapeToml(cfg.device_id) << "\"\n";
    }
  }
  if (cfg.footer_plugin.enabled || !cfg.footer_plugin.endpoint.empty() ||
      cfg.footer_plugin.allow_commit || cfg.footer_plugin.trigger_key != "tab" ||
      cfg.footer_plugin.timeout_ms != 2500) {
    os << "\n[footer_plugin]\n";
    os << "enabled = " << (cfg.footer_plugin.enabled ? "true" : "false") << "\n";
    if (!cfg.footer_plugin.endpoint.empty()) {
      os << "endpoint = \"" << EscapeToml(cfg.footer_plugin.endpoint) << "\"\n";
    }
    os << "trigger_key = \"" << EscapeToml(cfg.footer_plugin.trigger_key) << "\"\n";
    os << "timeout_ms = " << std::clamp(cfg.footer_plugin.timeout_ms, 200, 10000) << "\n";
    os << "allow_commit = " << (cfg.footer_plugin.allow_commit ? "true" : "false") << "\n";
  }

  os << "\n[schemas]\n";
  os << "enabled = [";
  for (size_t i = 0; i < cfg.enabled_schemas.size(); ++i) {
    if (i > 0) os << ", ";
    os << "\"" << EscapeToml(cfg.enabled_schemas[i]) << "\"";
  }
  os << "]\n";

  for (const auto& [id, sp] : cfg.schemas) {
    if (!sp.grammar.has_value() && !sp.max_code_length.has_value() &&
        !sp.auto_select.has_value() && !sp.completion.has_value() &&
        !sp.auto_space.has_value() && !sp.fuzzy_mn.has_value() &&
        !sp.fuzzy_pt.has_value() && !sp.fuzzy_nng.has_value() &&
        !sp.typo_corrections.has_value() && !sp.custom_fuzzy_rules.has_value() &&
        !sp.tone_display_mode.has_value() && !sp.tone_trigger.has_value() &&
        !sp.gloss_mode.has_value()) {
      continue;
    }
    os << "\n[schemas.overrides.\"" << EscapeToml(id) << "\"]\n";
    if (sp.grammar.has_value()) {
      os << "grammar = " << (*sp.grammar ? "true" : "false") << "\n";
    }
    if (sp.max_code_length.has_value()) {
      os << "max_code_length = " << *sp.max_code_length << "\n";
    }
    if (sp.auto_select.has_value()) {
      os << "auto_select = " << (*sp.auto_select ? "true" : "false") << "\n";
    }
    if (sp.completion.has_value()) {
      os << "completion = " << (*sp.completion ? "true" : "false") << "\n";
    }
    if (sp.auto_space.has_value()) {
      os << "auto_space = " << (*sp.auto_space ? "true" : "false") << "\n";
    }
    if (sp.fuzzy_mn.has_value()) {
      os << "fuzzy_mn = " << (*sp.fuzzy_mn ? "true" : "false") << "\n";
    }
    if (sp.fuzzy_pt.has_value()) {
      os << "fuzzy_pt = " << (*sp.fuzzy_pt ? "true" : "false") << "\n";
    }
    if (sp.fuzzy_nng.has_value()) {
      os << "fuzzy_nng = " << (*sp.fuzzy_nng ? "true" : "false") << "\n";
    }
    if (sp.typo_corrections.has_value()) {
      os << "typo_corrections = " << (*sp.typo_corrections ? "true" : "false") << "\n";
    }
    if (sp.custom_fuzzy_rules.has_value()) {
      os << "custom_fuzzy_rules = \"" << EscapeToml(*sp.custom_fuzzy_rules) << "\"\n";
    }
    if (sp.tone_display_mode.has_value()) {
      os << "tone_display_mode = \"" << EscapeToml(*sp.tone_display_mode) << "\"\n";
    }
    if (sp.tone_trigger.has_value()) {
      os << "tone_trigger = \"" << EscapeToml(*sp.tone_trigger) << "\"\n";
    }
    if (sp.gloss_mode.has_value()) {
      os << "gloss_mode = \"" << EscapeToml(*sp.gloss_mode) << "\"\n";
    }
  }

  os << "\n[peripheral]\n";
  os << "color_scheme = \"" << EscapeToml(cfg.color_scheme) << "\"\n";
  os << "color_mode = \"" << EscapeToml(cfg.color_mode) << "\"\n";
  os << "horizontal = " << (cfg.horizontal ? "true" : "false") << "\n";
  os << "page_size = " << std::clamp(cfg.page_size, 3, 9) << "\n";
  os << "inline_preedit = " << (cfg.inline_preedit ? "true" : "false") << "\n";
  os << "preedit_style = \"" << EscapeToml(cfg.preedit_style) << "\"\n";
  os << "comment_mode = \"" << EscapeToml(cfg.comment_mode) << "\"\n";

  const std::filesystem::path target = dir / "config.toml";
  const std::filesystem::path tmp = dir / "config.toml.tmp";
  {
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    const std::string data = os.str();
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!ofs.good()) return false;
  }
  return ::MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

bool SaveActiveSchema(const std::string& user_dir, const std::string& schema_id) {
  if (schema_id.empty()) return false;
  std::filesystem::path dir(user_dir);
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const std::string data = "active_schema = \"" + EscapeToml(schema_id) + "\"\n";
  const std::filesystem::path target = dir / "state.toml";
  const std::filesystem::path tmp = dir / "state.toml.tmp";
  {
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!ofs.good()) return false;
  }
  return ::MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

std::optional<SchemaPrefs> FindSchemaPrefs(const AppConfig& cfg, const std::string& schema_id) {
  auto it = cfg.schemas.find(schema_id);
  if (it == cfg.schemas.end()) return std::nullopt;
  return it->second;
}

#ifndef HKRIME_NO_CORE_ENGINE
void ApplyConfigToSession(HkSession* session, const AppConfig& cfg,
                          const std::string& schema_id, bool private_mode) {
  if (!session) return;
  const bool sentence = hk_session_supports_sentences(session);
  const SchemaPrefs sp = FindSchemaPrefs(cfg, schema_id).value_or(SchemaPrefs{});
  const bool grammar = sp.grammar.value_or(cfg.grammar);

  const uint32_t mask = HK_FLAG_GRAMMAR | HK_FLAG_NEURAL_LM | HK_FLAG_NEURAL_MANDARIN |
                        HK_FLAG_NEURAL_LEARNING | HK_FLAG_PERSONAL_CORPUS |
                        HK_FLAG_TRADITIONAL | HK_FLAG_EMOJI | HK_FLAG_KAOMOJI |
                        HK_FLAG_CUSTOM_PHRASE | HK_FLAG_ENGLISH_MIX | HK_FLAG_SHOW_TONE |
                        HK_FLAG_AUTO_SPACE | HK_FLAG_PREDICT | HK_FLAG_PRIVATE_MODE;
  uint32_t flags = 0;
  if (cfg.traditional) flags |= HK_FLAG_TRADITIONAL;
  if (cfg.emoji) flags |= HK_FLAG_EMOJI;
  if (cfg.kaomoji) flags |= HK_FLAG_KAOMOJI;
  if (cfg.custom_phrase) flags |= HK_FLAG_CUSTOM_PHRASE;
  if (cfg.english_mix) flags |= HK_FLAG_ENGLISH_MIX;
  if (cfg.predict_mode == "auto") flags |= HK_FLAG_PREDICT;
  if (sp.auto_space.value_or(cfg.auto_space)) flags |= HK_FLAG_AUTO_SPACE;
  const std::string tone_mode = sp.tone_display_mode.value_or(cfg.tone_display_mode);
  const std::string tone_trig = sp.tone_trigger.value_or(cfg.tone_trigger);
  const bool show_tone = (tone_mode != "off") && cfg.show_tone;
  if (show_tone) flags |= HK_FLAG_SHOW_TONE;
  if (private_mode) flags |= HK_FLAG_PRIVATE_MODE;
  if (sentence) {
    if (grammar) flags |= HK_FLAG_GRAMMAR;
    if (cfg.neural_lm) {
      flags |= HK_FLAG_NEURAL_LM | HK_FLAG_NEURAL_LEARNING;
    }
  }
  hk_session_set_flags(session, mask, flags);
  hk_session_set_tone_display_mode(session, tone_mode.c_str());
  hk_session_set_gloss_mode(session, sp.gloss_mode.value_or("both").c_str());
  char trig_ch = '\0';
  if (tone_trig == "tab" || tone_trig == "Tab") {
    trig_ch = '\t';
  } else if (tone_trig.size() == 1) {
    trig_ch = tone_trig[0];
  }
  hk_session_set_tone_trigger(session, trig_ch);

  if (sentence) {
    std::string fuzzy;
    auto add_rule = [&](const char* r) {
      if (!r || !*r) return;
      if (!fuzzy.empty()) fuzzy.push_back(';');
      fuzzy.append(r);
    };
    if (sp.fuzzy_mn.value_or(cfg.fuzzy_mn)) add_rule("@m=n");
    if (sp.fuzzy_pt.value_or(cfg.fuzzy_pt)) add_rule("@p=t");
    if (sp.fuzzy_nng.value_or(cfg.fuzzy_nng)) add_rule("@n=ng");
    if (sp.typo_corrections.value_or(cfg.typo_corrections)) {
      add_rule("@gn>ng");
      add_rule("@na>an");
      add_rule("@ma>am");
      add_rule("@ni>in");
      add_rule("@mi>im");
      add_rule("~ht>th");
    }
    const std::string custom = sp.custom_fuzzy_rules.value_or(cfg.custom_fuzzy_rules);
    if (!custom.empty()) {
      add_rule(custom.c_str());
    }
    hk_session_set_fuzzy_rules(session, fuzzy.c_str());
  } else {
    const int max_len = sp.max_code_length.value_or(-1);
    const int auto_sel = sp.auto_select.has_value() ? (*sp.auto_select ? 1 : 0) : -1;
    const int completion = sp.completion.has_value() ? (*sp.completion ? 1 : 0) : -1;
    hk_session_set_table_options(session, max_len, auto_sel, completion);
  }
}
#endif

}  // namespace hkrime::win
