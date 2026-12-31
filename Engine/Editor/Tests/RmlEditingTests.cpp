#include <gtest/gtest.h>

#include "UI/Tools/AssetEditors/UIDocumentEditor/RmlEditing.h"

using namespace Lumina;

namespace
{
    std::string Applied(std::string Text, const TOptional<RmlEditing::FChange>& Change)
    {
        if (!Change)
        {
            return "nothing";
        }
        return Text.replace(Change->From, Change->To - Change->From, *Change->Text, size_t(Change->Text.Len()));
    }

    RmlEditing::FSpan SpanOf(const std::string& Text, const std::string& Part)
    {
        const size_t From = Text.find(Part);
        return { From, From + Part.size() };
    }

    constexpr TOptional<FStringView> kNone;
}

TEST(RmlEditing, AttributesChangeWithoutTouchingTheRest)
{
    const std::string Text = "<div id='a'  title=\"x > y\" hidden>words</div>";
    EXPECT_EQ(Applied(Text, RmlEditing::SetAttribute(Text, 0, "id", FStringView("b"))), "<div id=\"b\"  title=\"x > y\" hidden>words</div>");
    EXPECT_EQ(Applied(Text, RmlEditing::SetAttribute(Text, 0, "TITLE", kNone)), "<div id='a' hidden>words</div>");
    EXPECT_EQ(Applied(Text, RmlEditing::SetAttribute(Text, 0, "hidden", kNone)), "<div id='a'  title=\"x > y\">words</div>");
    EXPECT_EQ(Applied(Text, RmlEditing::SetAttribute(Text, 0, "data-if", FStringView("A > \"1\""))), "<div id='a'  title=\"x > y\" hidden data-if=\"A > &quot;1&quot;\">words</div>");
    EXPECT_EQ(Applied(Text, RmlEditing::SetAttribute(Text, 0, "missing", kNone)), "nothing");
    EXPECT_EQ(Applied("<br/>", RmlEditing::SetAttribute("<br/>", 0, "class", FStringView("wide"))), "<br class=\"wide\"/>");
    EXPECT_EQ(Applied(Text, RmlEditing::SetAttribute(Text, 3, "id", FStringView("b"))), "nothing");
}

TEST(RmlEditing, StylesChangeOneDeclaration)
{
    const std::string Text = "<p style=\"color: red; background: url(a;b.png);  width: 10dp\">";
    EXPECT_EQ(Applied(Text, RmlEditing::SetStyle(Text, 0, "color", FStringView("blue"))), "<p style=\"color: blue; background: url(a;b.png);  width: 10dp\">");
    EXPECT_EQ(Applied(Text, RmlEditing::SetStyle(Text, 0, "background", kNone)), "<p style=\"color: red; width: 10dp\">");
    EXPECT_EQ(Applied(Text, RmlEditing::SetStyle(Text, 0, "width", kNone)), "<p style=\"color: red; background: url(a;b.png);\">");
    EXPECT_EQ(Applied(Text, RmlEditing::SetStyle(Text, 0, "height", FStringView("2dp"))), "<p style=\"color: red; background: url(a;b.png);  width: 10dp; height: 2dp;\">");
    EXPECT_EQ(Applied(Text, RmlEditing::SetStyle(Text, 0, "margin-left", kNone)), "nothing");
    EXPECT_EQ(Applied("<p>", RmlEditing::SetStyle("<p>", 0, "color", FStringView("red"))), "<p style=\"color: red;\">");
    EXPECT_EQ(Applied("<p style=\"color: red\">", RmlEditing::SetStyle("<p style=\"color: red\">", 0, "color", kNone)), "<p>");
}

TEST(RmlEditing, ClassesGoOnAndOff)
{
    const std::string Text = "<p class=\"slot wide\">";
    EXPECT_EQ(Applied(Text, RmlEditing::SetClass(Text, 0, "open", true)), "<p class=\"slot wide open\">");
    EXPECT_EQ(Applied(Text, RmlEditing::SetClass(Text, 0, "slot", false)), "<p class=\"wide\">");
    EXPECT_EQ(Applied(Text, RmlEditing::SetClass(Text, 0, "slot", true)), "nothing");
    EXPECT_EQ(Applied("<p class=\"slot\">", RmlEditing::SetClass("<p class=\"slot\">", 0, "slot", false)), "<p>");
}

TEST(RmlEditing, ElementsKeepTheirLines)
{
    const std::string Text = "<body>\n    <p>one</p>\n    <p>two</p>\n</body>";
    const RmlEditing::FSpan One = SpanOf(Text, "<p>one</p>");
    const RmlEditing::FSpan Two = SpanOf(Text, "<p>two</p>");
    EXPECT_EQ(Applied(Text, RmlEditing::Duplicate(Text, One)), "<body>\n    <p>one</p>\n    <p>one</p>\n    <p>two</p>\n</body>");
    EXPECT_EQ(Applied(Text, RmlEditing::Remove(Text, One)), "<body>\n    <p>two</p>\n</body>");
    EXPECT_EQ(Applied(Text, RmlEditing::Swap(Text, One, Two)), "<body>\n    <p>two</p>\n    <p>one</p>\n</body>");

    const std::string Row = "<b>a</b><i>b</i>";
    EXPECT_EQ(Applied(Row, RmlEditing::Duplicate(Row, SpanOf(Row, "<b>a</b>"))), "<b>a</b><b>a</b><i>b</i>");
    EXPECT_EQ(Applied(Row, RmlEditing::Remove(Row, SpanOf(Row, "<b>a</b>"))), "<i>b</i>");
}

TEST(RmlEditing, PlacesFollowTheirText)
{
    const std::string Before = "<a/><b/><c/>";
    const std::string After = "<a/><b class=\"x\"/><c/>";
    EXPECT_EQ(*RmlEditing::Follow(Before, After, Before.find("<a")), After.find("<a"));
    EXPECT_EQ(*RmlEditing::Follow(Before, After, Before.find("<b")), After.find("<b"));
    EXPECT_EQ(*RmlEditing::Follow(Before, After, Before.find("<c")), After.find("<c"));
    EXPECT_FALSE(RmlEditing::Follow("<a/><b/><c/>", "<a/><c/>", 5));
    EXPECT_EQ(*RmlEditing::Follow(Before, Before, 6), 6u);
}
