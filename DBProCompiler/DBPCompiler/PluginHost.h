// PluginHost.h — builds validated v1 host services from legacy core pieces.
//
// The host side of DbpPluginAbi.h: adapts the Core's string allocator
// (legacy CreateDeleteString contract: size>0 allocates a writable buffer
// whose address IS the handle, size==0 releases) and an error sink into the
// narrow, versioned DbpHostServices table handed to plugins. No DLLs, no
// globals: all host state travels through an explicit context pointer.
#pragma once

#include "DbpPluginAbi.h"

#include <cstdint>
#include <string>

namespace dbp {
namespace plugin {

// Binary-compatible with PTR_FuncCreateStr (void(*)(DWORD_PTR*, DWORD))
// on x64; asserted where it is reinterpreted at the boundary.
using LegacyCreateStringFn = void (*)(uint64_t* handle, uint32_t size);

// Host-side error sink: receives v1 reports with the caller-supplied context.
using HostReportFn = void (*)(int32_t code, const char* message, void* context);

struct PluginHostCore {
    LegacyCreateStringFn createDelete = nullptr;
    HostReportFn report = nullptr;
    void* reportContext = nullptr;
};

struct HostServicesResult {
    bool ok = false;
    DbpHostServices services{};
    std::string detail;
};

// Fails closed when any host piece is missing; the returned services borrow
// `core` (it must outlive every plugin call — typically a game-boot member).
HostServicesResult MakeHostServices(PluginHostCore* core);

// Convenience form that fills the report pair before delegating.
inline HostServicesResult MakeHostServices(PluginHostCore* core,
                                           HostReportFn report,
                                           void* reportContext) {
    if (core != nullptr) {
        core->report = report;
        core->reportContext = reportContext;
    }
    return MakeHostServices(core);
}

} // namespace plugin
} // namespace dbp
