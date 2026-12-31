#include "UIRenderer.h"

#include <charconv>

#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Profiler/Profile.h"
#include "Log/Log.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/Format.h"
#include "Renderer/GPUSpan.h"
#include "Renderer/MaterialManager.h"
#include "Renderer/RenderManager.h"
#include "Renderer/RenderResource.h"
#include "Renderer/RHIUpload.h"
#include "Renderer/ShaderLibrary.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        constexpr EFormat kLayerFormat = EFormat::RGBA8_UNORM;
        constexpr int32   kMostLayers = 48;
        constexpr uint64  kLayerIdleFrames = 240;
        constexpr uint64  kOtherSizeFrames = 2;
        constexpr uint32  kBrushSize = 256;
        constexpr uint32  kLargestBrush = 4096;
        constexpr uint32  kNoClip = 0xFFFFFFFFu;
        // A wider blur is worked out on a smaller picture.
        constexpr float   kWidestBlur = 8.0f;
        constexpr float   kBlurDeviations = 3.0f;
        constexpr uint32  kVerticesPerQuad = 6;

        enum class EPass : uint32 { Color, Blur, Shadow };

        enum EPictureFlags : uint32 { StraightAlpha = 1, SRGB = 2 };

        struct FPictureGPU
        {
            uint32 Texture = RHI::kInvalidHeapSlot;
            uint32 Flags = 0;
        };

        struct FQuadArgs
        {
            RHI::TGPUSpan<FUIQuad>          Quads;
            RHI::TGPUSpan<FVector4>         Extras;
            RHI::TGPUSpan<FUIDrawTransform> Transforms;
            RHI::TGPUSpan<FUIDrawClip>      Clips;
            RHI::TGPUSpan<FUIDrawMask>      Masks;
            RHI::TGPUSpan<FPictureGPU>      Pictures;
            RHI::TGPUSpan<uint32>           Pages;
            FVector2                        PageSize{ 1.0f, 1.0f };
            FVector2                        PagePerPixel{ 1.0f, 1.0f };
            uint32                          FirstQuad = 0;
            uint32                          Unused[3] = {};
        };
        static_assert(sizeof(FQuadArgs) == 144);

        struct FLayerArgs
        {
            FVector4                   Rows[3] = { FVector4(1.0f, 0.0f, 0.0f, 0.0f), FVector4(0.0f, 1.0f, 0.0f, 0.0f), FVector4(0.0f, 0.0f, 1.0f, 0.0f) };
            FVector4                   Tint{ 0.0f, 0.0f, 0.0f, 0.0f };
            FVector4                   BlurBounds{ 0.0f, 0.0f, 1.0f, 1.0f };
            FVector2                   BlurScale{ 1.0f, 1.0f };
            FVector2                   BlurStep{ 0.0f, 0.0f };
            FVector2                   BlurOffset{ 0.0f, 0.0f };
            FVector2                   SourceScale{ 1.0f, 1.0f };
            FVector2                   PagePerPixel{ 1.0f, 1.0f };
            float                      Sigma = 1.0f;
            float                      Opacity = 1.0f;
            EPass                      Kind = EPass::Color;
            uint32                     Source = RHI::kInvalidHeapSlot;
            uint32                     Blurred = RHI::kInvalidHeapSlot;
            uint32                     Mask = RHI::kInvalidHeapSlot;
            uint32                     Clip = kNoClip;
            uint32                     Unused[3] = {};
            RHI::TGPUSpan<FUIDrawClip> Clips;
            RHI::TGPUSpan<FUIDrawMask> Masks;
        };
        static_assert(sizeof(FLayerArgs) == 192);

        // Matches FUIMaterialArgs in UIMaterialGlobals.slang.
        struct FBrushArgs
        {
            FMaterialTableGPU Materials;
            uint32            MaterialIndex = 0;
            float             Time = 0.0f;
            uint32            Unused[2] = {};
            uint32            ScreenSize[4] = {};
        };
        static_assert(sizeof(FBrushArgs) == 64);

        FVector4 ToPremultiplied(FUIColor Color)
        {
            const float Alpha = float(Color.A) / 255.0f;
            return FVector4(float(Color.R) / 255.0f * Alpha, float(Color.G) / 255.0f * Alpha, float(Color.B) / 255.0f * Alpha, Alpha);
        }

        // Blends the usual color with what the filter turns it into, where both keep gray as it is.
        void MixRows(FVector4 (&Rows)[3], const FVector3 (&Full)[3], float Amount)
        {
            for (int32 Row = 0; Row < 3; ++Row)
            {
                for (int32 Column = 0; Column < 3; ++Column)
                {
                    Rows[Row][Column] = Full[Row][Column] * Amount + (Row == Column ? 1.0f - Amount : 0.0f);
                }
            }
        }

        void SetRows(const FUIDrawFilter& Filter, FVector4 (&Rows)[3])
        {
            const float Value = Filter.Value;
            const auto Uniform = [&](float Scale, float Offset)
            {
                for (int32 Row = 0; Row < 3; ++Row)
                {
                    Rows[Row] = FVector4(0.0f, 0.0f, 0.0f, Offset);
                    Rows[Row][Row] = Scale;
                }
            };
            switch (Filter.Kind)
            {
            case EUIFilter::Brightness: Uniform(Value, 0.0f); break;
            case EUIFilter::Contrast: Uniform(Value, 0.5f - 0.5f * Value); break;
            case EUIFilter::Invert:
            {
                const float Amount = Math::Clamp(Value, 0.0f, 1.0f);
                Uniform(1.0f - 2.0f * Amount, Amount);
                break;
            }
            case EUIFilter::Grayscale:
            {
                const FVector3 Gray(0.2126f, 0.7152f, 0.0722f);
                MixRows(Rows, { Gray, Gray, Gray }, Value);
                break;
            }
            case EUIFilter::Sepia:
                MixRows(Rows, { FVector3(0.393f, 0.769f, 0.189f), FVector3(0.349f, 0.686f, 0.168f), FVector3(0.272f, 0.534f, 0.131f) }, Value);
                break;
            case EUIFilter::Saturate:
            {
                const FVector3 Gray(0.213f, 0.715f, 0.072f);
                MixRows(Rows, { Gray, Gray, Gray }, 1.0f - Value);
                break;
            }
            case EUIFilter::HueRotate:
            {
                const float S = Math::Sin(Value);
                const float C = Math::Cos(Value);
                Rows[0] = FVector4(0.213f + 0.787f * C - 0.213f * S, 0.715f - 0.715f * C - 0.715f * S, 0.072f - 0.072f * C + 0.928f * S, 0.0f);
                Rows[1] = FVector4(0.213f - 0.213f * C + 0.143f * S, 0.715f + 0.285f * C + 0.140f * S, 0.072f - 0.072f * C - 0.283f * S, 0.0f);
                Rows[2] = FVector4(0.213f - 0.213f * C - 0.787f * S, 0.715f - 0.715f * C + 0.715f * S, 0.072f + 0.928f * C + 0.072f * S, 0.0f);
                break;
            }
            default: break;
            }
        }

        // Reads "path?w=512&h=256", where the size only matters for materials.
        FStringView SplitBrushPath(FStringView Path, FUIntVector2& OutSize)
        {
            constexpr FStringView kMaterialPrefix = "material:";
            if (Path.StartsWith(kMaterialPrefix))
            {
                Path.RemovePrefix(kMaterialPrefix.Len());
            }
            const int32 Query = Path.Find('?');
            if (Query < 0)
            {
                return Path;
            }
            StringUtils::ForEachPart(Path.RightChop(Query + 1), '&', [&](FStringView Part)
            {
                const int32 Axis = Part.StartsWith("w=") ? 0 : Part.StartsWith("h=") ? 1 : -1;
                uint32 Value = 0;
                if (Axis >= 0 && std::from_chars(Part.GetData() + 2, Part.GetData() + Part.Len(), Value).ec == std::errc() && Value > 0)
                {
                    OutSize[Axis] = Math::Min(Value, kLargestBrush);
                }
                return true;
            });
            return Path.Left(Query);
        }

        void WaitForColor(RHI::FCmdListH List)
        {
            RHI::CmdBarrier(List, RHI::EStageFlags::RasterColorOut, RHI::EStageFlags::PixelShader | RHI::EStageFlags::RasterColorOut);
        }
    }

    struct FUIRenderer::FPass : FLayerArgs
    {
        // Layers only this pass still reads.
        TVector<int32, 4> Owned;
    };

    struct FUIRenderer::FFrame
    {
        RHI::FCmdListH List;
        FUISurface&    Surface;
        FUITarget      Target;
        EFormat        Format = EFormat::UNKNOWN;
        FQuadArgs      Args;
        FVector2       Scale{ 1.0f, 1.0f };
        bool           bTargetCleared = false;
        TVector<int32> Stack;
    };

    FUIRenderer::FUIRenderer(FUIResources& InResources) : Resources(InResources)
    {
        // What a picture that could not be found is known by.
        Pictures.AddDefaultedGetRef();
        Resources.ImageLoader = [this](FName Path, FUIImage& Out) { return LoadImage(Path, Out); };
        AssetsChanged = FAssetRegistry::Get().GetOnAssetRegistryUpdated().AddLambda([this] { bAssetsChanged = bAssetsAdded = true; });
    }

    FUIRenderer::~FUIRenderer()
    {
        FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(AssetsChanged);
        Resources.ImageLoader = {};
        for (FPicture& Picture : Pictures)
        {
            RHI::Textures::Release(Picture.Brush);
        }
        for (RHI::FManagedTexture& Page : Pages)
        {
            RHI::Textures::Release(Page);
        }
        for (FLayer& Layer : Layers)
        {
            RHI::Textures::Release(Layer.Texture);
        }
        for (const auto& [Key, Pipeline] : Pipelines)
        {
            RHI::Retire(Pipeline);
        }
        for (const auto& [Key, Pipeline] : BrushPipelines)
        {
            RHI::Retire(Pipeline);
        }
    }

    bool FUIRenderer::LoadImage(FName Path, FUIImage& Out)
    {
        LUMINA_PROFILE_SCOPE();
        FUIntVector2 BrushSize(kBrushSize, kBrushSize);
        const FString Text = Path.ToString();
        const FStringView AssetPath = SplitBrushPath(Text, BrushSize);
        CObject* Asset = LoadObject<CObject>(AssetPath);
        FScopeLock Guard(Lock);
        FPicture Picture;
        Picture.Image = &Out;
        if (CTexture* Texture = Cast<CTexture>(Asset))
        {
            const FUIntVector2 Extent = Texture->GetTextureResource().ImageDescription.Extent;
            Picture.Texture = Texture;
            Out.Size = FVector2(float(Extent.x), float(Extent.y));
        }
        else if (CMaterialInterface* Material = Cast<CMaterialInterface>(Asset))
        {
            if (Material->GetMaterialType() != EMaterialType::UI)
            {
                LOG_WARN("[UI] '{}' cannot be shown on a page, its material type has to be UI.", AssetPath);
                return false;
            }
            Picture.Brush = RHI::Textures::Create({ .Width = BrushSize.x, .Height = BrushSize.y, .Format = kLayerFormat, .bRenderTarget = true, .DebugName = "UI.Brush" });
            if (!Picture.Brush.IsValid())
            {
                return false;
            }
            Picture.Material = Material;
            Picture.MaterialPath = AssetPath;
            Picture.BrushSize = BrushSize;
            Out.Size = FVector2(float(BrushSize.x), float(BrushSize.y));
            ++NumBrushes;
        }
        else
        {
            LOG_WARN("[UI] There is no texture or material at '{}'.", AssetPath);
            return false;
        }
        Out.Index = uint32(Pictures.Num());
        Pictures.Add(std::move(Picture));
        return true;
    }

    bool FUIRenderer::RefreshImages()
    {
        bool bResized = bAssetsAdded.exchange(false) && Resources.RetryImages([](FName Path)
        {
            FUIntVector2 Ignored;
            const FString Text = Path.ToString();
            return FAssetRegistry::Get().GetAssetByPath(SplitBrushPath(Text, Ignored)) != nullptr;
        });
        FScopeLock Guard(Lock);
        for (const FPicture& Picture : Pictures)
        {
            if (Picture.Texture)
            {
                const FUIntVector2 Extent = Picture.Texture->GetTextureResource().ImageDescription.Extent;
                const FVector2 Size(float(Extent.x), float(Extent.y));
                bResized |= Size != Picture.Image->Size;
                Picture.Image->Size = Size;
            }
        }
        return bResized;
    }

    void FUIRenderer::NextFrame()
    {
        const uint32 Index = Render().GetCurrentFrameIndex();
        if (Index != LastFrameIndex)
        {
            LastFrameIndex = Index;
            ++Frame;
            DropUnusedLayers(kLayerIdleFrames, FUIntVector2(0u, 0u));
        }
    }

    void FUIRenderer::UploadGlyphs()
    {
        bool bUploaded = false;
        Resources.Fonts.Atlas.TakeChanges([&](int32 Index, int32 FirstRow, int32 NumRows, const uint8* Pixels)
        {
            constexpr uint32 kSize = FUIGlyphAtlas::kPageSize;
            while (Pages.Num() <= Index)
            {
                Pages.Add(RHI::Textures::Create({ .Width = kSize, .Height = kSize, .Format = EFormat::R8_UNORM, .DebugName = "UI.Glyphs" }));
                FirstRow = 0;
                NumRows = kSize;
            }
            bUploaded |= RHI::Textures::UploadLayer(Pages[Index], 0, 0, Pixels + FirstRow * int32(kSize), uint64(NumRows) * kSize, kSize, kSize, uint32(NumRows), uint32(FirstRow));
        });
        if (bUploaded)
        {
            // They would otherwise only arrive after this frame has drawn with them.
            RHI::FlushUploads();
        }
    }

    void FUIRenderer::Upload(RHI::FCmdListH List, FUISurface& Surface)
    {
        LUMINA_PROFILE_SCOPE();
        const FUIDrawList& From = Surface.List;
        const TPair<const void*, uint64> Parts[] =
        {
            { From.Quads.GetData(), uint64(From.Quads.Num()) * sizeof(FUIQuad) },
            { From.Extras.GetData(), uint64(From.Extras.Num()) * sizeof(FVector4) },
            { From.Transforms.GetData(), uint64(From.Transforms.Num()) * sizeof(FUIDrawTransform) },
            { From.Clips.GetData(), uint64(From.Clips.Num()) * sizeof(FUIDrawClip) },
            { From.Masks.GetData(), uint64(From.Masks.Num()) * sizeof(FUIDrawMask) },
        };
        uint64 Size = 0;
        for (const auto& Part : Parts)
        {
            Size += Part.Value;
        }
        if (Surface.Memory.Size < Size)
        {
            Surface.Memory = RHI::Malloc(Math::Max<uint64>(Size + Size / 2, 4096), RHI::kDefaultAlign, RHI::EMemoryType::GPUOnly);
            RHI::SetDebugName(Surface.Memory.Gpu, "UI.Surface");
        }
        const RHI::FTransientAlloc Staged = RHI::AllocTransient(Size, 32);
        uint8* To = static_cast<uint8*>(Staged.Cpu);
        for (const auto& Part : Parts)
        {
            Memory::Memcpy(To, Part.Key, Part.Value);
            To += Part.Value;
        }
        constexpr RHI::EStageFlags kReaders = RHI::EStageFlags::VertexShader | RHI::EStageFlags::PixelShader;
        RHI::CmdBarrier(List, kReaders, RHI::EStageFlags::Transfer);
        RHI::CmdMemcpy(List, { Surface.Memory.Gpu, Size }, { Staged.Gpu, Size });
        RHI::CmdBarrier(List, RHI::EStageFlags::Transfer, kReaders);

        Surface.Brushes.Reset();
        for (int32 Index = 0; Index < From.Quads.Num() && NumBrushes > 0; ++Index)
        {
            const uint32 Source = From.Quads[Index].Source;
            if (EUIQuad(Source & 0xF) == EUIQuad::Image && Pictures[int32(Source >> 4)].Material)
            {
                Surface.Brushes.AddUnique(Source >> 4);
            }
        }
        Surface.bUploaded = true;
    }

    void FUIRenderer::CheckBrushes(RHI::FCmdListH List)
    {
        for (FPicture& Picture : Pictures)
        {
            if (!Picture.Material)
            {
                continue;
            }
            const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Picture.MaterialPath);
            const bool bLost = !Data || Data->AssetGUID != Picture.Material->GetGUID();
            // An empty picture shows that the page needs a new path, where the old look would hide it.
            Picture.bDrawn &= !bLost;
            Picture.BrushFrame = bLost == Picture.bLost ? Picture.BrushFrame : 0;
            Picture.bLost = bLost;
        }
    }

    RHI::FPipelineH FUIRenderer::FindBrushPipeline(FShaderH Vertex, FShaderH Pixel)
    {
        // A shader that is compiled again comes with another handle.
        uint64 Key = 0;
        Hash::HashCombine(Key, Vertex.Handle);
        Hash::HashCombine(Key, Pixel.Handle);
        if (const RHI::FPipelineH* Known = BrushPipelines.Find(Key))
        {
            return *Known;
        }
        const FShaderEntry* VertexEntry = FShaderLibrary::Resolve(Vertex);
        const FShaderEntry* PixelEntry = FShaderLibrary::Resolve(Pixel);
        if (!VertexEntry || !PixelEntry)
        {
            return {};
        }
        const RHI::FColorTarget Color{ .Format = kLayerFormat };
        const RHI::FRasterDesc Desc{ .ColorTargets = { &Color, 1 } };
        const RHI::FPipelineH Pipeline = RHI::CreateGraphicsPipeline(VertexEntry->Source(), PixelEntry->Source(), Desc);
        if (RHI::IsValid(Pipeline))
        {
            BrushPipelines[Key] = Pipeline;
        }
        return Pipeline;
    }

    RHI::FPipelineH FUIRenderer::FindPipeline(EFormat Format, bool bLayer, bool bBlend)
    {
        const uint64 Key = uint64(Format) << 2 | uint64(bLayer) << 1 | uint64(bBlend);
        if (const RHI::FPipelineH* Known = Pipelines.Find(Key))
        {
            return *Known;
        }
        const RHI::FColorTarget Color{ .Format = Format, .Blend = bBlend ? RHI::Blends::Premultiplied : RHI::FBlendDesc{} };
        const RHI::FRasterDesc Desc{ .ColorTargets = { &Color, 1 } };
        const RHI::FPipelineH Pipeline = bLayer ? RHI::CreateGraphicsPipeline("FullscreenQuad.slang", "UILayer.slang", Desc)
            : RHI::CreateGraphicsPipeline("UIVertex.slang", "UIPixel.slang", Desc);
        if (RHI::IsValid(Pipeline))
        {
            Pipelines[Key] = Pipeline;
        }
        return Pipeline;
    }

    void FUIRenderer::DrawBrushes(RHI::FCmdListH List, const FUISurface& Surface)
    {
        if (bAssetsChanged.exchange(false))
        {
            CheckBrushes(List);
        }
        bool bAny = false;
        for (const uint32 Index : Surface.Brushes)
        {
            FPicture& Picture = Pictures[int32(Index)];
            if (Picture.BrushFrame == Frame)
            {
                continue;
            }
            Picture.BrushFrame = Frame;
            FShaderH Vertex;
            FShaderH Pixel;
            const bool bReady = !Picture.bLost && Picture.Material->ResolveDomainShaders(EMaterialType::UI, Vertex, Pixel);
            const RHI::FPipelineH Pipeline = bReady ? FindBrushPipeline(Vertex, Pixel) : RHI::FPipelineH{};
            if (!RHI::IsValid(Pipeline) && Picture.bDrawn && Picture.Material->GetMaterialType() == EMaterialType::UI)
            {
                // It keeps its last look while its shader compiles.
                continue;
            }
            if (!bAny)
            {
                // Another surface may still be reading it.
                RHI::CmdBarrier(List, RHI::EStageFlags::PixelShader | RHI::EStageFlags::RasterColorOut, RHI::EStageFlags::RasterColorOut);
                bAny = true;
            }
            RHI::FRenderPassDesc Pass;
            Pass.Color[0] = { .Texture = Picture.Brush.Texture, .LoadOp = RHI::ELoadOp::Clear };
            Pass.RenderArea = Picture.BrushSize;
            RHI::CmdBeginRenderPass(List, Pass);
            if (RHI::IsValid(Pipeline))
            {
                FBrushArgs Args;
                Args.Materials = Render().GetMaterialManager().GetMaterialTable();
                Args.MaterialIndex = uint32(Picture.Material->GetMaterialIndex());
                Args.Time = float(PlatformTime::Seconds());
                Args.ScreenSize[0] = Picture.BrushSize.x;
                Args.ScreenSize[1] = Picture.BrushSize.y;
                RHI::CmdSetPipeline(List, Pipeline);
                RHI::CmdDraw(List, RHI::CopyTransient(Args), 3);
            }
            RHI::CmdEndRenderPass(List);
            Picture.bDrawn = RHI::IsValid(Pipeline);
        }
        if (bAny)
        {
            WaitForColor(List);
        }
    }

    void FUIRenderer::Draw(RHI::FCmdListH List, FUISurface& Surface, const FUITarget& Target)
    {
        LUMINA_PROFILE_SECTION("UI::Draw");
        FScopeLock Guard(Lock);
        NextFrame();
        FFrame Current{ .List = List, .Surface = Surface, .Target = Target };
        Current.Format = RHI::GetTextureDesc(Target.Texture).Format;
        if (!RHI::IsValid(FindPipeline(Current.Format, false, true)) || !RHI::IsValid(FindPipeline(kLayerFormat, false, true)))
        {
            return;
        }
        RHI::CmdBeginMarker(List, Target.Name);
        const FUIDrawList& From = Surface.List;
        if (From.Commands.Num() > 0)
        {
            UploadGlyphs();
            if (!Surface.bUploaded)
            {
                Upload(List, Surface);
            }
            DrawBrushes(List, Surface);

            TVector<FPictureGPU> Table;
            for (const FPicture& Picture : Pictures)
            {
                FPictureGPU& Entry = Table.AddDefaultedGetRef();
                if (Picture.Texture)
                {
                    // Streaming may give it another slot at any time.
                    const int32 Slot = Picture.Texture->GetResourceID();
                    const bool bSRGB = RHI::Format::Info(Picture.Texture->GetTextureResource().ImageDescription.Format).bIsSRGB;
                    Entry.Texture = Slot >= 0 ? uint32(Slot) : RHI::Textures::DefaultResourceID();
                    Entry.Flags = StraightAlpha | (bSRGB ? SRGB : 0u);
                }
                else
                {
                    Entry.Texture = Picture.Brush.IsValid() ? Picture.Brush.SampledSlot : RHI::Textures::DefaultResourceID();
                }
            }
            TVector<uint32> PageSlots;
            for (const RHI::FManagedTexture& Page : Pages)
            {
                PageSlots.Add(Page.SampledSlot);
            }
            uint64 Offset = Surface.Memory.Gpu;
            const auto Part = [&]<typename T>(RHI::TGPUSpan<T>& Out, const TVector<T>& Values)
            {
                Out = RHI::TGPUSpan<T>::FromAddress(Offset, uint32(Values.Num()));
                Offset += uint64(Values.Num()) * sizeof(T);
            };
            FQuadArgs& Args = Current.Args;
            Part(Args.Quads, From.Quads);
            Part(Args.Extras, From.Extras);
            Part(Args.Transforms, From.Transforms);
            Part(Args.Clips, From.Clips);
            Part(Args.Masks, From.Masks);
            Args.Pictures = RHI::CopyTransientArray(Table.GetData(), uint64(Table.Num()));
            Args.Pages = RHI::CopyTransientArray(PageSlots.GetData(), uint64(PageSlots.Num()));
            Args.PageSize = From.Size;
            Args.PagePerPixel = FVector2(From.Size.x / float(Target.Size.x), From.Size.y / float(Target.Size.y));
            Current.Scale = FVector2(1.0f / Args.PagePerPixel.x, 1.0f / Args.PagePerPixel.y);
        }

        // An effect that got no layer is left out, and what it applies to goes straight to where it would have ended up.
        const auto Into = [&]
        {
            int32 Last = kNoLayer;
            for (const int32 Layer : Current.Stack)
            {
                Last = Layer != kNoLayer ? Layer : Last;
            }
            return Last;
        };
        for (const FUICommand& Command : From.Commands)
        {
            switch (Command.Kind)
            {
            case EUICommand::Draw: DrawQuads(Current, Into(), Command.First, Command.Count); break;
            case EUICommand::PushLayer: Current.Stack.Add(TakeLayer(Current)); break;
            case EUICommand::Backdrop: DrawBackdrop(Current, Command); break;
            case EUICommand::PopLayer:
            {
                const int32 Layer = Current.Stack.Last();
                Current.Stack.Pop();
                if (Layer != kNoLayer)
                {
                    DrawLayer(Current, Command, Layer, Into());
                    FreeLayer(Layer);
                }
                break;
            }
            }
        }
        if (Target.Clear)
        {
            EnsureCleared(Current, kNoLayer);
        }
        RHI::CmdEndMarker(List);
    }

    void FUIRenderer::OpenPass(FFrame& Current, int32 Into, FUIntVector2 Size, bool bClear)
    {
        RHI::FRenderPassDesc Pass;
        Pass.RenderArea = Size;
        Pass.Color[0] = { .Texture = Into == kNoLayer ? Current.Target.Texture : Layers[Into].Texture.Texture, .LoadOp = RHI::ELoadOp::Load };
        if (Into != kNoLayer)
        {
            Pass.Color[0].LoadOp = bClear || !Layers[Into].bCleared ? RHI::ELoadOp::Clear : RHI::ELoadOp::Load;
            Layers[Into].bCleared = true;
        }
        else if (Current.Target.Clear && !Current.bTargetCleared)
        {
            Pass.Color[0].LoadOp = RHI::ELoadOp::Clear;
            for (int32 Channel = 0; Channel < 4; ++Channel)
            {
                Pass.Color[0].Clear[Channel] = (*Current.Target.Clear)[Channel];
            }
            Current.bTargetCleared = true;
        }
        WaitForColor(Current.List);
        RHI::CmdBeginRenderPass(Current.List, Pass);
    }

    void FUIRenderer::EnsureCleared(FFrame& Current, int32 Layer)
    {
        if (Layer == kNoLayer ? Current.Target.Clear && !Current.bTargetCleared : !Layers[Layer].bCleared)
        {
            OpenPass(Current, Layer, Current.Target.Size, false);
            RHI::CmdEndRenderPass(Current.List);
        }
    }

    void FUIRenderer::DrawQuads(FFrame& Current, int32 Into, uint32 First, uint32 Count)
    {
        OpenPass(Current, Into, Current.Target.Size, false);
        Current.Args.FirstQuad = First;
        RHI::CmdSetPipeline(Current.List, FindPipeline(Into == kNoLayer ? Current.Format : kLayerFormat, false, true));
        RHI::CmdDraw(Current.List, RHI::CopyTransient(Current.Args), Count * kVerticesPerQuad);
        RHI::CmdEndRenderPass(Current.List);
    }

    void FUIRenderer::DrawBackdrop(FFrame& Current, const FUICommand& Command)
    {
        int32 Into = kNoLayer;
        int32 From = kNoLayer;
        for (const int32 Layer : Current.Stack)
        {
            From = Layer != kNoLayer ? Into : From;
            Into = Layer != kNoLayer ? Layer : Into;
        }
        const bool bBelow = Command.bBelow && !Current.Stack.IsEmpty() && Current.Stack.Last() != kNoLayer;
        From = bBelow ? From : Into;
        EnsureCleared(Current, From);
        FPass Pass;
        if (bBelow && From != kNoLayer)
        {
            Pass.Source = Layers[From].Texture.SampledSlot;
        }
        else
        {
            // Nothing can read what it draws to, and the target itself cannot be read at all.
            const int32 Copy = TakeLayer(Current);
            if (Copy == kNoLayer)
            {
                return;
            }
            RHI::FTextureSlice Slice;
            Slice.Extent = FUIntVector3(Current.Target.Size.x, Current.Target.Size.y, 1);
            RHI::CmdBarrier(Current.List, RHI::EStageFlags::RasterColorOut | RHI::EStageFlags::PixelShader, RHI::EStageFlags::Transfer);
            RHI::CmdBlitTexture(Current.List, From == kNoLayer ? Current.Target.Texture : Layers[From].Texture.Texture, Slice, Layers[Copy].Texture.Texture, Slice, RHI::EFilter::Nearest);
            RHI::CmdBarrier(Current.List, RHI::EStageFlags::Transfer, RHI::EStageFlags::PixelShader | RHI::EStageFlags::RasterColorOut);
            Layers[Copy].bCleared = true;
            Pass.Source = Layers[Copy].Texture.SampledSlot;
            Pass.Owned.Add(Copy);
        }
        Pass.Opacity = Command.Opacity;
        Compose(Current, std::move(Pass), Command, Into);
    }

    void FUIRenderer::DrawLayer(FFrame& Current, const FUICommand& Command, int32 Layer, int32 Into)
    {
        if (Command.Region.x >= Command.Region.z || Command.Region.y >= Command.Region.w)
        {
            return;
        }
        EnsureCleared(Current, Layer);
        FPass Pass;
        Pass.Source = Layers[Layer].Texture.SampledSlot;
        if (Command.Count > 0)
        {
            const int32 Mask = TakeLayer(Current);
            if (Mask != kNoLayer)
            {
                DrawQuads(Current, Mask, Command.First, Command.Count);
                Pass.Mask = Layers[Mask].Texture.SampledSlot;
                Pass.Owned.Add(Mask);
            }
        }
        Compose(Current, std::move(Pass), Command, Into);
    }

    void FUIRenderer::Compose(FFrame& Current, FPass Pass, const FUICommand& Command, int32 Into)
    {
        const FVector4 Page = Command.Region;
        const FVector4 Region(Page.x * Current.Scale.x, Page.y * Current.Scale.y, Page.z * Current.Scale.x, Page.w * Current.Scale.y);
        FVector4 Around = Region;
        const TSpan<const FUIDrawFilter> Filters(Current.Surface.List.Filters.GetData() + Command.FirstFilter, Command.NumFilters);
        for (const FUIDrawFilter& Filter : Filters)
        {
            const float Reach = kBlurDeviations * Filter.Sigma;
            Around = Around + FVector4(-Reach - Math::Abs(Filter.Offset.x), -Reach - Math::Abs(Filter.Offset.y), Reach + Math::Abs(Filter.Offset.x), Reach + Math::Abs(Filter.Offset.y));
        }

        // Every filter that has to read the result of another one first needs that in a layer of its own.
        const uint32 Mask = Pass.Mask;
        const float Opacity = Pass.Opacity;
        Pass.Mask = RHI::kInvalidHeapSlot;
        Pass.Opacity = 1.0f;
        TVector<int32, 4> Kept = std::move(Pass.Owned);
        Pass.Owned.Reset();
        bool bPlain = true;
        const auto Settle = [&]
        {
            if (bPlain && Pass.Opacity == 1.0f)
            {
                return;
            }
            const int32 Layer = TakeLayer(Current);
            if (Layer == kNoLayer)
            {
                return;
            }
            RunPass(Current, Pass, Layer, Around, 1.0f, false);
            for (const int32 Read : Pass.Owned)
            {
                FreeLayer(Read);
            }
            Pass = FPass();
            Pass.Source = Layers[Layer].Texture.SampledSlot;
            Pass.Owned.Add(Layer);
            bPlain = true;
        };
        for (const FUIDrawFilter& Filter : Filters)
        {
            switch (Filter.Kind)
            {
            case EUIFilter::Opacity: Pass.Opacity *= Math::Clamp(Filter.Value, 0.0f, 1.0f); break;
            case EUIFilter::Blur:
                Settle();
                PrepareBlur(Current, Pass, Pass.Source, Filter.Sigma * Current.Scale.y, Around);
                Pass.Kind = EPass::Blur;
                bPlain = false;
                break;
            case EUIFilter::DropShadow:
                Settle();
                PrepareBlur(Current, Pass, Pass.Source, Filter.Sigma * Current.Scale.y, Around);
                Pass.Kind = EPass::Shadow;
                Pass.Tint = ToPremultiplied(Filter.Color);
                Pass.BlurOffset = Filter.Offset / Current.Args.PageSize;
                bPlain = false;
                break;
            default:
                if (!bPlain)
                {
                    Settle();
                }
                SetRows(Filter, Pass.Rows);
                bPlain = false;
                break;
            }
        }
        Pass.Mask = Mask;
        Pass.Opacity *= Opacity;
        Pass.Clip = Command.Clip;
        RunPass(Current, Pass, Into, Region, 1.0f, true);
        for (const int32 Read : Pass.Owned)
        {
            FreeLayer(Read);
        }
        for (const int32 Read : Kept)
        {
            FreeLayer(Read);
        }
    }

    void FUIRenderer::PrepareBlur(FFrame& Current, FPass& Pass, uint32 Source, float Sigma, const FVector4& Region)
    {
        const FVector2 Full(float(Current.Target.Size.x), float(Current.Target.Size.y));
        float Scale = 1.0f;
        FVector2 Held(1.0f, 1.0f);
        const auto SizeAt = [&](float At) { return FVector2(Math::Ceil(Full.x * At), Math::Ceil(Full.y * At)); };
        int32 Last = kNoLayer;
        while (Sigma * Scale > kWidestBlur)
        {
            const int32 Half = TakeLayer(Current);
            if (Half == kNoLayer)
            {
                break;
            }
            Scale *= 0.5f;
            FPass Shrink;
            Shrink.Source = Source;
            Shrink.SourceScale = Held;
            RunPass(Current, Shrink, Half, Region, Scale, false);
            FreeLayer(Last);
            Last = Half;
            Source = Layers[Half].Texture.SampledSlot;
            Held = SizeAt(Scale) / Full;
        }
        const FVector2 Texel(1.0f / Full.x, 1.0f / Full.y);
        const auto Read = [&](FPass& Reader, uint32 Texture, FVector2 Direction)
        {
            Reader.Blurred = Texture;
            Reader.BlurScale = Held;
            Reader.BlurBounds = FVector4(0.5f * Texel.x, 0.5f * Texel.y, Held.x - 0.5f * Texel.x, Held.y - 0.5f * Texel.y);
            Reader.BlurStep = Texel * Direction;
            Reader.Sigma = Math::Max(Sigma * Scale, 0.01f);
        };
        Read(Pass, Source, FVector2(0.0f, 1.0f));
        const int32 Across = TakeLayer(Current);
        if (Across != kNoLayer)
        {
            FPass Blur;
            Blur.Kind = EPass::Blur;
            Read(Blur, Source, FVector2(1.0f, 0.0f));
            RunPass(Current, Blur, Across, Region, Scale, false);
            Pass.Blurred = Layers[Across].Texture.SampledSlot;
            Pass.Owned.Add(Across);
        }
        FreeLayer(Last);
    }

    void FUIRenderer::RunPass(FFrame& Current, const FPass& Pass, int32 Into, const FVector4& Region, float Scale, bool bBlend)
    {
        const FVector2 Size(Math::Ceil(float(Current.Target.Size.x) * Scale), Math::Ceil(float(Current.Target.Size.y) * Scale));
        const RHI::FRect Rect
        {
            int32(Math::Max(Math::Floor(Region.x * Scale) - (Scale < 1.0f ? 1.0f : 0.0f), 0.0f)), int32(Math::Min(Math::Ceil(Region.z * Scale) + (Scale < 1.0f ? 1.0f : 0.0f), Size.x)),
            int32(Math::Max(Math::Floor(Region.y * Scale) - (Scale < 1.0f ? 1.0f : 0.0f), 0.0f)), int32(Math::Min(Math::Ceil(Region.w * Scale) + (Scale < 1.0f ? 1.0f : 0.0f), Size.y)),
        };
        const RHI::FPipelineH Pipeline = FindPipeline(Into == kNoLayer ? Current.Format : kLayerFormat, true, bBlend);
        if (!RHI::IsValid(Pipeline) || Rect.MinX >= Rect.MaxX || Rect.MinY >= Rect.MaxY)
        {
            return;
        }
        FLayerArgs Args = Pass;
        Args.PagePerPixel = Current.Args.PagePerPixel;
        Args.Clips = Current.Args.Clips;
        Args.Masks = Current.Args.Masks;
        OpenPass(Current, Into, FUIntVector2(uint32(Size.x), uint32(Size.y)), !bBlend);
        RHI::CmdSetScissor(Current.List, Rect);
        RHI::CmdSetPipeline(Current.List, Pipeline);
        RHI::CmdDraw(Current.List, RHI::CopyTransient(Args), 3);
        RHI::CmdEndRenderPass(Current.List);
    }

    int32 FUIRenderer::TakeLayer(FFrame& Current)
    {
        const FUIntVector2 Size = Current.Target.Size;
        int32 Index = Layers.IndexOfByPredicate([&](const FLayer& Layer) { return !Layer.bTaken && Layer.Texture.IsValid() && Layer.Size == Size; });
        if (Index < 0)
        {
            Index = Layers.IndexOfByPredicate([](const FLayer& Layer) { return !Layer.Texture.IsValid(); });
            if (Index < 0 && Layers.Num() >= kMostLayers)
            {
                LOG_WARN_ONCE("[UI] More than {} filters and masks at once, the rest is drawn without.", kMostLayers);
                return kNoLayer;
            }
            // Dragging the edge of a window would otherwise leave one behind for every size it passes through.
            DropUnusedLayers(kOtherSizeFrames, Size);
            RHI::FManagedTexture Texture = RHI::Textures::Create({ .Width = Size.x, .Height = Size.y, .Format = kLayerFormat, .bRenderTarget = true, .DebugName = "UI.Layer" });
            if (!Texture.IsValid())
            {
                return kNoLayer;
            }
            if (Index < 0)
            {
                Index = Layers.Num();
                Layers.AddDefaultedGetRef();
            }
            Layers[Index].Texture = Texture;
            Layers[Index].Size = Size;
        }
        Layers[Index].bTaken = true;
        Layers[Index].bCleared = false;
        Layers[Index].LastFrame = Frame;
        return Index;
    }

    void FUIRenderer::FreeLayer(int32 Layer)
    {
        if (Layer != kNoLayer)
        {
            Layers[Layer].bTaken = false;
        }
    }

    void FUIRenderer::DropUnusedLayers(uint64 IdleFrames, FUIntVector2 KeptSize)
    {
        for (FLayer& Layer : Layers)
        {
            if (Layer.Texture.IsValid() && !Layer.bTaken && Layer.Size != KeptSize && Layer.LastFrame + IdleFrames < Frame)
            {
                RHI::Textures::Release(Layer.Texture);
            }
        }
    }
}
