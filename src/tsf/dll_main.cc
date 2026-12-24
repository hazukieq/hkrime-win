#include <windows.h>

// M2 placeholder: ultra-thin TSF COM text service DLL entrypoints.
// Will implement ITfTextInputProcessorEx, ITfKeyEventSink, and ITfCompositionSink
// forwarding key events to HkrimeServer.exe over Named Pipe.

HINSTANCE g_hinst = nullptr;

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_hinst = hinst;
    ::DisableThreadLibraryCalls(hinst);
  }
  return TRUE;
}

STDAPI DllCanUnloadNow() { return S_OK; }

STDAPI DllGetClassObject(REFCLSID, REFIID, LPVOID* ppv) {
  if (ppv) *ppv = nullptr;
  return CLASS_E_CLASSNOTAVAILABLE;
}

STDAPI DllRegisterServer() { return S_OK; }

STDAPI DllUnregisterServer() { return S_OK; }
