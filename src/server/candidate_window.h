#pragma once

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>

#include <string>
#include <vector>

namespace hkrime::win {

struct CandidateDisplayItem {
  std::wstring text;
  std::wstring comment;
};

struct CandidateUiState {
  bool visible = false;
  std::wstring preedit;
  std::wstring schema_label;
  std::vector<CandidateDisplayItem> items;
  int highlighted = 0;
  RECT caret_rect{100, 100, 102, 124};
};

inline constexpr UINT kWmUpdateCandidateUi = WM_APP + 101;

// Per-Monitor V2 Direct2D/DirectWrite floating candidate popup matching HKRIME DESIGN.md (6dp radius).
class CandidateWindow {
 public:
  CandidateWindow() = default;
  ~CandidateWindow();

  bool Create(HINSTANCE hinst);
  void Destroy();
  HWND hwnd() const { return hwnd_; }

  // Called on GUI thread to apply latest state and repaint.
  void ApplyState(const CandidateUiState& state);

 private:
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);
  bool EnsureResources();
  void DiscardResources();
  void Paint();
  void ResizeAndPosition();

  HWND hwnd_ = nullptr;
  ID2D1Factory* d2d_factory_ = nullptr;
  ID2D1HwndRenderTarget* rt_ = nullptr;
  IDWriteFactory* dw_factory_ = nullptr;
  IDWriteTextFormat* fmt_preedit_ = nullptr;
  IDWriteTextFormat* fmt_cand_ = nullptr;
  IDWriteTextFormat* fmt_index_ = nullptr;
  IDWriteTextFormat* fmt_comment_ = nullptr;

  CandidateUiState state_;
  int win_w_ = 240;
  int win_h_ = 160;
};

}  // namespace hkrime::win
