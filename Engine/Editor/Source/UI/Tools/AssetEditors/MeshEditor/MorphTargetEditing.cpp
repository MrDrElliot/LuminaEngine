#include "EditorPCH.h"
#include "MorphTargetEditing.h"

#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Object/Cast.h"
#include "Renderer/MeshData.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/Transactions/EditorTransaction.h"
#include "UI/Widgets/WeightBar.h"

#include <utility>

namespace Lumina
{
    struct FMorphTargetEditing::FSnapshot
    {
        FSnapshot() = default;

        FSnapshot(const CSkeletalMesh& Mesh, const FSnapshot& Previous)
            : Poses(Mesh.MorphPoses)
        {
            const FMeshResource* Resource = Mesh.TryGetMeshResource();
            if (Resource == nullptr)
            {
                return;
            }
            NumVertices = Resource->Morphs.NumVertices;
            for (const FMorphTarget& Target : Resource->Morphs.Targets)
            {
                const auto Same = Algo::FindIf(Previous.Targets, [&](const TSharedPtr<const FMorphTarget>& Held) { return *Held == Target; });
                Targets.Add(Same != Previous.Targets.end() ? *Same : TSharedPtr<const FMorphTarget>(MakeShared<FMorphTarget>(Target)));
            }
        }

        void Restore(CSkeletalMesh& Mesh) const
        {
            FMorphTargetSet Set;
            Set.NumVertices = NumVertices;
            for (const TSharedPtr<const FMorphTarget>& Target : Targets)
            {
                Set.Targets.Add(*Target);
            }
            Mesh.SetMorphTargets(Move(Set));
            Mesh.MorphPoses = Poses;
            Mesh.MarkPackageDirty();
        }

        bool operator==(const FSnapshot&) const = default;

        TVector<TSharedPtr<const FMorphTarget>> Targets;
        TVector<SMorphPose>                     Poses;
        uint32                                  NumVertices = 0;
    };

    namespace
    {
        // Enough shapes that finding one by eye takes longer than typing.
        constexpr int32 kSearchFrom = 8;

        // As a part of the mesh's size.
        constexpr float kDefaultBrush = 0.06f;
    }

    const BrushUI::FTool FMorphTargetEditing::kBrushes[] =
    {
        { LE_ICON_HAND_FRONT_RIGHT, "Grab",    "Pull the skin along with the mouse",             IM_COL32(96, 176, 255, 255) },
        { LE_ICON_ARROW_EXPAND_ALL, "Inflate", "Push the skin outward, or inward with Ctrl held", IM_COL32(255, 168, 72, 255) },
        { LE_ICON_BLUR,             "Smooth",  "Even out bumps in the shape",                    IM_COL32(126, 220, 140, 255) },
        { LE_ICON_ERASER,           "Erase",   "Bring the skin back to where it rests",          IM_COL32(240, 104, 104, 255) },
    };

    FString FMorphTargetEditing::FormatLength(float Meters)
    {
        return Meters < 0.1f ? FString(Format("{:.1f} mm", Meters * 1000.0f)) : FString(Format("{:.2f} m", Meters));
    }

    FMorphTargetEditing::FMorphTargetEditing(FTransactionManager& InTransactions)
        : Transactions(&InTransactions)
        , LastSnapshot(MakeUnique<FSnapshot>())
    {
    }

    FMorphTargetEditing::~FMorphTargetEditing() = default;

    bool FMorphTargetEditing::IsPanelOpen() const
    {
        return PanelFrame >= 0 && ImGui::GetFrameCount() - PanelFrame <= 2;
    }

    const FMeshResource* FMorphTargetEditing::GetResource() const
    {
        const CSkeletalMesh* Target = Mesh.Get();
        return Target != nullptr ? Target->TryGetMeshResource() : nullptr;
    }

    int32 FMorphTargetEditing::FindSelected() const
    {
        const FMeshResource* Resource = GetResource();
        return Resource != nullptr && !Selected.IsNone() ? Resource->Morphs.Find(Selected) : Constants::kIndexNone;
    }

