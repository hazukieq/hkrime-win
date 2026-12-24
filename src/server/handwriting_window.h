#pragma once

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>

#include <functional>
#include <atomic>
#include <string>
#include <vector>

#include "common/config.h"

namespace hkrime::win {

struct HandwritingPoint {
  float x = 0.0f;
  float y = 0.0f;
};

struct HandwritingCallbacks {
  // Called after the stroke debounce timer; returns candidates asynchronously
  // through HandwritingWindow::PostCandidates(seq, ...).
  std::function<void(const std::vector<std::vector<HandwritingPoint>>&, int)> recognize;
  // Called when the user picks a candidate with the mouse (or window keys).
  std::function<void(const std::wstring&)> commit;
  // Called when the user closes the pad from the window itself.
  std::function<void()> closed;
};

// Desktop handwriting pad aligned with ibus-hkrime: square Mi-zi-ge canvas on
// the left plus a 3x3 candidate grid on the right. The window is a non-activating
// popup so the target application keeps keyboard focus; the server receives the
// candidate commit request through the queue drained by the TSF poll timer.
class HandwritingWindow {
 public:
  HandwritingWindow() = default;
  ~HandwritingWindow();

  bool Create(HINSTANCE hinst);
  void Destroy();
  void SetCallbacks(HandwritingCallbacks cb);

  void Show(const ThemePalette& palette, bool dark, bool model_ready);
  void Hide();
  void SetPalette(const ThemePalette& palette, bool dark);
  void SetModelReady(bool model_ready);

  // Thread-safe entry used by the recognition worker.
  void PostCandidates(int seq, std::vector<std::wstring> texts,
                      std::vector<std::wstring> readings);

  // Thread-safe actions used by the server pipe thread.
  void QueueClear();
  void QueueUndo();

  HWND hwnd() const { return hwnd_; }
  bool visible() const { return visible_; }
  int CurrentSeq() const { return seq_.load(); }

 private:
  struct CandidateMessage {
    int seq = 0;
    std::vector<std::wstring> texts;
    std::vector<std::wstring> readings;
  };

  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT HandleMessage(UINT msg, WPARAM wp, LPARAM lp);

  bool EnsureRenderTarget();
  void DiscardRenderTarget();
  void DiscardFactories();

  void Paint();
  void PaintCanvas();
  void PaintCandidates();
  void PaintButtons();

  void Clear();
  void Undo();
  void FireRecognize();
  void Pick(int index);
  void ScheduleRecognize();
  void ResizeAndPosition();

  float PxToDip(int px) const;
  int DipToPx(float dip) const;

  bool InCanvas(float x, float y) const;
  bool InUndo(float x, float y) const;
  bool InClear(float x, float y) const;
  int CellAt(float x, float y) const;

  HWND hwnd_ = nullptr;
  HINSTANCE hinst_ = nullptr;
  HandwritingCallbacks cb_;
  bool visible_ = false;
  bool placed_ = false;
  bool model_ready_ = true;
  bool drawing_ = false;
  int dpi_ = 96;

  ThemePalette palette_ = ResolveThemePalette("default", "auto");
  bool dark_ = false;

  std::vector<std::vector<HandwritingPoint>> strokes_;
  std::vector<HandwritingPoint>* active_stroke_ = nullptr;
  std::vector<std::wstring> candidates_;
  std::vector<std::wstring> readings_;
  std::atomic<int> seq_{0};
  bool debounce_active_ = false;

  ID2D1Factory* d2d_factory_ = nullptr;
  IDWriteFactory* dw_factory_ = nullptr;
  ID2D1HwndRenderTarget* rt_ = nullptr;
  ID2D1SolidColorBrush* solid_brush_ = nullptr;
  ID2D1StrokeStyle* stroke_style_ = nullptr;

  IDWriteTextFormat* fmt_title_ = nullptr;
  IDWriteTextFormat* fmt_hint_ = nullptr;
  IDWriteTextFormat* fmt_cand_ = nullptr;
  IDWriteTextFormat* fmt_reading_ = nullptr;
  IDWriteTextFormat* fmt_index_ = nullptr;
  IDWriteTextFormat* fmt_icon_ = nullptr;
  IDWriteTextFormat* fmt_button_ = nullptr;
};

}  // namespace hkrime::win
