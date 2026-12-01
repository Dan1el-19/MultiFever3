// Test double for a chained version.dll: answers with a value no real file has.
#include <windows.h>

extern "C" __declspec(dllexport) DWORD WINAPI mf3_fake_size(LPCWSTR /*file*/, LPDWORD /*handle*/) {
  return 4242;
}
