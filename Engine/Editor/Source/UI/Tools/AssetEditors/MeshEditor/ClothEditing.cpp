#include "EditorPCH.h"
#include "ClothEditing.h"

#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/PhysicsAsset/PhysicsAsset.h"
#include "Assets/Factories/Factory.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Object/Package/Package.h"
#include "MorphTargetOps.h"
#include "Renderer/MeshData.h"
#include "Renderer/SkeletonResource.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/AssetEditors/PhysicsAsset/PhysicsBodyDrawing.h"
#include "UI/Tools/EditorAssetActions.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/World.h"

namespace Lumina
{
    struct FClothEditing::FSnapshot
    {
        FSnapshot() = default;

        FSnapshot(const CSkeletalMesh& Mesh, const FSnapshot&)
            : Settings(Mesh.ClothPieces)
            , Body(Mesh.ClothBody)
        {
            const FMeshResource* Resource = Mesh.TryGetMeshResource();
            Cloth = Resource != nullptr ? Resource->Cloth : FClothMap();
        }

        void Restore(CSkeletalMesh& Mesh) const
        {
            Mesh.SetClothPieces(FClothMap(Cloth), TVector<SClothSettings>(Settings));
            Mesh.ClothBody = Body;
            Mesh.MarkPackageDirty();
        }

        bool operator==(const FSnapshot&) const = default;

        FClothMap                       Cloth;
        TVector<SClothSettings>         Settings;
        TStrongObjectPtr<CPhysicsAsset> Body;
    };

    namespace
    {
        // As a part of the mesh's size.
        constexpr float kDefaultBrush = 0.06f;
        constexpr float kMinBrush     = 2.0e-3f;
        constexpr float kMaxBrush     = 0.5f;

        // Past which a gentle breeze is a gale.
        constexpr float kMaxBreeze = 20.0f;

        const char* const kEdges[]   = { "Top", "Bottom", "Left", "Right", "Front", "Back" };
        const char* const kMotions[] = { "Still", "Walk", "Turn", "Hop" };
    }

    const BrushUI::FTool FClothEditing::kBrushes[] =
    {
        { LE_ICON_WEATHER_WINDY, "Loosen", "Let the skin swing as far as Looseness says",      IM_COL32(255, 140, 72, 255) },
        { LE_ICON_PIN,           "Pin",    "Hold cloth to the bones, which is what it hangs from", IM_COL32(96, 176, 255, 255) },
        { LE_ICON_BLUR,          "Smooth", "Even out the step from held to loose",             IM_COL32(126, 220, 140, 255) },
        { LE_ICON_ERASER,        "Erase",  "Make it skin again rather than cloth",             IM_COL32(240, 104, 104, 255) },
    };

    FClothEditing::FClothEditing(FTransactionManager& InTransactions)
        : Transactions(&InTransactions)
    {
        SettingsTable.SetShowSearchBar(false);
        SettingsTable.SetStartEditCallback([this](const FPropertyChangedEvent& Event)
        {
            CloseOpenTransaction();
            BeginTransaction(Event.PropertyName);
        });
        SettingsTable.SetPostEditCallback([this](const FPropertyChangedEvent&)
        {
            Mesh.Get()->MatchClothBudgets();
            Mesh.Get()->MarkPackageDirty();
            Refresh();
        });
        SettingsTable.SetFinishEditCallback([this](const FPropertyChangedEvent&) { Transactions->CommitTransaction(); });
    }

    FClothEditing::~FClothEditing() = default;

    bool FClothEditing::IsPanelOpen() const
    {
        return PanelFrame >= 0 && ImGui::GetFrameCount() - PanelFrame <= 2;
    }

    const FMeshResource* FClothEditing::GetResource() const
    {
        const CSkeletalMesh* Target = Mesh.Get();
        return Target != nullptr ? Target->TryGetMeshResource() : nullptr;
    }

    SClothSettings* FClothEditing::GetSelected() const
    {
        CSkeletalMesh* Target = Mesh.Get();
        return Target != nullptr && Target->ClothPieces.IsValidIndex(Selected) ? &Target->ClothPieces[Selected] : nullptr;
    }