    void FMorphTargetEditing::SetMesh(CSkeletalMesh* InMesh)
    {
        CloseOpenTransaction();
        const bool bOther = Mesh.Get() != InMesh;
        Mesh = InMesh;
        Skin.Reset();
        NormalSolver.reset();
        if (bOther)
        {
            Preview = SMorphWeights();
            Brush.Radius = InMesh != nullptr ? Math::Max(Math::Length(InMesh->GetAABB().GetSize()) * kDefaultBrush, 1.0e-3f) : Brush.Radius;
            Select(FName());
        }
        RebuildRows();
    }

    void FMorphTargetEditing::OnUndoRedo()
    {
        Active.reset();
        RebuildRows();
    }

    void FMorphTargetEditing::CloseOpenTransaction()
    {
        if (Active != nullptr)
        {
            EndStroke();
        }
    }

    void FMorphTargetEditing::Select(FName Name)
    {
        Selected = Name;
        NameEdit = Name.IsNone() ? FString() : Name.ToString();
        const int32 Index = FindSelected();
        SelectedFrame = Index != Constants::kIndexNone ? GetResource()->Morphs.Targets[Index].Frames.Num() - 1 : 0;
        bSweep     = false;
        bHeatStale = true;
        bSculpt    = bSculpt && Index != Constants::kIndexNone;
    }

    void FMorphTargetEditing::RebuildRows()
    {
        Rows.Reset();
        bHeatStale = true;
        const FMeshResource* Resource = GetResource();
        if (Resource == nullptr)
        {
            return;
        }

        THashMap<FString, int32> GroupSizes;
        for (const FMorphTarget& Target : Resource->Morphs.Targets)
        {
            FRow& Row = Rows.EmplaceGetRef();
            Row.Name  = Target.Name;
            Row.Label = Target.Name.ToString();
            Row.Group = FString(MorphOps::FirstWord(Row.Label));
            for (const FMorphFrame& Frame : Target.Frames)
            {
                Row.MovedVertices = Math::Max(Row.MovedVertices, static_cast<uint32>(Frame.Vertices.Num()));
                Row.LargestMove   = Math::Max(Row.LargestMove, MorphOps::LargestMove(Frame));
            }
            ++GroupSizes.FindOrAdd(Row.Group, 0);
        }
        for (FRow& Row : Rows)
        {
            Row.Group = GroupSizes[Row.Group] > 1 ? Row.Group : FString();
        }

        const int32 Index = FindSelected();
        if (Index == Constants::kIndexNone)
        {
            Select(FName());
        }
        else
        {
            SelectedFrame = Math::Clamp(SelectedFrame, 0, Resource->Morphs.Targets[Index].Frames.Num() - 1);
        }
    }

    void FMorphTargetEditing::BeginTransaction(FName Name)
    {
        Transactions->BeginTransaction(Name);
        LastSnapshot = MakeUnique<FSnapshot>(*Mesh.Get(), *LastSnapshot);
        Transactions->Record(MakeUnique<TMeshSnapshotCommand<FSnapshot>>(Mesh.Get(), Name, *LastSnapshot));
    }

    void FMorphTargetEditing::Edit(FName Name, auto&& Change)
    {
        CSkeletalMesh* Target = Mesh.Get();
        const FMeshResource* Resource = GetResource();
        if (Resource == nullptr)
        {
            return;
        }

        CloseOpenTransaction();
        BeginTransaction(Name);
        FMorphTargetSet Set = Resource->Morphs;
        if (Set.IsEmpty())
        {
            // The vertices shapes will name, which a mesh without any has not numbered yet.
            Set.NumVertices = FSkinnedSurface(*Resource).NumVertices();
        }
        TVector<SMorphPose> Poses = Target->MorphPoses;
        Change(Set, Poses);
        Target->SetMorphTargets(Move(Set));
        Target->MorphPoses = Move(Poses);
        Target->MarkPackageDirty();
        Transactions->CommitTransaction();
        RebuildRows();
    }

    float FMorphTargetEditing::GetWeight(FName Name) const
    {
        if (const SMorphTargetWeight* Held = Preview.Find(Name))
        {
            return Held->Weight;
        }
        const int32 Index = GetResource()->Morphs.Find(Name);
        return AnimatedWeights.IsValidIndex(Index) ? AnimatedWeights[Index] : 0.0f;
    }

    void FMorphTargetEditing::SetWeight(FName Name, float Weight)
    {
        Preview.Set(Name, Weight);
        const FName Other = bLinkSides ? MorphOps::OtherSide(Name) : Name;
        if (Other != Name && GetResource()->Morphs.Find(Other) != Constants::kIndexNone)
        {
            Preview.Set(Other, Weight);
        }
    }

