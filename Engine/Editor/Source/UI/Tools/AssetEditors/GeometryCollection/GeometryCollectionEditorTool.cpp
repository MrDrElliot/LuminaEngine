#include "GeometryCollectionEditorTool.h"
#include "World/ECS/Registry.h"

#include "Assets/AssetTypes/GeometryCollection/GeometryCollection.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Core/Object/Cast.h"
#include "Physics/CollisionGen.h"
#include "Physics/PhysicsScene.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "World/World.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/SceneRenderTypes.h"
#include "imgui.h"

namespace Lumina
{
    namespace
    {
        // Edits arrive per keystroke and drag step, so a short pause lets the last one win before the slice runs.
        constexpr float kRegenerateDelaySeconds = 0.35f;

        bool OnlyRebuildsMeshes(const FName& Property)
        {
            return Property == FName("Materials") || Property == FName("InteriorMaterial");
        }

        FVector4 PieceColor(int32 Index)
        {
            float R, G, B;
            ImGui::ColorConvertHSVtoRGB(Math::Mod((float)Index * 0.61803398f, 1.0f), 0.65f, 1.0f, R, G, B);
            return FVector4(R, G, B, 1.0f);
        }
    }

    FGeometryCollectionEditorTool::FGeometryCollectionEditorTool(IEditorToolContext* Context, CObject* InAsset)
        : FAssetEditorTool(Context, *InAsset->GetName(), InAsset, NewObject<CWorld>().Get())
    {
    }

    CGeometryCollection* FGeometryCollectionEditorTool::GetCollection() const
    {
        return Cast<CGeometryCollection>(Asset.Get());
    }

    void FGeometryCollectionEditorTool::OnInitialize()
    {
        CreateToolWindow(FractureWindowName.GetData(), [this](bool /*bFocused*/)
        {
            DrawFractureWindow();
        });
    }

    void FGeometryCollectionEditorTool::OnPropertyEditFinished(const FPropertyChangedEvent& Event)
    {
        if (CGeometryCollection* Collection = GetCollection())
        {
            Collection->InvalidatePieceMeshes();
        }
        bPreviewDirty = true;

        if (Event.PropertyName == FName("SourceMesh"))
        {
            bNeedsFraming = true;
        }
        if (bAutoRegenerate && !OnlyRebuildsMeshes(Event.PropertyName))
        {
            RegenerateCountdown = kRegenerateDelaySeconds;
        }
    }

    void FGeometryCollectionEditorTool::OnPostUndoRedo()
    {
        FAssetEditorTool::OnPostUndoRedo();
        if (CGeometryCollection* Collection = GetCollection())
        {
            Collection->InvalidatePieceMeshes();
        }
        RegenerateCountdown = -1.0f;
        bPreviewDirty = true;
    }

    void FGeometryCollectionEditorTool::SetupWorldForTool()
    {
        FEditorTool::SetupWorldForTool();

        World->GetRenderSettings().bDrawBillboards = false;

        LightEntity = World->ConstructEntity("Directional Light");
        World->EmplaceComponent<SDirectionalLightComponent>(LightEntity);
        World->EmplaceComponent<SEnvironmentComponent>(LightEntity);
        World->EmplaceComponent<SSkyLightComponent>(LightEntity);

        EditorCamera.Speed = 5.0f;

        EditorCamera.SetMode(EEditorCameraMode::Orbit);
        FrameCollection();
        RebuildPreview();
    }

    void FGeometryCollectionEditorTool::FrameCollection()
    {
        CGeometryCollection* Collection = GetCollection();
        const bool bHasPieces = Collection != nullptr && Collection->GetNumPieces() > 0;
        const SAABB Bounds = bHasPieces ? Collection->GetFractureData().SourceBounds : SAABB(FVector3(-1.0f), FVector3(1.0f));
        const float Radius = Math::Max(Math::Length(Bounds.GetSize() * 0.5f), 0.5f);
        EditorCamera.SetOrbitTarget(Bounds.GetCenter(), Radius * 3.0f);
        bNeedsFraming = !bHasPieces;
    }

    void FGeometryCollectionEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::Update(UpdateContext);

        if (!World.IsValid())
        {
            return;
        }

        if (RegenerateCountdown >= 0.0f)
        {
            RegenerateCountdown -= (float)UpdateContext.GetDeltaTime();
            if (RegenerateCountdown < 0.0f)
            {
                RegenerateWithUndo();
            }
        }

        // Spawning and destroying entities waits for Update, out of the ImGui draw.
        if (bPreviewDirty)
        {
            RebuildPreview();
        }

