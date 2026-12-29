// An otherwise unreferenced DLL so the loader tests can observe the last release.
extern "C" __declspec(dllexport) int NativeImportProbe() {
    return 42;
}
