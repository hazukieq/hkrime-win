#include <cassert>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>

#include "common/config.h"

namespace {

std::filesystem::path MakeTempDir() {
  const auto base = std::filesystem::temp_directory_path() / "hkrime_win_settings_config_test";
  std::error_code ec;
  std::filesystem::remove_all(base, ec);
  std::filesystem::create_directories(base, ec);
  return base;
}

void TestConfigRoundTrip() {
  const auto dir = MakeTempDir();
  const std::string dir_str = dir.string();

  hkrime::win::AppConfig cfg;
  cfg.color_scheme = "dark";
  cfg.color_mode = "dark";
  cfg.horizontal = false;
  cfg.inline_preedit = false;
  cfg.preedit_style = "preview";
  cfg.comment_mode = "show";
  cfg.page_size = 8;
  cfg.enabled_schemas = {"hakka", "rime_ice", "wubi86"};
  cfg.traditional = true;
  cfg.emoji = false;
  cfg.kaomoji = false;
  cfg.custom_phrase = false;
  cfg.english_mix = false;
  cfg.quick_menu = false;
  cfg.grammar = false;
  cfg.neural_lm = false;
  cfg.fuzzy_mn = true;
  cfg.fuzzy_pt = true;
  cfg.fuzzy_nng = true;
  cfg.typo_corrections = true;
  cfg.custom_fuzzy_rules = "~n=l";
  cfg.sync_dir = "D:\\OneDrive\\hkrime-sync";
  cfg.device_id = "win-unit-test";

  hkrime::win::SchemaPrefs hakka_ov;
  hakka_ov.custom_fuzzy_rules = "~f=h, @gn>ng";
  cfg.schemas["hakka"] = hakka_ov;

  hkrime::win::SchemaPrefs wubi_ov;
  wubi_ov.auto_select = true;
  wubi_ov.completion = false;
  wubi_ov.max_code_length = 4;
  cfg.schemas["wubi86"] = wubi_ov;

  assert(hkrime::win::SaveAppConfig(dir_str, cfg));
  assert(hkrime::win::SaveActiveSchema(dir_str, "rime_ice"));

  const auto loaded = hkrime::win::LoadAppConfig(dir_str, nullptr);
  assert(loaded.color_scheme == "dark");
  assert(loaded.color_mode == "dark");
  assert(loaded.horizontal == false);
  assert(loaded.inline_preedit == false);
  assert(loaded.preedit_style == "preview");
  assert(loaded.comment_mode == "show");
  assert(loaded.page_size == 8);
  assert(loaded.enabled_schemas == cfg.enabled_schemas);
  assert(loaded.traditional == true);
  assert(loaded.emoji == false);
  assert(loaded.kaomoji == false);
  assert(loaded.custom_phrase == false);
  assert(loaded.english_mix == false);
  assert(loaded.quick_menu == false);
  assert(loaded.grammar == false);
  assert(loaded.neural_lm == false);
  assert(loaded.fuzzy_mn == true);
  assert(loaded.fuzzy_pt == true);
  assert(loaded.fuzzy_nng == true);
  assert(loaded.typo_corrections == true);
  assert(loaded.custom_fuzzy_rules == "~n=l");
  assert(loaded.sync_dir == "D:\\OneDrive\\hkrime-sync");
  assert(loaded.device_id == "win-unit-test");
  assert(loaded.active_schema == "rime_ice");

  const auto ov = hkrime::win::FindSchemaPrefs(loaded, "wubi86");
  assert(ov.has_value());
  assert(ov->auto_select.has_value() && *ov->auto_select == true);
  assert(ov->completion.has_value() && *ov->completion == false);
  assert(ov->max_code_length.has_value() && *ov->max_code_length == 4);

  const auto hov = hkrime::win::FindSchemaPrefs(loaded, "hakka");
  assert(hov.has_value());
  assert(hov->custom_fuzzy_rules.has_value() && *hov->custom_fuzzy_rules == "~f=h, @gn>ng");

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

void TestThemesResolve() {
  const auto& builtins = hkrime::win::GetThemeOptions();
  assert(!builtins.empty());
  for (const auto& opt : builtins) {
    const auto light = hkrime::win::ResolveThemePalette(opt.id, "light");
    const auto dark = hkrime::win::ResolveThemePalette(opt.id, "dark");
    assert(light.id != nullptr);
    assert(dark.id != nullptr);
    assert(light.bg != light.text);
    assert(dark.bg != dark.text);
  }
}

}  // namespace

int main() {
  TestConfigRoundTrip();
  TestThemesResolve();
  std::cout << "hkrime_win_settings_test passed: config round-trip (sync/quick_menu/overrides) & themes.\n";
  return 0;
}
