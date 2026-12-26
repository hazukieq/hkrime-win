#pragma once

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <windows.h>

#include <string>
#include <vector>

#include "common/config.h"
#include "common/ipc_protocol.h"

namespace hkrime::win {

struct CandidateDisplayItem {
  std::wstring text;
  std::wstring comment;
  std::wstring badge;
  bool muted = false;
};

struct CandidateUiState {
  bool visible = false;
  PanelKind panel = PanelKind::kNone;
  bool horizontal = true;
  bool menu_badge_pill = false;
  bool mode_toast_ascii = false;
  std::wstring mode_toast;  // Non-empty => compact floating 中/英 pill with auto-hide
  std::string comment_mode = "auto";
  std::wstring preedit;
  std::wstring page_label;
  std::wstring footer_hint;
  std::vector<std::wstring> tabs;
  int active_tab = 0;
  std::vector<CandidateDisplayItem> items;
  int highlighted = 0;
  RECT caret_rect{160, 160, 162, 184};
  ThemePalette palette = ResolveThemePalette("default", "auto");
};

inline constexpr UINT kWmUpdateCandidateUi = WM_APP + 101;
inline constexpr UINT kWmOpenSettings = WM_APP + 102;
inline constexpr UINT kWmTrayIcon = WM_APP + 103;
// wParam: 1=panel tab clicked (lParam=tab index), 2=wheel (lParam=delta).
inline constexpr UINT kWmCandidateAction = WM_APP + 104;

// Per-Monitor V2 Direct2D/DirectWrite floating candidate & tool panel popup.
// Applies ibus-hkrime ThemePalette and Android external-mode panel layout parity.
class CandidateWindow {
 public:
  CandidateWindow() = default;
  ~CandidateWindow();

  bool Create(HINSTANCE hinst);
  void Destroy();
  HWND hwnd() const { return hwnd_; }

  void ApplyState(const CandidateUiState& state);

 private:
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
  bool EnsureResources();
  void DiscardResources();
  void Paint();
  void ResizeAndPosition();
  void RebuildLayout();
  float MeasureTextWidth(const std::wstring& s, IDWriteTextFormat* fmt) const;
  std::wstring FitTailWithEllipsis(const std::wstring& s, IDWriteTextFormat* fmt,
                                   float max_w) const;
  void DrawClippedText(const std::wstring& text, IDWriteTextFormat* fmt,
                       const D2D1_RECT_F& rc, uint32_t rgb, float alpha = 1.0f);
  void DrawMarqueeText(const std::wstring& text, IDWriteTextFormat* fmt,
                       const D2D1_RECT_F& rc, float full_w, uint32_t rgb, float alpha = 1.0f);
  void StopMarquee();
  void SyncMarqueeState();
  int SymbolColumns() const;
  int VisiblePanelRows() const;

  HWND hwnd_ = nullptr;
  ID2D1Factory1* d2d_factory_ = nullptr;
  ID3D11Device* d3d_device_ = nullptr;
  IDXGIDevice* dxgi_device_ = nullptr;
  ID2D1Device* d2d_device_ = nullptr;
  ID2D1DeviceContext* d2d_ctx_ = nullptr;
  IDXGISwapChain1* swap_chain_ = nullptr;
  IDCompositionDevice* dcomp_device_ = nullptr;
  IDCompositionTarget* dcomp_target_ = nullptr;
  IDCompositionVisual* dcomp_visual_ = nullptr;
  ID2D1HwndRenderTarget* hwnd_rt_ = nullptr;
  ID2D1RenderTarget* rt_ = nullptr;
  bool use_dcomp_ = false;
  ID2D1SolidColorBrush* solid_brush_ = nullptr;
  IDWriteFactory* dw_factory_ = nullptr;
  IDWriteTextFormat* fmt_preedit_ = nullptr;
  IDWriteTextFormat* fmt_page_ = nullptr;
  IDWriteTextFormat* fmt_cand_ = nullptr;
  IDWriteTextFormat* fmt_index_ = nullptr;
  IDWriteTextFormat* fmt_comment_ = nullptr;
  IDWriteTextFormat* fmt_hint_ = nullptr;
  IDWriteTextFormat* fmt_emoji_ = nullptr;
  IDWriteTextFormat* fmt_emoji_small_ = nullptr;

  CandidateUiState state_;
  std::vector<float> horiz_item_widths_;
  std::vector<std::wstring> effective_comments_;
  bool has_any_overflow_ = false;
  bool marquee_delay_pending_ = false;
  bool marquee_running_ = false;
  ULONGLONG marquee_start_ms_ = 0;
  std::wstring marquee_sig_;
  float tabs_total_width_ = 0.0f;
  int symbol_cols_ = 7;
  int scroll_top_row_ = 0;
  int last_highlighted_ = -1;
  int prev_active_tab_ = -1;
  D2D1_RECT_F panel_viewport_{};
  float row_height_ = 30.0f;
  int win_x_ = -1000000;
  int win_y_ = -1000000;
  int win_w_ = 260;
  int win_h_ = 160;
  UINT last_dpi_ = 0;
};

}  // namespace hkrime::win