    void FClothEditing::SetMesh(CSkeletalMesh* InMesh)
    {
        CloseOpenTransaction();
        const bool bOther = Mesh.Get() != InMesh;
        Mesh = InMesh;
        View.Reset();
        Map = FClothMap();
        if (bOther)
        {
            Brush.Radius = InMesh != nullptr ? Math::Max(Math::Length(InMesh->GetAABB().GetSize()) * kDefaultBrush, 1.0e-3f) : Brush.Radius;
        }
        Refresh();
    }

    void FClothEditing::OnUndoRedo()
    {
        Stroke.reset();
        bHanging = false;
        Refresh();
    }

    void FClothEditing::CloseOpenTransaction()
    {
        if (Stroke != nullptr || bHanging)
        {
            Stroke.reset();
            bHanging = false;
            Commit(TVector<SClothSettings>(Mesh.Get()->ClothPieces));
            Transactions->CommitTransaction();
        }
    }

    void FClothEditing::Select(int32 Piece)
    {
        CloseOpenTransaction();
        Selected    = Piece;
        bPaintStale = true;
        SClothSettings* Settings = GetSelected();
        bPaint = bPaint && Settings != nullptr;
        SettingsTable.SetObject(Settings, SClothSettings::StaticStruct());
        SettingsTable.MarkDirty();
    }

    void FClothEditing::Refresh()
    {
        const FMeshResource* Resource = GetResource();
        Map         = Resource != nullptr ? Resource->Cloth : FClothMap();
        Baked       = Resource != nullptr ? BakeCloth(*Resource) : FClothGpuData();
        bPaintStale = true;

        // Pointed at again only when the list has moved, since a row may be in the middle of an edit.
        const int32 Count = Mesh.Get() != nullptr ? Mesh.Get()->ClothPieces.Num() : 0;
        Selected = Math::Min(Selected == Constants::kIndexNone && Count > 0 ? 0 : Selected, Count - 1);
        if (SettingsTable.GetObject() != GetSelected())
        {
            Select(Selected);
            if (OnPiecesEdited)
            {
                OnPiecesEdited();
            }
        }
    }

    void FClothEditing::BeginTransaction(FName Name)
    {
        Transactions->BeginTransaction(Name);
        Transactions->Record(MakeUnique<TMeshSnapshotCommand<FSnapshot>>(Mesh.Get(), Name, FSnapshot(*Mesh.Get(), FSnapshot())));
    }

    void FClothEditing::Commit(TVector<SClothSettings>&& Settings)
    {
        CSkeletalMesh* Target = Mesh.Get();
        Target->SetClothPieces(FClothMap(Map), Move(Settings));
        Target->MarkPackageDirty();
        Refresh();
    }

    void FClothEditing::Edit(FName Name, auto&& Change)
    {
        const FMeshResource* Resource = GetResource();
        if (Resource == nullptr || !View.Build(*Resource))
        {
            return;
        }
        CloseOpenTransaction();
        BeginTransaction(Name);
        TVector<SClothSettings> Settings = Mesh.Get()->ClothPieces;
        Map.Resize(View.GetSurface().NumVertices());
        Map.Budgets.SetNum(Settings.Num());
        Change(Map, Settings);
        Commit(Move(Settings));
        Transactions->CommitTransaction();
    }

    void FClothEditing::DrawPanel()
    {
        PanelFrame = ImGui::GetFrameCount();
        const FMeshResource* Resource = GetResource();
        if (Resource == nullptr || !View.Build(*Resource))
        {
            ImGui::TextDisabled("This mesh has no geometry to turn into cloth.");
            return;
        }
        if (SettingsTable.GetObject() != GetSelected())
        {
            Select(Math::Min(Selected, Mesh.Get()->ClothPieces.Num() - 1));
        }

        DrawToolbar();
        if (Mesh.Get()->ClothPieces.IsEmpty())
        {
            ImGui::Spacing();
            BrushUI::Hint("This mesh has no cloth. Use the plus button to turn one of its materials into cloth, or to start an empty piece and paint it on the skin.");
            return;
        }
        DrawPieces();
        DrawSelectedPiece();
        DrawBody();
        DrawTryOut();
    }

