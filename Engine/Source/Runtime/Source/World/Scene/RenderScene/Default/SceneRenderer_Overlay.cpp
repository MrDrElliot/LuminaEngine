#include "RuntimePCH.h"
#include "SceneRendererInternal.h"

namespace Lumina
{
#if !defined(LE_SHIPPING)
    // Kept out of the lighting shader so the production path carries no debug branch.
    void FDefaultSceneRenderer::SceneDebugViewPass(RHI::FCmdListH CL)
    {
        const uint32 DebugMode = RenderFrame->SceneGlobalData.CullData.DebugMode;
        // Marches the field through every pixel, sky included, so it runs even with no deferred surface on screen.
        const bool bWorldField = DebugMode == (uint32)ERenderSceneDebugFlags::WorldDistanceField;
        if (DebugMode == 0u || (MaterialClassifyLayout.NumSlots == 0u && !bWorldField))
        {
            return;
        }

        static const FShaderH VertexShader = FShaderLibrary::Get("FullscreenQuad.slang");
        static const FShaderH SurfacePixelShader = FShaderLibrary::Get("SceneDebugViewPixel.slang");
        static const FShaderH FieldPixelShader = FShaderLibrary::Get("WorldDistanceFieldDebugPixel.slang");
        const FShaderH PixelShader = bWorldField ? FieldPixelShader : SurfacePixelShader;
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Scene Debug View");

        const FSceneImage& ColorImg = GetNamedImage(ENamedImage::HDR);
        const FUIntVector2 Extent   = bWorldField ? CurrentView->Size : FUIntVector2(MaterialClassifyLayout.ScreenW, MaterialClassifyLayout.ScreenH);

        RHI::FRenderAttachment Color;
        Color.Texture        = ColorImg.Texture;
        Color.LoadOp         = RHI::ELoadOp::Load;   // pixels the deferred lane does not own are discarded
        Color.StoreOp        = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = Extent;

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Extent);
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS          = VertexShader;
        Key.PS          = PixelShader;
        Key.ColorTargets.Add({ ColorImg.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        if (bWorldField)
        {
            const FWorldDistanceFieldGPU FieldArgs = MakeWorldDistanceFieldArgs();
            RHI::CmdDraw(CL, MakeArgs(FieldArgs), 3, 1, 0, 0);
            RHI::CmdEndRenderPass(CL);
            Barriers::RasterToRead(CL);
            return;
        }

        struct FSceneDebugViewPC
        {
            uint32 GBufferAIndex;
            uint32 GBufferBIndex;
            uint32 GBufferCIndex;
            uint32 GBufferDIndex;
            uint32 VisBufferIndex;
            uint32 DepthIndex;
            uint32 DrawListCount;
            uint32 _Pad0;
            RHI::TGPUSpan<uint32> ShadowRasterDebug;
        } PC = {};
        static_assert(sizeof(FSceneDebugViewPC) == 48, "FSceneDebugViewPC must match SceneDebugViewPixel.slang FSceneDebugViewArgs.");
        PC.GBufferAIndex  = (uint32)GetNamedImage(ENamedImage::GBufferA).GetResourceID();
        PC.GBufferBIndex  = (uint32)GetNamedImage(ENamedImage::GBufferB).GetResourceID();
        PC.GBufferCIndex  = (uint32)GetNamedImage(ENamedImage::GBufferC).GetResourceID();
        PC.GBufferDIndex  = (uint32)GetNamedImage(ENamedImage::GBufferD).GetResourceID();
        PC.VisBufferIndex = (uint32)GetNamedImage(ENamedImage::VisBuffer).GetResourceID();
        PC.DepthIndex     = (uint32)GetNamedImage(ENamedImage::DepthAttachment).GetResourceID();
        PC.DrawListCount  = DrawListCapacity;
        PC.ShadowRasterDebug = { VirtualShadowResources.ComputeRasterDebug, VirtualShadowResources.ComputeRasterDebugWords };

        RHI::CmdDraw(CL, MakeArgs(PC), 3, 1, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }
#endif

    namespace
    {
        RHI::FBlendDesc MakeOverlayAlphaBlend()
        {
            RHI::FBlendDesc AlphaBlend;
            AlphaBlend.bBlendEnable   = true;
            AlphaBlend.SrcColorFactor = RHI::EFactor::SrcAlpha;
            AlphaBlend.DstColorFactor = RHI::EFactor::OneMinusSrcAlpha;
            AlphaBlend.SrcAlphaFactor = RHI::EFactor::One;
            AlphaBlend.DstAlphaFactor = RHI::EFactor::OneMinusSrcAlpha;
            return AlphaBlend;
        }
    }

    RHI::ELoadOp FDefaultSceneRenderer::TakeHDRLoadOp(bool bAfterParticles)
    {
        const FFrameData& Frame = *RenderFrame;

        // These write HDR before any overlay pass and decide their own clear.
        const bool bWrittenUpstream = !Frame.Geometry.DrawCommands.IsEmpty() || FrameFlags.bHasEnvironment
            || !Frame.Extracts.TerrainExtracts.IsEmpty() || bSceneColorClearedForCallbacks
            || (bAfterParticles && !Frame.Extracts.ParticleExtracts.IsEmpty());

        // Stamped by tick and view, so a new frame or the next view starts uncleared without a reset.
        const bool bWrittenThisView = HDRWrittenTick == OptionalImageTick && HDRWrittenView == CurrentView;
        HDRWrittenTick = OptionalImageTick;
        HDRWrittenView = CurrentView;

        return (bWrittenUpstream || bWrittenThisView) ? RHI::ELoadOp::Load : RHI::ELoadOp::Clear;
    }

    void FDefaultSceneRenderer::BeginHDROverlayPass(RHI::FCmdListH CL, RHI::ELoadOp HDRLoadOp, bool bWithPicker,
                                                    const RHI::FBlendDesc& HDRBlend, FGraphicsPipelineKey& Key)
    {
        const FSceneImage& HDR = GetNamedImage(ENamedImage::HDR);

        RHI::FRenderAttachment Colors[2];
        uint32 NumColors = 1;
        Colors[0].Texture = HDR.Texture;
        Colors[0].LoadOp  = HDRLoadOp;
        Colors[0].StoreOp = RHI::EStoreOp::Store;

        Key.DepthFormat = EFormat::D32;
        Key.ColorTargets.Emplace(HDR.Desc.Format, HDRBlend);

        // Entity picking is editor-only; a packaged game binds no Picker MRT (SV_Target1 writes discard).
        #if USING(WITH_EDITOR)
        if (bWithPicker)
        {
            const FSceneImage& Picker = GetNamedImage(ENamedImage::Picker);
            Colors[1].Texture = Picker.Texture;
            Colors[1].LoadOp  = RHI::ELoadOp::Load;
            Colors[1].StoreOp = RHI::EStoreOp::Store;
            NumColors = 2;
            Key.ColorTargets.Add({ Picker.Desc.Format, {} });
        }
        #else
        (void)bWithPicker;
        #endif

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments        = TSpan<const RHI::FRenderAttachment>(Colors, NumColors);
        Pass.DepthAttachment.Texture = GetNamedImage(ENamedImage::DepthAttachment).Texture;
        Pass.DepthAttachment.LoadOp  = RHI::ELoadOp::Load;
        Pass.DepthAttachment.StoreOp = RHI::EStoreOp::Store;
        Pass.RenderArea              = HDR.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, HDR.GetExtent());
    }

    void FDefaultSceneRenderer::BillboardPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const auto& BillboardInstances = Frame.Primitives.BillboardInstances;

        // Component billboards come from the retained table, and the frame's own list holds editor icons and immediate draws.
        const RHI::TGPUSpan<FBillboardInstance> Retained = BillboardRecords.Table;
        if ((BillboardInstances.IsEmpty() && Retained.Count == 0u) || !FrameSettings.bDrawBillboards || !ShowsEditorOverlays())
        {
            return;
        }

        LUMINA_PROFILE_SECTION_COLORED("Billboard Pass", tracy::Color::Red);

        static const FShaderH VertexShader = FShaderLibrary::Get("BillboardVert.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("BillboardPixel.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        BeginHDROverlayPass(CL, TakeHDRLoadOp(/*bAfterParticles*/ true), /*bWithPicker*/ true, MakeOverlayAlphaBlend(), Key);
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        if (Retained.Count != 0u)
        {
            RHI::CmdDraw(CL, MakeArgs(Retained), 6, Retained.Count, 0, 0);
        }
        if (!BillboardInstances.IsEmpty())
        {
            const RHI::TGPUSpan<FBillboardInstance> Immediate = RHI::CopyTransientArray(BillboardInstances.GetData(), BillboardInstances.Num(),
                [&](FBillboardInstance& Billboard) { Billboard.Position = Frame.Origin.ToRender(Billboard.Position); });
            RHI::CmdDraw(CL, MakeArgs(Immediate), 6, Immediate.Count, 0, 0);
        }
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::WidgetPickerPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const auto& WidgetInstances = Frame.Primitives.WidgetInstances;

        if (WidgetInstances.IsEmpty())
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Widget Picker");

        static const FShaderH VertexShader = FShaderLibrary::Get("WidgetVert.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("WidgetPickerPixel.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        const FSceneImage& Picker = GetNamedImage(ENamedImage::Picker);

        RHI::FRenderAttachment Color;
        Color.Texture = Picker.Texture;
        Color.LoadOp  = RHI::ELoadOp::Load;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments        = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.DepthAttachment.Texture = GetNamedImage(ENamedImage::DepthAttachment).Texture;
        Pass.DepthAttachment.LoadOp  = RHI::ELoadOp::Load;
        Pass.DepthAttachment.StoreOp = RHI::EStoreOp::Store;
        Pass.RenderArea              = Picker.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Picker.GetExtent());

        // Reversed-Z, so GreaterOrEqual keeps fragments at or in front of scene depth.
        RHI::FDepthStencilDesc DepthDesc;
        DepthDesc.DepthMode = RHI::EDepthFlags::Read;
        DepthDesc.DepthTest = RHI::EOp::GreaterEqual;
        RHI::CmdSetDepthStencil(CL, (DepthDesc));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS          = VertexShader;
        Key.PS          = PixelShader;
        Key.DepthFormat = EFormat::D32;
        Key.ColorTargets.Add({ Picker.Desc.Format, {} });
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        RHI::CmdDraw(CL, MakeArgs(), 6, (uint32)WidgetInstances.Num(), 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::WidgetPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame = *RenderFrame;
        const auto& WidgetInstances = Frame.Primitives.WidgetInstances;

        if (WidgetInstances.IsEmpty() || !CurrentView->Output.IsValid())
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Widgets");

        static const FShaderH VertexShader = FShaderLibrary::Get("WidgetVert.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("WidgetPixel.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        const FSceneImage& Output = CurrentView->Output;
        const FSceneImage& Depth  = GetWidgetDepth(CL, Output.GetExtent());
        if (!Depth.IsValid())
        {
            return;
        }

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Load;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments        = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.DepthAttachment.Texture = Depth.Texture;
        Pass.DepthAttachment.LoadOp  = RHI::ELoadOp::Load;
        Pass.DepthAttachment.StoreOp = RHI::EStoreOp::Store;
        Pass.RenderArea              = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());

        // Reversed-Z, so GreaterOrEqual keeps fragments in front and discards occluded ones.
        RHI::FDepthStencilDesc DepthDesc;
        DepthDesc.DepthMode = RHI::EDepthFlags::Read;
        DepthDesc.DepthTest = RHI::EOp::GreaterEqual;
        RHI::CmdSetDepthStencil(CL, (DepthDesc));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS          = VertexShader;
        Key.PS          = PixelShader;
        Key.DepthFormat = EFormat::D32;
        Key.ColorTargets.Emplace(Output.Desc.Format, MakeOverlayAlphaBlend());
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        RHI::CmdDraw(CL, MakeArgs(), 6, (uint32)WidgetInstances.Num(), 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    // The widgets draw at display resolution, so an upscaled view needs its render-resolution depth resampled to match.
    const FSceneImage& FDefaultSceneRenderer::GetWidgetDepth(RHI::FCmdListH CL, const FUIntVector2& Extent)
    {
        const FSceneImage& SceneDepth = GetNamedImage(ENamedImage::DepthAttachment);
        if (!SceneDepth.IsValid() || SceneDepth.GetExtent() == Extent)
        {
            WidgetDepth.Release();
            return SceneDepth;
        }

        if (!WidgetDepth.IsValid() || WidgetDepth.GetExtent() != Extent)
        {
            WidgetDepth.Release();

            RHI::FTextureDesc Desc;
            Desc.Type      = RHI::ETextureType::Tex2D;
            Desc.Dimension = FUIntVector3(Extent.x, Extent.y, 1);
            Desc.Format    = EFormat::D32;
            Desc.Usage     = RHI::EImageUsageFlags::DepthAttachment | RHI::EImageUsageFlags::TransferDst;
            WidgetDepth    = CreateSceneImage(Desc, /*bSampled*/ false);
            if (!WidgetDepth.IsValid())
            {
                return WidgetDepth;
            }
        }

        // Nearest, since a filtered depth would place occluder edges between two surfaces.
        Barriers::SceneToTransfer(CL);
        RHI::CmdBlitTexture(CL, SceneDepth.Texture, RHI::FTextureSlice{}, WidgetDepth.Texture, RHI::FTextureSlice{}, RHI::EFilter::Nearest);
        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite,
            RHI::EStageFlags::FragmentTests, RHI::EAccessFlags::DepthStencilRead | RHI::EAccessFlags::DepthStencilWrite);
        return WidgetDepth;
    }

    void FDefaultSceneRenderer::SpritePass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame     = *RenderFrame;
        const auto&       Batches   = Frame.Primitives.SpriteBatches;

        if (Batches.IsEmpty() || SpriteRecords.Table.Count == 0u || SpriteOrder.Table.Count == 0u)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Sprites");

        static const FShaderH VertexShader = FShaderLibrary::Get("SpriteVert.slang");
        static const FShaderH PixelShader  = FShaderLibrary::Get("SpritePixel.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        // Blend only the color target; the Picker (uint id) must not blend.
        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        BeginHDROverlayPass(CL, TakeHDRLoadOp(/*bAfterParticles*/ true), /*bWithPicker*/ true, MakeOverlayAlphaBlend(), Key);
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        // Blended sprites must not occlude the ones sorted behind them, so depth is read but never written.
        RHI::FDepthStencilDesc DepthTested;
        DepthTested.DepthMode = RHI::EDepthFlags::Read;
        DepthTested.DepthTest = RHI::EOp::GreaterEqual;

        const RHI::TGPUSpan<uint32> OrderSpan = SpriteOrder.Table;

        struct FSpritePushConstants
        {
            RHI::TGPUSpan<FGPUSprite> Instances;
            RHI::TGPUSpan<uint32>     Order;
            uint32 TextureIndex;
            uint32 Pad0;
        };
        static_assert(sizeof(FSpritePushConstants) == 40, "FSpritePushConstants must match SpriteCommon.slang.");

        bool bDepthStateSet  = false;
        bool bLastDepthTest  = false;
        bool bCullStateSet   = false;
        bool bLastDoubleSided = false;

        for (const FFrameData::FSpriteBatch& Batch : Batches)
        {
            if (!bDepthStateSet || bLastDepthTest != Batch.bDepthTest)
            {
                RHI::CmdSetDepthStencil(CL, (Batch.bDepthTest ? DepthTested : RHI::FDepthStencilDesc{}));
                bLastDepthTest = Batch.bDepthTest;
                bDepthStateSet = true;
            }

            if (!bCullStateSet || bLastDoubleSided != Batch.bDoubleSided)
            {
                RHI::CmdSetCullMode(CL, Batch.bDoubleSided ? RHI::ECullMode::None : RHI::ECullMode::Back);
                bLastDoubleSided = Batch.bDoubleSided;
                bCullStateSet    = true;
            }

            FSpritePushConstants PC = {};
            PC.Instances = SpriteRecords.Table;
            PC.Order     = OrderSpan;
            PC.TextureIndex  = Batch.TextureIndex;

            // An order that found no room this frame draws nothing rather than a stale one.
            if (Batch.FirstInstance + Batch.Count <= OrderSpan.Count)
            {
                RHI::CmdDraw(CL, MakeArgs(PC), 6, Batch.Count, 0, Batch.FirstInstance);
            }
        }

        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::TextPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame   = *RenderFrame;
        const auto&       Batches = Frame.Primitives.TextBatches;

        if (Batches.IsEmpty() || TextGlyphTable.Table.Count == 0u)
        {
            return;
        }

        LUMINA_PROFILE_SECTION_COLORED("Text Pass", tracy::Color::Yellow);

        static const FShaderH VertexShader = FShaderLibrary::Get("TextVert.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("TextPixel.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        // Blend only the color target; the Picker (uint id) must not blend.
        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        BeginHDROverlayPass(CL, TakeHDRLoadOp(/*bAfterParticles*/ true), /*bWithPicker*/ true, MakeOverlayAlphaBlend(), Key);
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        RHI::FDepthStencilDesc DepthTested;
        DepthTested.DepthMode = RHI::EDepthFlags::Read | RHI::EDepthFlags::Write;
        DepthTested.DepthTest = RHI::EOp::GreaterEqual;

        // All glyphs across every batch share the retained table, and batches index it via FirstInstance.
        const RHI::TGPUSpan<FGPUGlyph> GlyphsRange = TextGlyphTable.Table;

        struct FTextPushConstants
        {
            RHI::TGPUSpan<FGPUGlyph> Glyphs;
            uint32 AtlasIndex;
            uint32 AtlasWidth;
            uint32 AtlasHeight;
            float  DistanceRange;
            uint32 ScreenWidth;   // 0 for world text (only the debug screen-space pass uses these)
            uint32 ScreenHeight;
        };
        static_assert(sizeof(FTextPushConstants) == 40, "FTextPushConstants must match TextCommon.slang.");

        auto DrawBatch = [&](const FFrameData::FTextBatch& Batch)
        {
            FTextPushConstants PC = {};
            PC.Glyphs        = GlyphsRange;
            PC.AtlasIndex    = Batch.AtlasIndex;
            PC.AtlasWidth    = Batch.AtlasWidth;
            PC.AtlasHeight   = Batch.AtlasHeight;
            PC.DistanceRange = Batch.DistanceRange;

            RHI::CmdDraw(CL, MakeArgs(PC), 6, Batch.Count, 0, Batch.FirstInstance);
        };

        // Depth-tested text first (sorts against the scene), then always-on-top text last so it stays on top.
        RHI::CmdSetDepthStencil(CL, (DepthTested));
        for (const FFrameData::FTextBatch& Batch : Batches)
        {
            if (Batch.bDepthTest)
            {
                DrawBatch(Batch);
            }
        }

        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        for (const FFrameData::FTextBatch& Batch : Batches)
        {
            if (!Batch.bDepthTest)
            {
                DrawBatch(Batch);
            }
        }

        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    void FDefaultSceneRenderer::DebugTextPass(RHI::FCmdListH CL)
    {
        const FFrameData& Frame  = *RenderFrame;
        const auto&       Glyphs = Frame.Primitives.DebugTextGlyphs;
        const auto&       Batch  = Frame.Primitives.DebugTextBatch;

        if (Glyphs.IsEmpty() || Batch.Count == 0 || !CurrentView->Output.IsValid())
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Debug Text");

        static const FShaderH VertexShader = FShaderLibrary::Get("DebugTextVert.slang");
        static const FShaderH PixelShader = FShaderLibrary::Get("DebugTextPixel.slang");
        if (!VertexShader || !PixelShader)
        {
            return;
        }

        const FSceneImage& Output = CurrentView->Output;

        RHI::FRenderAttachment Color;
        Color.Texture = Output.Texture;
        Color.LoadOp  = RHI::ELoadOp::Load;
        Color.StoreOp = RHI::EStoreOp::Store;

        RHI::FRenderPassDesc Pass;
        Pass.ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1);
        Pass.RenderArea       = Output.GetExtent();

        RHI::CmdBeginRenderPass(CL, Pass);
        SetViewportScissor(CL, Output.GetExtent());
        RHI::CmdSetDepthStencil(CL, (RHI::FDepthStencilDesc{}));
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);

        FGraphicsPipelineKey Key;
        Key.VS = VertexShader;
        Key.PS = PixelShader;
        Key.ColorTargets.Emplace(Output.Desc.Format, MakeOverlayAlphaBlend());
        RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));

        struct FTextPushConstants
        {
            RHI::TGPUSpan<FGPUGlyph> Glyphs;
            uint32 AtlasIndex;
            uint32 AtlasWidth;
            uint32 AtlasHeight;
            float  DistanceRange;
            uint32 ScreenWidth;
            uint32 ScreenHeight;
        };
        static_assert(sizeof(FTextPushConstants) == 40, "FTextPushConstants must match TextCommon.slang.");

        const uint32   ScreenW   = Output.GetSizeX();
        const uint32   ScreenH   = Output.GetSizeY();

        FTextPushConstants PC = {};
        PC.Glyphs        = RHI::CopyTransientArray(Glyphs.GetData(), Glyphs.Num());
        PC.AtlasIndex    = Batch.AtlasIndex;
        PC.AtlasWidth    = Batch.AtlasWidth;
        PC.AtlasHeight   = Batch.AtlasHeight;
        PC.DistanceRange = Batch.DistanceRange;
        PC.ScreenWidth   = ScreenW;
        PC.ScreenHeight  = ScreenH;

        RHI::CmdDraw(CL, MakeArgs(PC), 6, Batch.Count, 0, 0);
        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }

    namespace
    {
        // Matches FSimpleElementPass in SimpleElementVertex.slang.
        struct FSimpleElementPassData
        {
            RHI::TGPUSpan<FSimpleElementVertex> Vertices;
        };

        // Matches FDebugShapePass in DebugShapes.slang.
        struct FDebugShapePassArgs
        {
            RHI::TGPUSpan<FDebugShapeInstance> Shapes;
            FVector2 ViewportSize = FVector2(1.0f);
            uint32   Shape = 0;
            uint32   Pad = 0;
        };
        static_assert(sizeof(FDebugShapePassArgs) == 32, "FDebugShapePassArgs must match FDebugShapePass in DebugShapes.slang.");

        // Segments each wire shape draws, matching WireSegmentCount in DebugShapes.slang.
        constexpr uint32 kWireSegments[(uint32)EDebugWireShape::Count] = { 1, 12, 96, 32, 68, 36, 132, 9, 3 };

        // Vertices each solid shape draws, matching SolidVertexCount in DebugShapes.slang.
        constexpr uint32 kSolidVertices[(uint32)EDebugSolidShape::Count] = { 36, 1728, 288, 144, 1872, 96, 144 };
    }

    void FDefaultSceneRenderer::DebugDrawPass(RHI::FCmdListH CL)
    {
        DrawDebugFrame(CL, RenderFrame->Primitives.DebugDraw);
        if (ShowsEditorOverlays())
        {
            DrawDebugFrame(CL, RenderFrame->Primitives.EditorDebugDraw);
        }
    }

    void FDefaultSceneRenderer::DrawDebugFrame(RHI::FCmdListH CL, const FDebugDrawRenderer::FFrame& Debug)
    {
        using FDebug = FDebugDrawRenderer;
        if (!Debug.HasGeometry())
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Debug Draw");
        LUMINA_PROFILE_SECTION_COLORED("Debug Draw", tracy::Color::Red2);

        static const FShaderH ElementVS  = FShaderLibrary::Get("SimpleElementVertex.slang");
        static const FShaderH ElementPS  = FShaderLibrary::Get("SimpleElementPixel.slang");
        static const FShaderH ShapeLineVS  = FShaderLibrary::Get("DebugShapeLineVert.slang");
        static const FShaderH ShapeQuadVS  = FShaderLibrary::Get("DebugShapeQuadVert.slang");
        static const FShaderH ShapeSolidVS = FShaderLibrary::Get("DebugShapeSolidVert.slang");
        static const FShaderH ShapePS      = FShaderLibrary::Get("DebugShapePixel.slang");
        if (!ElementVS || !ElementPS || !ShapeLineVS || !ShapeQuadVS || !ShapeSolidVS || !ShapePS)
        {
            return;
        }

        // Whatever overflowed the mapped buffers goes up in one copy.
        const RHI::GPUPtr SpillBase = Debug.Spill.IsEmpty() ? 0 : RHI::CopyTransientArray(Debug.Spill.GetData(), (uint64)Debug.Spill.Num()).Address;

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::PixelShader | RHI::EStageFlags::Compute, RHI::EAccessFlags::ShaderWrite,
            RHI::EStageFlags::FragmentTests,
            RHI::EAccessFlags::DepthStencilRead | RHI::EAccessFlags::DepthStencilWrite);

        FGraphicsPipelineKey BlendedKey;
        BeginHDROverlayPass(CL, TakeHDRLoadOp(/*bAfterParticles*/ false), /*bWithPicker*/ false, MakeOverlayAlphaBlend(), BlendedKey);
        RHI::CmdSetCullMode(CL, RHI::ECullMode::None);
        RHI::CmdSetLineWidth(CL, 1.0f);

        FGraphicsPipelineKey OpaqueKey = BlendedKey;
        OpaqueKey.ColorTargets[0].Blend = RHI::FBlendDesc{};

        const FSceneImage& HDR = GetNamedImage(ENamedImage::HDR);
        const FVector2 ViewportSize((float)HDR.GetSizeX(), (float)HDR.GetSizeY());

        RHI::FDepthStencilDesc DepthWrite;
        DepthWrite.DepthMode = RHI::EDepthFlags::Read | RHI::EDepthFlags::Write;
        DepthWrite.DepthTest = RHI::EOp::Greater;

        RHI::FDepthStencilDesc DepthRead;
        DepthRead.DepthMode = RHI::EDepthFlags::Read;
        DepthRead.DepthTest = RHI::EOp::Greater;

        const RHI::FDepthStencilDesc DepthNone{};

        enum class EKind : uint8 { Lines, Triangles, WireThin, WireThick, Solid };

        auto BindState = [&](FShaderH VS, FShaderH PS, RHI::ETopology Topology, bool bOpaque, const RHI::FDepthStencilDesc& Depth)
        {
            FGraphicsPipelineKey Key = bOpaque ? OpaqueKey : BlendedKey;
            Key.VS       = VS;
            Key.PS       = PS;
            Key.Topology = Topology;
            RHI::CmdSetPipeline(CL, GetOrCreatePipeline(Key));
            RHI::CmdSetDepthStencil(CL, Depth);
        };

        // Draws both runs of one stream, the mapped buffer and the overflow, with the state already bound.
        auto DrawStream = [&](uint32 Stream, EKind Kind, uint32 ShapeIndex)
        {
            const FDebug::FStreamRange& Range = Debug.Streams[Stream];
            const RHI::GPUPtr Runs[2]   = { Range.Elements, Range.SpillCount > 0 ? SpillBase + Range.SpillOffset : 0 };
            const uint32      Counts[2] = { Range.Count, Range.SpillCount };

            for (uint32 Run = 0; Run < 2; ++Run)
            {
                if (Runs[Run] == 0 || Counts[Run] == 0)
                {
                    continue;
                }

                if (Kind == EKind::Lines || Kind == EKind::Triangles)
                {
                    const uint32 VerticesPerElement = Kind == EKind::Lines ? 2u : 3u;
                    const uint32 VertexCount = Counts[Run] * VerticesPerElement;
                    FSimpleElementPassData Args;
                    Args.Vertices = RHI::TGPUSpan<FSimpleElementVertex>::FromAddress(Runs[Run], VertexCount);
                    RHI::CmdDraw(CL, MakeArgs(Args), VertexCount, 1, 0, 0);
                    continue;
                }

                FDebugShapePassArgs Args;
                Args.Shapes       = RHI::TGPUSpan<FDebugShapeInstance>::FromAddress(Runs[Run], Counts[Run]);
                Args.Shape        = ShapeIndex;
                Args.ViewportSize = ViewportSize;

                const uint32 VertexCount = Kind == EKind::Solid   ? kSolidVertices[ShapeIndex]
                                         : Kind == EKind::WireThin ? kWireSegments[ShapeIndex] * 2u
                                         :                           kWireSegments[ShapeIndex] * 6u;
                RHI::CmdDraw(CL, MakeArgs(Args), VertexCount, Counts[Run], 0, 0);
            }
        };

        auto HasStream = [&](uint32 Stream)
        {
            return Debug.Streams[Stream].Count > 0 || Debug.Streams[Stream].SpillCount > 0;
        };

        auto DrawSolids = [&](EDebugFillMode Mode, const RHI::FDepthStencilDesc& Depth)
        {
            const bool bOpaque = Mode == EDebugFillMode::Opaque;
            if (HasStream(FDebug::TriangleStream(Mode)))
            {
                BindState(ElementVS, ElementPS, RHI::ETopology::TriangleList, bOpaque, Depth);
                DrawStream(FDebug::TriangleStream(Mode), EKind::Triangles, 0);
            }

            bool bBound = false;
            for (uint32 Shape = 0; Shape < (uint32)EDebugSolidShape::Count; ++Shape)
            {
                const uint32 Stream = FDebug::SolidStream((EDebugSolidShape)Shape, Mode);
                if (!HasStream(Stream))
                {
                    continue;
                }
                if (!bBound)
                {
                    BindState(ShapeSolidVS, ShapePS, RHI::ETopology::TriangleList, bOpaque, Depth);
                    bBound = true;
                }
                DrawStream(Stream, EKind::Solid, Shape);
            }
        };

        auto DrawWires = [&](FDebug::EDepth DepthMode, const RHI::FDepthStencilDesc& Depth)
        {
            if (HasStream(FDebug::LineStream(DepthMode)))
            {
                BindState(ElementVS, ElementPS, RHI::ETopology::LineList, false, Depth);
                DrawStream(FDebug::LineStream(DepthMode), EKind::Lines, 0);
            }

            for (uint32 Thick = 0; Thick < 2; ++Thick)
            {
                bool bBound = false;
                for (uint32 Shape = 0; Shape < (uint32)EDebugWireShape::Count; ++Shape)
                {
                    const uint32 Stream = FDebug::WireStream((EDebugWireShape)Shape, DepthMode, Thick != 0);
                    if (!HasStream(Stream))
                    {
                        continue;
                    }
                    if (!bBound)
                    {
                        BindState(Thick != 0 ? ShapeQuadVS : ShapeLineVS, ShapePS,
                                  Thick != 0 ? RHI::ETopology::TriangleList : RHI::ETopology::LineList, false, Depth);
                        bBound = true;
                    }
                    DrawStream(Stream, Thick != 0 ? EKind::WireThick : EKind::WireThin, Shape);
                }
            }
        };

        DrawSolids(EDebugFillMode::Opaque, DepthWrite);
        DrawWires(FDebug::DepthTested, DepthWrite);
        DrawSolids(EDebugFillMode::Translucent, DepthRead);

        DrawSolids(EDebugFillMode::XRay, DepthNone);
        DrawWires(FDebug::XRay, DepthNone);

        RHI::CmdEndRenderPass(CL);
        Barriers::RasterToRead(CL);
    }
}
