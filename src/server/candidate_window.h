#pragma once

#include <d2d1.h>
#include <dwrite.h>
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
  int SymbolColumns() const;
  int VisiblePanelRows() const;

  HWND hwnd_ = nullptr;
  ID2D1Factory* d2d_factory_ = nullptr;
  ID2D1HwndRenderTarget* rt_ = nullptr;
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
  float tabs_total_width_ = 0.0f;
  int symbol_cols_ = 7;
  int scroll_top_row_ = 0;
  int last_highlighted_ = -1;
  int prev_active_tab_ = -1;
  D2D1_RECT_F panel_viewport_{};
  float row_height_ = 30.0f;
  int win_w_ = 260;
  int win_h_ = 160;
};

}  // namespace hkrime::win
