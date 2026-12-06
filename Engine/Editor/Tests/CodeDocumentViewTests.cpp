#include <gtest/gtest.h>

#include "UI/CodeEditor/CodeDocumentView.h"
#include "UI/Tools/EditorToolRegistry.h"

using namespace Lumina;

namespace
{
    class FLabeledView : public ICodeDocumentView
    {
    public:

        explicit FLabeledView(const char* InLabel) : Label(InLabel) {}

        FStringView GetLabel() const override { return Label; }
        void Draw(FCodeEditor&, const ImVec2&) override {}

    private:

        const char* Label;
    };

    FString LabelFor(FStringView VirtualPath)
    {
        const TUniquePtr<ICodeDocumentView> View = FEditorToolRegistry::Get().CreateCodeDocumentView(VirtualPath);
        return View != nullptr ? FString(View->GetLabel()) : FString();
    }
}

// A graph plugin claims only the scripts it generated, so every other script keeps whichever view was there before.
TEST(CodeDocumentViewTests, TheNewestViewThatAcceptsAFileWinsAndTheOwnerTakesItsViewsAway)
{
    const FName Owner("CodeDocumentViewTests");
    FEditorToolRegistry& Registry = FEditorToolRegistry::Get();

    Registry.RegisterCodeDocumentView(".cs", [](FStringView) -> TUniquePtr<ICodeDocumentView>
    {
        return MakeUnique<FLabeledView>("Outline");
    }, Owner);
    Registry.RegisterCodeDocumentView("CS", [](FStringView VirtualPath) -> TUniquePtr<ICodeDocumentView>
    {
        if (!VirtualPath.Contains("Graph"))
        {
            return nullptr;
        }
        return MakeUnique<FLabeledView>("Visual");
    }, Owner);

    EXPECT_EQ(LabelFor("/Game/Scripts/DoorGraph.cs"), "Visual");
    EXPECT_EQ(LabelFor("/Game/Scripts/Door.CS"), "Outline");
    EXPECT_EQ(LabelFor("/Game/Scripts/DoorGraph.json"), "");

    EXPECT_EQ(Registry.UnregisterAll(Owner), 2);
    EXPECT_EQ(LabelFor("/Game/Scripts/DoorGraph.cs"), "");
}
