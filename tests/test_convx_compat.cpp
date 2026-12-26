#include "XFileLegacyCompat.h"
#include <gtest/gtest.h>
#include <string>

using dbp::convx::IsTextXFileHeader;
using dbp::convx::NormalizeLegacyXTextTemplates;

TEST(ConvXCompat, ReplacesCStringInsideSkinWeightsTemplate) {
    const std::string input =
        "xof 0303txt 0032\r\n"
        "\r\n"
        "template SkinWeights\r\n"
        "{\r\n"
        "    <6F0D123B-BAD2-4167-A0D0-80224F25FABB>\r\n"
        "    CSTRING transformNodeName;\r\n"
        "    DWORD nWeights;\r\n"
        "}\r\n";

    std::string out;
    size_t count = 0;
    EXPECT_TRUE(NormalizeLegacyXTextTemplates(input.data(), input.size(), out, &count));
    EXPECT_EQ(count, 1u);

    const std::string expected =
        "xof 0303txt 0032\r\n"
        "\r\n"
        "template SkinWeights\r\n"
        "{\r\n"
        "    <6F0D123B-BAD2-4167-A0D0-80224F25FABB>\r\n"
        "    STRING transformNodeName;\r\n"
        "    DWORD nWeights;\r\n"
        "}\r\n";
    EXPECT_EQ(out, expected);
}

TEST(ConvXCompat, LeavesCommentsUntouched) {
    const std::string input =
        "xof 0303txt 0032\n"
        "// CSTRING in slash comment\n"
        "# CSTRING in hash comment\n"
        "template Foo {\n"
        "    // CSTRING inside template slash comment\n"
        "    # CSTRING inside template hash comment\n"
        "    CSTRING name;\n"
        "}\n";

    std::string out;
    size_t count = 0;
    EXPECT_TRUE(NormalizeLegacyXTextTemplates(input.data(), input.size(), out, &count));
    EXPECT_EQ(count, 1u);
    EXPECT_NE(out.find("// CSTRING in slash comment\n"), std::string::npos);
    EXPECT_NE(out.find("# CSTRING in hash comment\n"), std::string::npos);
    EXPECT_NE(out.find("// CSTRING inside template slash comment\n"), std::string::npos);
    EXPECT_NE(out.find("# CSTRING inside template hash comment\n"), std::string::npos);
    EXPECT_NE(out.find("    STRING name;\n"), std::string::npos);
}

TEST(ConvXCompat, LeavesStringLiteralsWithEscapesUntouched) {
    const std::string input =
        "xof 0303txt 0032\n"
        "template Foo {\n"
        "    STRING note;\n"
        "    CSTRING realField;\n"
        "}\n"
        "Foo bar { \"CSTRING \\\"CSTRING\\\" \\\\CSTRING\\\\\"; \"ok\"; }\n";

    std::string out;
    size_t count = 0;
    EXPECT_TRUE(NormalizeLegacyXTextTemplates(input.data(), input.size(), out, &count));
    EXPECT_EQ(count, 1u);
    EXPECT_NE(out.find("STRING realField;"), std::string::npos);
    EXPECT_NE(out.find("\"CSTRING \\\"CSTRING\\\" \\\\CSTRING\\\\\""), std::string::npos);
}

TEST(ConvXCompat, LeavesCStringOutsideTemplateUntouched) {
    const std::string input =
        "xof 0303txt 0032\r\n"
        "Frame CSTRING {\r\n"
        "    CSTRING field;\r\n"
        "}\r\n";

    std::string out;
    size_t count = 0;
    EXPECT_FALSE(NormalizeLegacyXTextTemplates(input.data(), input.size(), out, &count));
    EXPECT_EQ(count, 0u);
    EXPECT_TRUE(out.empty());
}

TEST(ConvXCompat, ValidStringTemplateReturnsFalse) {
    const std::string input =
        "xof 0303txt 0032\r\n"
        "template SkinWeights\r\n"
        "{\r\n"
        "    <6F0D123B-BAD2-4167-A0D0-80224F25FABB>\r\n"
        "    STRING transformNodeName;\r\n"
        "}\r\n";

    std::string out = "stale";
    size_t count = 99;
    EXPECT_FALSE(NormalizeLegacyXTextTemplates(input.data(), input.size(), out, &count));
    EXPECT_EQ(count, 0u);
    EXPECT_TRUE(out.empty());
}

TEST(ConvXCompat, BinaryAndCompressedHeadersRejected) {
    const char binHdr[] = "xof 0303bin 0032\0\0\0\0template X { CSTRING a; }";
    const char tzipHdr[] = "xof 0303tzip0032template X { CSTRING a; }";
    const char bzipHdr[] = "xof 0303bzip0032template X { CSTRING a; }";
    const char nonXHdr[] = "not an x file   template X { CSTRING a; }";

    EXPECT_FALSE(IsTextXFileHeader(binHdr, sizeof(binHdr) - 1));
    EXPECT_FALSE(IsTextXFileHeader(tzipHdr, sizeof(tzipHdr) - 1));
    EXPECT_FALSE(IsTextXFileHeader(bzipHdr, sizeof(bzipHdr) - 1));
    EXPECT_FALSE(IsTextXFileHeader(nonXHdr, sizeof(nonXHdr) - 1));

    std::string out;
    EXPECT_FALSE(NormalizeLegacyXTextTemplates(binHdr, sizeof(binHdr) - 1, out));
    EXPECT_FALSE(NormalizeLegacyXTextTemplates(tzipHdr, sizeof(tzipHdr) - 1, out));
    EXPECT_FALSE(NormalizeLegacyXTextTemplates(bzipHdr, sizeof(bzipHdr) - 1, out));
    EXPECT_FALSE(NormalizeLegacyXTextTemplates(nonXHdr, sizeof(nonXHdr) - 1, out));
    EXPECT_FALSE(NormalizeLegacyXTextTemplates(nullptr, 100, out));
    EXPECT_FALSE(NormalizeLegacyXTextTemplates("xof 0303txt ", 12, out));
}

TEST(ConvXCompat, PreservesNestedBracesLineEndingsAndIdentifierBoundaries) {
    const std::string input =
        "xof 0303txt 0032\r\n"
        "template Outer {\n"
        "    MYCSTRING a;\r\n"
        "    CSTRING2 b;\n"
        "    _CSTRING c;\r\n"
        "    CSTRING_VAR d;\n"
        "    Nested { CSTRING inner; }\r\n"
        "    CSTRING outer;\n"
        "}\r\n"
        "Frame after { CSTRING notATemplate; }\n";

    std::string out;
    size_t count = 0;
    EXPECT_TRUE(NormalizeLegacyXTextTemplates(input.data(), input.size(), out, &count));
    EXPECT_EQ(count, 2u);

    const std::string expected =
        "xof 0303txt 0032\r\n"
        "template Outer {\n"
        "    MYCSTRING a;\r\n"
        "    CSTRING2 b;\n"
        "    _CSTRING c;\r\n"
        "    CSTRING_VAR d;\n"
        "    Nested { STRING inner; }\r\n"
        "    STRING outer;\n"
        "}\r\n"
        "Frame after { CSTRING notATemplate; }\n";
    EXPECT_EQ(out, expected);
}
