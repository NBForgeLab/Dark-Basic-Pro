#ifndef _ENCRYPTEDFILE_H_
#define _ENCRYPTEDFILE_H_

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdint>

inline bool DbpCopyStringBounded(char* dest, size_t destCap, const char* src) noexcept
{
	if (!dest || destCap == 0)
		return false;
	if (!src)
	{
		dest[0] = '\0';
		return true;
	}
	const size_t len = strnlen(src, destCap);
	const bool fits = (len < destCap);
	const size_t copyLen = fits ? len : (destCap - 1u);
	if (copyLen > 0)
		memcpy(dest, src, copyLen);
	dest[copyLen] = '\0';
	return fits;
}

// Resolves an encrypted ("_e_") media variant of a virtual filename.
// Pure DBPro engine asset-protection feature; no Steam / Steam Workshop dependency.
inline bool CheckForWorkshopFile(LPSTR VirtualFilename)
{
	if (!VirtualFilename) return false;
	const size_t inputLen = strnlen(VirtualFilename, _MAX_PATH);
	if (inputLen < 3 || inputLen >= _MAX_PATH) return false;

	char* tempCharPointerCheck = strrchr(VirtualFilename, '\\');
	if (tempCharPointerCheck == VirtualFilename + inputLen - 1) return false;
	if (VirtualFilename[0] == '.') return false;
	if (strstr(VirtualFilename, ".fpm")) return false;

	// encrypted file check
	char szEncryptedFilename[_MAX_PATH];
	char szEncryptedFilenameFolder[_MAX_PATH];
	if (!DbpCopyStringBounded(szEncryptedFilenameFolder, sizeof(szEncryptedFilenameFolder), VirtualFilename))
		return false;

	// replace forward slashes with backslash
	for (size_t c = 0; c < inputLen; c++)
	{
		if (szEncryptedFilenameFolder[c] == '/')
			szEncryptedFilenameFolder[c] = '\\';
	}

	int written = -1;
	char* tempCharPointer = strrchr(szEncryptedFilenameFolder, '\\');
	if (tempCharPointer && tempCharPointer != szEncryptedFilenameFolder + inputLen - 1)
	{
		tempCharPointer[0] = 0;
		written = snprintf(szEncryptedFilename, sizeof(szEncryptedFilename), "%s\\_e_%s", szEncryptedFilenameFolder, tempCharPointer + 1);
	}
	else
	{
		written = snprintf(szEncryptedFilename, sizeof(szEncryptedFilename), "_e_%s", szEncryptedFilenameFolder);
	}
	if (written < 0 || static_cast<size_t>(written) >= sizeof(szEncryptedFilename))
		return false;

	// Most media have no encrypted sibling. A metadata query avoids opening
	// an absent file through the CRT, including on repeated sound loads.
	const DWORD attributes = GetFileAttributesA(szEncryptedFilename);
	if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
		return false;

	// Preserve the readability and sharing checks for an existing candidate.
	FILE* tempFile = fopen(szEncryptedFilename, "r");
	if (tempFile)
	{
		fclose(tempFile);
		memcpy(VirtualFilename, szEncryptedFilename, static_cast<size_t>(written) + 1);
		return true;
	}

	return false;
}

#endif
