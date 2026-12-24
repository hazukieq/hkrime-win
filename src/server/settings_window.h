#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/config.h"
#include "common/schema_meta.h"

namespace hkrime::win {

struct SchemaListEntry {
  std::string id;
  std::wstring name;
  bool enabled = false;
  bool active = false;
  int support_level = 2;  // HkDesktopSupport
};

struct SettingsCallbacks {
  std::function<AppConfig()> get_config;
  std::function<std::vector<SchemaListEntry>()> list_schemas;
  std::function<void(const AppConfig&)> apply_config;
  std::function<void(const std::string& color_scheme, const std::string& color_mode)> apply_theme;
  std::function<void(const std::string&)> select_active_schema;
  std::function<void(bool full)> trigger_deploy;
  std::function<std::wstring()> get_user_dir_w;
};

// Modern Direct2D/DirectWrite Settings window.
// Pages and controls mirror hkrime-ibus (ibus-setup-hkrime):
//   常规 / 方案(+方案详情) / 候选窗 / 主题 / 资源
// Deliberately excludes the legacy Rime cursor_type option.
class SettingsWindow {
 public:
  SettingsWindow() = default;
  ~SettingsWindow();

  void Show(HINSTANCE hinst, SettingsCallbacks cb, int initial_page = -1);
  void RefreshFromConfig();
  void PostRefresh();
  void Close();
  HWND hwnd() const { return hwnd_; }

 private:
  struct HitRegion {
    int id = 0;
    D2D1_RECT_F rect{};
  };

  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);

  bool EnsureRenderTarget();
  void DiscardRenderTarget();
  void LoadBrandIcon();
  void Paint();
  void ReloadFromCallbacks(bool reload_meta = true);
  void SyncSchemasFromCallbacks(bool reload_meta = false);
  void RefreshCachedResources();
  void StartDeployAsync(bool full, const std::wstring& done_toast);
  void ApplyConfigChange();
  void ApplyThemeChange();
  void SetToast(const std::wstring& msg);
  void ShowSchemaDetail(const std::string& id);
  const SchemaMeta& CurrentSchemaMeta() const;

  float PxToDip(int v) const { return static_cast<float>(v) * 96.0f / static_cast<float>(dpi_ > 0 ? dpi_ : 96); }
  float DipToPx(float v) const { return v * static_cast<float>(dpi_ > 0 ? dpi_ : 96) / 96.0f; }
  void AddHit(int id, float x, float y, float w, float h);
  int HitTest(float dip_x, float dip_y) const;
  void OnClick(int id);

  void PaintSidebar();
  void PaintTitleBarControls();
  void PaintFooter();
  void PaintPageHeader(const std::wstring& title, const std::wstring& subtitle);
  void PaintGeneralPage();
  void PaintSchemasPage();
  void PaintSchemaDetailPage();
  void PaintCandidatePage();
  void PaintThemesPage();
  void PaintResourcesPage();
  void PaintResourcePopup();
  void PaintToast();
  void StartSchemaInstall();
  void StartModelDownload(int model_index);
  void StartTsfRegister();

  void FillRound(float x, float y, float w, float h, float radius, uint32_t rgb, float alpha = 1.0f);
  void FillGradientRound(float x, float y, float w, float h, float radius,
                         uint32_t rgb0, float alpha0, uint32_t rgb1, float alpha1,
                         bool vertical = false);
  void DrawBannerArt(float x, float y, float w, float h, int kind);
  void StrokeRound(float x, float y, float w, float h, float radius, uint32_t rgb,
                   float width = 1.0f, float alpha = 1.0f);
  void DrawCard(float x, float y, float w, float h);
  void DrawText(const std::wstring& text, float x, float y, float w, float h,
                IDWriteTextFormat* fmt, uint32_t rgb,
                DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                float alpha = 1.0f);
  float MeasureTextHeight(const std::wstring& text, float width,
                          IDWriteTextFormat* fmt) const;
  void DrawToggle(float x, float y, bool on);
  void DrawSegmented(float x, float y, float w, float h,
                     const std::vector<std::wstring>& opts, int selected,
                     const std::vector<int>& hit_ids, bool disabled = false);
  void DrawStepper(float x, float y, int value, int dec_id, int inc_id);
  void DrawBadge(float x, float y, float w, float h, const std::wstring& glyph,
                 uint32_t bg, uint32_t fg, float radius = 8.0f);
  void DrawMiniCandidate(float x, float y, float w, float h, const ThemePalette& pal,
                         bool horizontal, const std::string& comment_mode, int page_size,
                         bool preview_style, float scale);

