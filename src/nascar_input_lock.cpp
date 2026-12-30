// [inputlock] The ReXGlue SDK at bd833a2 renews its controller list inside every XamInput* call without a lock, and
// this game asks from more than one thread: after a few minutes two of them met there and the game closed (access
// violation in InputSystem::RefreshDevices). So the game's controller calls go one at a time.
#include <mutex>

#include <rex/ppc/context.h>
#include <rex/ppc/func.h>

#include <Windows.h>

namespace {
std::recursive_mutex g_input;
PPCFunc* Original(const char* name) {
  return reinterpret_cast<PPCFunc*>(GetProcAddress(GetModuleHandleW(L"rexruntime.dll"), name));
}
}  // namespace

#define NASCAR_LOCKED_INPUT(name)                      \
  REX_EXTERN(name) {                                   \
    static PPCFunc* const original = Original(#name);  \
    std::lock_guard lock(g_input);                     \
    original(ctx, base);                               \
  }

NASCAR_LOCKED_INPUT(__imp__XamInputGetCapabilities)
NASCAR_LOCKED_INPUT(__imp__XamInputGetState)
NASCAR_LOCKED_INPUT(__imp__XamInputSetState)
NASCAR_LOCKED_INPUT(__imp__XamInputGetKeystrokeEx)
