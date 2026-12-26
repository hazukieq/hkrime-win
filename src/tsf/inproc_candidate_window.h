#pragma once

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace hkrime::win {

// Lightweight pure-GDI in-process candidate/toast popup hosted inside Immersive
// / AppContainer processes (e.g. Windows Search SearchApp.exe / SearchHost.exe,
// Start Menu, UWP apps). Because it is created inside the host process and owned
// by the host's foreground HWND, Windows places it in the host's Immersive
// Z-order band (above Search), without requiring Authenticode uiAccess signing.
class InprocCandidateWindow {
 public:
  InprocCandidateWindow() = default;
  ~InprocCandidateWindow() { Destroy(); }

  void SetInstance(HINSTANCE hinst) { hinst_ = hinst; }

  void Destroy() {
    if (hwnd_) {
      ::KillTimer(hwnd_, kToastTimerId);
      ::DestroyWindow(hwnd_);
      hwnd_ = nullptr;
    }
  }

  void Hide() {
    visible_ = false;
    mode_toast_.clear();
    if (hwnd_) {
      ::KillTimer(hwnd_, kToastTimerId);
      ::ShowWindow(hwnd_, SW_HIDE);
    }
  }

  void ApplySerialized(const std::string& data, RECT caret_rect, HWND owner_hwnd) {
    if (data.empty()) {
      Hide();
      return;
    }
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= data.size()) {
      size_t nl = data.find('\n', start);
      if (nl == std::string::npos) {
        if (start < data.size()) lines.push_back(data.substr(start));
        break;
      }
      lines.push_back(data.substr(start, nl - start));
      start = nl + 1;
    }
    if (lines.size() < 4) {
      Hide();
      return;
    }

    // Parse header: visible|horizontal|is_dark|highlighted|mode_toast_ascii
    int f_vis = 0, f_horiz = 1, f_dark = 0, f_hi = 0, f_toast_ascii = 0;
    if (sscanf_s(lines[0].c_str(), "%d|%d|%d|%d|%d",
                 &f_vis, &f_horiz, &f_dark, &f_hi, &f_toast_ascii) < 4) {
      Hide();
      return;
    }
    if (!f_vis) {
      Hide();
      return;
    }

    visible_ = true;
    horizontal_ = (f_horiz != 0);
    is_dark_ = (f_dark != 0);
    highlighted_ = f_hi;
    toast_ascii_ = (f_toast_ascii != 0);
    preedit_ = Utf8ToWide(lines[1]);
    page_label_ = Utf8ToWide(lines[2]);
    mode_toast_ = Utf8ToWide(lines[3]);
    items_.clear();
    for (size_t i = 4; i < lines.size(); ++i) {
      if (lines[i].empty()) continue;
      size_t tab = lines[i].find('\t');
      if (tab == std::string::npos) {
        items_.push_back({Utf8ToWide(lines[i]), L""});
      } else {
        items_.push_back({Utf8ToWide(lines[i].substr(0, tab)),
                          Utf8ToWide(lines[i].substr(tab + 1))});
      }
    }

    if (mode_toast_.empty() && preedit_.empty() && items_.empty()) {
      Hide();
      return;
    }

    caret_rect_ = caret_rect;
    if (!EnsureWindow(owner_hwnd)) return;

    ::KillTimer(hwnd_, kToastTimerId);
    LayoutAndShow();
    if (!mode_toast_.empty()) {
      ::SetTimer(hwnd_, kToastTimerId, 950u, nullptr);
    }
  }

 private:
  static constexpr wchar_t kClassName[] = L"HkrimeInprocCandidatePopup";
  static constexpr UINT_PTR kToastTimerId = 1;

  static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
  }

  bool EnsureWindow(HWND owner_hwnd) {
    if (hwnd_ && ::IsWindow(hwnd_)) {
      if (owner_hwnd && ::IsWindow(owner_hwnd) && owner_hwnd != owner_hwnd_) {
        owner_hwnd_ = owner_hwnd;
        ::SetWindowLongPtrW(hwnd_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner_hwnd));
      }
      return true;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
    wc.lpfnWndProc = &InprocCandidateWindow::WndProc;
    wc.hInstance = hinst_;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClassName;
    ::RegisterClassExW(&wc);

    owner_hwnd_ = (owner_hwnd && ::IsWindow(owner_hwnd)) ? owner_hwnd : nullptr;
    hwnd_ = ::CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kClassName, L"HKRIME", WS_POPUP,
        0, 0, 120, 48, owner_hwnd_, nullptr, hinst_, this);
    return hwnd_ != nullptr;
  }

  HFONT CreateUiFont(int px, int weight) const {
    return ::CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
  }

  void LayoutAndShow() {
    POINT pt{caret_rect_.left, caret_rect_.bottom};
    HMONITOR mon = ::MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    UINT dpi = ::GetDpiForWindow(hwnd_);
    if (dpi == 0) dpi = 96;
    const float sc = static_cast<float>(dpi) / 96.0f;
    auto dp = [&](float v) -> int { return std::max(1, static_cast<int>(std::lround(v * sc))); };

    HDC hdc = ::GetDC(hwnd_);
    HFONT f_pre = CreateUiFont(dp(14), FW_SEMIBOLD);
    HFONT f_cand = CreateUiFont(dp(15), FW_NORMAL);
    HFONT f_cmt = CreateUiFont(dp(11), FW_NORMAL);

    auto measure = [&](HFONT f, const std::wstring& s) -> int {
      if (s.empty() || !hdc) return 0;
      HGDIOBJ old = ::SelectObject(hdc, f);
      SIZE sz{};
      ::GetTextExtentPoint32W(hdc, s.c_str(), static_cast<int>(s.size()), &sz);
      ::SelectObject(hdc, old);
      return sz.cx;
    };

    int w = dp(180);
    int h = dp(36);
    if (!mode_toast_.empty()) {
      w = std::clamp(measure(f_pre, mode_toast_) + dp(26), dp(44), dp(120));
      h = dp(26);
    } else {
      const int header_h = (preedit_.empty() && page_label_.empty()) ? dp(6) : dp(32);
      const int pre_w = measure(f_pre, preedit_) + measure(f_cmt, page_label_) + dp(36);
      if (horizontal_) {
        int row_w = dp(16);
        for (size_t i = 0; i < items_.size(); ++i) {
          std::wstring lbl = std::to_wstring(i + 1) + L" " + items_[i].first;
          row_w += measure(f_cand, lbl) + dp(18);
          if (!items_[i].second.empty()) {
            row_w += measure(f_cmt, items_[i].second) + dp(6);
          }
        }
        w = std::clamp(std::max(pre_w, row_w), dp(140), dp(620));
        h = header_h + (items_.empty() ? dp(6) : dp(34)) + dp(6);
      } else {
        int max_row = pre_w;
        for (size_t i = 0; i < items_.size(); ++i) {
          std::wstring lbl = std::to_wstring(i + 1) + L" " + items_[i].first;
          int rw = measure(f_cand, lbl) + dp(30);
          if (!items_[i].second.empty()) rw += measure(f_cmt, items_[i].second) + dp(8);
          max_row = std::max(max_row, rw);
        }
        w = std::clamp(max_row, dp(180), dp(360));
        h = header_h + static_cast<int>(items_.size()) * dp(30) + dp(8);
      }
    }

    ::DeleteObject(f_pre);
    ::DeleteObject(f_cand);
    ::DeleteObject(f_cmt);
    if (hdc) ::ReleaseDC(hwnd_, hdc);

    int x = caret_rect_.left;
    int y = caret_rect_.bottom + dp(6);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon && ::GetMonitorInfoW(mon, &mi)) {
      const RECT& wa = mi.rcWork;
      if (x + w > wa.right) x = wa.right - w - dp(8);
      if (x < wa.left) x = wa.left + dp(8);
      if (y + h > wa.bottom) y = caret_rect_.top - h - dp(6);
      if (y < wa.top) y = wa.top + dp(8);
    }

    win_w_ = w;
    win_h_ = h;
    const int rad = mode_toast_.empty() ? dp(10) : (h / 2);
    HRGN rgn = ::CreateRoundRectRgn(0, 0, w + 1, h + 1, rad * 2, rad * 2);
    if (rgn && ::SetWindowRgn(hwnd_, rgn, TRUE) == 0) ::DeleteObject(rgn);
    ::SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    ::InvalidateRect(hwnd_, nullptr, TRUE);
    ::UpdateWindow(hwnd_);
  }

  void Paint(HDC hdc) {
    UINT dpi = ::GetDpiForWindow(hwnd_);
    if (dpi == 0) dpi = 96;
    const float sc = static_cast<float>(dpi) / 96.0f;
    auto dp = [&](float v) -> int { return std::max(1, static_cast<int>(std::lround(v * sc))); };

    const COLORREF bg = is_dark_ ? RGB(36, 38, 43) : RGB(255, 255, 255);
    const COLORREF border = is_dark_ ? RGB(68, 72, 80) : RGB(214, 219, 226);
    const COLORREF fg = is_dark_ ? RGB(238, 240, 244) : RGB(31, 35, 41);
    const COLORREF muted = is_dark_ ? RGB(154, 160, 166) : RGB(118, 126, 138);
    const COLORREF sel_bg = is_dark_ ? RGB(43, 122, 75) : RGB(27, 138, 76);
    const COLORREF sel_fg = RGB(255, 255, 255);

    RECT full{0, 0, win_w_, win_h_};
    HBRUSH bg_br = ::CreateSolidBrush(bg);
    ::FillRect(hdc, &full, bg_br);
    ::DeleteObject(bg_br);

    HPEN bpen = ::CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_pen = ::SelectObject(hdc, bpen);
    HGDIOBJ old_br = ::SelectObject(hdc, ::GetStockObject(NULL_BRUSH));
    ::RoundRect(hdc, 0, 0, win_w_, win_h_, dp(18), dp(18));
    ::SelectObject(hdc, old_br);
    ::SelectObject(hdc, old_pen);
    ::DeleteObject(bpen);

    ::SetBkMode(hdc, TRANSPARENT);
    HFONT f_pre = CreateUiFont(dp(14), FW_SEMIBOLD);
    HFONT f_cand = CreateUiFont(dp(15), FW_NORMAL);
    HFONT f_cmt = CreateUiFont(dp(11), FW_NORMAL);

    if (!mode_toast_.empty()) {
      const COLORREF pbg = toast_ascii_ ? (is_dark_ ? RGB(44, 44, 46) : RGB(255, 255, 255)) : sel_bg;
      const COLORREF pbd = toast_ascii_ ? (is_dark_ ? RGB(82, 85, 92) : RGB(200, 205, 213)) : sel_bg;
      const COLORREF pfg = toast_ascii_ ? (is_dark_ ? RGB(245, 245, 247) : RGB(29, 29, 31)) : sel_fg;
      HBRUSH pbr = ::CreateSolidBrush(pbg);
      HPEN ppen = ::CreatePen(PS_SOLID, 1, pbd);
      old_br = ::SelectObject(hdc, pbr);
      old_pen = ::SelectObject(hdc, ppen);
      ::RoundRect(hdc, 0, 0, win_w_, win_h_, win_h_, win_h_);
      ::SelectObject(hdc, old_br);
      ::SelectObject(hdc, old_pen);
      ::DeleteObject(pbr);
      ::DeleteObject(ppen);
      HGDIOBJ old_f = ::SelectObject(hdc, f_pre);
      ::SetTextColor(hdc, pfg);
      ::DrawTextW(hdc, mode_toast_.c_str(), -1, &full, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      ::SelectObject(hdc, old_f);
    } else {
      int y = dp(6);
      if (!preedit_.empty() || !page_label_.empty()) {
        HGDIOBJ old_f = ::SelectObject(hdc, f_pre);
        ::SetTextColor(hdc, sel_bg);
        RECT prc{dp(12), y, win_w_ - dp(60), y + dp(22)};
        ::DrawTextW(hdc, preedit_.c_str(), -1, &prc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (!page_label_.empty()) {
          ::SelectObject(hdc, f_cmt);
          ::SetTextColor(hdc, muted);
          RECT lrc{dp(12), y, win_w_ - dp(12), y + dp(22)};
          ::DrawTextW(hdc, page_label_.c_str(), -1, &lrc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        ::SelectObject(hdc, old_f);
        y += dp(26);
        HPEN dpen = ::CreatePen(PS_SOLID, 1, border);
        old_pen = ::SelectObject(hdc, dpen);
        ::MoveToEx(hdc, dp(10), y - dp(2), nullptr);
        ::LineTo(hdc, win_w_ - dp(10), y - dp(2));
        ::SelectObject(hdc, old_pen);
        ::DeleteObject(dpen);
        y += dp(2);
      }

      int x = dp(8);
      for (size_t i = 0; i < items_.size(); ++i) {
        const bool active = (static_cast<int>(i) == highlighted_);
        std::wstring lbl = std::to_wstring(i + 1) + L" " + items_[i].first;
        HGDIOBJ old_f = ::SelectObject(hdc, f_cand);
        SIZE tsz{};
        ::GetTextExtentPoint32W(hdc, lbl.c_str(), static_cast<int>(lbl.size()), &tsz);
        SIZE csz{};
        if (!items_[i].second.empty()) {
          ::SelectObject(hdc, f_cmt);
          ::GetTextExtentPoint32W(hdc, items_[i].second.c_str(),
                                  static_cast<int>(items_[i].second.size()), &csz);
        }
        RECT irc;
        if (horizontal_) {
          int iw = tsz.cx + (csz.cx > 0 ? csz.cx + dp(6) : 0) + dp(14);
          irc = {x, y, std::min(win_w_ - dp(8), x + iw), y + dp(28)};
          x = irc.right + dp(4);
        } else {
          irc = {dp(8), y, win_w_ - dp(8), y + dp(28)};
          y += dp(30);
        }
        if (active) {
          HBRUSH sbr = ::CreateSolidBrush(sel_bg);
          HPEN spen = ::CreatePen(PS_SOLID, 1, sel_bg);
          old_br = ::SelectObject(hdc, sbr);
          old_pen = ::SelectObject(hdc, spen);
          ::RoundRect(hdc, irc.left, irc.top, irc.right, irc.bottom, dp(10), dp(10));
          ::SelectObject(hdc, old_br);
          ::SelectObject(hdc, old_pen);
          ::DeleteObject(sbr);
          ::DeleteObject(spen);
        }
        ::SelectObject(hdc, f_cand);
        ::SetTextColor(hdc, active ? sel_fg : fg);
        RECT trc{irc.left + dp(7), irc.top, irc.right - dp(6), irc.bottom};
        ::DrawTextW(hdc, lbl.c_str(), -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (csz.cx > 0 && irc.left + dp(7) + tsz.cx + dp(6) < irc.right - dp(4)) {
          ::SelectObject(hdc, f_cmt);
          ::SetTextColor(hdc, active ? sel_fg : muted);
          RECT crc{irc.left + dp(7) + tsz.cx + dp(5), irc.top, irc.right - dp(5), irc.bottom};
          ::DrawTextW(hdc, items_[i].second.c_str(), -1, &crc,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        ::SelectObject(hdc, old_f);
      }
    }

    ::DeleteObject(f_pre);
    ::DeleteObject(f_cand);
    ::DeleteObject(f_cmt);
  }

  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    InprocCandidateWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      self = static_cast<InprocCandidateWindow*>(cs->lpCreateParams);
      ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
      self->hwnd_ = hwnd;
    } else {
      self = reinterpret_cast<InprocCandidateWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) return ::DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
      case WM_TIMER:
        if (wp == kToastTimerId) {
          ::KillTimer(hwnd, kToastTimerId);
          if (!self->mode_toast_.empty()) self->Hide();
        }
        return 0;
      case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = ::BeginPaint(hwnd, &ps);
        self->Paint(hdc);
        ::EndPaint(hwnd, &ps);
        return 0;
      }
      case WM_ERASEBKGND:
        return 1;
      case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
      default:
        return ::DefWindowProcW(hwnd, msg, wp, lp);
    }
  }

  HINSTANCE hinst_ = nullptr;
  HWND hwnd_ = nullptr;
  HWND owner_hwnd_ = nullptr;
  int win_w_ = 120;
  int win_h_ = 48;
  bool visible_ = false;
  bool horizontal_ = true;
  bool is_dark_ = false;
  bool toast_ascii_ = false;
  int highlighted_ = 0;
  RECT caret_rect_{200, 200, 202, 224};
  std::wstring preedit_;
  std::wstring page_label_;
  std::wstring mode_toast_;
  std::vector<std::pair<std::wstring, std::wstring>> items_;
};

}  // namespace hkrime::win
