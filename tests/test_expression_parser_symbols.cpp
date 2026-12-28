#include <gtest/gtest.h>
#include "../DBProCompiler/DBPCompiler/ExpressionParser.h"

TEST(ExpressionParserSymbolsTest, DetectsPlusSymbolAndPriority) {
    CExpressionParser parser;
    DWORD dwMathType = 0;
    DWORD dwPriority = 0;
    DWORD dwSymbolWidth = 0;

    EXPECT_TRUE(parser.CheckForSymbol("+", 0, &dwMathType, &dwPriority, &dwSymbolWidth));
    EXPECT_GT(dwPriority, 0u);
    EXPECT_GT(dwSymbolWidth, 0u);
}

TEST(ExpressionParserSymbolsTest, DetectsWordOperatorsCaseInsensitively) {
    CExpressionParser parser;
    DWORD mathType = 0;
    DWORD priority = 0;
    DWORD width = 0;

    ASSERT_TRUE(parser.CheckForSymbol(
        " and ", 0, &mathType, &priority, &width));
    EXPECT_EQ(mathType, 41u);
    EXPECT_EQ(width, 5u);

    ASSERT_TRUE(parser.CheckForSymbol(
        " mod ", 0, &mathType, &priority, &width));
    EXPECT_EQ(mathType, 6u);
    EXPECT_EQ(width, 5u);
}

TEST(ExpressionParserSymbolsTest, PreservesSymbolPriorityAtAnOffset) {
    const CExpressionParser parser;
    const struct {
        std::string_view spelling;
        DWORD type;
        DWORD priority;
        DWORD width;
    } cases[] = {
        {"^", 1, 1, 1}, {"/", 3, 2, 1}, {"*", 2, 3, 1}, {"+", 4, 5, 1},
        {"-", 5, 4, 1}, {"=", 27, 27, 1}, {">", 25, 25, 1}, {"<", 26, 26, 1},
        {"<>", 22, 22, 2}, {">=", 23, 23, 2}, {"=>", 23, 23, 2},
        {"<=", 24, 24, 2}, {"=<", 24, 24, 2},
        {"%%", 6, 3, 2}, {"&&", 31, 31, 2}, {"||", 32, 32, 2},
        {"~~", 33, 33, 2}, {"..", 34, 34, 2}, {">>", 11, 11, 2}, {"<<", 12, 12, 2},
        {" Or ", 42, 42, 4}, {"NoT ", 43, 43, 4}, {" AnD ", 41, 41, 5},
        {" XOr ", 33, 44, 5}, {" DiV ", 3, 3, 5}, {" MoD ", 6, 3, 5}
    };
    for (const auto& item : cases) {
        SCOPED_TRACE(item.spelling);
        std::string input = "lhs";
        input.append(item.spelling);
        input.append("rhs");
        const std::string_view expression(input);
        DWORD type = 0, priority = 0, width = 0;
        ASSERT_TRUE(parser.CheckForSymbol(expression, 3, &type, &priority, &width));
        EXPECT_EQ(type, item.type);
        EXPECT_EQ(priority, item.priority);
        EXPECT_EQ(width, item.width);
    }
    EXPECT_FALSE(parser.CheckForSymbol("x AND y", 2, nullptr, nullptr, nullptr));
    EXPECT_FALSE(parser.CheckForSymbol(std::string_view("x && y", 3), 2, nullptr, nullptr, nullptr));
}
