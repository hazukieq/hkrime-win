#pragma once

#include <msctf.h>
#include <windows.h>

#include <atomic>
#include <string>

#include "tsf/inproc_candidate_window.h"
#include "tsf/pipe_client.h"

namespace hkrime::win {

void DllAddRef();
void DllRelease();

class HkrimeTextService final : public ITfTextInputProcessorEx,
                                public ITfKeyEventSink,
                                public ITfThreadMgrEventSink,
                                public ITfCompositionSink,
                                public ITfTextLayoutSink {
 public:
  explicit HkrimeTextService(HINSTANCE hinst);
  ~HkrimeTextService();

  // IUnknown
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
  STDMETHODIMP_(ULONG) AddRef() override;
  STDMETHODIMP_(ULONG) Release() override;

  // ITfTextInputProcessor / Ex
  STDMETHODIMP Activate(ITfThreadMgr* ptim, TfClientId tid) override;
  STDMETHODIMP Deactivate() override;
  STDMETHODIMP ActivateEx(ITfThreadMgr* ptim, TfClientId tid, DWORD flags) override;

  // ITfKeyEventSink
  STDMETHODIMP OnSetFocus(BOOL foreground) override;
  STDMETHODIMP OnTestKeyDown(ITfContext* pic, WPARAM wparam, LPARAM lparam, BOOL* eaten) override;
  STDMETHODIMP OnTestKeyUp(ITfContext* pic, WPARAM wparam, LPARAM lparam, BOOL* eaten) override;
  STDMETHODIMP OnKeyDown(ITfContext* pic, WPARAM wparam, LPARAM lparam, BOOL* eaten) override;
  STDMETHODIMP OnKeyUp(ITfContext* pic, WPARAM wparam, LPARAM lparam, BOOL* eaten) override;
  STDMETHODIMP OnPreservedKey(ITfContext* pic, REFGUID rguid, BOOL* eaten) override;

  // ITfThreadMgrEventSink
  STDMETHODIMP OnInitDocumentMgr(ITfDocumentMgr* pdim) override { return S_OK; }
  STDMETHODIMP OnUninitDocumentMgr(ITfDocumentMgr* pdim) override { return S_OK; }
  STDMETHODIMP OnSetFocus(ITfDocumentMgr* pdimFocus, ITfDocumentMgr* pdimPrevFocus) override;
  STDMETHODIMP OnPushContext(ITfContext* pic) override { return S_OK; }
  STDMETHODIMP OnPopContext(ITfContext* pic) override { return S_OK; }

  // ITfCompositionSink
  STDMETHODIMP OnCompositionTerminated(TfEditCookie ecWrite, ITfComposition* pComposition) override;

  // ITfTextLayoutSink
  STDMETHODIMP OnLayoutChange(ITfContext* pic, TfLayoutCode lcode, ITfContextView* pView) override;

  // Called by internal EditSession
  void ApplyEditResult(TfEditCookie ec, ITfContext* pic, const IpcReply& reply);
  bool QueryCaretRectInSession(TfEditCookie ec, ITfContext* pic,
                               ITfContextView* opt_view, ITfRange* opt_range);

 private:
  bool ShouldEatKey(WPARAM vk, uint32_t* out_keyval, uint32_t* out_mods,
                    PanelKind* out_panel = nullptr) const;
  bool SyncCaretFromContext(ITfContext* pic, bool sync_only);
  void SyncCaretFallback();
  void SendCaretRect(HWND ref_hwnd, RECT rc);
  void EndComposition(TfEditCookie ec);
  static LRESULT CALLBACK HelperWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  void CreateHelperWindow();
  void DestroyHelperWindow();
  void UpdatePollTimer();
  void PollPending();
  uint32_t HelperHwndU32() const;
  void SetActiveContext(ITfContext* pic);
  void CaptureContextFromDocument(ITfDocumentMgr* dim);
  void ResolveActiveContext();
  void CommitPendingText(const std::string& text);
  void SyncInprocPopup();

  std::atomic<LONG> ref_{1};
  HINSTANCE hinst_ = nullptr;
  ITfThreadMgr* thread_mgr_ = nullptr;
  TfClientId client_id_ = TF_CLIENTID_NULL;
  DWORD thread_mgr_sink_cookie_ = TF_INVALID_COOKIE;
  DWORD text_layout_sink_cookie_ = TF_INVALID_COOKIE;
  ITfComposition* composition_ = nullptr;
  ITfContext* context_ = nullptr;
  HWND helper_hwnd_ = nullptr;
  UINT wm_commit_ready_ = 0;
  bool poll_timer_ = false;
  bool foreground_ = false;
  bool has_valid_tsf_caret_ = false;
  bool has_sent_caret_ = false;
  RECT last_sent_caret_{0, 0, 0, 0};
  UINT poll_interval_ = 0;
  bool composing_ = false;
  bool panel_open_ = false;
  bool ascii_mode_ = false;
  bool shift_alone_ = false;
  bool inproc_ui_mode_ = false;
  InprocCandidateWindow inproc_popup_;
  PipeClient pipe_;
};

}  // namespace hkrime::win
