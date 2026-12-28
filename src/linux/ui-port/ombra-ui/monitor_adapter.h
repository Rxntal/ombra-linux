// Linux's stand-in for src/ombra-ui/monitor_adapter.h (this folder comes first on the include path): the
// window is drawn on the CPU, so there is no graphics card to match to a monitor.
#pragma once
#include <dxgi1_2.h>
#include <wrl/client.h>
namespace ombra_ui {
inline Microsoft::WRL::ComPtr<IDXGIAdapter1> AdapterForMonitor(HMONITOR) { return nullptr; }
}  // namespace ombra_ui
