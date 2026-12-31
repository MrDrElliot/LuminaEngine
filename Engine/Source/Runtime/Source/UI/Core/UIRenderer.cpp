#include "UIRenderer.h"

#include <charconv>

#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/AssetTypes/Textures/TextureRenderTarget.h"
#include "Containers/Algorithm.h"
#include "Containers/HashPrimitives.h"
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
        constexpr int32   kMostLayers = 128;
        constexpr uint64  kLayerIdleFrames = 240;
        // Once another size is needed, what is idle for this long most likely has the wrong one.
        constexpr uint64  kOtherSizeFrames = 30;
        constexpr uint64  kKeptIdleFrames = 30;
        // Kept layers together take up no more room than this many targets.
        constexpr float   kMostKeptTargets = 2.0f;
        constexpr uint32  kLayerSizeStep = 64;
        // A free layer is passed over when it is this many times larger than what is needed.
        constexpr uint64  kMostLayerWaste = 4;
        constexpr uint32  kBrushSize = 256;
        constexpr uint32  kLargestBrush = 4096;
        constexpr uint32  kNoClip = 0xFFFFFFFFu;
        // A wider blur is worked out on a smaller picture.
        constexpr float   kWidestBlur = 8.0f;
        constexpr float   kBlurDeviations = 3.0f;
        constexpr uint32  kVerticesPerQuad = 6;

        enum class EPass : uint32 { Color, Blur, Shadow, Copy };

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
            uint32                          Unused = 0;
            FVector2                        PixelOrigin{ 0.0f, 0.0f };
        };
        static_assert(sizeof(FQuadArgs) == 144);

        struct FLayerArgs
        {
            FVector4                   Rows[3] = { FVector4(1.0f, 0.0f, 0.0f, 0.0f), FVector4(0.0f, 1.0f, 0.0f, 0.0f), FVector4(0.0f, 0.0f, 1.0f, 0.0f) };
            FVector4                   Tint{ 0.0f, 0.0f, 0.0f, 0.0f };
            FVector4                   SourceUV{ 0.0f, 0.0f, 0.0f, 0.0f };
            FVector4                   BlurredUV{ 0.0f, 0.0f, 0.0f, 0.0f };
            FVector4                   MaskUV{ 0.0f, 0.0f, 0.0f, 0.0f };
            FVector4                   SourceBounds{ 0.0f, 0.0f, 1.0f, 1.0f };
            FVector4                   BlurredBounds{ 0.0f, 0.0f, 1.0f, 1.0f };
            FVector2                   PixelScale{ 1.0f, 1.0f };
            FVector2                   PixelOrigin{ 0.0f, 0.0f };
            FVector2                   BlurStep{ 0.0f, 0.0f };
            FVector2                   BlurOffset{ 0.0f, 0.0f };
            FVector2                   PagePerPixel{ 1.0f, 1.0f };
            float                      Sigma = 1.0f;
            float                      Opacity = 1.0f;
            EPass                      Kind = EPass::Copy;
            uint32                     Source = RHI::kInvalidHeapSlot;
            uint32                     Blurred = RHI::kInvalidHeapSlot;
            uint32                     Mask = RHI::kInvalidHeapSlot;
            uint32                     Clip = kNoClip;
            uint32                     Unused[3] = {};
            RHI::TGPUSpan<FUIDrawClip> Clips;
            RHI::TGPUSpan<FUIDrawMask> Masks;
        };
        static_assert(sizeof(FLayerArgs) == 256);

        // Light that is added shows no matter how see-through the target is, so its alpha stays out of these.
        constexpr RHI::FBlendDesc MakeBlend(RHI::EFactor Source, RHI::EFactor Target)
        {
            return { .bBlendEnable = true, .SrcColorFactor = Source, .DstColorFactor = Target, .SrcAlphaFactor = RHI::EFactor::Zero, .DstAlphaFactor = RHI::EFactor::One };
        }

        RHI::FBlendDesc ToBlendDesc(TOptional<EUIBlend> Blend)
        {
            if (!Blend.IsSet())
            {
                return {};
            }
            switch (*Blend)
            {
            case EUIBlend::PlusLighter: return MakeBlend(RHI::EFactor::One, RHI::EFactor::One);
            case EUIBlend::Multiply:    return MakeBlend(RHI::EFactor::DstColor, RHI::EFactor::OneMinusSrcAlpha);
            case EUIBlend::Screen:      return MakeBlend(RHI::EFactor::One, RHI::EFactor::OneMinusSrcColor);
            default:                    return RHI::Blends::Premultiplied;
            }
        }

        FVector4 Grow(const FVector4& Region, FVector2 By) { return FVector4(Region.x - By.x, Region.y - By.y, Region.z + By.x, Region.w + By.y); }

        FVector4 Join(const FVector4& A, const FVector4& B)
        {
            return FVector4(Math::Min(A.x, B.x), Math::Min(A.y, B.y), Math::Max(A.z, B.z), Math::Max(A.w, B.w));
        }

        // How far a blur can be seen, one more for the two texels it reads at once.
        float ReachOf(float Sigma) { return Math::Ceil(kBlurDeviations * Sigma) + 1.0f; }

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
        // The layer that Source, or for a blur Blurred, is a part of.
        int32             From = kNoLayer;
        // Everything it can leave a trace on, in pixels of the target.
        FVector4          Reached{ 0.0f, 0.0f, 0.0f, 0.0f };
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
        // Of everything outside of the page that changes how it looks.
        uint64         Look = 0;
        bool           bTargetCleared = false;
        TVector<int32> Stack;
        // What each layer of the stack is kept as, zero for one that is not.
        TVector<uint64> Keys;

        NODISCARD FVector4 ToPixels(const FVector4& Page) const { return FVector4(Page.x * Scale.x, Page.y * Scale.y, Page.z * Scale.x, Page.w * Scale.y); }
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
        if (FUIPixels Made; Resources.MakePixels(Path, Made))
        {
            return ShowPixels(Made, Out);
        }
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
            Picture.bLive = Cast<CTextureRenderTarget>(Asset) != nullptr;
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
            Picture.bLive = true;
            Picture.MaterialPath = AssetPath;
            Picture.BrushSize = BrushSize;
            Out.Size = FVector2(float(BrushSize.x), float(BrushSize.y));
        }
        else
        {
            LOG_WARN("[UI] There is no texture or material at '{}'.", AssetPath);
            return false;
        }
        NumLive += Picture.bLive ? 1 : 0;
        Out.Index = uint32(Pictures.Num());
        Pictures.Add(std::move(Picture));
        return true;
    }

    bool FUIRenderer::ShowPixels(const FUIPixels& Pixels, FUIImage& Out)
    {
        const RHI::FManagedTexture Texture = RHI::Textures::Create({ .Width = Pixels.Size.x, .Height = Pixels.Size.y, .Format = EFormat::RGBA8_UNORM, .DebugName = "UI.Pixels" });
        if (!Texture.IsValid() || !RHI::Textures::UploadLayer(Texture, 0, 0, Pixels.Colors.GetData(), uint64(Pixels.Colors.Num()), Pixels.Size.x, Pixels.Size.x, Pixels.Size.y, 0u))
        {
            return false;
        }
        bPixelsWaiting = true;
        FScopeLock Guard(Lock);
        // A drawing whose file changed keeps its number, since pages have it in what they painted.
        if (Out.Index == 0)
        {
            Out.Index = uint32(Pictures.Num());
            Pictures.AddDefaultedGetRef().Image = &Out;
        }
        FPicture& Picture = Pictures[int32(Out.Index)];
        RHI::Textures::Release(Picture.Brush);
        Picture.Brush = Texture;
        Out.Size = FVector2(float(Pixels.Size.x), float(Pixels.Size.y));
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
            for (FLayer& Layer : Layers)
            {
                if (Layer.Key != 0 && Layer.LastFrame + kKeptIdleFrames < Frame)
                {
                    Layer.Key = 0;
                    Layer.bTaken = false;
                }
            }
            DropUnusedLayers(kLayerIdleFrames);
        }
    }

    FUIRenderer::FUsage FUIRenderer::GetUsage()
    {
        FScopeLock Guard(Lock);
        FUsage Usage;
        Usage.NumGlyphPages = Pages.Num();
        Usage.GlyphBytes = uint64(Pages.Num()) * FUIGlyphAtlas::kPageSize * FUIGlyphAtlas::kPageSize;
        Usage.NumLayers = Layers.Num();
        for (const FLayer& Layer : Layers)
        {
            Usage.LayerBytes += uint64(Layer.TextureSize.x) * Layer.TextureSize.y * RHI::Format::Info(kLayerFormat).BytesPerBlock;
        }
        return Usage;
    }

    void FUIRenderer::UploadGlyphs()
    {
        bool bUploaded = bPixelsWaiting.exchange(false);
        Resources.Fonts.Atlas.TakeChanges([&](int32 Index, int32 FirstRow, int32 NumRows, const uint8* Pixels)
        {
            constexpr uint32 kSize = FUIGlyphAtlas::kPageSize;
            while (Pages.Num() <= Index)
            {
                Pages.Add(RHI::Textures::Create({ .Width = kSize, .Height = kSize, .Format = EFormat::R8_UNORM, .DebugName = "UI.Glyphs" }));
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
        TVector<uint32> LiveQuads;
        for (int32 Index = 0; Index < From.Quads.Num() && NumLive > 0; ++Index)
        {
            const uint32 Source = From.Quads[Index].Source;
            if (EUIQuad(Source & 0xF) == EUIQuad::Image && Pictures[int32(Source >> 4)].bLive)
            {
                LiveQuads.Add(uint32(Index));
                if (Pictures[int32(Source >> 4)].Material)
                {
                    Surface.Brushes.AddUnique(Source >> 4);
                }
            }
        }
        for (int32 Index = 0; Index < From.Commands.Num() && !LiveQuads.IsEmpty(); ++Index)
        {
            FUICommand& Push = Surface.List.Commands[Index];
            for (int32 Inside = Index + 1; Push.Kind == EUICommand::PushLayer && Push.Key != 0 && Inside <= int32(Push.First); ++Inside)
            {
                const FUICommand& Drawn = From.Commands[Inside];
                if (Drawn.Kind == EUICommand::Draw || Drawn.Kind == EUICommand::PopLayer)
                {
                    const bool bLive = Algo::AnyOf(LiveQuads, [&](uint32 Quad) { return Quad - Drawn.First < Drawn.Count; });
                    Push.Key = bLive ? 0 : Push.Key;
                }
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

    RHI::FPipelineH FUIRenderer::FindPipeline(EFormat Format, bool bLayer, FBlend Blend)
    {
        const uint64 Key = uint64(Format) << 8 | uint64(bLayer) << 7 | (Blend.IsSet() ? uint64(*Blend) + 1 : 0);
        if (const RHI::FPipelineH* Known = Pipelines.Find(Key))
        {
            return *Known;
        }
        const RHI::FColorTarget Color{ .Format = Format, .Blend = ToBlendDesc(Blend) };
        const RHI::FRasterDesc Desc{ .ColorTargets = { &Color, 1 } };
        const RHI::FPipelineH Pipeline = bLayer ? RHI::CreateGraphicsPipeline("FullscreenQuad.slang", "UILayer.slang", Desc)
            : RHI::CreateGraphicsPipeline("UIVertex.slang", "UIPixel.slang", Desc);
        if (RHI::IsValid(Pipeline))
        {
            Pipelines[Key] = Pipeline;
        }
        return Pipeline;
    }

    bool FUIRenderer::PreparePipelines(EFormat Format)
    {
        return RHI::IsValid(FindPipeline(Format, false, EUIBlend::Normal)) && RHI::IsValid(FindPipeline(Format, true, EUIBlend::Normal))
            && RHI::IsValid(FindPipeline(kLayerFormat, false, EUIBlend::Normal)) && RHI::IsValid(FindPipeline(kLayerFormat, true, EUIBlend::Normal))
            && RHI::IsValid(FindPipeline(kLayerFormat, true, {}));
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
        if (!PreparePipelines(Current.Format))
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
            Current.Look = Containers::CombineHash(Containers::HashBytes(Table.GetData(), uint64(Table.Num()) * sizeof(FPictureGPU)), Containers::HashBytes(&Target.Size, sizeof(Target.Size)));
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
        TVector<uint64> Seen;
        // Nothing inside of a layer that is about to be kept has to be kept as well.
        int32 KeepsUntil = -1;
        for (int32 Index = 0; Index < From.Commands.Num(); ++Index)
        {
            const FUICommand& Command = From.Commands[Index];
            switch (Command.Kind)
            {
            case EUICommand::Draw: DrawQuads(Current, Into(), Command); break;
            case EUICommand::Backdrop: DrawBackdrop(Current, Command); break;
            case EUICommand::PushLayer:
            {
                const FUICommand& Pop = From.Commands[int32(Command.First)];
                if (Command.Region.x >= Command.Region.z || Command.Region.y >= Command.Region.w || Pop.Region.x >= Pop.Region.z || Pop.Region.y >= Pop.Region.w)
                {
                    Index = int32(Command.First);
                    break;
                }
                const uint64 Key = Command.Key != 0 && Index > KeepsUntil ? Containers::CombineHash(Command.Key, Current.Look) : 0;
                if (Key != 0)
                {
                    Seen.Add(Key);
                    if (const int32 Kept = FindKept(Key); Kept != kNoLayer)
                    {
                        DrawKept(Current, Pop, Kept, Into());
                        Index = int32(Command.First);
                        break;
                    }
                }
                const bool bKeep = Key != 0 && Surface.Layers.Contains(Key) && CanKeep(Current, Current.ToPixels(Pop.Region));
                KeepsUntil = bKeep ? int32(Command.First) : KeepsUntil;
                Current.Stack.Add(TakeLayer(Current, Current.ToPixels(Command.Region)));
                Current.Keys.Add(bKeep ? Key : 0);
                break;
            }
            case EUICommand::PopLayer:
            {
                const int32 Layer = Current.Stack.Last();
                const uint64 Key = Current.Keys.Last();
                Current.Stack.Pop();
                Current.Keys.Pop();
                if (Layer != kNoLayer)
                {
                    DrawLayer(Current, Command, Layer, Into(), Key);
                }
                break;
            }
            }
        }
        Surface.Layers = std::move(Seen);
        if (Target.Clear)
        {
            EnsureCleared(Current, kNoLayer);
        }
        RHI::CmdEndMarker(List);
    }

    void FUIRenderer::OpenPass(FFrame& Current, int32 Into, bool bClear)
    {
        RHI::FRenderPassDesc Pass;
        Pass.RenderArea = Into == kNoLayer ? Current.Target.Size : Layers[Into].Size;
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
            OpenPass(Current, Layer, false);
            RHI::CmdEndRenderPass(Current.List);
        }
    }

    void FUIRenderer::DrawQuads(FFrame& Current, int32 Into, const FUICommand& Command)
    {
        const bool bMask = Command.Kind == EUICommand::PopLayer;
        const RHI::FPipelineH Pipeline = FindPipeline(Into == kNoLayer ? Current.Format : kLayerFormat, false, bMask ? EUIBlend::Normal : Command.Blend);
        if (!RHI::IsValid(Pipeline))
        {
            return;
        }
        OpenPass(Current, Into, false);
        FQuadArgs Args = Current.Args;
        Args.FirstQuad = Command.First;
        if (Into != kNoLayer)
        {
            const FLayer& Layer = Layers[Into];
            Args.PixelOrigin = FVector2(float(Layer.Origin.x), float(Layer.Origin.y));
            RHI::CmdSetViewport(Current.List, { -Layer.Origin.x, int32(Current.Target.Size.x) - Layer.Origin.x, -Layer.Origin.y, int32(Current.Target.Size.y) - Layer.Origin.y });
            RHI::CmdSetScissor(Current.List, { 0, int32(Layer.Size.x), 0, int32(Layer.Size.y) });
        }
        RHI::CmdSetPipeline(Current.List, Pipeline);
        RHI::CmdDraw(Current.List, RHI::CopyTransient(Args), Command.Count * kVerticesPerQuad);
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
        int32 Copy = kNoLayer;
        if (!bBelow || From == kNoLayer)
        {
            // Nothing can read what it draws to, and the target itself cannot be read at all.
            FVector2 Reach(0.0f, 0.0f);
            for (uint32 Index = 0; Index < Command.NumFilters; ++Index)
            {
                const FUIDrawFilter& Filter = Current.Surface.List.Filters[int32(Command.FirstFilter + Index)];
                const float Blurred = ReachOf(Filter.Sigma * Current.Scale.y);
                Reach += FVector2(Blurred + Math::Abs(Filter.Offset.x) * Current.Scale.x, Blurred + Math::Abs(Filter.Offset.y) * Current.Scale.y);
            }
            FVector4 Region = Grow(Current.ToPixels(Command.Region), Reach);
            if (From != kNoLayer)
            {
                const FLayer& Source = Layers[From];
                Region = FVector4(Math::Max(Region.x, float(Source.Origin.x + 1)), Math::Max(Region.y, float(Source.Origin.y + 1)),
                    Math::Min(Region.z, float(Source.Origin.x + int32(Source.Size.x) - 1)), Math::Min(Region.w, float(Source.Origin.y + int32(Source.Size.y) - 1)));
            }
            Copy = Region.x < Region.z && Region.y < Region.w ? TakeLayer(Current, Region) : kNoLayer;
            if (Copy == kNoLayer)
            {
                return;
            }
            FLayer& Copied = Layers[Copy];
            const FIntVector2 SourceOrigin = From != kNoLayer ? Layers[From].Origin : FIntVector2(0, 0);
            RHI::FTextureSlice Read;
            Read.Offset = FUIntVector3(uint32(Copied.Origin.x - SourceOrigin.x), uint32(Copied.Origin.y - SourceOrigin.y), 0u);
            Read.Extent = FUIntVector3(Copied.Size.x, Copied.Size.y, 1u);
            RHI::FTextureSlice Written;
            Written.Extent = Read.Extent;
            RHI::CmdBarrier(Current.List, RHI::EStageFlags::RasterColorOut | RHI::EStageFlags::PixelShader, RHI::EStageFlags::Transfer);
            RHI::CmdBlitTexture(Current.List, From == kNoLayer ? Current.Target.Texture : Layers[From].Texture.Texture, Read, Copied.Texture.Texture, Written, RHI::EFilter::Nearest);
            RHI::CmdBarrier(Current.List, RHI::EStageFlags::Transfer, RHI::EStageFlags::PixelShader | RHI::EStageFlags::RasterColorOut);
            Copied.bCleared = true;
        }
        FPass Pass = ApplyFilters(Current, Command, Copy != kNoLayer ? Copy : From, Command.Opacity);
        Pass.Clip = Command.Clip;
        RunPass(Current, Pass, Into, Current.ToPixels(Command.Region), EUIBlend::Normal);
        FreeLayers(Pass);
        FreeLayer(Copy);
    }

    void FUIRenderer::DrawLayer(FFrame& Current, const FUICommand& Command, int32 Layer, int32 Into, uint64 Key)
    {
        const FVector4 Region = Current.ToPixels(Command.Region);
        EnsureCleared(Current, Layer);
        FPass Pass = ApplyFilters(Current, Command, Layer, 1.0f);
        if (Command.Count > 0)
        {
            const int32 Mask = TakeLayer(Current, Region);
            if (Mask != kNoLayer)
            {
                DrawQuads(Current, Mask, Command);
                Pass.Mask = Layers[Mask].Texture.SampledSlot;
                Pass.MaskUV = UVOf(Layers[Mask]);
                Pass.Owned.Add(Mask);
            }
        }
        const int32 Kept = Key != 0 ? TakeLayer(Current, Region) : kNoLayer;
        if (Kept != kNoLayer)
        {
            RunPass(Current, Pass, Kept, Region, {});
            Layers[Kept].Key = Key;
            DrawKept(Current, Command, Kept, Into);
        }
        else
        {
            Pass.Clip = Command.Clip;
            RunPass(Current, Pass, Into, Region, Command.Blend);
        }
        FreeLayers(Pass);
        FreeLayer(Layer);
    }

    void FUIRenderer::DrawKept(FFrame& Current, const FUICommand& Command, int32 Kept, int32 Into)
    {
        Layers[Kept].LastFrame = Frame;
        FPass Pass = ReadLayer(Kept);
        Pass.Clip = Command.Clip;
        RunPass(Current, Pass, Into, Current.ToPixels(Command.Region), Command.Blend);
    }

    FVector4 FUIRenderer::UVOf(const FLayer& Layer)
    {
        const FVector2 Texel(1.0f / float(Layer.TextureSize.x), 1.0f / float(Layer.TextureSize.y));
        return FVector4(Layer.Scale * Texel.x, Layer.Scale * Texel.y, -float(Layer.Origin.x) * Texel.x, -float(Layer.Origin.y) * Texel.y);
    }

    FVector4 FUIRenderer::BoundsOf(const FLayer& Layer)
    {
        const FVector2 Texel(1.0f / float(Layer.TextureSize.x), 1.0f / float(Layer.TextureSize.y));
        return FVector4(0.5f * Texel.x, 0.5f * Texel.y, (float(Layer.Size.x) - 0.5f) * Texel.x, (float(Layer.Size.y) - 0.5f) * Texel.y);
    }

    FUIRenderer::FPass FUIRenderer::ReadLayer(int32 Index) const
    {
        const FLayer& Layer = Layers[Index];
        FPass Pass;
        Pass.From = Index;
        Pass.Source = Layer.Texture.SampledSlot;
        Pass.SourceUV = UVOf(Layer);
        Pass.SourceBounds = BoundsOf(Layer);
        Pass.Reached = FVector4(float(Layer.Origin.x), float(Layer.Origin.y), float(Layer.Origin.x + int32(Layer.Size.x)), float(Layer.Origin.y + int32(Layer.Size.y))) * (1.0f / Layer.Scale);
        return Pass;
    }

    FUIRenderer::FPass FUIRenderer::ApplyFilters(FFrame& Current, const FUICommand& Command, int32 Source, float Opacity)
    {
        FPass Pass = ReadLayer(Source);
        // Every filter that has to read the result of another one first needs that in a layer of its own.
        const auto Settle = [&]
        {
            if (Pass.Kind == EPass::Copy && Pass.Opacity == 1.0f)
            {
                return;
            }
            const int32 Layer = TakeLayer(Current, Pass.Reached);
            if (Layer != kNoLayer)
            {
                RunPass(Current, Pass, Layer, Pass.Reached, {});
                FreeLayers(Pass);
                Pass = ReadLayer(Layer);
                Pass.Owned.Add(Layer);
            }
        };
        const TSpan<const FUIDrawFilter> Filters(Current.Surface.List.Filters.GetData() + Command.FirstFilter, Command.NumFilters);
        for (const FUIDrawFilter& Filter : Filters)
        {
            const float Sigma = Filter.Sigma * Current.Scale.y;
            const FVector2 Reach(ReachOf(Sigma), ReachOf(Sigma));
            switch (Filter.Kind)
            {
            case EUIFilter::Opacity: Pass.Opacity *= Math::Clamp(Filter.Value, 0.0f, 1.0f); break;
            case EUIFilter::Blur:
                Settle();
                Pass.Reached = Grow(Pass.Reached, Reach);
                PrepareBlur(Current, Pass, Sigma, Pass.Reached);
                Pass.Kind = EPass::Blur;
                break;
            case EUIFilter::DropShadow:
            {
                Settle();
                const FVector2 Offset = Filter.Offset * Current.Scale;
                const FVector4 Shadow = Grow(Pass.Reached, Reach);
                PrepareBlur(Current, Pass, Sigma, Shadow);
                Pass.Kind = EPass::Shadow;
                Pass.Tint = ToPremultiplied(Filter.Color);
                Pass.BlurOffset = Offset;
                Pass.Reached = Join(Pass.Reached, Shadow + FVector4(Offset.x, Offset.y, Offset.x, Offset.y));
                break;
            }
            default:
                if (Pass.Kind != EPass::Copy)
                {
                    Settle();
                }
                SetRows(Filter, Pass.Rows);
                Pass.Kind = EPass::Color;
                break;
            }
        }
        Pass.Opacity *= Opacity;
        return Pass;
    }

    void FUIRenderer::PrepareBlur(FFrame& Current, FPass& Pass, float Sigma, const FVector4& Reached)
    {
        int32 Source = Pass.From;
        while (Sigma * Layers[Source].Scale > kWidestBlur)
        {
            const FPass Shrink = ReadLayer(Source);
            const int32 Half = TakeLayer(Current, Shrink.Reached, Layers[Source].Scale * 0.5f);
            if (Half == kNoLayer)
            {
                break;
            }
            RunPass(Current, Shrink, Half, Shrink.Reached, {});
            if (Source != Pass.From)
            {
                FreeLayer(Source);
            }
            Source = Half;
        }
        const auto Read = [&](FPass& Reader, int32 Index, FVector2 Direction)
        {
            const FLayer& Layer = Layers[Index];
            Reader.Blurred = Layer.Texture.SampledSlot;
            Reader.BlurredUV = UVOf(Layer);
            Reader.BlurredBounds = BoundsOf(Layer);
            Reader.BlurStep = Direction / FVector2(float(Layer.TextureSize.x), float(Layer.TextureSize.y));
            Reader.Sigma = Math::Max(Sigma * Layer.Scale, 0.01f);
        };
        const FPass Held = ReadLayer(Source);
        // Only the second direction can reach other rows.
        const int32 Across = TakeLayer(Current, FVector4(Reached.x, Held.Reached.y, Reached.z, Held.Reached.w), Layers[Source].Scale);
        Read(Pass, Across != kNoLayer ? Across : Source, FVector2(0.0f, 1.0f));
        if (Across != kNoLayer)
        {
            FPass Blur;
            Blur.Kind = EPass::Blur;
            Read(Blur, Source, FVector2(1.0f, 0.0f));
            RunPass(Current, Blur, Across, ReadLayer(Across).Reached, {});
            Pass.Owned.Add(Across);
        }
        if (Source != Pass.From)
        {
            FreeLayer(Source);
        }
    }

    void FUIRenderer::RunPass(FFrame& Current, const FPass& Pass, int32 Into, const FVector4& Region, FBlend Blend)
    {
        FLayerArgs Args = Pass;
        FUIntVector2 Size = Current.Target.Size;
        FIntVector2 Origin(0, 0);
        float Scale = 1.0f;
        if (Into != kNoLayer)
        {
            const FLayer& Layer = Layers[Into];
            Size = Layer.Size;
            Origin = Layer.Origin;
            Scale = Layer.Scale;
            Args.PixelScale = FVector2(1.0f / Scale, 1.0f / Scale);
            Args.PixelOrigin = FVector2(float(Origin.x), float(Origin.y)) / Scale;
        }
        // What replaces everything has no reason to leave the border out.
        RHI::FRect Rect{ 0, int32(Size.x), 0, int32(Size.y) };
        if (Blend.IsSet())
        {
            Rect.MinX = Math::Max(int32(Math::Floor(Region.x * Scale)) - Origin.x, 0);
            Rect.MaxX = Math::Min(int32(Math::Ceil(Region.z * Scale)) - Origin.x, int32(Size.x));
            Rect.MinY = Math::Max(int32(Math::Floor(Region.y * Scale)) - Origin.y, 0);
            Rect.MaxY = Math::Min(int32(Math::Ceil(Region.w * Scale)) - Origin.y, int32(Size.y));
        }
        const RHI::FPipelineH Pipeline = FindPipeline(Into == kNoLayer ? Current.Format : kLayerFormat, true, Blend);
        if (!RHI::IsValid(Pipeline) || Rect.MinX >= Rect.MaxX || Rect.MinY >= Rect.MaxY)
        {
            return;
        }
        Args.PagePerPixel = Current.Args.PagePerPixel;
        Args.Clips = Current.Args.Clips;
        Args.Masks = Current.Args.Masks;
        OpenPass(Current, Into, !Blend.IsSet());
        RHI::CmdSetScissor(Current.List, Rect);
        RHI::CmdSetPipeline(Current.List, Pipeline);
        RHI::CmdDraw(Current.List, RHI::CopyTransient(Args), 3);
        RHI::CmdEndRenderPass(Current.List);
    }

    int32 FUIRenderer::TakeLayer(FFrame& Current, const FVector4& Region, float Scale)
    {
        const FIntVector2 Most(int32(Math::Ceil(float(Current.Target.Size.x) * Scale)), int32(Math::Ceil(float(Current.Target.Size.y) * Scale)));
        const FIntVector2 Origin(Math::Max(int32(Math::Floor(Region.x * Scale)) - 1, 0), Math::Max(int32(Math::Floor(Region.y * Scale)) - 1, 0));
        const FIntVector2 End(Math::Min(int32(Math::Ceil(Region.z * Scale)) + 1, Most.x), Math::Min(int32(Math::Ceil(Region.w * Scale)) + 1, Most.y));
        if (Origin.x >= End.x || Origin.y >= End.y)
        {
            return kNoLayer;
        }
        const FUIntVector2 Size(uint32(End.x - Origin.x), uint32(End.y - Origin.y));
        const FUIntVector2 Rounded((Size.x + kLayerSizeStep - 1) / kLayerSizeStep * kLayerSizeStep, (Size.y + kLayerSizeStep - 1) / kLayerSizeStep * kLayerSizeStep);
        const auto PixelsOf = [](FUIntVector2 Of) { return uint64(Of.x) * Of.y; };

        int32 Index = kNoLayer;
        uint64 Fewest = PixelsOf(Rounded) * kMostLayerWaste + 1;
        int32 Empty = kNoLayer;
        for (int32 Candidate = 0; Candidate < Layers.Num(); ++Candidate)
        {
            const FLayer& Layer = Layers[Candidate];
            if (!Layer.Texture.IsValid())
            {
                Empty = Candidate;
            }
            else if (!Layer.bTaken && Layer.TextureSize.x >= Size.x && Layer.TextureSize.y >= Size.y && PixelsOf(Layer.TextureSize) < Fewest)
            {
                Index = Candidate;
                Fewest = PixelsOf(Layer.TextureSize);
            }
        }
        if (Index == kNoLayer)
        {
            DropUnusedLayers(kOtherSizeFrames);
            if (Empty == kNoLayer && Layers.Num() >= kMostLayers)
            {
                LOG_WARN_ONCE("[UI] More than {} filters and masks at once, the rest is drawn without.", kMostLayers);
                return kNoLayer;
            }
            RHI::FManagedTexture Texture = RHI::Textures::Create({ .Width = Rounded.x, .Height = Rounded.y, .Format = kLayerFormat, .bRenderTarget = true, .DebugName = "UI.Layer" });
            if (!Texture.IsValid())
            {
                return kNoLayer;
            }
            Index = Empty != kNoLayer ? Empty : Layers.Num();
            if (Index == Layers.Num())
            {
                Layers.AddDefaultedGetRef();
            }
            Layers[Index].Texture = Texture;
            Layers[Index].TextureSize = Rounded;
        }
        FLayer& Layer = Layers[Index];
        Layer.Size = Size;
        Layer.Origin = Origin;
        Layer.Scale = Scale;
        Layer.Key = 0;
        Layer.bTaken = true;
        Layer.bCleared = false;
        Layer.LastFrame = Frame;
        return Index;
    }

    void FUIRenderer::FreeLayer(int32 Layer)
    {
        if (Layer != kNoLayer)
        {
            Layers[Layer].bTaken = false;
        }
    }

    void FUIRenderer::FreeLayers(FPass& Pass)
    {
        for (const int32 Layer : Pass.Owned)
        {
            FreeLayer(Layer);
        }
        Pass.Owned.Reset();
    }

    int32 FUIRenderer::FindKept(uint64 Key)
    {
        const int32 Index = Layers.IndexOfByPredicate([&](const FLayer& Layer) { return Layer.Key == Key; });
        return Index >= 0 ? Index : kNoLayer;
    }

    bool FUIRenderer::CanKeep(const FFrame& Current, const FVector4& Region) const
    {
        float Pixels = (Region.z - Region.x) * (Region.w - Region.y);
        for (const FLayer& Layer : Layers)
        {
            Pixels += Layer.Key != 0 ? float(Layer.TextureSize.x) * float(Layer.TextureSize.y) : 0.0f;
        }
        return Pixels < kMostKeptTargets * float(Current.Target.Size.x) * float(Current.Target.Size.y);
    }

    void FUIRenderer::DropUnusedLayers(uint64 IdleFrames)
    {
        for (FLayer& Layer : Layers)
        {
            if (Layer.Texture.IsValid() && !Layer.bTaken && Layer.LastFrame + IdleFrames < Frame)
            {
                RHI::Textures::Release(Layer.Texture);
            }
        }
    }
}
