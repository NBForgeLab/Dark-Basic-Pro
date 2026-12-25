// CoreV1Exports.cpp — undecorated v1 aliases for the Core boot surface.
//
// Additive migration step: every mangled export EXEBlock resolves through
// CoreRuntimeApi (plus the two security-code functions) gains a plain-C
// alias that forwards to the C++ implementation in this same DLL. Legacy
// exports, handshake order, and the DBDLLCore.rc command table are untouched.
//
// Only the needed overload is declared per name (GetGlobPtr/Sync), so each
// call binds unambiguously to the exact mangled definition it replaces.
#include <windows.h>

#include "globstruct.h"

// Declarations mirroring the definitions in DBDLLCore.cpp (which deliberately
// keeps them out of the public headers — the historical lookup path was
// GetProcAddress on the decorated names).
void PassCmdLineHandlerPtr(LPVOID pCmdLinePtr);
void PassErrorHandlerPtr(LPVOID pErrorPtr);
void PassEscapePtr(LPVOID pEscapePtr);
void PassBreakOutPtr(LPVOID pBreakOutPtr);
void PassDataStatementPtr(LPSTR pDataStatements, LPSTR pDataStatementsEnd);
void PassStructurePatterns(LPVOID pPtrToPatternStrings, DWORD dwQty);
DWORD InitDisplay(
    DWORD dwDisplayType, DWORD dwWidth, DWORD dwHeight, DWORD dwDepth,
    HINSTANCE hInstance, LPSTR pApplicationName);
void PassDLLs();
void ConstructDLLs();
GlobStruct* GetGlobPtr();
DWORD CloseDisplay();
DWORD_PTR CreateVariableSpace(DWORD VariableSpaceSize);
void DeleteVariableSpace();
DWORD_PTR CreateDataSpace(DWORD DataSpaceSize);
void DeleteDataSpace();
void DeleteSingleVariableAllocation(DWORD_PTR* dwVariableSpaceAddress);
DWORD_PTR UnDimDD(DWORD_PTR dwAllocation);
void Sync();
int GetSecurityCode();
void WipeSecurityCode();

extern "C" {

__declspec(dllexport) void DbpCore_PassCmdLineHandlerPtr(void* pCmdLinePtr) {
    PassCmdLineHandlerPtr(pCmdLinePtr);
}

__declspec(dllexport) void DbpCore_PassErrorHandlerPtr(void* pErrorPtr) {
    PassErrorHandlerPtr(pErrorPtr);
}

__declspec(dllexport) void DbpCore_PassEscapePtr(void* pEscapePtr) {
    PassEscapePtr(pEscapePtr);
}

__declspec(dllexport) void DbpCore_PassBreakOutPtr(void* pBreakOutPtr) {
    PassBreakOutPtr(pBreakOutPtr);
}

__declspec(dllexport) void DbpCore_PassDataStatementPtr(
    char* pDataStatements, char* pDataStatementsEnd) {
    PassDataStatementPtr(pDataStatements, pDataStatementsEnd);
}

__declspec(dllexport) void DbpCore_PassStructurePatterns(
    void* pPtrToPatternStrings, DWORD dwQty) {
    PassStructurePatterns(pPtrToPatternStrings, dwQty);
}

__declspec(dllexport) DWORD DbpCore_InitDisplay(
    DWORD dwDisplayType, DWORD dwWidth, DWORD dwHeight, DWORD dwDepth,
    HINSTANCE hInstance, LPSTR pApplicationName) {
    return InitDisplay(
        dwDisplayType, dwWidth, dwHeight, dwDepth, hInstance, pApplicationName);
}

__declspec(dllexport) void DbpCore_PassDLLs() {
    PassDLLs();
}

__declspec(dllexport) void DbpCore_ConstructDLLs() {
    ConstructDLLs();
}

__declspec(dllexport) void* DbpCore_GetGlobPtr() {
    return GetGlobPtr();
}

__declspec(dllexport) DWORD DbpCore_CloseDisplay() {
    return CloseDisplay();
}

__declspec(dllexport) DWORD_PTR DbpCore_CreateVariableSpace(DWORD VariableSpaceSize) {
    return CreateVariableSpace(VariableSpaceSize);
}

__declspec(dllexport) void DbpCore_DeleteVariableSpace() {
    DeleteVariableSpace();
}

__declspec(dllexport) DWORD_PTR DbpCore_CreateDataSpace(DWORD DataSpaceSize) {
    return CreateDataSpace(DataSpaceSize);
}

__declspec(dllexport) void DbpCore_DeleteDataSpace() {
    DeleteDataSpace();
}

__declspec(dllexport) void DbpCore_DeleteSingleVariableAllocation(
    DWORD_PTR* dwVariableSpaceAddress) {
    DeleteSingleVariableAllocation(dwVariableSpaceAddress);
}

__declspec(dllexport) DWORD_PTR DbpCore_UnDimDD(DWORD_PTR dwAllocation) {
    return UnDimDD(dwAllocation);
}

__declspec(dllexport) void DbpCore_Sync() {
    Sync();
}

__declspec(dllexport) int DbpCore_GetSecurityCode() {
    return GetSecurityCode();
}

__declspec(dllexport) void DbpCore_WipeSecurityCode() {
    WipeSecurityCode();
}

} // extern "C"
