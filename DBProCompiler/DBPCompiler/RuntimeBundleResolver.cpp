#include "RuntimeBundleResolver.h"

#include "PeExportInspector.h"

#include <algorithm>
#include <array>
#include <system_error>

namespace {

bool HasExport(const PeImageInfo& image, const char* name) {
    return image.exports.count(name) != 0;
}

// v1 plain names are canonical; the x64-mangled spelling counts as a
// transition fallback so pre-migration runtimes keep resolving.
bool HasCoreExport(const PeImageInfo& image,
                   const char* mangledName,
                   const char* plainName) {
    return HasExport(image, plainName) || HasExport(image, mangledName);
}

RuntimeCapabilities DeriveCapabilities(const PeImageInfo& image) {
    RuntimeCapabilities capabilities;

    // Capability derivation accepts the v1 plain names canonically; the
    // x64-mangled spellings count as a transition fallback so pre-migration
    // runtimes keep resolving until their fallback is deleted.
    const bool hasPassCommandLine = HasCoreExport(
        image, "?PassCmdLineHandlerPtr@@YAXPEAX@Z", "DbpCore_PassCmdLineHandlerPtr");
    const bool hasPassError = HasCoreExport(
        image, "?PassErrorHandlerPtr@@YAXPEAX@Z", "DbpCore_PassErrorHandlerPtr");
    const bool hasPassEscape = HasCoreExport(
        image, "?PassEscapePtr@@YAXPEAX@Z", "DbpCore_PassEscapePtr");
    const bool hasPassBreakout = HasCoreExport(
        image, "?PassBreakOutPtr@@YAXPEAX@Z", "DbpCore_PassBreakOutPtr");
    const bool hasPassData = HasCoreExport(
        image, "?PassDataStatementPtr@@YAXPEAD0@Z", "DbpCore_PassDataStatementPtr");
    const bool hasPassStructurePatterns = HasCoreExport(
        image, "?PassStructurePatterns@@YAXPEAXK@Z", "DbpCore_PassStructurePatterns");

    const bool hasInitDisplay = HasCoreExport(
        image, "?InitDisplay@@YAKKKKKPEAUHINSTANCE__@@PEAD@Z", "DbpCore_InitDisplay");
    const bool hasDeleteVarItem = HasCoreExport(
        image, "?DeleteSingleVariableAllocation@@YAXPEA_K@Z",
        "DbpCore_DeleteSingleVariableAllocation");

    const std::array<std::pair<const char*, const char*>, 10> basicLifecycleExports{{
        {"?PassDLLs@@YAXXZ", "DbpCore_PassDLLs"},
        {"?ConstructDLLs@@YAXXZ", "DbpCore_ConstructDLLs"},
        {"?CloseDisplay@@YAKXZ", "DbpCore_CloseDisplay"},
        {"?DeleteVariableSpace@@YAXXZ", "DbpCore_DeleteVariableSpace"},
        {"?DeleteDataSpace@@YAXXZ", "DbpCore_DeleteDataSpace"},
        {"?UnDimDD@@YA_K_K@Z", "DbpCore_UnDimDD"},
        {"?Sync@@YAXXZ", "DbpCore_Sync"},
        {"?GetGlobPtr@@YAPEAUGlobStruct@@XZ", "DbpCore_GetGlobPtr"},
        {"?CreateVariableSpace@@YA_KK@Z", "DbpCore_CreateVariableSpace"},
        {"?CreateDataSpace@@YA_KK@Z", "DbpCore_CreateDataSpace"},
    }};

    const bool hasBasicLifecycle =
        std::all_of(
            basicLifecycleExports.begin(), basicLifecycleExports.end(),
            [&image](const std::pair<const char*, const char*>& names) {
                return HasCoreExport(image, names.first, names.second);
            });

    const bool hasLifecycle = hasBasicLifecycle && hasInitDisplay && hasDeleteVarItem;

    if (hasPassCommandLine &&
        hasPassError &&
        hasPassEscape &&
        hasPassBreakout &&
        hasLifecycle) {
        capabilities.insert(RuntimeCapability::CoreBootstrapV1);
    }
    if (hasPassData) {
        capabilities.insert(RuntimeCapability::CoreDataStatementsV1);
    }
    if (hasPassStructurePatterns) {
        capabilities.insert(RuntimeCapability::CoreStructurePatternsV1);
    }
    if (hasPassError) {
        capabilities.insert(RuntimeCapability::CoreRuntimeErrorsV1);
    }
    return capabilities;
}

RuntimeResult<ResolvedRuntimeBundle> Failure(
    const RuntimeErrorCode code,
    const std::string& message,
    const std::filesystem::path& root,
    const std::filesystem::path& component = {},
    const std::optional<RuntimeCapability> capability = std::nullopt) {
    return RuntimeResult<ResolvedRuntimeBundle>::Failure(
        {code, message, root, component, capability});
}

} // namespace

