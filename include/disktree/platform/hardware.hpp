#pragma once
// What this PC can run: memory, processor features and graphics cards. The
// built-in AI uses it to offer only a model that will run well here.

#include <cstdint>
#include <string>
#include <vector>

namespace disktree::platform {

struct Gpu {
    std::string name;
    uint64_t    vram = 0;          // dedicated video memory, bytes
    bool        integrated = false; // shares system memory (little or no dedicated VRAM)
};

struct Hardware {
    uint64_t ram_total = 0;   // bytes
    uint64_t ram_free  = 0;   // available right now
    unsigned threads   = 0;   // logical processors
    bool     avx2      = false;
    bool     avx512    = false;
    bool     arm64     = false;
    bool     on_battery = false;
    std::vector<Gpu> gpus;    // real adapters only, biggest VRAM first
};

Hardware detect_hardware();

} // namespace disktree::platform