    void FClothEditing::DrawToolbar()
    {
        ImGui::BeginDisabled(Mesh.Get()->ClothPieces.Num() >= static_cast<int32>(kMaxClothPieces));
        if (ImGui::Button(LE_ICON_PLUS))
        {
            ImGui::OpenPopup("##NewPiece");
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Make a piece of cloth");
        DrawNewPiecePopup();

        ImGui::SameLine();
        ToolToggle(bSimulate ? LE_ICON_PAUSE : LE_ICON_PLAY, bSimulate, "Simulate the cloth in the preview");
        ImGui::SameLine();
        ImGui::BeginDisabled(!bSimulate || Mesh.Get()->ClothPieces.IsEmpty());
        bRestart |= ImGui::Button(LE_ICON_RESTART);
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Start the cloth over from where the bones hold it");
        ImGui::SameLine();
        ToolToggle(LE_ICON_FORMAT_PAINT, bShowPaint, "Color the cloth from held in blue to loose in red, while it is not simulating");
        ImGui::SameLine();
        ToolToggle(LE_ICON_VECTOR_TRIANGLE, bShowPoints, "Draw the points the cloth is simulated with, while it is not simulating");
        ImGui::SameLine();
        ToolToggle(LE_ICON_HUMAN, bShowBodies, "Draw the body the cloth is kept outside of");
    }

    void FClothEditing::DrawNewPiecePopup()
    {
        if (!ImGui::BeginPopup("##NewPiece"))
        {
            return;
        }
        const auto AddPiece = [this](FStringView Name, int32 Slot)
        {
            Edit("Add Cloth", [&](FClothMap& Cloth, TVector<SClothSettings>& Settings)
            {
                const uint32 Piece = static_cast<uint32>(Settings.Num());
                Settings.EmplaceGetRef().Name = FName(Name);
                Cloth.Budgets.Add(static_cast<uint16>(Settings.Last().MaxParticles));
                if (Slot != Constants::kIndexNone)
                {
                    ClothOps::FillSlot(Cloth, View.GetSurface(), Slot, Piece);
                    ClothOps::HangFrom(Cloth, View.GetSurface(), Piece, HangEdge, HangHeld, HangBlend);
                }
            });
            Select(Mesh.Get()->ClothPieces.Num() - 1);
        };

        if (ImGui::MenuItem(LE_ICON_BRUSH " Empty, to Paint"))
        {
            AddPiece("Cloth", Constants::kIndexNone);
            bPaint = true;
        }
        ImGui::SeparatorText("Everything using a Material");
        const TVector<TStrongObjectPtr<CMaterialInterface>>& Materials = Mesh.Get()->Materials;
        for (int32 Slot = 0; Slot < Materials.Num(); ++Slot)
        {
            const FString Name = Materials[Slot].IsValid() ? Materials[Slot]->GetName().ToString() : FString(Format("Material {}", Slot));
            ImGui::PushID(Slot);
            if (ImGui::MenuItem(*Name))
            {
                AddPiece(FStringView(*Name, Name.Len()), Slot);
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }

    void FClothEditing::DrawPieces()
    {
        ImGui::Spacing();
        int32 Removed = Constants::kIndexNone;
        const TVector<SClothSettings>& Pieces = Mesh.Get()->ClothPieces;
        for (int32 i = 0; i < Pieces.Num(); ++i)
        {
            ImGui::PushID(i);
            const FClothPiece* Piece = Baked.Pieces.FindByPredicate([i](const FClothPiece& P) { return P.Slot == static_cast<uint32>(i); });
            const FString Points = Piece != nullptr ? FString(Format("{} points", Piece->NumParticles)) : FString("Not painted");
            if (ImGui::Selectable(*Pieces[i].Name.ToString(), i == Selected, ImGuiSelectableFlags_AllowOverlap))
            {
                Select(i);
            }
            if (ImGui::BeginPopupContextItem())
            {
                Removed = ImGui::MenuItem(LE_ICON_DELETE_OUTLINE " Delete") ? i : Removed;
                ImGui::EndPopup();
            }
            ImGui::SameLine(Math::Max(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(*Points).x, 0.0f));
            ImGui::TextDisabled("%s", *Points);
            ImGui::PopID();
        }
        if (Removed != Constants::kIndexNone)
        {
            Edit("Delete Cloth", [&](FClothMap& Cloth, TVector<SClothSettings>& Settings)
            {
                Cloth.RemovePiece(static_cast<uint32>(Removed));
                Settings.RemoveAt(Removed);
            });
        }
    }

    void FClothEditing::DrawSelectedPiece()
    {
        if (GetSelected() == nullptr)
        {
            return;
        }
        ImGui::SeparatorText("Paint");

        const float Half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        ImGui::PushStyleColor(ImGuiCol_Button, bPaint ? EditorColors::WithAlpha(EditorColors::Accent(), 0.55f) : EditorColors::Button());
        if (ImGui::Button(bPaint ? LE_ICON_BRUSH " Done Painting" : LE_ICON_BRUSH " Paint", ImVec2(Half, 0.0f)))
        {
            CloseOpenTransaction();
            bPaint = !bPaint;
        }
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("Brush on the mesh what is cloth and how freely it swings");
        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_HANGER " Hang From an Edge", ImVec2(Half, 0.0f)))
        {
            ImGui::OpenPopup("##Hang");
        }
        ImGui::SetItemTooltip("Hold one edge of the piece still and let the rest go, such as the waist of a skirt or the pole side of a flag");
        DrawHangPopup();
        DrawWarnings();
        if (bPaint)
        {
            DrawPaintSettings();
        }

        ImGui::SeparatorText("Fabric");
        SettingsTable.DrawTree();
    }

    void FClothEditing::DrawWarnings()
    {
        const FClothPiece* Piece = Baked.Pieces.FindByPredicate([this](const FClothPiece& P) { return P.Slot == static_cast<uint32>(Selected); });
        const bool bLoose = Algo::AnyOf(Map.Looseness, [](uint8 Looseness) { return Looseness != 0u; });
        const char* Warning = nullptr;
        if (Piece == nullptr)
        {
            Warning = bLoose && Baked.NumUnpinned != 0u ? "Nothing holds this cloth up, so it stays with the bones. Pin part of it, or hang it from an edge."
                                                         : "Nothing is painted yet. Paint the skin that should swing, and leave or pin the edge it hangs from.";
        }
        else if (Baked.NumUnpinned != 0u)
        {
            Warning = "Part of the cloth hangs from nothing and stays with the bones. Pin a spot on every separate patch.";
        }
        if (Warning != nullptr)
        {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextColored(EditorColors::Warning(), LE_ICON_ALERT " %s", Warning);
            ImGui::PopTextWrapPos();
        }
        else
        {
            ImGui::TextDisabled("%u points, %u of them held", Piece->NumParticles, Piece->NumPinned);
        }
    }

    void FClothEditing::DrawPaintSettings()
    {
        int32 Tool = static_cast<int32>(Brush.Brush);
        if (BrushUI::ToolPalette(kBrushes, IM_ARRAYSIZE(kBrushes), Tool))
        {
            Brush.Brush = static_cast<EClothBrush>(Tool);
        }
        if (Brush.Brush == EClothBrush::Loosen)
        {
            float Percent = Brush.Looseness * 100.0f;
            if (BrushUI::Slider("Looseness", &Percent, 1.0f, 100.0f, "%.0f%%", kBrushes[Tool].Color))
            {
                Brush.Looseness = Percent / 100.0f;
            }
            ImGui::SetItemTooltip("At 100%% the cloth swings freely. Below that it stays within a part of Max Drift of the bones.");
        }
        const float Size = Math::Length(Mesh.Get()->GetAABB().GetSize());
        BrushUI::BrushSection(Brush.Radius, Size * kMaxBrush, Brush.Strength, Brush.Falloff, Brush.Curve, kBrushes[Tool].Color, Size * kMinBrush, "%.3f m");
        ImGui::Checkbox("Both Sides", &Brush.bSymmetric);
        ImGui::SetItemTooltip("Do the same on the other side of the mesh, across X = 0");
        BrushUI::Hint("Drag on the mesh, which stays still meanwhile. Hold Ctrl to pin. [ and ] change the size, with Shift the strength. Escape takes the stroke back.");
    }

    void FClothEditing::DrawHangPopup()
    {
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 20.0f, 0.0f));
        if (!ImGui::BeginPopup("##Hang"))
        {
            if (bHanging)
            {
                CloseOpenTransaction();
            }
            return;
        }
        if (ImGui::IsWindowAppearing())
        {
            CloseOpenTransaction();
            BeginTransaction("Hang Cloth");
            HangBase = Map;
            bHanging = true;
        }