  HINSTANCE hinst_ = nullptr;
  HWND hwnd_ = nullptr;
  int dpi_ = 96;
  int cur_page_ = 0;
  std::vector<HitRegion> hits_;
  int hovered_id_ = 0;
  bool mouse_tracking_ = false;
  bool dirty_ = false;
  bool suppress_callbacks_ = false;
  ULONGLONG toast_until_ = 0;
  std::wstring toast_text_;

  std::string detail_schema_id_;
  float detail_scroll_ = 0.0f;
  float detail_max_scroll_ = 0.0f;
  float schema_scroll_ = 0.0f;
  float schema_max_scroll_ = 0.0f;
  float theme_scroll_ = 0.0f;
  float theme_max_scroll_ = 0.0f;
  int resource_popup_ = 0;  // 0 none, 1 schemes, 2 models

  // Cached resource/system state (never queried on every Paint frame).
  bool cached_sys_dark_ = false;
  bool cached_tsf_ok_ = false;
  bool cached_schemas_ok_ = false;
  bool cached_model_ok_[2] = {false, false};
  uintmax_t cached_model_sz_[2] = {0, 0};
  std::vector<std::filesystem::path> cached_model_paths_;
  std::atomic<bool> deploy_busy_{false};
  std::wstring deploy_done_toast_;

  std::atomic<bool> ob_busy_{false};
  std::atomic<bool> ob_cancel_{false};
  std::atomic<float> ob_progress_{0.0f};
  std::mutex ob_mu_;
  std::wstring ob_status_;
  std::wstring ob_done_toast_;
  bool ob_done_need_deploy_ = false;

  ID2D1Factory* d2d_factory_ = nullptr;
  ID2D1HwndRenderTarget* rt_ = nullptr;
  ID2D1SolidColorBrush* solid_brush_ = nullptr;
  ID2D1Bitmap* brand_icon_ = nullptr;
  IDWriteFactory* dw_factory_ = nullptr;

  IDWriteTextFormat* fmt_title_ = nullptr;
  IDWriteTextFormat* fmt_subtitle_ = nullptr;
  IDWriteTextFormat* fmt_section_ = nullptr;
  IDWriteTextFormat* fmt_body_ = nullptr;
  IDWriteTextFormat* fmt_body_bold_ = nullptr;
  IDWriteTextFormat* fmt_small_ = nullptr;
  IDWriteTextFormat* fmt_small_wrap_ = nullptr;
  IDWriteTextFormat* fmt_brand_ = nullptr;
  IDWriteTextFormat* fmt_icon_ = nullptr;
  IDWriteTextFormat* fmt_preview_ = nullptr;
  IDWriteTextFormat* fmt_preview_sm_ = nullptr;
  IDWriteTextFormat* fmt_large_ = nullptr;

  SettingsCallbacks cb_;
  AppConfig cfg_;
  std::vector<SchemaListEntry> schemas_;
  std::unordered_map<std::string, SchemaMeta> schema_metas_;
  mutable SchemaMeta detail_meta_;

  ThemePalette app_pal_{};
  bool dark_ui_ = false;
  uint32_t c_bg_ = 0;
  uint32_t c_sidebar_ = 0;
  uint32_t c_card_ = 0;
  uint32_t c_border_ = 0;
  uint32_t c_text_ = 0;
  uint32_t c_text2_ = 0;
  uint32_t c_muted_ = 0;
  uint32_t c_hover_ = 0;
  uint32_t c_control_ = 0;
  uint32_t c_toggle_off_ = 0;
  uint32_t c_accent_ = 0;
};

}  // namespace hkrime::win
