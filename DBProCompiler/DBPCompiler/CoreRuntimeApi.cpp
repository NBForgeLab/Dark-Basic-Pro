#include "CoreRuntimeApi.h"

namespace {

CoreApiResult Missing(const char* exportName) {
    return CoreApiResult::Failure({
        CoreApiErrorCode::MissingRequiredExport,
        exportName,
        std::string("DBProCore.dll is missing required export '") +
            exportName + "'."});
}

template <typename T>
T Resolve(const CoreSymbolLookup& lookup, const char* name) {
    return reinterpret_cast<T>(lookup(name));
}

// v1 plain names resolve first; the mangled spelling remains as a
// transition fallback for runtimes built before the Core migration
// (delete the fallback once prebuilt legacy cores are gone).
template <typename T>
T ResolvePlainOrLegacy(const CoreSymbolLookup& lookup,
                       const char* plainName,
                       const char* legacyName) {
    if (T plain = Resolve<T>(lookup, plainName)) {
        return plain;
    }
    return Resolve<T>(lookup, legacyName);
}

} // namespace

CoreApiResult ResolveCoreRuntimeApi(
    const CoreSymbolLookup& lookup,
    const ProgramRuntimeRequirements& requirements) {
    CoreRuntimeApi api;

#define RESOLVE_REQUIRED(member, type, plain, legacy) \
    api.member = ResolvePlainOrLegacy<type>(lookup, plain, legacy); \
    if (!api.member) return Missing(plain)

    // The v1 canonical surface is undecorated; each entry keeps its
    // x64-mangled spelling as a transition fallback only.
    RESOLVE_REQUIRED(passCommandLine, CorePassPointer,
                     "DbpCore_PassCmdLineHandlerPtr",
                     "?PassCmdLineHandlerPtr@@YAXPEAX@Z");
    RESOLVE_REQUIRED(passError, CorePassPointer,
                     "DbpCore_PassErrorHandlerPtr",
                     "?PassErrorHandlerPtr@@YAXPEAX@Z");
    RESOLVE_REQUIRED(passEscape, CorePassPointer,
                     "DbpCore_PassEscapePtr",
                     "?PassEscapePtr@@YAXPEAX@Z");
    RESOLVE_REQUIRED(passBreakout, CorePassPointer,
                     "DbpCore_PassBreakOutPtr",
                     "?PassBreakOutPtr@@YAXPEAX@Z");
    RESOLVE_REQUIRED(passDataStatements, CorePassDataStatements,
                     "DbpCore_PassDataStatementPtr",
                     "?PassDataStatementPtr@@YAXPEAD0@Z");

    api.passStructurePatterns = ResolvePlainOrLegacy<CorePassStructurePatterns>(
        lookup, "DbpCore_PassStructurePatterns", "?PassStructurePatterns@@YAXPEAXK@Z");
    if (requirements.count(RuntimeCapability::CoreStructurePatternsV1) != 0 &&
        !api.passStructurePatterns) {
        return Missing("DbpCore_PassStructurePatterns");
    }

    RESOLVE_REQUIRED(initializeDisplay, CoreInitializeDisplay,
                     "DbpCore_InitDisplay",
                     "?InitDisplay@@YAKKKKKPEAUHINSTANCE__@@PEAD@Z");
    RESOLVE_REQUIRED(deleteVariableItem, CoreSlotFree,
                     "DbpCore_DeleteSingleVariableAllocation",
                     "?DeleteSingleVariableAllocation@@YAXPEA_K@Z");
    RESOLVE_REQUIRED(passDlls, CoreVoid,
                     "DbpCore_PassDLLs", "?PassDLLs@@YAXXZ");
    RESOLVE_REQUIRED(constructDlls, CoreVoid,
                     "DbpCore_ConstructDLLs", "?ConstructDLLs@@YAXXZ");
    RESOLVE_REQUIRED(getGlob, CoreGetGlob,
                     "DbpCore_GetGlobPtr", "?GetGlobPtr@@YAPEAUGlobStruct@@XZ");
    RESOLVE_REQUIRED(closeDisplay, CoreDword,
                     "DbpCore_CloseDisplay", "?CloseDisplay@@YAKXZ");
    RESOLVE_REQUIRED(createVariableSpace, CoreCreateSpace,
                     "DbpCore_CreateVariableSpace",
                     "?CreateVariableSpace@@YA_KK@Z");
    RESOLVE_REQUIRED(deleteVariableSpace, CoreVoid,
                     "DbpCore_DeleteVariableSpace",
                     "?DeleteVariableSpace@@YAXXZ");
    RESOLVE_REQUIRED(createDataSpace, CoreCreateSpace,
                     "DbpCore_CreateDataSpace",
                     "?CreateDataSpace@@YA_KK@Z");
    RESOLVE_REQUIRED(deleteDataSpace, CoreVoid,
                     "DbpCore_DeleteDataSpace", "?DeleteDataSpace@@YAXXZ");
    RESOLVE_REQUIRED(unDim, CoreArrayFree,
                     "DbpCore_UnDimDD", "?UnDimDD@@YA_K_K@Z");
    RESOLVE_REQUIRED(sync, CoreVoid, "DbpCore_Sync", "?Sync@@YAXXZ");
#undef RESOLVE_REQUIRED
    return CoreApiResult::Success(std::move(api));
}
