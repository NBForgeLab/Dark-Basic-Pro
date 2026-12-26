#pragma once

#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace dbp::convx {

inline bool IsXIdentChar(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') || ch == '_';
}

inline bool IsXIdentStart(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

inline bool IsTextXFileHeader(const char* data, size_t size) {
    if (!data || size < 16) {
        return false;
    }
    return std::memcmp(data, "xof ", 4) == 0 && std::memcmp(data + 8, "txt ", 4) == 0;
}

// Rewrites non-standard standalone `CSTRING` identifier tokens to `STRING`
// strictly inside `template <name> { ... }` definition bodies of text `.X`
// files (MilkShape3D export quirk). Preserves comments, string literals,
// whitespace, line endings, and all other bytes verbatim.
// Returns true iff at least one replacement occurred.
inline bool NormalizeLegacyXTextTemplates(const char* data, size_t size, std::string& out,
                                          size_t* outReplacedCount = nullptr) {
    out.clear();
    if (outReplacedCount) {
        *outReplacedCount = 0;
    }
    if (!IsTextXFileHeader(data, size)) {
        return false;
    }

    bool modified = false;
    size_t replacedCount = 0;
    bool pendingTemplateBody = false;
    int templateDepth = 0;
    std::vector<bool> braceStack;
    braceStack.reserve(16);

    auto emitRange = [&](size_t start, size_t end) {
        if (modified && end > start) {
            out.append(data + start, end - start);
        }
    };

    size_t i = 0;
    while (i < size) {
        const unsigned char ch = static_cast<unsigned char>(data[i]);

        // Line comments: "//..." or "#..."
        if ((ch == '/' && i + 1 < size && data[i + 1] == '/') || ch == '#') {
            const size_t start = i;
            i += (ch == '#') ? 1 : 2;
            while (i < size && data[i] != '\n') {
                ++i;
            }
            emitRange(start, i);
            continue;
        }

        // String literals: "..." with backslash escapes
        if (ch == '"') {
            const size_t start = i;
            ++i;
            while (i < size) {
                if (data[i] == '\\' && i + 1 < size) {
                    i += 2;
                    continue;
                }
                if (data[i] == '"') {
                    ++i;
                    break;
                }
                ++i;
            }
            emitRange(start, i);
            continue;
        }

        // Identifiers
        if (IsXIdentStart(ch)) {
            const size_t start = i;
            ++i;
            while (i < size && IsXIdentChar(static_cast<unsigned char>(data[i]))) {
                ++i;
            }
            const size_t len = i - start;

            if (templateDepth > 0 && len == 7 && std::memcmp(data + start, "CSTRING", 7) == 0) {
                if (!modified) {
                    out.reserve(size);
                    out.append(data, start);
                    modified = true;
                }
                out.append("STRING", 6);
                ++replacedCount;
            } else {
                emitRange(start, i);
                if (templateDepth == 0 && len == 8 &&
                    std::memcmp(data + start, "template", 8) == 0) {
                    pendingTemplateBody = true;
                }
            }
            continue;
        }

        if (ch == '{') {
            if (modified) {
                out.push_back('{');
            }
            if (pendingTemplateBody) {
                braceStack.push_back(true);
                ++templateDepth;
                pendingTemplateBody = false;
            } else {
                braceStack.push_back(false);
            }
            ++i;
            continue;
        }

        if (ch == '}') {
            if (modified) {
                out.push_back('}');
            }
            if (!braceStack.empty()) {
                if (braceStack.back() && templateDepth > 0) {
                    --templateDepth;
                }
                braceStack.pop_back();
            }
            ++i;
            continue;
        }

        if (ch == ';') {
            if (modified) {
                out.push_back(';');
            }
            pendingTemplateBody = false;
            ++i;
            continue;
        }

        if (modified) {
            out.push_back(data[i]);
        }
        ++i;
    }

    if (outReplacedCount) {
        *outReplacedCount = replacedCount;
    }
    return modified;
}

} // namespace dbp::convx
