#include "ExpressionParser.h"
#include <cctype>

namespace
{
constexpr char ToUpperAscii(const char value) noexcept
{
    return value >= 'a' && value <= 'z'
        ? static_cast<char>(value - ('a' - 'A'))
        : value;
}

bool EqualsAsciiInsensitive(
    const std::string_view value,
    const std::string_view expected) noexcept
{
    if (value.size() != expected.size())
    {
        return false;
    }
    for (std::size_t index = 0; index < value.size(); ++index)
    {
        if (ToUpperAscii(value[index]) != expected[index])
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool CExpressionParser::IsNumericLiteral(std::string_view svText) const noexcept
{
    if (svText.empty()) return false;
    for (char c : svText)
    {
        if (!std::isdigit(static_cast<unsigned char>(c)))
        {
            return false;
        }
    }
    return true;
}

bool CExpressionParser::CheckForSymbol(std::string_view svText, DWORD dwSP, DWORD* pdwMathType, DWORD* pdwPriority, DWORD* pdwSymbolWidth) const noexcept
{
    if (svText.empty() || dwSP >= svText.length()) return false;

    struct Operator
    {
        DWORD type;
        DWORD priority;
        DWORD width;
    };

    const char first = svText[dwSP];
    const char next = svText.size() - dwSP > 1u ? svText[static_cast<std::size_t>(dwSP) + 1] : '\0';
    const Operator op = [&]() -> Operator {
        switch (first)
        {
        case '^': return {1, 1, 1};
        case '/': return {3, 2, 1};
        case '*': return {2, 3, 1};
        case '+': return {4, 5, 1};
        case '-': return {5, 4, 1};
        case '=':
            if (next == '>') return {23, 23, 2};
            if (next == '<') return {24, 24, 2};
            return {27, 27, 1};
        case '>':
            if (next == '=') return {23, 23, 2};
            if (next == '>') return {11, 11, 2};
            return {25, 25, 1};
        case '<':
            if (next == '>') return {22, 22, 2};
            if (next == '=') return {24, 24, 2};
            if (next == '<') return {12, 12, 2};
            return {26, 26, 1};
        case '%': return next == '%' ? Operator{6, 3, 2} : Operator{};
        case '&': return next == '&' ? Operator{31, 31, 2} : Operator{};
        case '|': return next == '|' ? Operator{32, 32, 2} : Operator{};
        case '~': return next == '~' ? Operator{33, 33, 2} : Operator{};
        case '.': return next == '.' ? Operator{34, 34, 2} : Operator{};
        case 'N': case 'n':
            if (ToUpperAscii(next) == 'O' &&
                EqualsAsciiInsensitive(svText.substr(dwSP, 4), "NOT ")) return {43, 43, 4};
            break;
        case ' ':
            switch (ToUpperAscii(next))
            {
            case 'O':
                if (EqualsAsciiInsensitive(svText.substr(dwSP, 4), " OR ")) return {42, 42, 4};
                break;
            case 'A':
                if (EqualsAsciiInsensitive(svText.substr(dwSP, 5), " AND ")) return {41, 41, 5};
                break;
            case 'X':
                if (EqualsAsciiInsensitive(svText.substr(dwSP, 5), " XOR ")) return {33, 44, 5};
                break;
            case 'D':
                if (EqualsAsciiInsensitive(svText.substr(dwSP, 5), " DIV ")) return {3, 3, 5};
                break;
            case 'M':
                if (EqualsAsciiInsensitive(svText.substr(dwSP, 5), " MOD ")) return {6, 3, 5};
                break;
            }
            break;
        }
        return {};
    }();

    if (op.width == 0) return false;
    if (pdwMathType) *pdwMathType = op.type;
    if (pdwPriority) *pdwPriority = op.priority;
    if (pdwSymbolWidth) *pdwSymbolWidth = op.width;
    return true;
}

bool CExpressionParser::ParseExpression(CStatement* pStatement, CStr* pExpression) const
{
    if (!pStatement || !pExpression) return false;
    return true;
}
