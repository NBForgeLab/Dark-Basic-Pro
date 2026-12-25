// PluginHost.cpp — v1 host-services adapters over the legacy core.
#include "PluginHost.h"

#include <cstring>

namespace dbp {
namespace plugin {

namespace {

DbpStatus CreateAdapter(void* context, DbpStringHandle* out, const char* utf8) {
    const auto* core = static_cast<const PluginHostCore*>(context);
    if (core == nullptr || core->createDelete == nullptr || out == nullptr ||
        utf8 == nullptr) {
        return kDbpErrInvalidArg;
    }
    const size_t len = std::strlen(utf8) + 1;
    if (len > UINT32_MAX) {
        return kDbpErrInvalidArg;
    }
    uint64_t handle = 0;
    core->createDelete(&handle, static_cast<uint32_t>(len));
    if (handle == 0) {
        return kDbpErrInvalidArg;
    }
    // Legacy contract (cf. dbReturnString in globstruct.h): the handle IS a
    // writable buffer of the requested size.
    std::memcpy(reinterpret_cast<void*>(handle), utf8, len);
    *out = handle;
    return kDbpOk;
}

DbpStatus DeleteAdapter(void* context, DbpStringHandle handle) {
    const auto* core = static_cast<const PluginHostCore*>(context);
    if (core == nullptr || core->createDelete == nullptr || handle == 0) {
        return kDbpErrInvalidArg;
    }
    uint64_t owned = handle;
    core->createDelete(&owned, 0);
    return kDbpOk;
}

void ReportAdapter(void* context, int32_t code, const char* message) {
    const auto* core = static_cast<const PluginHostCore*>(context);
    if (core == nullptr || core->report == nullptr) {
        return;
    }
    core->report(code, message != nullptr ? message : "", core->reportContext);
}

} // namespace

HostServicesResult MakeHostServices(PluginHostCore* core) {
    HostServicesResult result;
    if (core == nullptr) {
        result.detail = "null host core";
        return result;
    }
    if (core->createDelete == nullptr) {
        result.detail = "host core provides no string allocator";
        return result;
    }
    if (core->report == nullptr) {
        result.detail = "host core provides no error sink";
        return result;
    }
    DbpHostServices services{};
    services.structSize = sizeof(DbpHostServices);
    services.abiVersion = DBP_PLUGIN_ABI_VERSION;
    services.context = core;
    services.createString = &CreateAdapter;
    services.deleteString = &DeleteAdapter;
    services.reportError = &ReportAdapter;
    result.ok = true;
    result.services = services;
    return result;
}

} // namespace plugin
} // namespace dbp
