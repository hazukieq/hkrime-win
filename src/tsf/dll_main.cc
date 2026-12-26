#include <msctf.h>
#include <windows.h>

#include <atomic>
#include <string>

#include "tsf/guids.h"
#include "tsf/text_service.h"

namespace {

HINSTANCE g_hinst = nullptr;
std::atomic<LONG> g_dll_refs{0};

}  // namespace

namespace hkrime::win {
void DllAddRef() { ++g_dll_refs; }
void DllRelease() { --g_dll_refs; }
}  // namespace hkrime::win

namespace {

class HkrimeClassFactory final : public IClassFactory {
 public:
  STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_INVALIDARG;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
      *ppv = static_cast<IClassFactory*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  STDMETHODIMP_(ULONG) AddRef() override { return ++g_dll_refs; }
  STDMETHODIMP_(ULONG) Release() override { return --g_dll_refs; }

  STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
    if (outer) return CLASS_E_NOAGGREGATION;
    auto* svc = new hkrime::win::HkrimeTextService(g_hinst);
    HRESULT hr = svc->QueryInterface(riid, ppv);
    svc->Release();
    return hr;
  }
  STDMETHODIMP LockServer(BOOL lock) override {
    if (lock) ++g_dll_refs;
    else --g_dll_refs;
    return S_OK;
  }
};

HkrimeClassFactory g_factory;

const GUID kCategories[] = {
    GUID_TFCAT_TIP_KEYBOARD,
    GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT,
    GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
    GUID_TFCAT_TIPCAP_UIELEMENTENABLED,
};

bool RegisterComServer() {
  wchar_t dll_path[MAX_PATH] = {};
  if (::GetModuleFileNameW(g_hinst, dll_path, MAX_PATH) == 0) return false;

  const std::wstring base = std::wstring(L"CLSID\\") + hkrime::win::kClsidString;
  const std::wstring inproc = base + L"\\InprocServer32";

  HKEY hk = nullptr;
  if (::RegCreateKeyExW(HKEY_CLASSES_ROOT, base.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
    return false;
  }
  ::RegSetValueExW(hk, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(hkrime::win::kServiceName),
                   static_cast<DWORD>((wcslen(hkrime::win::kServiceName) + 1) * sizeof(wchar_t)));
  ::RegCloseKey(hk);

  if (::RegCreateKeyExW(HKEY_CLASSES_ROOT, inproc.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS) {
    return false;
  }
  ::RegSetValueExW(hk, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(dll_path),
                   static_cast<DWORD>((wcslen(dll_path) + 1) * sizeof(wchar_t)));
  static constexpr wchar_t kModel[] = L"Apartment";
  ::RegSetValueExW(hk, L"ThreadingModel", 0, REG_SZ, reinterpret_cast<const BYTE*>(kModel),
                   sizeof(kModel));
  ::RegCloseKey(hk);
  return true;
}

void UnregisterComServer() {
  const std::wstring base = std::wstring(L"CLSID\\") + hkrime::win::kClsidString;
  ::RegDeleteTreeW(HKEY_CLASSES_ROOT, base.c_str());
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_hinst = hinst;
    ::DisableThreadLibraryCalls(hinst);
  }
  return TRUE;
}

STDAPI DllCanUnloadNow() { return (g_dll_refs.load() == 0) ? S_OK : S_FALSE; }

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
  if (!IsEqualCLSID(rclsid, hkrime::win::kClsidHkrimeTextService)) {
    if (ppv) *ppv = nullptr;
    return CLASS_E_CLASSNOTAVAILABLE;
  }
  return g_factory.QueryInterface(riid, ppv);
}

STDAPI DllRegisterServer() {
  if (!RegisterComServer()) return E_FAIL;

  ITfInputProcessorProfileMgr* mgr = nullptr;
  HRESULT hr = ::CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_ITfInputProcessorProfileMgr, reinterpret_cast<void**>(&mgr));
  if (FAILED(hr) || !mgr) return hr;

  wchar_t dll_path[MAX_PATH] = {};
  ::GetModuleFileNameW(g_hinst, dll_path, MAX_PATH);

  // Register under Simplified Chinese (zh-CN = 0x0804).
  hr = mgr->RegisterProfile(
      hkrime::win::kClsidHkrimeTextService,
      0x0804,
      hkrime::win::kGuidHkrimeProfile,
      hkrime::win::kServiceName,
      static_cast<ULONG>(wcslen(hkrime::win::kServiceName)),
      dll_path,
      static_cast<ULONG>(wcslen(dll_path)),
      0,
      nullptr,
      0,
      TRUE,
      0);
  mgr->Release();
  if (FAILED(hr)) return hr;

  ITfCategoryMgr* cat = nullptr;
  if (SUCCEEDED(::CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_ITfCategoryMgr, reinterpret_cast<void**>(&cat))) && cat) {
    for (const auto& g : kCategories) {
      cat->RegisterCategory(hkrime::win::kClsidHkrimeTextService, g,
                            hkrime::win::kClsidHkrimeTextService);
    }
    cat->Release();
  }
  return S_OK;
}

STDAPI DllUnregisterServer() {
  ITfCategoryMgr* cat = nullptr;
  if (SUCCEEDED(::CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_ITfCategoryMgr, reinterpret_cast<void**>(&cat))) && cat) {
    for (const auto& g : kCategories) {
      cat->UnregisterCategory(hkrime::win::kClsidHkrimeTextService, g,
                              hkrime::win::kClsidHkrimeTextService);
    }
    cat->Release();
  }

  ITfInputProcessorProfileMgr* mgr = nullptr;
  if (SUCCEEDED(::CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_ITfInputProcessorProfileMgr,
                                   reinterpret_cast<void**>(&mgr))) && mgr) {
    mgr->UnregisterProfile(hkrime::win::kClsidHkrimeTextService, 0x0804,
                           hkrime::win::kGuidHkrimeProfile, 0);
    mgr->Release();
  }
  UnregisterComServer();
  return S_OK;
}
