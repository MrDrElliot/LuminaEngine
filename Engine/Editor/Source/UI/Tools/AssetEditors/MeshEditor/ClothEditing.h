#pragma once

#include "ClothPaintOps.h"
#include "Containers/Function.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "MeshSkinView.h"
#include "UI/Properties/Customizations/AssetPickerFilter.h"
#include "UI/Properties/PropertyTable.h"
#include "World/ECS/Registry.h"

namespace Lumina
{
    class CPhysicsAsset;
    class FTransactionManager;
    struct SClothSettings;

    // The cloth of the open skeletal mesh, painted on the skin and tried out in the preview from one tab and the viewport.
    class FClothEditing
    {
    public:

        explicit FClothEditing(FTransactionManager& InTransactions);
        ~FClothEditing();

        FClothEditing(const FClothEditing&) = delete;
        FClothEditing& operator=(const FClothEditing&) = delete;

        // Rereads InMesh, which may hold other geometry or other cloth than it did.
        void SetMesh(CSkeletalMesh* InMesh);
        void OnUndoRedo();
        void CloseOpenTransaction();

        void DrawPanel();
        void DrawViewMenuItems();

        // Holds, moves and blows on the preview entity, and draws what the view options ask for.
        void Tick(CWorld* World, ECS::FEntity Entity, float DeltaTime);
        void TickViewport(CWorld* World, ImVec2 ViewportOrigin, ImVec2 ViewportSize, bool bHovered, bool bSuppressClicks);

        // Whether a click on the mesh belongs to the brush rather than to anything else in the viewport.
        bool OwnsViewport() const { return bPaint && IsPanelOpen(); }

        // Called once the mesh's list of pieces has moved, for panels that point into it.
        TFunction<void()> OnPiecesEdited;

    private:

        // What the mesh's cloth was at one moment.
        struct FSnapshot;

        enum class EMotion : uint8 { Still, Walk, Turn, Hop, Count };

        static const BrushUI::FTool kBrushes[static_cast<int32>(EClothBrush::Count)];

        bool IsPanelOpen() const;
        // Cloth is brushed where the bones hold it, since a swinging one could not be pointed at.
        bool IsHeld() const { return IsPanelOpen() && (bPaint || bHanging); }

        const FMeshResource* GetResource() const;
        // The settings of the selected piece, or null.
        SClothSettings* GetSelected() const;
        void Select(int32 Piece);

        void Refresh();
        void BeginTransaction(FName Name);
        // Puts Map and Settings on the mesh as they are.
        void Commit(TVector<SClothSettings>&& Settings);
        // One undo step around Change(Map, Settings).
        void Edit(FName Name, auto&& Change);

        void DrawToolbar();
        void DrawNewPiecePopup();
        void DrawPieces();
        void DrawSelectedPiece();
        void DrawWarnings();
        void DrawPaintSettings();
        void DrawHangPopup();
        void DrawBody();
        void SetBody(CPhysicsAsset* Body);
        void MakeBody();
        void DrawTryOut();

        void MovePreview(CWorld* World, ECS::FEntity Entity, float DeltaTime);
        void DrawPaint(CWorld* World) const;
        void DrawPoints(CWorld* World) const;
        void DrawBodies(CWorld* World) const;
        NODISCARD uint32 PaintColor(uint32 Vertex) const;

        FTransactionManager*          Transactions;
        TWeakObjectPtr<CSkeletalMesh> Mesh;
        FMeshSkinView                 View;
        TVector<FVector3>             Offsets;

        // The mesh's paint, ahead of it while a stroke is down.
        FClothMap                     Map;
        // What the mesh's cloth comes to once it is simulated.
        FClothGpuData                 Baked;
        TVector<uint32>               PaintTriangles;
        bool                          bPaintStale = true;

        int32                         Selected = Constants::kIndexNone;
        int32                         PanelFrame = -1;

        FPropertyTable                SettingsTable;
        AssetPickerFilter::FAssetSlot BodySlot;

        bool                          bSimulate   = true;
        bool                          bRestart    = false;
        bool                          bShowPaint  = true;
        bool                          bShowPoints = false;
        bool                          bShowBodies = false;

        bool                          bPaint = false;
        FClothBrushSettings           Brush;
        TUniquePtr<FClothStroke>      Stroke;
        // What the stroke that is down does, which Ctrl may have changed.
        EClothBrush                   StrokeBrush = EClothBrush::Loosen;

        // Hang is tried out live from the paint as it was when its popup opened.
        FClothMap                     HangBase;
        ClothOps::EEdge               HangEdge  = ClothOps::EEdge::Top;
        float                         HangHeld  = 0.1f;
        float                         HangBlend = 0.2f;
        bool                          bHanging  = false;

        EMotion                       Motion     = EMotion::Still;
        float                         MotionTime = 0.0f;
        float                         Breeze     = 0.0f;
        bool                          bMoved     = false;
        FTransform                    RestTransform;
    };
}
