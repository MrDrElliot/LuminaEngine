#pragma once

#include "Containers/HashTable.h"
#include "Core/Delegates/Delegate.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Threading/Mutex.h"
#include "Renderer/RHICore.h"
#include "Renderer/RHITexture.h"
#include "Renderer/ShaderHandle.h"
#include "UI/Core/UIDrawList.h"

namespace Lumina
{
    class CMaterialInterface;
    class CTexture;
    class FUIResources;
    struct FUIImage;

    // What a surface shows, and the copy the GPU draws it from for as long as it does not change.
    class FUISurface
    {
    public:

        FUISurface() = default;
        FUISurface(const FUISurface&) = delete;
        FUISurface& operator=(const FUISurface&) = delete;

        // Call after recording the list again.
        void MarkChanged() { bUploaded = false; }
        // A surface that shows a material looks different every frame.
        NODISCARD bool HasBrushes() const { return Brushes.Num() > 0; }

        FUIDrawList List;

    private:

        friend class FUIRenderer;

        RHI::FUniqueGPUAllocation Memory;
        TVector<uint32>           Brushes;
        bool                      bUploaded = false;
    };

    struct FUITarget
    {
        RHI::FTextureH Texture;
        FUIntVector2   Size{ 0u, 0u };
        // What the target is filled with first, where nothing keeps what is already there.
        const FVector4* Clear = nullptr;
        const char*    Name = "UI";
    };

    // Draws surfaces and owns every picture, layer and pipeline they share.
    class FUIRenderer
    {
    public:

        explicit FUIRenderer(FUIResources& InResources);
        ~FUIRenderer();
        FUIRenderer(const FUIRenderer&) = delete;
        FUIRenderer& operator=(const FUIRenderer&) = delete;

        // Finds the texture or material a page names.
        bool LoadImage(FName Path, FUIImage& Out);
        // Returns whether a picture appeared or has another size than it was laid out with.
        bool RefreshImages();
        void Draw(RHI::FCmdListH List, FUISurface& Surface, const FUITarget& Target);

    private:

        static constexpr int32 kNoLayer = -1;

        struct FPicture
        {
            FUIImage*                          Image = nullptr;
            TStrongObjectPtr<CTexture>         Texture;
            TStrongObjectPtr<CMaterialInterface> Material;
            FString                            MaterialPath;
            // Materials are drawn into this once per frame.
            RHI::FManagedTexture               Brush;
            FUIntVector2                       BrushSize{ 0u, 0u };
            uint64                             BrushFrame = 0;
            // The asset it came from was renamed or deleted.
            bool                               bLost = false;
            bool                               bDrawn = false;
        };

        struct FLayer
        {
            RHI::FManagedTexture Texture;
            FUIntVector2         Size{ 0u, 0u };
            uint64               LastFrame = 0;
            bool                 bTaken = false;
            bool                 bCleared = false;
        };

        // One full screen pass over a layer, described the way UILayer.slang takes it.
        struct FPass;
        // Everything one call to Draw keeps passing around.
        struct FFrame;

        void NextFrame();
        void UploadGlyphs();
        void Upload(RHI::FCmdListH List, FUISurface& Surface);
        void DrawBrushes(RHI::FCmdListH List, const FUISurface& Surface);
        void CheckBrushes(RHI::FCmdListH List);
        NODISCARD RHI::FPipelineH FindBrushPipeline(FShaderH Vertex, FShaderH Pixel);
        NODISCARD RHI::FPipelineH FindPipeline(EFormat Format, bool bLayer, bool bBlend);

        void DrawQuads(FFrame& Frame, int32 Into, uint32 First, uint32 Count);
        void DrawBackdrop(FFrame& Frame, const FUICommand& Command);
        void DrawLayer(FFrame& Frame, const FUICommand& Command, int32 Layer, int32 Into);
        // Applies the filters to what the pass reads and blends the result into a layer or the target.
        void Compose(FFrame& Frame, FPass Pass, const FUICommand& Command, int32 Into);
        void RunPass(FFrame& Frame, const FPass& Pass, int32 Into, const FVector4& Region, float Scale, bool bBlend);
        // Blurs along the first direction and leaves the second one to the pass.
        void PrepareBlur(FFrame& Frame, FPass& Pass, uint32 Source, float Sigma, const FVector4& Region);
        void OpenPass(FFrame& Frame, int32 Into, FUIntVector2 Size, bool bClear);
        void EnsureCleared(FFrame& Frame, int32 Layer);

        NODISCARD int32 TakeLayer(FFrame& Frame);
        void FreeLayer(int32 Layer);
        // Releases what nothing used for that long, except for layers of one size.
        void DropUnusedLayers(uint64 IdleFrames, FUIntVector2 KeptSize);

        FUIResources&                        Resources;
        // Pages load pictures while the frame before is still being drawn.
        FMutex                               Lock;
        TVector<FPicture>                    Pictures;
        TVector<RHI::FManagedTexture>        Pages;
        TVector<FLayer>                      Layers;
        THashMap<uint64, RHI::FPipelineH>    Pipelines;
        THashMap<uint64, RHI::FPipelineH>    BrushPipelines;
        uint64                               Frame = 1;
        uint32                               LastFrameIndex = 0;
        int32                                NumBrushes = 0;
        // Set when assets were renamed, deleted or added.
        TAtomic<bool>                        bAssetsChanged{ false };
        TAtomic<bool>                        bAssetsAdded{ false };
        FDelegateHandle                      AssetsChanged;
    };
}
