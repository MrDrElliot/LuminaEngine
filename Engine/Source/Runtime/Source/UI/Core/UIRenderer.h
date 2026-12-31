#pragma once

#include "Containers/HashTable.h"
#include "Containers/Optional.h"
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
    struct FUIPixels;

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
        // What every layer looked like when this was last drawn.
        TVector<uint64>           Layers;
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
        bool ShowPixels(const FUIPixels& Pixels, FUIImage& Out);
        // Returns whether a picture appeared or has another size than it was laid out with.
        bool RefreshImages();
        void Draw(RHI::FCmdListH List, FUISurface& Surface, const FUITarget& Target);

        // What all surfaces share on the GPU.
        struct FUsage
        {
            int32  NumGlyphPages = 0;
            uint64 GlyphBytes = 0;
            int32  NumLayers = 0;
            uint64 LayerBytes = 0;
        };

        NODISCARD FUsage GetUsage();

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
            bool                               bLive = false;
            // The asset it came from was renamed or deleted.
            bool                               bLost = false;
            bool                               bDrawn = false;
        };

        struct FLayer
        {
            RHI::FManagedTexture Texture;
            // A texture is often larger than what is drawn to it.
            FUIntVector2         TextureSize{ 0u, 0u };
            FUIntVector2         Size{ 0u, 0u };
            // How many of its pixels cover one of the target, and the first of those that it has.
            float                Scale = 1.0f;
            FIntVector2          Origin{ 0, 0 };
            // What it shows, for one that is kept to be drawn again.
            uint64               Key = 0;
            uint64               LastFrame = 0;
            bool                 bTaken = false;
            bool                 bCleared = false;
        };

        // How a pass changes what is already there, where nothing means that it replaces it.
        using FBlend = TOptional<EUIBlend>;

        // One pass over a part of a layer, described the way UILayer.slang takes it.
        struct FPass;
        // Everything one call to Draw keeps passing around.
        struct FFrame;

        void NextFrame();
        void UploadGlyphs();
        void Upload(RHI::FCmdListH List, FUISurface& Surface);
        void DrawBrushes(RHI::FCmdListH List, const FUISurface& Surface);
        void CheckBrushes(RHI::FCmdListH List);
        NODISCARD RHI::FPipelineH FindBrushPipeline(FShaderH Vertex, FShaderH Pixel);
        NODISCARD RHI::FPipelineH FindPipeline(EFormat Format, bool bLayer, FBlend Blend);
        // Makes what most pages need up front, so that the first effect on one does not hold up a frame.
        NODISCARD bool PreparePipelines(EFormat Format);

        void DrawQuads(FFrame& Frame, int32 Into, const FUICommand& Command);
        void DrawBackdrop(FFrame& Frame, const FUICommand& Command);
        void DrawLayer(FFrame& Frame, const FUICommand& Command, int32 Layer, int32 Into, uint64 Key);
        void DrawKept(FFrame& Frame, const FUICommand& Command, int32 Kept, int32 Into);
        NODISCARD static FVector4 UVOf(const FLayer& Layer);
        NODISCARD static FVector4 BoundsOf(const FLayer& Layer);
        // A pass that shows a layer the way it is.
        NODISCARD FPass ReadLayer(int32 Index) const;
        // Applies all filters to a layer and leaves the last of them to the pass it returns.
        NODISCARD FPass ApplyFilters(FFrame& Frame, const FUICommand& Command, int32 Source, float Opacity);
        void RunPass(FFrame& Frame, const FPass& Pass, int32 Into, const FVector4& Region, FBlend Blend);
        // Blurs along the first direction and leaves the second one to the pass.
        void PrepareBlur(FFrame& Frame, FPass& Pass, float Sigma, const FVector4& Reached);
        void OpenPass(FFrame& Frame, int32 Into, bool bClear);
        void EnsureCleared(FFrame& Frame, int32 Layer);

        // Region is in pixels of the target. An empty border around it keeps a blur from smearing out what is at the edge.
        NODISCARD int32 TakeLayer(FFrame& Frame, const FVector4& Region, float Scale = 1.0f);
        void FreeLayer(int32 Layer);
        void FreeLayers(FPass& Pass);
        NODISCARD int32 FindKept(uint64 Key);
        // Whether there is room for another one that is as large as Region.
        NODISCARD bool CanKeep(const FFrame& Frame, const FVector4& Region) const;
        void DropUnusedLayers(uint64 IdleFrames);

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
        // How many pictures may look different every time without the page changing.
        int32                                NumLive = 0;
        // Set when assets were renamed, deleted or added.
        TAtomic<bool>                        bAssetsChanged{ false };
        TAtomic<bool>                        bAssetsAdded{ false };
        // Set when pictures that were made here have not been sent to the GPU.
        TAtomic<bool>                        bPixelsWaiting{ false };
        FDelegateHandle                      AssetsChanged;
    };
}
