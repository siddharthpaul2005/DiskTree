#include "disktree/platform/hardware.hpp"

#include <algorithm>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi.h>
#endif

namespace disktree::platform {

#ifdef _WIN32
namespace {

std::string narrow(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string s(size_t(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::vector<Gpu> gpus() {
    std::vector<Gpu> out;
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory)
        return out;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(adapter->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            Gpu g;
            g.name = narrow(d.Description);
            g.vram = uint64_t(d.DedicatedVideoMemory);
            // Integrated graphics report little dedicated memory (usually under 1 GB)
            g.integrated = g.vram < (1ull << 30);
            out.push_back(std::move(g));
        }
        adapter->Release();
    }
    factory->Release();
    std::stable_sort(out.begin(), out.end(), [](const Gpu& a, const Gpu& b) { return a.vram > b.vram; });
    return out;
}

}  // namespace
#endif

Hardware detect_hardware() {
    Hardware h;
    h.threads = std::max(1u, std::thread::hardware_concurrency());
#ifdef _WIN32
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        h.ram_total = ms.ullTotalPhys;
        h.ram_free  = ms.ullAvailPhys;
    }
    h.avx2   = IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) != FALSE;
    h.avx512 = IsProcessorFeaturePresent(PF_AVX512F_INSTRUCTIONS_AVAILABLE) != FALSE;
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    h.arm64 = si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
    SYSTEM_POWER_STATUS ps{};
    if (GetSystemPowerStatus(&ps)) h.on_battery = ps.ACLineStatus == 0;
    h.gpus = gpus();
#endif
    return h;
}

} // namespace disktree::platform
