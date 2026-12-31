#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Memory/SmartPtr.h"
#include "Renderer/RHI.h"
#include "UI/UIDesignModel.h"

namespace Lumina
{
    class CObject;
    class FUIObjectModel;
    struct FUIDiagnostic;

    // Where one element with an id ended up on the page.
    struct FUISlot
    {
        FString  Id;
        FString  Tag;
        FVector2 Offset{ 0.0f, 0.0f };
        FVector2 Size{ 0.0f, 0.0f };
        int32    Depth = 0;
        int32    NumChildren = 0;
    };

    // Shows a page while it is being written, with made-up data in place of what a game would fill it with.
    class RUNTIME_API FUIPreview
    {
    public:

        FUIPreview();
        ~FUIPreview();
        FUIPreview(const FUIPreview&) = delete;
        FUIPreview& operator=(const FUIPreview&) = delete;

        NODISCARD bool IsValid() const { return Screen != 0; }
        NODISCARD uint32 GetScreen() const { return Screen; }

        // The page fills the corner of the texture that is this large.
        void SetTarget(RHI::FTextureH InTarget, FUIntVector2 InSize);
        // How many pixels a density independent pixel takes.
        void SetScale(float InScale);

        // Takes the page away, which has to be loaded again to use the new models.
        void SetModels(const TVector<FUIDesignModel>& Designs);
        // Null when there is a model of that name already.
        TSharedPtr<FUIObjectModel> AddObject(FStringView Name, CObject& Object);
        void RemoveObject(FUIObjectModel& Model);

        // Returns false when the markup cannot be shown at all.
        bool ShowPage(FStringView Markup, FStringView Path, TVector<FUIDiagnostic>& OutProblems);
        void ClearPage();

        void SetValue(FStringView Model, FStringView Variable, FStringView Text);
        NODISCARD FString GetValue(FStringView Model, FStringView Variable) const;
        void SetRows(FStringView Model, FStringView List, const TVector<TVector<FString>>& Rows);
        // Commands the page ran since the last call.
        void TakeFired(TVector<FString>& Out);

        // Position is in pixels of the page.
        void MoveMouse(FVector2 Position, float Wheel, bool bLeft, bool bRight);
        void LeaveMouse();

        void GatherSlots(TVector<FUISlot>& Out) const;

    private:

        friend class FUIManager;

        uint32           Screen = 0;
        uint64           Page = 0;
        RHI::FTextureH   Target = {};
        FUIntVector2     Size{ 0, 0 };
        float            Scale = 1.0f;
        bool             bLeftDown = false;
        bool             bRightDown = false;
        TVector<uint64>  Models;
        TVector<FString> Fired;
    };
}
