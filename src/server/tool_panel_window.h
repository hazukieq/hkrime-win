#pragma once

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "common/clipboard_store.h"
#include "common/config.h"
#include "common/symbol_repo.h"

namespace hkrime::win {

enum class ToolPanelMode {
  kSymbols = 0,
  kClipboard = 1,
};

struct ToolPanelCallbacks {
  std::function<void(const std::wstring&)> commit;
  std::function<std::vector<ClipboardEntry>()> clipboard_entries;
  std::function<void(int64_t)> clipboard_toggle_pin;
  std::function<void(int64_t)> clipboard_remove;
  std::function<void()> closed;
};

// Desktop tool window for symbols and clipboard history. Mirrors the standalone
// ibus-hkrime tools: ordinary movable top-level window (caption/minimize/close),
// stays open across focus changes, and mouse clicks queue commits for the next
// focused input context.
class ToolPanelWindow {
 public:
  explicit ToolPanelWindow(ToolPanelMode mode) : mode_(mode) {}
  ~ToolPanelWindow();

  bool Create(HINSTANCE hinst, const std::wstring& title);
  void Destroy();
  void SetCallbacks(ToolPanelCallbacks cb);

  void Show(const std::string& user_dir, const ThemePalette& palette, bool dark);
  void Hide();
  void RefreshClipboard();
  void SetClipboardEntries(std::vector<ClipboardEntry> entries);

  HWND hwnd() const { return hwnd_; }
  bool visible() const { return visible_; }
  ToolPanelMode mode() const { return mode_; }

 private:
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);

  bool EnsureRenderTarget();
  void DiscardRenderTarget();
  void CloseRequested();
  void Paint();
  void PaintSymbols();
  void PaintClipboard();

  float PxToDip(int px) const;
  int DipToPx(float dip) const;
  float MeasureTextWidth(const std::wstring& text, IDWriteTextFormat* fmt) const;

  int SymbolColumns() const;
  std::vector<D2D1_RECT_F> SymbolTabRects() const;
  int SymbolVisibleRows() const;
  float SymbolCellWidth() const;
  void OnSymbolClick(float x, float y);
  void OnClipboardClick(float x, float y);
  void OnWheel(int delta);
  void ClampSelection();
  void DrawGlyphCell(const std::wstring& text, IDWriteTextFormat* fmt,
                     const D2D1_RECT_F& rc, uint32_t rgb);

  ToolPanelMode mode_ = ToolPanelMode::kSymbols;
  HWND hwnd_ = nullptr;
  HINSTANCE hinst_ = nullptr;
  ToolPanelCallbacks cb_;
  bool visible_ = false;
  bool placed_ = false;
  int dpi_ = 96;

  ThemePalette palette_ = ResolveThemePalette("default", "auto");
  bool dark_ = false;

  std::string user_dir_;
  std::vector<SymbolCategory> symbols_;
  int sym_cat_ = 0;
  int scroll_row_ = 0;
  int clip_scroll_ = 0;
  int clip_sel_ = 0;
  std::vector<ClipboardEntry> clipboard_;

  ID2D1Factory* d2d_factory_ = nullptr;
  IDWriteFactory* dw_factory_ = nullptr;
  ID2D1HwndRenderTarget* rt_ = nullptr;
  ID2D1SolidColorBrush* solid_brush_ = nullptr;

  IDWriteTextFormat* fmt_body_ = nullptr;
  IDWriteTextFormat* fmt_body_bold_ = nullptr;
  IDWriteTextFormat* fmt_small_ = nullptr;
  IDWriteTextFormat* fmt_symbol_ = nullptr;
  IDWriteTextFormat* fmt_symbol_small_ = nullptr;
};

}  // namespace hkrime::win