    void FMorphTargetEditing::DrawPanel()
    {
        PanelFrame = ImGui::GetFrameCount();
        const FMeshResource* Resource = GetResource();
        if (Resource == nullptr)
        {
            ImGui::TextDisabled("This mesh has no geometry.");
            return;
        }

        DrawToolbar();
        if (Rows.IsEmpty())
        {
            ImGui::Spacing();
            BrushUI::Hint("This mesh has no blend shapes. Reimport it from a file that has some with Import Blend Shapes on, or make one with the plus button and sculpt it here.");
            return;
        }

        DrawExpressions();
        const float Spacing = ImGui::GetStyle().ItemSpacing.y;
        const float Rest    = ImGui::GetContentRegionAvail().y - DetailsHeight - Spacing;
        DrawShapeList(Math::Max(Rest, ImGui::GetFrameHeightWithSpacing() * 6.0f));
        RunShapeAction(std::exchange(PendingAction, EShapeAction::None), PendingShape);

        const float Top = ImGui::GetCursorPosY();
        DrawSelectedShape();
        DetailsHeight = ImGui::GetCursorPosY() - Top;
        DrawActionPopups();
    }

    void FMorphTargetEditing::DrawToolbar()
    {
        if (ImGui::Button(LE_ICON_PLUS))
        {
            ImGui::OpenPopup("##New");
        }
        ImGui::SetItemTooltip("Make a blend shape");
        if (ImGui::BeginPopup("##New"))
        {
            const auto AddShape = [this](FName Wanted, FMorphFrame&& Frame)
            {
                FName Made;
                Edit("Add Blend Shape", [&](FMorphTargetSet& Set, TVector<SMorphPose>&)
                {
                    FMorphTarget& Target = Set.Targets.EmplaceGetRef();
                    Made        = Set.MakeUniqueName(Wanted);
                    Target.Name = Made;
                    Target.Frames.Add(Move(Frame));
                });
                Select(Made);
            };
            if (ImGui::MenuItem(LE_ICON_BRUSH " Empty Shape to Sculpt"))
            {
                AddShape("NewShape", FMorphFrame());
                bSculpt = true;
            }
            const bool bMixed = Algo::AnyOf(Weights, [](float Weight) { return Weight != 0.0f; });
            if (ImGui::MenuItem(LE_ICON_EMOTICON_OUTLINE " Shape from the Current Mix", nullptr, false, bMixed))
            {
                AddShape("Mix", MorphOps::Combine(GetResource()->Morphs, Weights));
                Preview = SMorphWeights();
                SetWeight(Selected, 1.0f);
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine();
        ToolToggle(LE_ICON_LINK_VARIANT, bLinkSides, "Move the left and right of a pair together, such as EyeBlinkLeft and EyeBlinkRight");
        ImGui::SameLine();
        ToolToggle(LE_ICON_HEADPHONES, bSolo, "Show the selected shape alone, at rest otherwise");
        ImGui::SameLine();
        ToolToggle(LE_ICON_THERMOMETER, bShowHeat, "Color the mesh by how far the selected shape moves it");
        ImGui::SameLine();
        ToolToggle(LE_ICON_ARROW_TOP_RIGHT, bShowArrows, "Draw where the selected shape takes each vertex");
        ImGui::SameLine();
        ToolToggle(LE_ICON_GHOST, bShowRest, "Show the mesh without the selected shape as a ghost");

        ImGui::SameLine();
        ImGui::BeginDisabled(FindSelected() == Constants::kIndexNone);
        bFrameSelected |= ImGui::Button(LE_ICON_IMAGE_FILTER_CENTER_FOCUS);
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Look closely at the part the selected shape moves. Double-clicking a shape does the same.");
        ImGui::SameLine();
        ImGui::BeginDisabled(Preview.Entries.IsEmpty());
        if (ImGui::Button(LE_ICON_RESTORE))
        {
            Preview = SMorphWeights();
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Let go of every slider");

        if (Rows.Num() >= kSearchFrom)
        {
            ImGuiX::SearchBar("##Search", Search, "Search shapes", ImGui::GetContentRegionAvail().x);
        }
    }

    void FMorphTargetEditing::DrawExpressions()
    {
        CSkeletalMesh* Target = Mesh.Get();
        const float RowEnd = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        const auto FitsBeside = [RowEnd](const char* Label)
        {
            const ImGuiStyle& Style = ImGui::GetStyle();
            if (ImGui::GetItemRectMax().x + Style.ItemSpacing.x + ImGui::CalcTextSize(Label).x + Style.FramePadding.x * 2.0f <= RowEnd)
            {
                ImGui::SameLine();
            }
        };

        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Expressions");
        for (int32 i = 0; i < Target->MorphPoses.Num(); ++i)
        {
            ImGui::PushID(i);
            const FString Label = Target->MorphPoses[i].Name.ToString();
            FitsBeside(*Label);
            if (ImGui::Button(*Label))
            {
                Preview = Target->MorphPoses[i].Weights;
            }
            ImGui::SetItemTooltip("%d shapes. Play it from code with ApplyMorphPose(\"%s\").", Target->MorphPoses[i].Weights.Entries.Num(), *Label);
            if (ImGui::BeginPopupContextItem())
            {
                const bool bUpdate = ImGui::MenuItem(LE_ICON_CONTENT_SAVE " Update from the Sliders", nullptr, false, !Preview.Entries.IsEmpty());
                const bool bDelete = ImGui::MenuItem(LE_ICON_DELETE_OUTLINE " Delete");
                ImGui::EndPopup();
                if (bUpdate || bDelete)
                {
                    Edit(bUpdate ? "Update Expression" : "Delete Expression", [&](FMorphTargetSet&, TVector<SMorphPose>& Poses)
                    {
                        if (bUpdate)
                        {
                            Poses[i].Weights = Preview;
                        }
                        else
                        {
                            Poses.RemoveAt(i);
                        }
                    });
                    ImGui::PopID();
                    return;
                }
            }
            ImGui::PopID();
        }

        constexpr const char* kSave = LE_ICON_CONTENT_SAVE " Save Mix";
        FitsBeside(kSave);
        ImGui::BeginDisabled(!Algo::AnyOf(Weights, [](float Weight) { return Weight != 0.0f; }));
        if (ImGui::Button(kSave))
        {
            ExpressionName = FString();
            ImGui::OpenPopup("##SaveMix");
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Keep the shapes as they stand under a name, to play from code with ApplyMorphPose");
        if (ImGui::BeginPopup("##SaveMix"))
        {
            if (ImGui::IsWindowAppearing())
            {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14.0f);
            const bool bEntered = ImGuiX::InputText("##Name", ExpressionName, ImGuiInputTextFlags_EnterReturnsTrue, "Expression name");
            ImGui::SameLine();
            if ((ImGui::Button("Save") || bEntered) && !ExpressionName.IsEmpty())
            {
                SMorphPose Pose;
                Pose.Name = FName(ExpressionName);
                for (int32 i = 0; i < Rows.Num() && i < Weights.Num(); ++i)
                {
                    if (Weights[i] != 0.0f)
                    {
                        Pose.Weights.Set(Rows[i].Name, Weights[i]);
                    }
                }
                Edit("Save Expression", [&](FMorphTargetSet&, TVector<SMorphPose>& Poses)
                {
                    SMorphPose* Same = Poses.FindByPredicate([&](const SMorphPose& Existing) { return Existing.Name == Pose.Name; });
                    (Same != nullptr ? *Same : Poses.EmplaceGetRef()) = Pose;
                });
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    void FMorphTargetEditing::DrawShapeList(float Height)
    {
        constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_PadOuterX;
        if (!ImGui::BeginTable("##Shapes", 3, kFlags, ImVec2(0.0f, Height)))
        {
            return;
        }
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.45f);
        ImGui::TableSetupColumn("Weight", ImGuiTableColumnFlags_WidthStretch, 0.55f);
        ImGui::TableSetupColumn("Reset", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, ImGui::GetFrameHeight());

        const auto Passes = [this](const FRow& Row) { return ImGuiX::PassSearchFilter(Search, Row.Label); };
        const auto DrawGroup = [&](const FString& Group)
        {
            for (int32 i = 0; i < Rows.Num(); ++i)
            {
                if (Rows[i].Group == Group && Passes(Rows[i]))
                {
                    DrawShapeRow(i);
                }
            }
        };

        TVector<const FString*> Groups;
        for (const FRow& Row : Rows)
        {
            if (Passes(Row) && !Row.Group.IsEmpty() && !Algo::AnyOf(Groups, [&](const FString* Known) { return *Known == Row.Group; }))
            {
                Groups.Add(&Row.Group);
            }
        }
        for (const FString* Group : Groups)
        {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            constexpr ImGuiTreeNodeFlags kHeader = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_FramePadding;
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::SectionHeader());
            const bool bOpen = ImGui::TreeNodeEx(**Group, kHeader);
            ImGui::PopStyleColor();
            if (bOpen)
            {
                DrawGroup(*Group);
                ImGui::TreePop();
            }
        }
        const float Indent = Groups.IsEmpty() ? 0.0f : ImGui::GetStyle().IndentSpacing;
        ImGui::Indent(Math::Max(Indent, FLT_MIN));
        DrawGroup(FString());
        ImGui::Unindent(Math::Max(Indent, FLT_MIN));
        ImGui::EndTable();
    }

    void FMorphTargetEditing::DrawShapeRow(int32 Index)
    {
        const FRow& Row = Rows[Index];
        ImGui::PushID(Index);
        ImGui::TableNextRow();
        if (Row.Name == Selected)
        {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, EditorColors::U32(EditorColors::WithAlpha(EditorColors::Accent(), 0.28f)));
        }
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        if (ImGui::Selectable(*Row.Label, Row.Name == Selected, ImGuiSelectableFlags_AllowDoubleClick))
        {
            Select(Row.Name);
            bFrameSelected |= ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        }
        if (Row.Name == Selected && std::exchange(bScrollToSelected, false))
        {
            ImGui::SetScrollHereY();
        }
        ImGui::SetItemTooltip("Moves %u vertices, up to %s", Row.MovedVertices, *FormatLength(Row.LargestMove));

        if (ImGui::BeginPopupContextItem())
        {
            const EShapeAction Action = DrawShapeActions(true);
            if (Action != EShapeAction::None)
            {
                PendingAction = Action;
                PendingShape  = Index;
            }
            ImGui::EndPopup();
        }

        ImGui::TableNextColumn();
        const bool bHeld = Preview.Find(Row.Name) != nullptr;
        float Weight = GetWeight(Row.Name);
        ImGui::SetNextItemWidth(-FLT_MIN);
        const ImVec4 Fill = bHeld ? EditorColors::Accent() : EditorColors::AccentAlt();
        if (EditorWidgets::WeightBar("##Weight", Weight, EditorColors::U32(EditorColors::WithAlpha(Fill, 0.6f))))
        {
            SetWeight(Row.Name, Weight);
        }
        if (ImGui::IsItemActivated())
        {
            Select(Row.Name);
        }

        ImGui::TableNextColumn();
        if (bHeld)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
            if (ImGui::Button(LE_ICON_RESTORE, ImVec2(-FLT_MIN, 0.0f)))
            {
                Preview.Remove(Row.Name);
                if (bLinkSides)
                {
                    Preview.Remove(MorphOps::OtherSide(Row.Name));
                }
            }
            ImGui::PopStyleColor();
            ImGui::SetItemTooltip("Let go of this slider, so the preview clip or rest decides");
        }
        ImGui::PopID();
    }

    FMorphTargetEditing::EShapeAction FMorphTargetEditing::DrawShapeActions(bool bMenu)
    {
        struct FAction
        {
            EShapeAction Action;
            const char*  Icon;
            const char*  Label;
            const char*  Tooltip;
        };
        constexpr FAction kActions[] =
        {
            { EShapeAction::Duplicate, LE_ICON_CONTENT_DUPLICATE, "Duplicate", "Copy the shape under a new name" },
            { EShapeAction::Mirror,    LE_ICON_MIRROR,            "Mirror",    "Turn the shape over to the other side of the mesh, replacing its other half when it has one" },
            { EShapeAction::Split,     LE_ICON_CALL_SPLIT,        "Split",     "Make a left and a right shape that add up to this one" },
            { EShapeAction::Scale,     LE_ICON_RESIZE,            "Scale",     "Make the shape stronger or weaker for good" },
            { EShapeAction::Delete,    LE_ICON_DELETE_OUTLINE,    "Delete",    "Remove the shape, also from every expression" },
        };

        // Words when every one of them fits, and the icons alone in a narrow panel.
        const auto TextOf = [](const FAction& Action) { return FString(Format("{} {}", Action.Icon, Action.Label)); };
        EShapeAction Picked = EShapeAction::None;
        const float Width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * (IM_ARRAYSIZE(kActions) - 1)) / IM_ARRAYSIZE(kActions);
        const bool bWords = !Algo::AnyOf(kActions, [&](const FAction& Action) { return ImGui::CalcTextSize(*TextOf(Action)).x > Width; });
        for (const FAction& Action : kActions)
        {
            bool bClicked = false;
            if (bMenu)
            {
                bClicked = ImGui::MenuItem(*TextOf(Action));
            }
            else
            {
                bClicked = ImGui::Button(bWords ? *TextOf(Action) : Action.Icon, ImVec2(Width, 0.0f));
                ImGui::SetItemTooltip("%s\n%s", Action.Label, Action.Tooltip);
                if (&Action != &kActions[IM_ARRAYSIZE(kActions) - 1])
                {
                    ImGui::SameLine();
                }
            }
            Picked = bClicked ? Action.Action : Picked;
        }
        return Picked;
    }

    void FMorphTargetEditing::RunShapeAction(EShapeAction Action, int32 Index)
    {
        if (Action == EShapeAction::None)
        {
            return;
        }

        const FName Name = Rows[Index].Name;
        FName Next = Name;
        switch (Action)
        {
        case EShapeAction::Duplicate:
            Edit("Duplicate Blend Shape", [&](FMorphTargetSet& Set, TVector<SMorphPose>&)
            {
                FMorphTarget Copy = Set.Targets[Index];
                Copy.Name = Next = Set.MakeUniqueName(Name);
                Set.Targets.Insert(Move(Copy), Index + 1);
            });
            break;
        case EShapeAction::Mirror:
            Skin.Build(*GetResource());
            Edit("Mirror Blend Shape", [&](FMorphTargetSet& Set, TVector<SMorphPose>&)
            {
                FMorphTarget Mirrored = MorphOps::Mirror(Set.Targets[Index], Skin.GetSurface());
                const FName Other = MorphOps::OtherSide(Name);
                const int32 Held  = Other != Name ? Set.Find(Other) : Constants::kIndexNone;
                Mirrored.Name = Next = Other != Name ? Other : Set.MakeUniqueName(FName(Format("{}Mirrored", Name)));
                if (Held != Constants::kIndexNone)
                {
                    Set.Targets[Held] = Move(Mirrored);
                }
                else
                {
                    Set.Targets.Insert(Move(Mirrored), Index + 1);
                }
            });
            break;
        case EShapeAction::Delete:
            Edit("Delete Blend Shape", [&](FMorphTargetSet& Set, TVector<SMorphPose>& Poses)
            {
                Set.Targets.RemoveAt(Index);
                for (SMorphPose& Pose : Poses)
                {
                    Pose.Weights.Remove(Name);
                }
                Next = Set.IsEmpty() ? FName() : Set.Targets[Math::Min(Index, Set.Targets.Num() - 1)].Name;
            });
            Preview.Remove(Name);
            break;
        case EShapeAction::Split:
            OpenPopup = "##Split";
            break;
        case EShapeAction::Scale:
            ScaleFactor = 1.0f;
            OpenPopup = "##Scale";
            break;
        default:
            break;
        }
        if (Next != Name)
        {
            Select(Next);
        }
    }

    void FMorphTargetEditing::DrawActionPopups()
    {
        // Opened here rather than from the row, whose ids are gone once its menu closes.
        if (OpenPopup != nullptr)
        {
            ImGui::OpenPopup(OpenPopup);
            OpenPopup = nullptr;
        }

        const int32 Index = FindSelected();
        if (Index == Constants::kIndexNone)
        {
            return;
        }
        const float Width = ImGui::GetFontSize() * 14.0f;

        if (ImGui::BeginPopup("##Split"))
        {
            ImGui::TextUnformatted("Split into left and right");
            float Percent = SplitBlend * 100.0f;
            ImGui::SetNextItemWidth(Width);
            if (ImGui::SliderFloat("##Blend", &Percent, 0.0f, 50.0f, "%.0f%% of the width blended"))
            {
                SplitBlend = Percent / 100.0f;
            }
            ImGui::SetItemTooltip("How wide a band down the middle both sides share");
            if (ImGui::Button("Split", ImVec2(Width, 0.0f)))
            {
                Skin.Build(*GetResource());
                Edit("Split Blend Shape", [&](FMorphTargetSet& Set, TVector<SMorphPose>&)
                {
                    const FMorphTarget Whole = Set.Targets[Index];
                    const float        Blend = Skin.GetSurface().Bounds.GetSize().x * SplitBlend;
                    int32 At = Index;
                    for (const auto& [Side, Suffix] : { std::pair{ MorphOps::ESide::Left, "Left" }, std::pair{ MorphOps::ESide::Right, "Right" } })
                    {
                        FMorphTarget Half = MorphOps::KeepSide(Whole, Skin.GetSurface(), Side, Blend);
                        Half.Name = Set.MakeUniqueName(FName(Format("{}{}", Whole.Name, Suffix)));
                        Set.Targets.Insert(Move(Half), ++At);
                    }
                });
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (ImGui::BeginPopup("##Scale"))
        {
            ImGui::TextUnformatted("Scale the shape");
            ImGui::SetNextItemWidth(Width);
            ImGui::SliderFloat("##Factor", &ScaleFactor, 0.0f, 3.0f, "%.2f times");
            if (ImGui::Button("Apply", ImVec2(Width, 0.0f)))
            {
                Edit("Scale Blend Shape", [&](FMorphTargetSet& Set, TVector<SMorphPose>&) { MorphOps::Scale(Set.Targets[Index], ScaleFactor); });
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }

    void FMorphTargetEditing::DrawSelectedShape()
    {
        const int32 Index = FindSelected();
        if (Index == Constants::kIndexNone)
        {
            BrushUI::Hint("Pick a shape in the list, or point at the mesh to see which shapes move that spot and click to pick one.");
            return;
        }

        const FRow Row = Rows[Index];
        ImGui::SeparatorText("Selected Shape");

        // Each shape has a field of its own, or text left in it when another is picked would rename that one.
        ImGui::PushID(*Row.Label);
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGuiX::InputText("##Name", NameEdit, ImGuiInputTextFlags_None, "Name");
        ImGui::PopID();
        if (ImGui::IsItemDeactivatedAfterEdit() && !NameEdit.IsEmpty() && NameEdit != Row.Label)
        {
            FName Renamed;
            Edit("Rename Blend Shape", [&](FMorphTargetSet& Set, TVector<SMorphPose>& Poses)
            {
                Renamed = Set.MakeUniqueName(FName(NameEdit));
                Set.Targets[Index].Name = Renamed;
                for (SMorphPose& Pose : Poses)
                {
                    for (SMorphTargetWeight& Part : Pose.Weights.Entries)
                    {
                        Part.Target = Part.Target == Row.Name ? Renamed : Part.Target;
                    }
                }
            });
            if (const SMorphTargetWeight* Held = Preview.Find(Row.Name))
            {
                const float Weight = Held->Weight;
                Preview.Remove(Row.Name);
                Preview.Set(Renamed, Weight);
            }
            Select(Renamed);
            return;
        }
        ImGui::SetItemTooltip("Animation clips and code find the shape by this name, so renaming it stops clips that use the old one");

        ImGui::TextDisabled("Moves %u of %u vertices, up to %s", Row.MovedVertices, GetResource()->Morphs.NumVertices, *FormatLength(Row.LargestMove));

        DrawInBetweens(Index);
        const EShapeAction Action = DrawShapeActions(false);
        if (Action != EShapeAction::None)
        {
            RunShapeAction(Action, Index);
            return;
        }

        ImGui::PushStyleColor(ImGuiCol_Button, bSculpt ? EditorColors::WithAlpha(EditorColors::Accent(), 0.55f) : EditorColors::Button());
        if (ImGui::Button(bSculpt ? LE_ICON_BRUSH " Done Sculpting" : LE_ICON_BRUSH " Sculpt This Shape", ImVec2(-FLT_MIN, 0.0f)))
        {
            CloseOpenTransaction();
            bSculpt = !bSculpt;
            bSweep  = false;
        }
        ImGui::PopStyleColor();
        if (bSculpt)
        {
            DrawSculptSettings();
        }
    }

    void FMorphTargetEditing::DrawInBetweens(int32 Index)
    {
        const TVector<FMorphFrame>& Frames = GetResource()->Morphs.Targets[Index].Frames;
        ImGui::BeginDisabled(bSculpt);
        if (ImGui::Button(bSweep ? LE_ICON_PAUSE : LE_ICON_PLAY))
        {
            bSweep    = !bSweep;
            SweepTime = 0.0f;
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Play the shape from rest to full and back");

        int32 Removed = Constants::kIndexNone;
        for (int32 i = 0; i < Frames.Num(); ++i)
        {
            ImGui::PushID(i);
            ImGui::SameLine();
            const bool bPicked = i == SelectedFrame;
            ImGui::PushStyleColor(ImGuiCol_Button, bPicked ? EditorColors::WithAlpha(EditorColors::Accent(), 0.55f) : EditorColors::Button());
            if (ImGui::Button(*FString(Format("{:.0f}%", Frames[i].Weight * 100.0f))))
            {
                CloseOpenTransaction();
                SelectedFrame = i;
                bHeatStale    = true;
                Preview.Set(Selected, Frames[i].Weight);
            }
            ImGui::PopStyleColor();
            const bool bFull = i == Frames.Num() - 1;
            ImGui::SetItemTooltip(bFull ? "The full shape. Click to show it, and sculpting changes it." : "An in-between the shape passes through here. Click to show it, and sculpting changes it. Right-click to remove it.");
            if (!bFull && ImGui::BeginPopupContextItem())
            {
                Removed = ImGui::MenuItem(LE_ICON_DELETE_OUTLINE " Remove In-Between") ? i : Removed;
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        if (Removed != Constants::kIndexNone)
        {
            Edit("Remove In-Between", [&](FMorphTargetSet& Set, TVector<SMorphPose>&) { Set.Targets[Index].Frames.RemoveAt(Removed); });
            Select(Selected);
            return;
        }

        const float Weight = GetWeight(Selected);
        const bool bFree = Weight > 0.01f && Weight < 0.99f && !Algo::AnyOf(Frames, [Weight](const FMorphFrame& Frame) { return Math::Abs(Frame.Weight - Weight) < 0.01f; });
        ImGui::SameLine();
        ImGui::BeginDisabled(!bFree);
        const FString Label = bFree ? FString(Format(LE_ICON_PLUS " In-Between at {:.0f}%###Add", Weight * 100.0f)) : FString(LE_ICON_PLUS " In-Between###Add");
        if (ImGui::Button(*Label))
        {
            Edit("Add In-Between", [&](FMorphTargetSet& Set, TVector<SMorphPose>&) { MorphOps::AddInBetween(Set.Targets[Index], Weight); });
            SelectedFrame = Algo::IndexOf(GetResource()->Morphs.Targets[Index].Frames, Weight, &FMorphFrame::Weight);
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("Sculpt how the shape looks partway, so an eyelid can follow the eye instead of cutting through it.\nSet the slider to where it belongs first.");
        }
    }

    void FMorphTargetEditing::DrawSculptSettings()
    {
        int32 Tool = static_cast<int32>(Brush.Brush);
        if (BrushUI::ToolPalette(kBrushes, IM_ARRAYSIZE(kBrushes), Tool))
        {
            Brush.Brush = static_cast<EMorphBrush>(Tool);
        }
        const float Size = Math::Length(Mesh.Get()->GetAABB().GetSize());
        BrushUI::BrushSection(Brush.Radius, Size * kMaxBrush, Brush.Strength, Brush.Falloff, Brush.Curve, kBrushes[Tool].Color, Size * kMinBrush, "%.3f m");
        ImGui::Checkbox("Both Sides", &Brush.bSymmetric);
        ImGui::SetItemTooltip("Do the same on the other side of the mesh, across X = 0");
        BrushUI::Hint("Drag on the mesh. [ and ] change the size, with Shift the strength. Escape while dragging takes the stroke back.");
    }

    void FMorphTargetEditing::DrawViewMenuItems()
    {
        ImGui::MenuItem(LE_ICON_THERMOMETER " Blend Shape Heat Map", nullptr, &bShowHeat);
        ImGui::MenuItem(LE_ICON_ARROW_TOP_RIGHT " Blend Shape Arrows", nullptr, &bShowArrows);
        ImGui::MenuItem(LE_ICON_GHOST " Ghost without the Shape", nullptr, &bShowRest);
    }
}