RuntimeResult<ResolvedRuntimeBundle> RuntimeBundleResolver::Resolve(
    const RuntimeSelection& selection,
    const ProgramRuntimeRequirements& requirements) {
    std::filesystem::path selectedRoot;
    if (selection.explicitRoot) {
        selectedRoot = *selection.explicitRoot;
    } else {
        const auto versionedCandidate =
            selection.compilerDirectory.parent_path() / "runtime";
        std::error_code existsError;
        if (std::filesystem::is_directory(versionedCandidate, existsError)) {
            selectedRoot = versionedCandidate;
        } else {
            selectedRoot = selection.compilerDirectory;
        }
    }

    std::error_code canonicalError;
    const auto root = std::filesystem::weakly_canonical(
        selectedRoot, canonicalError);
    if (canonicalError || !std::filesystem::is_directory(root)) {
        return Failure(
            RuntimeErrorCode::MissingRoot,
            "The selected DBPro runtime root does not exist.",
            selectedRoot);
    }

    ResolvedRuntimeBundle bundle;
    bundle.root = root;
    bundle.pluginsDirectory = root / "plugins";
    bundle.userPluginsDirectory = root / "plugins-user";
    bundle.licensedPluginsDirectory = root / "plugins-licensed";
    bundle.effectsDirectory = root / "effects";
    bundle.corePath = bundle.pluginsDirectory / "DBProCore.dll";
    bundle.classification = std::filesystem::exists(
        root / "runtime-manifest.json")
        ? RuntimeBundleClassification::Versioned
        : RuntimeBundleClassification::LegacyUnversioned;

    if (!std::filesystem::is_regular_file(bundle.corePath)) {
        return Failure(
            RuntimeErrorCode::MissingComponent,
            "The selected runtime does not contain plugins/DBProCore.dll.",
            root,
            bundle.corePath);
    }

    const auto inspection = PeExportInspector::Inspect(bundle.corePath);
    if (!inspection) {
        return Failure(
            RuntimeErrorCode::InvalidComponent,
            inspection.error().message,
            root,
            bundle.corePath);
    }

    // The SDK is native x64: DBProCore.dll must be a 64-bit PE image.
    if (inspection.value().machine != PeMachine::X64) {
        return Failure(
            RuntimeErrorCode::IncompatibleArchitecture,
            inspection.value().machine == PeMachine::X86
                ? "DBProCore.dll is a 32-bit (x86) image; the SDK requires a native x64 runtime."
                : "DBProCore.dll must be a native x64 PE image.",
            root,
            bundle.corePath);
    }

    bundle.capabilities = DeriveCapabilities(inspection.value());
    for (const auto required : requirements) {
        if (bundle.capabilities.count(required) == 0) {
            return Failure(
                RuntimeErrorCode::MissingCapability,
                "The selected runtime lacks required capability " +
                    std::to_string(static_cast<int>(required)) + ".",
                root,
                bundle.corePath,
                required);
        }
    }

    return RuntimeResult<ResolvedRuntimeBundle>::Success(std::move(bundle));
}
