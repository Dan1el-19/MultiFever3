// Test double for mf3_bridge.dll: records that the proxy loaded it.
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE /*instance*/, DWORD reason, LPVOID /*reserved*/) {
  if (reason == DLL_PROCESS_ATTACH) SetEnvironmentVariableW(L"MF3_FAKE_BRIDGE", L"loaded");
  return TRUE;
}