        const ImU32 Color = kBrushes[static_cast<int32>(EClothBrush::Pin)].Color;
        int32 Edge     = static_cast<int32>(HangEdge);
        bool  bChanged = ImGui::IsWindowAppearing();
        bChanged |= BrushUI::Combo("Edge", &Edge, kEdges, IM_ARRAYSIZE(kEdges));
        float Held  = HangHeld * 100.0f;
        float Blend = HangBlend * 100.0f;
        bChanged |= BrushUI::Slider("Held", &Held, 0.0f, 90.0f, "%.0f%%", Color);
        ImGui::SetItemTooltip("How much of the piece, from that edge, only follows the bones");
        bChanged |= BrushUI::Slider("Blend", &Blend, 0.0f, 100.0f, "%.0f%%", Color);
        ImGui::SetItemTooltip("How much of it loosens gradually after that");
        if (bChanged)
        {
            HangEdge    = static_cast<ClothOps::EEdge>(Edge);
            HangHeld    = Held / 100.0f;
            HangBlend   = Blend / 100.0f;
            Map         = HangBase;
            bPaintStale = true;
            ClothOps::HangFrom(Map, View.GetSurface(), static_cast<uint32>(Selected), HangEdge, HangHeld, HangBlend);
        }
        ImGui::EndPopup();
    }

    void FClothEditing::DrawBody()
    {
        ImGui::SeparatorText("Body");
        CSkeletalMesh* Target = Mesh.Get();
        const TStrongObjectPtr<CPhysicsAsset>& Body = Target->ClothBody;
        const CPackage* Package = Body.IsValid() ? Body->GetPackage() : nullptr;
        const FString   Name    = Body.IsValid() ? Body->GetName().ToString() : FString();
        const FString   Path    = Package != nullptr ? Package->GetName().ToString() : FString();
        if (const AssetPickerFilter::FAssetSlot::FEdit Picked = BodySlot.Draw(CPhysicsAsset::StaticClass(), { Name, Path }))
        {
            CObject* Object = Picked.Dropped != nullptr ? Picked.Dropped : (Picked.Picked != nullptr ? LoadObject<CObject>(Picked.Picked->AssetGUID) : nullptr);
            SetBody(Cast<CPhysicsAsset>(Object));
        }
        if (!Body.IsValid())
        {
            BrushUI::Hint("Pick the character's physics asset, or the cloth passes through the body that wears it.");
            if (ImGui::Button(LE_ICON_AUTO_FIX " Fit a Body to the Skin", ImVec2(-1.0f, 0.0f)))
            {
                MakeBody();
            }
            ImGui::SetItemTooltip("Makes a physics asset beside this mesh, with a capsule around the skin each bone moves");
        }
    }

    void FClothEditing::SetBody(CPhysicsAsset* Body)
    {
        CloseOpenTransaction();
        BeginTransaction("Set Cloth Body");
        Mesh.Get()->ClothBody = Body;
        Mesh.Get()->MarkPackageDirty();
        Transactions->CommitTransaction();
    }

    void FClothEditing::MakeBody()
    {
        const CSkeletalMesh*     Target   = Mesh.Get();
        const FSkeletonResource* Skeleton = Target->Skeleton.IsValid() ? Target->Skeleton->GetSkeletonResource() : nullptr;
        TVector<SPhysicsBodySetup> Bodies = Skeleton != nullptr ? ClothOps::FitBody(View.GetSurface(), Map, *Skeleton) : TVector<SPhysicsBodySetup>();
        if (Bodies.IsEmpty())
        {
            ImGuiX::Notifications::NotifyError("No bone of '{0}' moves enough skin to fit a body to.", Target->GetName());
            return;
        }

        const FFixedString Path = MakeSiblingAssetPath(Target->GetPackage()->GetName().ToString(), "_ClothBody");
        const TStrongObjectPtr<CPhysicsAsset> Made(CFactory::CreateNewOf<CPhysicsAsset>(Path));
        if (!Made)
        {
            ImGuiX::Notifications::NotifyError("Failed to create a physics asset at '{0}'.", Path);
            return;
        }
        Made->Skeleton = Target->Skeleton;
        Made->Bodies   = Move(Bodies);
        if (KeepNewAsset({}, Made.Get(), Path))
        {
            SetBody(Made.Get());
            bShowBodies = true;
            ImGuiX::Notifications::NotifySuccess("Created '{0}' with {1} capsules.", Path, Made->Bodies.Num());
        }
    }

    void FClothEditing::DrawTryOut()
    {
        ImGui::SeparatorText("Try It Out");
        int32 Picked = static_cast<int32>(Motion);
        for (int32 i = 0; i < IM_ARRAYSIZE(kMotions); ++i)
        {
            if (i != 0)
            {
                ImGui::SameLine();
            }
            Picked = ImGui::RadioButton(kMotions[i], Picked == i) ? i : Picked;
        }
        if (Picked != static_cast<int32>(Motion))
        {
            Motion     = static_cast<EMotion>(Picked);
            MotionTime = 0.0f;
            bRestart   = true;
        }
        BrushUI::Slider("Breeze", &Breeze, 0.0f, kMaxBreeze, "%.1f m/s2", kBrushes[0].Color);
        ImGui::SetItemTooltip("Blows on the preview only. In a level the cloth follows the world's wind and the component's Cloth Force.");
    }

    void FClothEditing::DrawViewMenuItems()
    {
        ImGui::MenuItem(LE_ICON_FORMAT_PAINT " Cloth Paint", nullptr, &bShowPaint);
        ImGui::MenuItem(LE_ICON_VECTOR_TRIANGLE " Cloth Points", nullptr, &bShowPoints);
        ImGui::MenuItem(LE_ICON_HUMAN " Cloth Body", nullptr, &bShowBodies);
    }

    void FClothEditing::Tick(CWorld* World, ECS::FEntity Entity, float DeltaTime)
    {
        const FMeshResource*    Resource  = GetResource();
        SSkeletalMeshComponent* Component = World->TryGetComponent<SSkeletalMeshComponent>(Entity);
        if (Component == nullptr || Resource == nullptr)
        {
            return;
        }

        const bool bSwinging = bSimulate && !IsHeld();
        Component->bSimulateCloth = bSwinging;
        if (std::exchange(bRestart, false))
        {
            Component->ResetCloth();
        }
        MovePreview(World, Entity, DeltaTime);

        const float Gust = 0.6f + 0.4f * std::sin(MotionTime * 1.7f) * std::sin(MotionTime * 0.6f + 1.0f);
        Component->ClothForce = IsPanelOpen() ? FVector3(0.5f, 0.0f, -1.0f) * (Breeze * Gust) : FVector3(0.0f);

        if (!IsPanelOpen() || !View.Build(*Resource))
        {
            return;
        }
        Offsets.Reset();
        if (!Resource->Morphs.IsEmpty() && Resource->Morphs.NumVertices == View.GetSurface().NumVertices())
        {
            TVector<float> Weights(Resource->Morphs.Targets.Num(), 0.0f);
            Component->ResolveMorphWeights(Resource->Morphs, Weights);
            Offsets.SetNum(static_cast<int32>(View.GetSurface().NumVertices()));
            MorphOps::SumOffsets(Resource->Morphs, Weights, Offsets);
        }
        View.Pose(*Component, World->GetEntityTransform(Entity).GetMatrix(), Offsets);

        if (bShowBodies)
        {
            DrawBodies(World);
        }
        if (bSwinging)
        {
            return;
        }
        if (std::exchange(bPaintStale, false))
        {
            PaintTriangles.Reset();
            const TVector<uint32>& Indices = View.GetSurface().Indices;
            for (int32 i = 0; i < Indices.Num() && !Map.IsEmpty(); i += 3)
            {
                if (Algo::AnyOf(TSpan<const uint32>(&Indices[i], 3), [this](uint32 Vertex) { return Map.Pieces[Vertex] != FClothMap::kNoPiece; }))
                {
                    PaintTriangles.Add(static_cast<uint32>(i));
                }
            }
        }
        if (bShowPaint || IsHeld())
        {
            DrawPaint(World);
        }
        if (bShowPoints)
        {
            DrawPoints(World);
        }
    }

    void FClothEditing::MovePreview(CWorld* World, ECS::FEntity Entity, float DeltaTime)
    {
        MotionTime += DeltaTime;
        const bool bMoves = Motion != EMotion::Still && IsPanelOpen() && !IsHeld();
        if (!bMoves && !bMoved)
        {
            return;
        }
        if (!bMoved)
        {
            RestTransform = World->GetEntityTransform(Entity);
            MotionTime    = 0.0f;
        }
        bMoved = bMoves;

        FTransform At = RestTransform;
        if (bMoves)
        {
            const float Size = Math::Length(Mesh.Get()->GetAABB().GetSize());
            switch (Motion)
            {
            case EMotion::Walk:
                At.SetLocation(At.GetLocation() + FVector3(0.0f, 0.0f, std::sin(MotionTime * 2.0f) * Size * 0.4f));
                break;
            case EMotion::Turn:
                At.SetRotation(Math::AngleAxis(std::sin(MotionTime * 2.0f) * 1.8f, FVector3(0.0f, 1.0f, 0.0f)) * At.GetRotation());
                break;
            case EMotion::Hop:
                At.SetLocation(At.GetLocation() + FVector3(0.0f, Math::Abs(std::sin(MotionTime * 3.0f)) * Size * 0.15f, 0.0f));
                break;
            default:
                break;
            }
        }
        World->SetEntityTransform(Entity, At);
    }

    uint32 FClothEditing::PaintColor(uint32 Vertex) const
    {
        const uint8 Piece = Map.Pieces[Vertex];
        if (Piece == FClothMap::kNoPiece)
        {
            return 0u;
        }
        return Piece == Selected ? PackColor(FVector4(HeatStop(Map.Looseness[Vertex] / 255.0f), 0.75f)) : PackColor(FVector4(0.7f, 0.7f, 0.7f, 0.25f));
    }

    void FClothEditing::DrawPaint(CWorld* World) const
    {
        View.DrawTriangles(World, PaintTriangles, [this](uint32 Vertex) { return PaintColor(Vertex); });
    }

    void FClothEditing::DrawPoints(CWorld* World) const
    {
        const TVector<FMatrix4>& Bones = View.GetSkinToWorld();
        const auto PoseParticle = [&](const FClothParticle& Particle)
        {
            FVector3 At(0.0f);
            for (uint32 b = 0; b < 4u; ++b)
            {
                const uint32 Joint  = (Particle.Joints[b / 2u] >> ((b & 1u) * 16u)) & 0xFFFFu;
                const float  Weight = static_cast<float>((Particle.Weights >> (b * 8u)) & 0xFFu) / 255.0f;
                At += Weight > 0.0f && Bones.IsValidIndex(static_cast<int32>(Joint)) ? FVector3(Bones[Joint] * FVector4(Particle.Position, 1.0f)) * Weight : FVector3(0.0f);
            }
            return At;
        };

        auto* Draw = World->GetDebugInterface(ESceneOverlay::Editor);
        for (const FClothPiece& Piece : Baked.Pieces)
        {
            if (Piece.Slot != static_cast<uint32>(Selected))
            {
                continue;
            }
            TVector<FVector3> At;
            for (uint32 p = 0; p < Piece.NumParticles; ++p)
            {
                At.Add(PoseParticle(Baked.Particles[Piece.FirstParticle + p]));
            }
            TVector<FVector3> Links;
            for (uint32 b = Piece.FirstBatch; b < Piece.FirstBatch + Piece.NumStretchBatches; ++b)
            {
                for (uint32 c = Baked.Batches[b].First; c < Baked.Batches[b].First + Baked.Batches[b].Count; ++c)
                {
                    Links.Add(At[Baked.Constraints[c].A]);
                    Links.Add(At[Baked.Constraints[c].B]);
                }
            }
            Draw->DrawLines(Links, FVector4(1.0f, 1.0f, 1.0f, 0.55f), 1.0f, false);
            const float Cross = Piece.Spacing * 0.25f;
            for (uint32 p = 0; p < Piece.NumPinned; ++p)
            {
                Draw->DrawPoint(At[p], Cross, FVector4(0.35f, 0.7f, 1.0f, 1.0f), 2.0f, false);
            }
        }
    }

    void FClothEditing::DrawBodies(CWorld* World) const
    {
        const CSkeletalMesh*     Target   = Mesh.Get();
        const CPhysicsAsset*     Body     = Target->ClothBody.Get();
        const FSkeletonResource* Skeleton = Target->Skeleton.IsValid() ? Target->Skeleton->GetSkeletonResource() : nullptr;
        if (Body == nullptr || Skeleton == nullptr)
        {
            return;
        }
        for (const SPhysicsBodySetup& Setup : Body->Bodies)
        {
            const int32 Bone = Skeleton->FindBoneIndex(Setup.BoneName);
            if (View.GetSkinToWorld().IsValidIndex(Bone))
            {
                const FMatrix4 BoneToWorld = View.GetSkinToWorld()[Bone] * Skeleton->BindGlobalMatrices[Bone];
                DrawPhysicsBody(World, Setup, GetPhysicsBodyMatrix(Setup, BoneToWorld), FVector4(0.4f, 0.8f, 1.0f, 0.9f), 1.5f);
            }
        }
    }

    void FClothEditing::TickViewport(CWorld* World, ImVec2 ViewportOrigin, ImVec2 ViewportSize, bool bHovered, bool bSuppressClicks)
    {
        const SCameraComponent* Camera = World->GetCamera()->GetActiveCamera();
        if (!OwnsViewport() || Camera == nullptr || !View.IsPosed() || GetSelected() == nullptr)
        {
            if (Stroke != nullptr)
            {
                CloseOpenTransaction();
            }
            return;
        }

        const bool bDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (Stroke != nullptr && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            Stroke.reset();
            Transactions->CancelTransaction();
            Refresh();
            return;
        }
        if (Stroke != nullptr && !bDown)
        {
            CloseOpenTransaction();
            return;
        }

        const bool bCameraMoves = ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        if (Stroke == nullptr && (!bHovered || bSuppressClicks || bCameraMoves))
        {
            return;
        }

        const float Size = Math::Length(Mesh.Get()->GetAABB().GetSize());
        BrushUI::HandleBrushKeys(Brush.Radius, Size * kMaxBrush, Brush.Strength, Size * kMinBrush);

        FVisualizerView Eye;
        Eye.SetFromCamera(*Camera, ViewportOrigin, ViewportSize);
        FVector3 Origin, Direction;
        FSkinHit Hit;
        Eye.ScreenToRay(ImGui::GetMousePos(), Origin, Direction);
        if (!View.Raycast(Origin, Direction, Hit))
        {
            return;
        }

        const EClothBrush Now = Stroke == nullptr && ImGui::GetIO().KeyCtrl ? EClothBrush::Pin : (Stroke != nullptr ? StrokeBrush : Brush.Brush);
        DrawSkinBrushCursor(Eye, Hit, Brush.Radius, Brush.Falloff, kBrushes[static_cast<int32>(Now)]);
        if (Stroke == nullptr && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            FClothBrushSettings Local = Brush;
            Local.Brush  = StrokeBrush = Now;
            // The brush is sized in the world, and the paint lies on the mesh.
            Local.Radius = View.ToMeshLength(Brush.Radius, View.GetSurface().Indices[Hit.Triangle]);
            Map.Resize(View.GetSurface().NumVertices());
            BeginTransaction("Paint Cloth");
            Stroke = MakeUnique<FClothStroke>(View.GetSurface(), Map, static_cast<uint32>(Selected), Local);
        }
        if (Stroke != nullptr)
        {
            Stroke->Dab(Hit.Triangle, View.ToMesh(Hit, Offsets), Math::Min(ImGui::GetIO().DeltaTime, 0.1f));
            Stroke->Apply(Map);
            bPaintStale = true;
        }
    }
}