        DrawOverlays();
    }

    void FGeometryCollectionEditorTool::ClearPreviewEntities()
    {
        if (World.IsValid())
        {
            for (ECS::FEntity Entity : PieceEntities)
            {
                if (Entity != ECS::NullEntity && World->IsValidEntity(Entity))
                {
                    World->DestroyEntity(Entity);
                }
            }
            if (FloorEntity != ECS::NullEntity && World->IsValidEntity(FloorEntity))
            {
                World->DestroyEntity(FloorEntity);
            }
        }
        FloorEntity = ECS::NullEntity;
        PieceEntities.Reset();
        PieceWires.Reset();
    }

    void FGeometryCollectionEditorTool::RebuildPreview()
    {
        bPreviewDirty = false;
        if (bBreaking && World.IsValid())
        {
            World->SetPaused(true);
            bBreaking = false;
        }

        ClearPreviewEntities();

        CGeometryCollection* Collection = GetCollection();
        if (Collection == nullptr || !World.IsValid())
        {
            return;
        }

        const TVector<TStrongObjectPtr<CStaticMesh>>& Meshes = Collection->GetPieceMeshes();
        const int32 NumPieces = Collection->GetNumPieces();
        PieceEntities.Reserve(NumPieces);
        PieceWires.SetNum(NumPieces);

        for (int32 i = 0; i < NumPieces; ++i)
        {
            const FFracturePiece& Piece = Collection->GetPiece(i);
            Physics::CollisionGen::BuildHullWireframe(Piece.HullPoints, PieceWires[i].Vertices, PieceWires[i].Edges);
            for (FVector3& Vertex : PieceWires[i].Vertices)
            {
                Vertex -= Piece.Center;
            }

            CStaticMesh* PieceMesh = i < Meshes.Num() ? Meshes[i].Get() : nullptr;
            if (PieceMesh == nullptr)
            {
                PieceEntities.Add(ECS::NullEntity);
                continue;
            }

            ECS::FEntity Entity = World->ConstructEntity("Piece");
            World->EmplaceComponent<SStaticMeshComponent>(Entity).SetStaticMesh(PieceMesh);
            PieceEntities.Add(Entity);
        }

        if (bNeedsFraming)
        {
            FrameCollection();
        }
        ApplyExplode();
    }

    void FGeometryCollectionEditorTool::ApplyExplode()
    {
        CGeometryCollection* Collection = GetCollection();
        if (Collection == nullptr || !World.IsValid() || bBreaking)
        {
            return;
        }

        const FVector3 Center = Collection->GetFractureData().SourceBounds.GetCenter();
        const int32 Count = Math::Min(PieceEntities.Num(), Collection->GetNumPieces());

        for (int32 i = 0; i < Count; ++i)
        {
            const ECS::FEntity Entity = PieceEntities[i];
            if (Entity == ECS::NullEntity || !World->IsValidEntity(Entity))
            {
                continue;
            }

            // Piece meshes are centered on their center of mass, so placing them there reassembles the source.
            const FVector3 PieceCenter = Collection->GetPiece(i).Center;
            const FVector3 Delta = PieceCenter - Center;
            const float Length = Math::Length(Delta);
            const FVector3 Offset = (Length > 1e-4f ? Delta / Length : FVector3(0.0f)) * ExplodeAmount;
            World->GetComponent<STransformComponent>(Entity).SetLocation(PieceCenter + Offset);
        }
    }

    FVector3 FGeometryCollectionEditorTool::GetImpactPoint() const
    {
        const CGeometryCollection* Collection = GetCollection();
        if (Collection == nullptr)
        {
            return FVector3(0.0f);
        }
        const SAABB& Bounds = Collection->GetFractureData().SourceBounds;
        const FVector3 Normalized = Collection->Pattern == EFracturePattern::Uniform ? FVector3(0.5f) : Collection->ImpactPoint;
        return Bounds.Min + Bounds.GetSize() * Normalized;
    }

    void FGeometryCollectionEditorTool::DrawOverlays()
    {
        CGeometryCollection* Collection = GetCollection();
        if (Collection == nullptr)
        {
            return;
        }
        FWorldDebugInterface* Debug = World->GetDebugInterface(ESceneOverlay::Editor);

        if (bShowCollision)
        {
            for (int32 i = 0; i < Math::Min(PieceEntities.Num(), PieceWires.Num()); ++i)
            {
                const ECS::FEntity Entity = PieceEntities[i];
                if (Entity == ECS::NullEntity || !World->IsValidEntity(Entity))
                {
                    continue;
                }
                const FTransform Transform = World->GetEntityTransform(Entity);
                const FPieceWire& Wire = PieceWires[i];
                const FVector4 Color = PieceColor(i);
                for (int32 e = 0; e + 1 < Wire.Edges.Num(); e += 2)
                {
                    Debug->DrawLine(Transform.TransformPosition(Wire.Vertices[Wire.Edges[e]]), Transform.TransformPosition(Wire.Vertices[Wire.Edges[e + 1]]), Color, 1.5f, false);
                }
            }
        }

        if (bShowImpact && Collection->Pattern != EFracturePattern::Uniform && !bBreaking)
        {
            const float Radius = Math::Max(Math::Length(Collection->GetFractureData().SourceBounds.GetSize()) * 0.02f, 0.01f);
            Debug->DrawSphere(GetImpactPoint(), Radius, FVector4(1.0f, 0.35f, 0.2f, 1.0f), 2.0f, false);
        }
    }

    void FGeometryCollectionEditorTool::RegenerateWithUndo()
    {
        RegenerateCountdown = -1.0f;
        CGeometryCollection* Collection = GetCollection();
        if (Collection == nullptr || !Collection->SourceMesh.IsValid())
        {
            return;
        }

        const FObjectSnapshotCommand::FSerializer Serializer = [](FArchive& Ar, CObject* Object)
        {
            Object->GetClass()->SerializeProperties(Ar, Object);
            if (CGeometryCollection* Target = Cast<CGeometryCollection>(Object))
            {
                Target->SerializeFractureData(Ar);
                if (Ar.IsReading())
                {
                    Target->InvalidatePieceMeshes();
                }
            }
        };

        TVector<uint8> Before;
        FObjectSnapshotCommand::Capture(Collection, Before, Serializer);
        Collection->Rebuild();
        TVector<uint8> After;
        FObjectSnapshotCommand::Capture(Collection, After, Serializer);

        const FName Label("Generate Fracture");
        FTransactionManager& Manager = GetTransactionManager();
        Manager.BeginTransaction(Label);
        Manager.Record(MakeUnique<FObjectSnapshotCommand>(Collection, Label, Move(Before), Move(After), Serializer));
        Manager.CommitTransaction();

        NotifyAssetDataChanged();
        bPreviewDirty = true;
    }

    void FGeometryCollectionEditorTool::StartBreak()
    {
        CGeometryCollection* Collection = GetCollection();
        if (bBreaking || Collection == nullptr || PieceEntities.IsEmpty() || !World.IsValid())
        {
            return;
        }

        Physics::IPhysicsScene* Physics = World->EnsurePhysicsScene();
        if (Physics == nullptr)
        {
            return;
        }

        // The preview floor plane carries no collider, so the pieces need one to land on.
        const SAABB& Bounds = Collection->GetFractureData().SourceBounds;
        const float Extent = Math::Max(Math::Length(Bounds.GetSize()) * 8.0f, 10.0f);
        FloorEntity = World->ConstructEntity("Break Floor");
        World->GetComponent<STransformComponent>(FloorEntity).SetLocation(FVector3(Bounds.GetCenter().x, Bounds.Min.y - 0.5f, Bounds.GetCenter().z));
        SBoxColliderComponent FloorBox;
        FloorBox.HalfExtent = FVector3(Extent, 0.5f, Extent);
        World->EmplaceComponent<SBoxColliderComponent>(FloorEntity, FloorBox);

        ExplodeAmount = 0.0f;
        bBreaking = false;
        ApplyExplode();
        bBreaking = true;

        const TVector<TStrongObjectPtr<CStaticMesh>>& Meshes = Collection->GetPieceMeshes();
        const FVector3 Impact = GetImpactPoint();
        for (int32 i = 0; i < PieceEntities.Num(); ++i)
        {
            const ECS::FEntity Entity = PieceEntities[i];
            if (Entity == ECS::NullEntity || i >= Meshes.Num())
            {
                continue;
            }
            SMeshColliderComponent Collider;
            Collider.Mesh = Meshes[i];
            Collider.bConvex = true;
            World->EmplaceComponent<SMeshColliderComponent>(Entity, Move(Collider));

            const FVector3 Away = Collection->GetPiece(i).Center - Impact;
            const float Length = Math::Length(Away);
            const FVector3 Direction = Length > 1e-4f ? Away / Length : FVector3(0.0f, 1.0f, 0.0f);
            Physics->SetLinearVelocity(Entity, Direction * BreakStrength + FVector3(0.0f, BreakStrength * 0.2f, 0.0f));
        }

        // Editor worlds are created paused, which stops systems and the physics step alike.
        World->SetPaused(false);
    }

    void FGeometryCollectionEditorTool::StopBreak()
    {
        bPreviewDirty = true;
    }

    void FGeometryCollectionEditorTool::DrawStats(const CGeometryCollection& Collection)
    {
        const FFractureData& Data = Collection.GetFractureData();
        const FFractureStats& Stats = Collection.GetLastStats();

        uint32 TotalVerts = 0;
        uint32 TotalTris  = 0;
        float MinVolume = FLT_MAX;
        float MaxVolume = 0.0f;
        for (const FFracturePiece& Piece : Data.Pieces)
        {
            TotalVerts += (uint32)Piece.Vertices.Num();
            TotalTris  += (uint32)Piece.Indices.Num() / 3;
            MinVolume = Math::Min(MinVolume, Piece.Volume);
            MaxVolume = Math::Max(MaxVolume, Piece.Volume);
        }

        ImGui::Text("Pieces: %d", Collection.GetNumPieces());
        ImGui::Text("Vertices: %u   Triangles: %u", TotalVerts, TotalTris);
        if (Collection.GetNumPieces() == 0)
        {
            return;
        }

        if (Data.Mode == EFractureMode::Surface)
        {
            ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1.0f), "Surface pieces");
            ImGuiX::TextTooltip("Pieces keep the source surface and its UVs, with interior faces where the cells cut it.");
        }
        else
        {
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.3f, 1.0f), "Hull pieces");
            ImGuiX::TextTooltip("Pieces fill the source's convex hull, so concave detail and source UVs are not kept.");
        }
        ImGui::Text("Piece volume: %.3g to %.3g m3", MinVolume, MaxVolume);
        if (Stats.Milliseconds > 0.0)
        {
            ImGui::TextDisabled("Generated in %.1f ms", Stats.Milliseconds);
        }
        if (!Stats.Message.IsEmpty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.75f, 0.3f, 1.0f));
            ImGui::TextWrapped("%s", *Stats.Message);
            ImGui::PopStyleColor();
        }
    }

    void FGeometryCollectionEditorTool::DrawFractureWindow()
    {
        CGeometryCollection* Collection = GetCollection();
        if (Collection == nullptr)
        {
            return;
        }

        ImGui::SeparatorText("Fracture");
        ImGui::Spacing();
        DrawStats(*Collection);
        ImGui::Spacing();

        const bool bHasSource = Collection->SourceMesh.IsValid();
        ImGui::BeginDisabled(!bHasSource);
        if (ImGui::Button(RegenerateCountdown >= 0.0f ? "Generating..." : "Generate Fracture", ImVec2(-FLT_MIN, 0.0f)))
        {
            RegenerateWithUndo();
        }
        ImGui::EndDisabled();
        ImGuiX::TextTooltip("Re-bake the pieces from the source mesh using the settings below.");
        if (!bHasSource)
        {
            ImGui::TextDisabled("Pick a Source Mesh below to generate a fracture.");
        }
        ImGui::Checkbox("Regenerate on edit", &bAutoRegenerate);
        ImGuiX::TextTooltip("Re-bake shortly after a fracture setting changes.");

        ImGui::Spacing();
        ImGui::SeparatorText("Preview");
        ImGui::Spacing();

        ImGui::BeginDisabled(bBreaking);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::SliderFloat("##Explode", &ExplodeAmount, 0.0f, 3.0f, "Explode: %.2f"))
        {
            ApplyExplode();
        }
        ImGui::EndDisabled();
        ImGuiX::TextTooltip("Pushes each piece outward from the center so you can inspect the break.");

        ImGui::Checkbox("Show collision", &bShowCollision);
        ImGuiX::TextTooltip("Draws each piece's convex hull, which is the shape its fragment simulates with.");
        ImGui::SameLine();
        ImGui::Checkbox("Show impact point", &bShowImpact);

        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::SliderFloat("##BreakStrength", &BreakStrength, 0.0f, 20.0f, "Break strength: %.1f m/s");
        if (!bBreaking)
        {
            ImGui::BeginDisabled(Collection->GetNumPieces() == 0);
            if (ImGui::Button(LE_ICON_PLAY " Simulate Break", ImVec2(-FLT_MIN, 0.0f)))
            {
                StartBreak();
            }
            ImGui::EndDisabled();
            ImGuiX::TextTooltip("Drops the pieces onto a floor with physics, blasted outward from the impact point.");
        }
        else if (ImGui::Button(LE_ICON_RESTORE " Reset", ImVec2(-FLT_MIN, 0.0f)))
        {
            StopBreak();
        }

        ImGui::Spacing();
        ImGui::SeparatorText("Settings");
        ImGui::Spacing();
        PropertyTable.DrawTree();
    }

    void FGeometryCollectionEditorTool::DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize)
    {
        EditorCamera.DrawModeSelector();
    }

    void FGeometryCollectionEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        SplitDockingLayoutLeftRight(InDockspaceID, ViewportWindowName, FractureWindowName.GetData(), 0.3f);
    }
}
