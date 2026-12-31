#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

struct HkEngine;
struct HkSession;

namespace hkrime::win {

struct ThemePalette {
  const char* id;
  const wchar_t* display_name;
  bool is_dark;
  uint32_t bg;
  uint32_t border;
  uint32_t divider;
  uint32_t text;
  uint32_t preedit;
  uint32_t index_text;
  uint32_t comment_text;
  uint32_t accent;
  uint32_t selected_bg;
  uint32_t selected_text;
  uint32_t selected_index;
  uint32_t hover_bg;
  uint32_t tab_bg;
};

struct ThemeOptionInfo {
  std::string id;
  std::wstring name;
  uint32_t swatch_bg;
  uint32_t swatch_accent;
  bool is_custom = false;
};

struct SchemaPrefs {
  std::optional<bool> grammar;
  std::optional<int> max_code_length;
  std::optional<bool> auto_select;
  std::optional<bool> completion;
  std::optional<bool> auto_space;
  std::optional<bool> fuzzy_mn;
  std::optional<bool> fuzzy_pt;
  std::optional<bool> fuzzy_nng;
  std::optional<bool> typo_corrections;
  std::optional<std::string> custom_fuzzy_rules;
  std::optional<std::string> tone_display_mode;
  std::optional<std::string> tone_trigger;
  std::optional<std::string> gloss_mode;
};

struct FooterPluginConfig {
  bool enabled = false;
  std::string endpoint;  // Named pipe name (default "\\\\.\\pipe\\hkrime-footer-plugin" when bare/empty)
  std::string trigger_key = "tab";  // "tab" | "f2"
  int timeout_ms = 2500;            // 200..10000
  bool allow_commit = false;
};

struct AppConfig {
  // [style]
  std::string color_scheme = "default";
  std::string color_mode = "auto";
  bool horizontal = true;
  bool inline_preedit = true;
  std::string preedit_style = "composition"; // composition | preview
  // Android-aligned comment strategy for panels/candidate window: auto | off | show.
  // Settings window maps its boolean toggle to off/show (auto shown as enabled).
  std::string comment_mode = "auto";

  // [menu]
  int page_size = 5;  // 3..9
  std::vector<std::string> enabled_schemas;

  // [hkrime]
  bool traditional = false;
  bool emoji = true;
  bool kaomoji = true;  // ywz
  bool custom_phrase = true;
  bool english_mix = true;
  std::string predict_mode = "off";  // "off" | "tab" | "auto"
  bool auto_space = true;
  bool show_tone = true;
  std::string tone_display_mode;  // "" (schema default) | "vowel" | "suffix" | "off"
  std::string tone_trigger;       // "" (schema default ';') | "tab" | "\\" | "/" | single char
  bool quick_menu = true;
  bool grammar = true;
  bool neural_lm = true;
  bool fuzzy_mn = false;
  bool fuzzy_pt = false;
  bool fuzzy_nng = false;
  bool typo_corrections = false;
  std::string custom_fuzzy_rules;

  // [footer_plugin]
  FooterPluginConfig footer_plugin;

  // [schemas.<id>]
  std::map<std::string, SchemaPrefs> schemas;

  // [sync]
  std::string sync_dir;
  std::string device_id;

  // state.toml
  std::string active_schema = "hakka";
};

const std::vector<ThemeOptionInfo>& GetThemeOptions();
void ReloadUserThemes(const std::string& user_dir);
std::vector<ThemeOptionInfo> GetAllThemeOptions();
bool IsWindowsDarkMode();
ThemePalette ResolveThemePalette(const std::string& color_scheme, const std::string& color_mode);
std::string DefaultUserDataDir();
std::string ResolveUserDataDir();
bool SetCustomUserDataDir(const std::string& dir);
AppConfig LoadAppConfig(const std::string& user_dir, HkEngine* engine);
bool SaveAppConfig(const std::string& user_dir, const AppConfig& cfg);
bool SaveActiveSchema(const std::string& user_dir, const std::string& schema_id);
void ApplyConfigToSession(HkSession* session, const AppConfig& cfg,
                          const std::string& schema_id, bool private_mode = false);
std::optional<SchemaPrefs> FindSchemaPrefs(const AppConfig& cfg, const std::string& schema_id);

}  // namespace hkrime::win
