#include <gtest/gtest.h>

#include "UI/Tools/AssetEditors/UIDocumentEditor/RmlBindingAnalysis.h"

using namespace Lumina;

TEST(RmlBindingAnalysis, EnclosingFindsTheInnermostDataModel)
{
    const std::string_view Text =
        "<body data-model=\"Outer\">"
        "<span data-text=\"Score\"/>"
        "<div data-model=\"Inner\"><p data-if=\"Ready\">{{ Name }}</p></div>"
        "<em data-text=\"Lives\"></em>"
        "</body><footer/>";

    EXPECT_EQ(RmlBinding::Enclosing(Text, Text.find("<span")).Model, "Outer");
    EXPECT_EQ(RmlBinding::Enclosing(Text, Text.find("<div")).Model, "Inner");
    EXPECT_EQ(RmlBinding::Enclosing(Text, Text.find("<p")).Model, "Inner");
    EXPECT_EQ(RmlBinding::Enclosing(Text, Text.find("Name")).Model, "Inner");
    EXPECT_EQ(RmlBinding::Enclosing(Text, Text.find("<em")).Model, "Outer");
    EXPECT_EQ(RmlBinding::Enclosing(Text, Text.find("<footer")).Model, "");
}

// Two loops may use the same name for what they go over, each with members of its own.
TEST(RmlBindingAnalysis, LoopsThatShareANameKeepTheirOwnMembers)
{
    const std::string_view Text =
        "<body data-model=\"Bag\">"
        "<p data-for=\"Item : Items\">{{ Item.Name }}<em data-for=\"Need : Item.Needs\">{{ Need.Count }}</em></p>"
        "<p data-for=\"Item : Notes\">{{ Item.Title }}</p>"
        "<p data-for=\"Item : Gone\"></p>"
        "{{ Item.Name }}"
        "</body>";
    RmlBinding::FDocumentBindings Bindings;
    RmlBinding::Scan(Text, Bindings);
    ASSERT_EQ(Bindings.ForScopes.Num(), 4);

    FUIDesignModel Bag;
    Bag.Name = "Bag";
    FUIDesignList& Items = Bag.Lists.AddDefaultedGetRef();
    Items.Name = "Items";
    Items.Members.Add("Name");
    Items.Members.Add("Needs");
    FUIDesignList& Notes = Bag.Lists.AddDefaultedGetRef();
    Notes.Name = "Notes";
    Notes.Members.Add("Title");

    TVector<RmlBinding::FProblem> Problems;
    RmlBinding::Lint(Bindings, { Bag }, { true }, Problems);
    ASSERT_EQ(Problems.Num(), 2);
    EXPECT_TRUE(Problems[0].Message.Contains("Gone"));
    EXPECT_TRUE(Problems[1].Message.Contains("Item"));

    const RmlBinding::FEnclosing Inside = RmlBinding::Enclosing(Text, Text.find("Need.Count"));
    ASSERT_EQ(Inside.Loops.Num(), 2);
    EXPECT_EQ(Inside.Loops[0].List, "Items");
    EXPECT_EQ(Inside.Loops[1].Alias, "Need");
}
