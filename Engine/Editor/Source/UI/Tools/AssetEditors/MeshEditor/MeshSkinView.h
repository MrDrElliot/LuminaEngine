#pragma once

#define USE_IMGUI_API
#include <imgui.h>

#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Core/Object/Cast.h"
#include "Memory/SmartPtr.h"
#include "Renderer/SkinnedSurface.h"
#include "TaskSystem/TaskSystem.h"
#include "UI/Tools/BrushModeUI.h"
#include "UI/Tools/Transactions/EditorTransaction.h"

namespace Lumina
{
    class CWorld;
    struct FMeshResource;
    struct FSimpleElementVertex;
    struct SSkeletalMeshComponent;

    struct FSkinHit
    {
        uint32   Triangle = 0;
        FVector3 Weights  = FVector3(0.0f);
        FVector3 Position = FVector3(0.0f);
        FVector3 Normal   = FVector3(0.0f);
    };

    // The surface of the open skeletal mesh as its preview stands, for the tabs that draw over it, point at it and brush it.
    class FMeshSkinView
    {
    public:

        void Reset();

        // Built once and kept until Reset, since it walks the whole mesh. False when the mesh kept nothing to edit.
        bool Build(const FMeshResource& Resource);

        // Offsets move each source vertex first, and may be empty.
        void Pose(const SSkeletalMeshComponent& Component, const FMatrix4& EntityMatrix, TSpan<const FVector3> Offsets);

        NODISCARD bool IsPosed() const;
        NODISCARD const FSkinnedSurface& GetSurface() const { return *Surface; }
        NODISCARD const TVector<FVector3>& GetPosed() const { return Posed; }
        NODISCARD const TVector<FMatrix4>& GetSkinToWorld() const { return SkinToWorld; }

        // The turn and scale from the mesh at rest to the preview at one vertex.
        NODISCARD FMatrix3 ToWorldAt(uint32 Vertex) const { return Surface->SkinLinear(SkinToWorld, Vertex); }
        // A length in the world as a length on the mesh at rest.
        NODISCARD float ToMeshLength(float Length, uint32 Vertex) const;

        NODISCARD bool Raycast(const FVector3& Origin, const FVector3& Direction, FSkinHit& OutHit) const;
        // The hit on the mesh at rest, with Offsets as they were posed.
        NODISCARD FVector3 ToMesh(const FSkinHit& Hit, TSpan<const FVector3> Offsets) const;

        // Lays the named triangles over the mesh, each corner in the color ColorOf gives its source vertex.
        template<typename TColorOf>
        void DrawTriangles(CWorld* World, const TVector<uint32>& Triangles, TColorOf&& ColorOf) const;

    private:

        // Toward the eye rather than out of the skin, so neighbors sharing a corner never part.
        NODISCARD FVector3 Lifted(uint32 Vertex, const FVector3& Eye) const;
        static FSimpleElementVertex* AllocTriangles(CWorld* World, uint32 Count);
        static void SetCorner(FSimpleElementVertex& Out, const FVector3& At, uint32 Color);

        TUniquePtr<FSkinnedSurface> Surface;
        TVector<FMatrix4>           SkinToWorld;
        TVector<FVector3>           Posed;
    };

    FVector3 GetPreviewEye(CWorld* World);

    // From blue at 0 through green and yellow to red at 1.
    FVector3 HeatStop(float Heat);

    // Rings laid on the skin where the brush would land, the inner one where it starts to fall off.
    void DrawSkinBrushCursor(const FVisualizerView& View, const FSkinHit& Hit, float Radius, float Falloff, const BrushUI::FTool& Tool);

    // Resets nothing itself, so a caller that acts on the change reads the result.
    bool ToolToggle(const char* Icon, bool& bOn, const char* Tooltip);

    // Undoes an edit of a skeletal mesh by putting back the part of it a snapshot holds.
    template<typename TSnapshot>
    class TMeshSnapshotCommand final : public IUndoableCommand
    {
    public:

        TMeshSnapshotCommand(CSkeletalMesh* InMesh, FName InName, const TSnapshot& InBefore)
            : Mesh(InMesh)
            , Name(InName)
            , Before(InBefore)
        {
        }

        void  Undo() override             { Before.Restore(*Mesh); }
        void  Redo() override             { After.Restore(*Mesh); }
        void  Finalize() override         { After = TSnapshot(*Mesh, Before); }
        bool  IsNoOp() const override     { return Before == After; }
        FName GetName() const override    { return Name; }

        void VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func) override
        {
            Mesh = Cast<CSkeletalMesh>(Func(Mesh.Get()));
        }

    private:

        TStrongObjectPtr<CSkeletalMesh> Mesh;
        FName                           Name;
        TSnapshot                       Before;
        TSnapshot                       After;
    };

    template<typename TColorOf>
    void FMeshSkinView::DrawTriangles(CWorld* World, const TVector<uint32>& Triangles, TColorOf&& ColorOf) const
    {
        const uint32          Count = static_cast<uint32>(Triangles.Num());
        const FVector3        Eye   = GetPreviewEye(World);
        FSimpleElementVertex* Out   = Count != 0u ? AllocTriangles(World, Count) : nullptr;
        if (Out == nullptr)
        {
            return;
        }
        Jobs::ParallelFor(Count, [&](uint32 i)
        {
            for (uint32 c = 0; c < 3u; ++c)
            {
                const uint32 Vertex = Surface->Indices[Triangles[i] + c];
                SetCorner(Out[i * 3u + c], Lifted(Vertex, Eye), ColorOf(Vertex));
            }
        }, 1024);
    }
}
