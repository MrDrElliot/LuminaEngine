#include "RuntimePCH.h"
#include "SceneRendererInternal.h"
#include "World/Entity/Components/TerrainAreaComponent.h"
#include "World/Entity/Components/TerrainErosionComponent.h"
#include "World/Entity/Components/TerrainLandformComponent.h"
#include "World/Entity/Components/TerrainPaintRuleComponent.h"
#include "World/Entity/Components/TerrainSplineComponent.h"
#include "World/Entity/Components/VisibilityComponent.h"
#include "World/Subsystems/TerrainSculptSystem.h"

namespace Lumina
{
    void FDefaultSceneRenderer::SchedulePrimitiveExtracts(ECS::FRegistry& Registry, FFrameData& Frame)
    {
        LUMINA_PROFILE_SCOPE();
        auto Transforms   = Registry.GetStorage<SGlobalTransformComponent>();
        auto WidgetView   = Registry.View<ECS::Write<SWidgetComponent>, ECS::Without<SInheritedDisabledTag>, ECS::Without<SInheritedHiddenTag>>();


        #if USING(WITH_EDITOR)
        auto SelectedView = Registry.View<FSelectedInEditorComponent>();
        #endif

        Jobs::Spawn(Jobs::EJobPriority::Normal, ExtractLatch, [=, this, &Frame]() -> Jobs::TTask<void>
        {
            co_await Jobs::Fork([this, &Frame, WidgetView, Transforms]                  { ExtractWidgets(Frame, WidgetView, Transforms); });
            co_await Jobs::Fork([this, &Frame]                                          { ExtractText(Frame); });
            co_await Jobs::Fork([this, &Frame]                                          { ExtractSprites(Frame); });
            #if USING(WITH_EDITOR)
            co_await Jobs::Fork([this, &Frame, SelectedView]                            { ExtractSelection(Frame, SelectedView); });
            #endif
            co_await Jobs::Fork([this, &Frame]                                          { ExtractDecals(Frame); });
            co_await Jobs::Call([this, &Frame]                                          { ExtractWater(Frame); });
            co_await Jobs::Join();
        });
    }

    void FDefaultSceneRenderer::ExtractWidgets(FFrameData& Frame, const auto& WidgetView, const auto& Transforms)
    {
        LUMINA_PROFILE_SECTION("Process Widget Primitives");

        const FSceneGlobalData& SceneGlobalData = Frame.SceneGlobalData;
        auto& WidgetInstances = Frame.Primitives.WidgetInstances;

        const FFrustum& WidgetFrustum = Frame.CameraFrustum;
        const bool      bCullWidgets   = SceneGlobalData.CullData.bFrustumCull != 0u;

        WidgetView.ForEach([&](ECS::FEntity Entity, ECS::TMut<SWidgetComponent> WidgetComponentMut)
        {
            SWidgetComponent& WidgetComponent = WidgetComponentMut.BypassChangeDetection();
            FWidgetRuntime& Runtime = WidgetComponent.Runtime;

            const FMatrix4 WorldMatrix = Transforms.Read(Entity).GetMatrix();
            const FVector3 Center = FVector3(WorldMatrix[3]);
            const float ScaleXY = Math::Max(Math::Length(FVector3(WorldMatrix[0])), Math::Length(FVector3(WorldMatrix[1])));
            const float Radius  = 0.5f * Math::Length(WidgetComponent.WorldSize) * Math::Max(1.0f, ScaleXY);

            Runtime.bVisible = Frame.ViewLayers.Draws(WidgetComponent.RenderLayers)
                            && (!bCullWidgets || WidgetFrustum.IntersectsSphere(Center, Radius));

            if (!Runtime.bVisible || Runtime.ResourceID < 0)
            {
                return;
            }

            FWidgetInstance& Inst = WidgetInstances.EmplaceGetRef();
            Inst.Transform    = WorldMatrix;
            Inst.WorldSize    = WidgetComponent.WorldSize;
            Inst.TextureIndex = (uint32)Runtime.ResourceID;
            Inst.Flags        = (WidgetComponent.bBillboard ? WIDGET_FLAG_BILLBOARD : 0u) | (WidgetComponent.bReceivesFog ? WIDGET_FLAG_FOG : 0u);
            Inst.ColorPack    = PackColor(WidgetComponent.Tint);
            Inst.EntityID     = Entity.Value;
            Inst.Pad0         = 0u;
            Inst.Pad1         = 0u;
        });
    }

    void FDefaultSceneRenderer::ExtractText(FFrameData& Frame)
    {
        LUMINA_PROFILE_SECTION("Process Text Primitives");

        FSceneRecordContext Context;
        TextSet.Sync(Context);

        // Fall back to the engine default font when none is set, or its atlas failed to bake.
        CFont* const DefaultFont = Fonts::GetDefaultFont();
        const auto ResolveFont = [DefaultFont](CFont* Font) -> CFont*
        {
            Font = (Font != nullptr && Font->HasAtlas()) ? Font : DefaultFont;
            return (Font != nullptr && Font->HasAtlas() && Font->GetAtlasResourceID() >= 0) ? Font : nullptr;
        };

        // A font rebakes with no tick on the text, so what each record's font is now goes into the key.
        const TSpan<const FTextSource::FRecord> Records  = TextSet.GetRecords();
        const TSpan<const ECS::FEntity>         Entities = TextSet.GetEntities();
        uint64 Key = HashExtractValue(Frame.Origin.Value, HashExtractValue(Frame.ViewLayers.CullMask, TextSet.GetRevision()));
        for (const FTextSource::FRecord& Record : Records)
        {
            CFont* Font = ResolveFont(Record.Font);
            Key = HashExtractValue(Font, Key);
            if (Font != nullptr)
            {
                Key = HashExtractValue(Font->GetAtlasResourceID(), HashExtractValue(Font->GetShapeVersion(), Key));
            }
        }

        if (Key != TextKey || TextGlyphTable.bLost.exchange(false, std::memory_order_acq_rel))
        {
            TextKey = Key;
            TextGlyphs.Reset();
            TextBatchesRetained.Reset();

            ECS::FRegistry& Registry = *TextSet.GetRegistry();
            for (int32 Index = 0; Index < Entities.Num(); ++Index)
            {
                const ECS::FEntity               Entity        = Entities[Index];
                const STextComponent*            TextComponent = Registry.GetStorage<STextComponent>().TryGetUntracked(Entity);
                const SGlobalTransformComponent* Transform     = Registry.GetStorage<SGlobalTransformComponent>().TryGetUntracked(Entity);
                CFont*                           Font          = ResolveFont(Records[Index].Font);
                if (TextComponent == nullptr || Transform == nullptr || Font == nullptr || !Frame.ViewLayers.Draws(TextComponent->RenderLayers))
                {
                    continue;
                }

                const float HAlign = (TextComponent->HorizontalAlign == ETextHorizontalAlign::Left)   ? 0.0f
                                   : (TextComponent->HorizontalAlign == ETextHorizontalAlign::Center) ? 0.5f : 1.0f;
                // Top places the text above the origin, Bottom below (block bottom/top anchored at origin).
                const float VAlign = (TextComponent->VerticalAlign == ETextVerticalAlign::Top)        ? 1.0f
                                   : (TextComponent->VerticalAlign == ETextVerticalAlign::Middle)     ? 0.5f : 0.0f;

                FTextRenderCache& Cache    = TextCache.FindOrAdd(Entity);
                Cache.SeenSerial           = ExtractSerial;
                const uint64      TextHash = Hash::GetHash64(TextComponent->Text);

                const bool bCacheValid =
                       Cache.bValid
                    && Cache.Font        == Font
                    && Cache.FontVersion == Font->GetShapeVersion()
                    && Cache.TextHash    == TextHash
                    && Cache.TextLength  == (uint32)TextComponent->Text.Len()
                    && Cache.HAlign      == TextComponent->HorizontalAlign
                    && Cache.VAlign      == TextComponent->VerticalAlign
                    && Cache.LineSpacing == TextComponent->LineSpacing;

                if (!bCacheValid)
                {
                    Cache.bValid = false;
                    if (!Font->ShapeText(TextComponent->Text, HAlign, VAlign, TextComponent->LineSpacing, Cache.Glyphs))
                    {
                        continue;
                    }

                    Cache.TextHash    = TextHash;
                    Cache.TextLength  = (uint32)TextComponent->Text.Len();
                    Cache.Font        = Font;
                    Cache.FontVersion = Font->GetShapeVersion();
                    Cache.HAlign      = TextComponent->HorizontalAlign;
                    Cache.VAlign      = TextComponent->VerticalAlign;
                    Cache.LineSpacing = TextComponent->LineSpacing;
                    Cache.bValid      = true;
                }

                const TVector<FShapedGlyph>& Shaped = Cache.Glyphs;
                if (Shaped.IsEmpty())
                {
                    continue;
                }

                // A billboard keeps only the em size here, and the vertex shader supplies the camera's axes.
                const FMatrix4 WorldMatrix = Transform->GetMatrix();
                const FVector3 RightDir    = TextComponent->bBillboard ? FVector3(1.0f, 0.0f, 0.0f) : Math::Normalize(FVector3(WorldMatrix[0]));
                const FVector3 UpDir       = TextComponent->bBillboard ? FVector3(0.0f, 1.0f, 0.0f) : Math::Normalize(FVector3(WorldMatrix[1]));
                const uint32   Color       = PackColor(TextComponent->Color);
                const uint32   First       = (uint32)TextGlyphs.Num();

                for (const FShapedGlyph& S : Shaped)
                {
                    FGPUGlyph& G = TextGlyphs.EmplaceGetRef();
                    G.Origin    = FVector3(WorldMatrix[3]);
                    G.Intensity = TextComponent->Intensity;
                    G.Right     = RightDir * TextComponent->WorldSize;
                    G.Pad1      = 0.0f;
                    G.Up        = UpDir * TextComponent->WorldSize;
                    G.Pad2      = 0.0f;
                    G.UVRect    = S.UV;
                    G.PlaneMin  = S.Min;
                    G.PlaneMax  = S.Max;
                    G.ColorPack = Color;
                    G.EntityID  = Entity.Value;
                    G.Flags     = TextComponent->bBillboard ? GLYPH_FLAG_BILLBOARD : 0u;
                    G.Pad5      = 0u;
                }

                const uint32 GlyphCount = (uint32)TextGlyphs.Num() - First;
                const int32  AtlasID    = Font->GetAtlasResourceID();

                // Extending the open batch never reorders anything, and same-font neighbors are common.
                if (!TextBatchesRetained.IsEmpty())
                {
                    FFrameData::FTextBatch& Last = TextBatchesRetained.Last();
                    if (Last.AtlasIndex == (uint32)AtlasID && Last.bDepthTest == TextComponent->bDepthTest)
                    {
                        Last.Count += GlyphCount;
                        continue;
                    }
                }

                FFrameData::FTextBatch& Batch = TextBatchesRetained.EmplaceGetRef();
                Batch.AtlasIndex    = (uint32)AtlasID;
                Batch.AtlasWidth    = Font->GetAtlasWidth();
                Batch.AtlasHeight   = Font->GetAtlasHeight();
                Batch.DistanceRange = Font->GetDistanceRange();
                Batch.FirstInstance = First;
                Batch.Count         = GlyphCount;
                Batch.bDepthTest    = TextComponent->bDepthTest;
            }

            SweepUnseenExtractCache(TextCache, ExtractSerial, 0u);

            TextGlyphTable.Upload.Reset();
            TextGlyphTable.Upload.Count = (uint32)TextGlyphs.Num();
            for (int32 Index = 0; Index < TextGlyphs.Num(); ++Index)
            {
                FGPUGlyph Glyph = TextGlyphs[Index];
                Glyph.Origin = Frame.Origin.ToRender(Glyph.Origin);
                TextGlyphTable.Upload.Indices.Add((uint32)Index);
                TextGlyphTable.Upload.Records.Add(Glyph);
            }
        }

        Frame.Primitives.TextBatches = TextBatchesRetained;
    }

    void FDefaultSceneRenderer::ExtractSprites(FFrameData& Frame)
    {
        LUMINA_PROFILE_SECTION("Process Sprite Primitives");

        FSceneRecordContext Context;
        SpriteRecords.Set.Sync(Context);

        // A texture streams or reloads with no tick on the sprite, and runs of one texture are checked once.
        {
            const TSpan<const FSpriteSource::FRecord> Records  = SpriteRecords.Set.GetRecords();
            const TSpan<const ECS::FEntity>           Entities = SpriteRecords.Set.GetEntities();
            const CTexture* LastTexture = nullptr;
            int32           LastID      = -1;
            for (int32 Index = 0; Index < Records.Num(); ++Index)
            {
                if (Records[Index].Texture != LastTexture)
                {
                    LastTexture = Records[Index].Texture;
                    LastID      = LastTexture->GetResourceID();
                }
                if (LastID != (int32)Records[Index].TextureIndex)
                {
                    SpriteRecords.Set.Touch(Entities[Index]);
                }
            }
        }
        SyncRecords(SpriteRecords, Context, Frame);

        const TSpan<const FSpriteSource::FRecord> Records = SpriteRecords.Set.GetRecords();
        const bool     bCullSprites = Frame.SceneGlobalData.CullData.bFrustumCull != 0u;
        const FVector3 SpriteCamPos = Frame.ViewVolume.GetViewPosition();

        // The order depends on the camera, so a still view over unchanged sprites keeps the one it has.
        uint64 OrderKey = HashExtractValue(Frame.ViewVolume.GetViewProjectionMatrix(), SpriteRecords.Set.GetRevision());
        OrderKey = HashExtractValue(SpriteCamPos, HashExtractValue(Frame.ViewLayers.CullMask, HashExtractValue(bCullSprites, OrderKey)));
        if (OrderKey != SpriteOrderKey || SpriteOrder.bLost.exchange(false, std::memory_order_acq_rel))
        {
            SpriteOrderKey = OrderKey;

            const FFrustum& SpriteFrustum = Frame.CameraFrustum;
            SpriteSortScratch.Reset();
            for (int32 Index = 0; Index < Records.Num(); ++Index)
            {
                const FSpriteSource::FRecord& Record = Records[Index];
                if (!Frame.ViewLayers.Draws(SRenderLayerMask(Record.LayerBits)) || (bCullSprites && !SpriteFrustum.IntersectsSphere(Record.Gpu.Origin, Record.Radius)))
                {
                    continue;
                }
                // A squared distance is never negative, so its bits order the way its value does.
                const float  DepthSq = Math::LengthSquared(Record.Gpu.Origin - SpriteCamPos);
                uint32       DepthBits;
                Memory::Memcpy(&DepthBits, &DepthSq, sizeof(DepthBits));
                const uint64 Order   = (uint64)((uint32)Record.SortOrder ^ 0x80000000u);
                const uint32 FarFirst = ~DepthBits;
                SpriteSortScratch.Add(FSpriteSortEntry{ (Order << 32) | FarFirst, (uint32)Index, 0u });
            }

            SpriteSortSwap.SetNum(SpriteSortScratch.Num());
            Algo::RadixSort(SpriteSortScratch.GetData(), SpriteSortSwap.GetData(), (uint64)SpriteSortScratch.Num(), [](const FSpriteSortEntry& Entry) { return Entry.Key; });

            SpriteOrder.Upload.Reset();
            SpriteOrder.Upload.Count = (uint32)SpriteSortScratch.Num();
            SpriteBatchesRetained.Reset();
            for (int32 Slot = 0; Slot < SpriteSortScratch.Num(); ++Slot)
            {
                const uint32                  Index        = SpriteSortScratch[Slot].Index;
                const FSpriteSource::FRecord& Record       = Records[Index];
                const bool                    bDepthTest   = (Record.StateBits & FSpriteSource::kDepthTest) != 0u;
                const bool                    bDoubleSided = (Record.StateBits & FSpriteSource::kDoubleSided) != 0u;
                SpriteOrder.Upload.Indices.Add((uint32)Slot);
                SpriteOrder.Upload.Records.Add(Index);

                if (!SpriteBatchesRetained.IsEmpty())
                {
                    FFrameData::FSpriteBatch& Last = SpriteBatchesRetained.Last();
                    if (Last.TextureIndex == Record.TextureIndex && Last.bDepthTest == bDepthTest && Last.bDoubleSided == bDoubleSided)
                    {
                        ++Last.Count;
                        continue;
                    }
                }

                FFrameData::FSpriteBatch& Batch = SpriteBatchesRetained.EmplaceGetRef();
                Batch.TextureIndex  = Record.TextureIndex;
                Batch.FirstInstance = (uint32)Slot;
                Batch.Count         = 1;
                Batch.bDepthTest    = bDepthTest;
                Batch.bDoubleSided  = bDoubleSided;
            }
        }

        Frame.Primitives.SpriteBatches = SpriteBatchesRetained;
    }

    // In the draw tasks, since the editor icons reuse what the light pass read instead of walking the lights again.
    void FDefaultSceneRenderer::ScheduleBillboardExtract(ECS::FRegistry& Registry, FFrameData& Frame)
    {
        LUMINA_PROFILE_SCOPE();
        auto Transforms    = Registry.GetStorage<SGlobalTransformComponent>();

        #if USING(WITH_EDITOR)
        if (bRecordLightIcons)
        {
            auto CameraView        = Registry.View<ECS::Read<SCameraComponent>, ECS::Without<SInheritedDisabledTag>, ECS::Without<FEditorComponent>>();
            auto CharacterView     = Registry.View<ECS::Read<SCharacterControllerComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto SkyLightView      = Registry.View<ECS::Read<SSkyLightComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto ParticleView      = Registry.View<ECS::Read<SParticleSystemComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto AudioSourceView   = Registry.View<ECS::Read<SAudioSourceComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto AudioListenerView = Registry.View<ECS::Read<SAudioListenerComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto TerrainView       = Registry.View<ECS::Read<STerrainComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto LandformView      = Registry.View<ECS::Read<STerrainLandformComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto AreaView          = Registry.View<ECS::Read<STerrainAreaComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto TerrainSplineView = Registry.View<ECS::Read<STerrainSplineComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto ErosionView       = Registry.View<ECS::Read<STerrainErosionComponent>, ECS::Without<SInheritedDisabledTag>>();
            auto PaintRuleView     = Registry.View<ECS::Read<STerrainPaintRuleComponent>, ECS::Without<SInheritedDisabledTag>>();

            Jobs::Spawn(Jobs::EJobPriority::Normal, ExtractLatch,
                [this, &Frame, Transforms, CameraView, CharacterView, SkyLightView, ParticleView, AudioSourceView, AudioListenerView,
                 TerrainView, LandformView, AreaView, TerrainSplineView, ErosionView, PaintRuleView]() -> Jobs::TTask<void>
            {
                ExtractBillboards(Frame);

                co_await LightsReady;
                ExtractEditorIcons(Frame, Transforms, CameraView, CharacterView, SkyLightView, ParticleView, AudioSourceView, AudioListenerView,
                                   TerrainView, LandformView, AreaView, TerrainSplineView, ErosionView, PaintRuleView);
            });
            return;
        }
        #endif

        Jobs::Spawn(Jobs::EJobPriority::Normal, ExtractLatch, [this, &Frame]
        {
            ExtractBillboards(Frame);
        });
    }

    void FDefaultSceneRenderer::ExtractBillboards(FFrameData& Frame)
    {
        LUMINA_PROFILE_SECTION("Process Billboard Primitives");

        FSceneRecordContext Context;
        BillboardRecords.Set.Sync(Context);

        // A texture streams or reloads with no tick on the billboard, and runs of one texture are checked once.
        const TSpan<const FBillboardSource::FRecord> Records  = BillboardRecords.Set.GetRecords();
        const TSpan<const ECS::FEntity>              Entities = BillboardRecords.Set.GetEntities();
        const CTexture* LastTexture = nullptr;
        int32           LastID      = -1;
        for (int32 Index = 0; Index < Records.Num(); ++Index)
        {
            const FBillboardSource::FRecord& Record = Records[Index];
            if (Record.Texture != LastTexture)
            {
                LastTexture = Record.Texture;
                LastID      = Record.Texture->GetResourceID();
            }
            if (LastID != (int32)Record.Gpu.TextureIndex)
            {
                BillboardRecords.Set.Touch(Entities[Index]);
            }
        }
        SyncRecords(BillboardRecords, Context, Frame);
    }

#if USING(WITH_EDITOR)
    // Editor visualizer billboards, skipped in game and thumbnail worlds.
    void FDefaultSceneRenderer::ExtractEditorIcons(FFrameData& Frame, const auto& Transforms, const auto& CameraView, const auto& CharacterView,
                                                   const auto& SkyLightView, const auto& ParticleView, const auto& AudioSourceView, const auto& AudioListenerView,
                                                   const auto& TerrainView, const auto&... TerrainModifierViews)
    {
        LUMINA_PROFILE_SECTION("Process Editor Icons");

        auto& BillboardInstances = Frame.Primitives.BillboardInstances;
        auto EmplaceVisualizer = [this, &BillboardInstances](ECS::FEntity Entity, const FVector3& Position, ENamedImage Icon, const FVector4& Color, float Size = 0.20f)
        {
            FBillboardInstance& Billboard = BillboardInstances.EmplaceGetRef();
            Billboard.TextureIndex        = (uint32)GetNamedImage(Icon).GetResourceID();
            Billboard.ColorPack           = PackColor(Color);
            Billboard.Position            = Position;
            Billboard.Size                = Size;
            Billboard.EntityID            = Entity.Value;
        };

        auto EmplaceAt = [&](ECS::FEntity Entity, ENamedImage Icon, const FVector4& Color)
        {
            EmplaceVisualizer(Entity, Transforms.Read(Entity).GetLocation(), Icon, Color);
        };

        auto EmplaceLightIcons = [&](ESceneLightKind Kind, ENamedImage Icon)
        {
            for (const FLightIcon& LightIcon : LocalLightIcons[(uint32)Kind])
            {
                EmplaceVisualizer(LightIcon.Entity, LightIcon.Position, Icon, FVector4(LightIcon.Color, 1.0f));
            }
        };

        CameraView.ForEach([&](ECS::FEntity Entity, const SCameraComponent&)                            { EmplaceAt(Entity, ENamedImage::CameraIcon, FColor::White); });
        CharacterView.ForEach([&](ECS::FEntity Entity, const SCharacterControllerComponent&)            { EmplaceAt(Entity, ENamedImage::CharacterIcon, FColor::White); });

        EmplaceLightIcons(ESceneLightKind::Point, ENamedImage::PointLightIcon);
        EmplaceLightIcons(ESceneLightKind::Spot,  ENamedImage::SpotLightIcon);
        EmplaceLightIcons(ESceneLightKind::Area,  ENamedImage::SpotLightIcon);
        for (const FLightIcon& LightIcon : DirectionalLightIcons)
        {
            EmplaceVisualizer(LightIcon.Entity, LightIcon.Position, ENamedImage::DirectionalLightIcon, FVector4(LightIcon.Color, 1.0f));
        }

        SkyLightView.ForEach([&](ECS::FEntity Entity, const SSkyLightComponent&)                  { EmplaceAt(Entity, ENamedImage::SkyLightIcon, FVector4(1.0f)); });
        ParticleView.ForEach([&](ECS::FEntity Entity, const SParticleSystemComponent&)            { EmplaceAt(Entity, ENamedImage::ParticleSystemIcon, FVector4(1.0f)); });
        AudioSourceView.ForEach([&](ECS::FEntity Entity, const SAudioSourceComponent& Source)
        {
            // A live voice tints cyan, so an audible emitter is obvious without selecting it.
            EmplaceAt(Entity, ENamedImage::AudioSourceIcon, Source.bPlaying ? FVector4(0.35f, 0.95f, 1.0f, 1.0f) : FVector4(1.0f));
        });
        AudioListenerView.ForEach([&](ECS::FEntity Entity, const SAudioListenerComponent&)        { EmplaceAt(Entity, ENamedImage::AudioListenerIcon, FVector4(1.0f)); });

        // Landform, area, spline, erosion and paint rule, in the order the views arrive.
        constexpr FVector4 kModifierTints[] =
        {
            FVector4(1.00f, 0.72f, 0.38f, 1.0f), FVector4(0.55f, 1.00f, 0.45f, 1.0f), FVector4(0.45f, 0.80f, 1.00f, 1.0f),
            FVector4(0.75f, 0.60f, 1.00f, 1.0f), FVector4(1.00f, 0.55f, 0.75f, 1.0f)
        };
        constexpr float kModifierIconSize = 1.0f;
        int32 Kind = 0;
        auto EmplaceModifiers = [&](const auto& View)
        {
            View.ForEach([&](ECS::FEntity Entity, const auto&)
            {
                // Raised onto the ground a modifier builds over its own entity, which would bury an icon left at the origin.
                FVector3 Position = Transforms.Read(Entity).GetLocation();
                TerrainView.ForEach([&](ECS::FEntity Terrain, const STerrainComponent& Component)
                {
                    float Height = 0.0f;
                    if (FTerrainSculptSystem::SampleHeight(Component, Transforms.Read(Terrain).GetLocation(), Position.x, Position.z, Height))
                    {
                        Position.y = Math::Max(Position.y, Height);
                    }
                });
                Position.y += kModifierIconSize;
                EmplaceVisualizer(Entity, Position, ENamedImage::TerrainModifierIcon, kModifierTints[Kind], kModifierIconSize);
            });
            ++Kind;
        };
        (EmplaceModifiers(TerrainModifierViews), ...);
    }

    void FDefaultSceneRenderer::ExtractSelection(FFrameData& Frame, const auto& SelectedView)
    {
        LUMINA_PROFILE_SECTION("Extract Selection");

        TVector<uint32>& Bits = Frame.Extracts.SelectionBits;
        Bits.Reset();

        // Sized to the highest selected slot, since an entity above the top bit reads as unselected.
        uint32 HighestWord = 0u;
        bool   bAnySelected = false;
        SelectedView.ForEach([&](ECS::FEntity Entity)
        {
            HighestWord  = Math::Max(HighestWord, Entity.GetIndex() >> 5u);
            bAnySelected = true;
        });

        // Sized once, since the view yields entities in no particular order.
        if (bAnySelected)
        {
            Bits.SetNum(HighestWord + 1u, 0u);
            SelectedView.ForEach([&](ECS::FEntity Entity)
            {
                const uint32 Index = Entity.GetIndex();
                Bits[Index >> 5u] |= (1u << (Index & 31u));
            });
        }
    }
#endif

    void FDefaultSceneRenderer::ExtractDebugText(FFrameData& Frame)
    {
        Frame.Primitives.DebugTextGlyphs.Reset();
        for (FSceneView& View : SceneViews)
        {
            View.DebugText = {};
        }
#if !defined(LE_SHIPPING)
        AppendDebugText(Frame, SceneViews[0], Frame.ViewVolume);
        for (const FFrameData::FCaptureViewData& Capture : Frame.Views.CaptureViews)
        {
            AppendDebugText(Frame, SceneViews[Capture.SceneViewIndex], Capture.ViewVolume);
        }
#endif
    }

#if !defined(LE_SHIPPING)
    void FDefaultSceneRenderer::AppendDebugText(FFrameData& Frame, FSceneView& View, const FViewVolume& Volume)
    {
        CFont* DebugFont = Fonts::GetDefaultFont();
        const int32 DebugAtlasID = DebugFont ? DebugFont->GetAtlasResourceID() : -1;
        if (DebugFont == nullptr || !DebugFont->HasAtlas() || DebugAtlasID < 0)
        {
            return;
        }

        const FVector2 DisplaySize((float)View.DisplaySize.x, (float)View.DisplaySize.y);

        // Pixels per em, smaller in a view too narrow to fit a line at full size.
        constexpr float FullPxSize               = 32.0f;
        constexpr float FullPxSizeWidth          = 1280.0f;
        const float     PxSize                   = View.bIsPrimary ? FullPxSize : Math::Clamp(FullPxSize * DisplaySize.x / FullPxSizeWidth, 16.0f, FullPxSize);
        // Located text is 28 px at 50 m and shrinks with the square root of distance, softer than perspective.
        constexpr float LocatedPxSizeAtReference = 28.0f;
        constexpr float LocatedReferenceDistance = 50.0f;
        constexpr float MinReadablePxSize        = 8.0f;
        constexpr float MaxLocatedPxSize         = 64.0f;
        constexpr float Margin                   = 12.0f;
        // In ems around the text, so the panel grows with the label.
        constexpr float PanelPadding             = 0.25f;
        const uint32    PanelColor               = PackColor(FVector4(0.0f, 0.0f, 0.0f, 0.6f));
        float           PenY                     = Margin + View.DebugTextTopInset;

        TVector<FGPUGlyph>& Glyphs = Frame.Primitives.DebugTextGlyphs;
        const int32 FirstGlyph = Glyphs.Num();

        TVector<FShapedGlyph> DebugShaped;
        for (int32 Index = 0; Index < kNumSceneOverlays; ++Index)
        {
            const ESceneOverlay Overlay = (ESceneOverlay)(1u << Index);
            if (!View.Settings.Shows(Overlay))
            {
                continue;
            }

            for (const FDebugTextLine& Line : Frame.Primitives.DebugDraw[Index].Text)
            {
                // The game's on-screen messages belong to its own view, while a debug overlay's go wherever it is shown.
                if (!Line.Location.IsSet() && Overlay == ESceneOverlay::World && !View.bIsPrimary)
                {
                    continue;
                }

                int32 NumLines = 1;
                for (const char C : Line.Text)
                {
                    if (C == '\n') ++NumLines;
                }

                FVector2 Origin(Margin, PenY);
                float    LinePxSize = PxSize;
                float    Align      = 0.0f;
                if (Line.Location.IsSet())
                {
                    float ViewDepth;
                    if (!Volume.WorldToScreen(*Line.Location, DisplaySize, Origin, ViewDepth))
                        continue;
                    LinePxSize = Math::Min(
                        Line.Scale * LocatedPxSizeAtReference * Math::Sqrt(LocatedReferenceDistance / ViewDepth),
                        MaxLocatedPxSize);
                    if (LinePxSize < MinReadablePxSize)
                        continue;
                    // No glyph is wider than an em, so this bounds how far the label reaches from its center.
                    const float ReachX = (float)Line.Text.Len() * LinePxSize;
                    const float ReachY = (float)NumLines * LinePxSize;
                    if (Origin.x < -ReachX || Origin.x > DisplaySize.x + ReachX ||
                        Origin.y < -ReachY || Origin.y > DisplaySize.y + ReachY)
                        continue;
                    Align = 0.5f;
                }

                const uint32 Color = PackColor(Line.Color);
                if (DebugFont->ShapeText(Line.Text, Align, Align, 1.0f, DebugShaped) && !DebugShaped.IsEmpty())
                {
                    if (Line.bBackground)
                    {
                        FVector2 Min(TNumericLimits<float>::Max());
                        FVector2 Max(-TNumericLimits<float>::Max());
                        for (const FShapedGlyph& S : DebugShaped)
                        {
                            Min = Math::Min(Min, FVector2(S.Min.x, -S.Max.y));
                            Max = Math::Max(Max, FVector2(S.Max.x, -S.Min.y));
                        }

                        FGPUGlyph& Panel = Glyphs.EmplaceGetRef();
                        Panel.PlaneMin  = Origin + (Min - FVector2(PanelPadding)) * LinePxSize;
                        Panel.PlaneMax  = Origin + (Max + FVector2(PanelPadding)) * LinePxSize;
                        Panel.ColorPack = PanelColor;
                        Panel.Flags     = GLYPH_FLAG_SOLID;
                    }

                    for (const FShapedGlyph& S : DebugShaped)
                    {
                        FGPUGlyph& G = Glyphs.EmplaceGetRef();
                        G.PlaneMin  = FVector2(Origin.x + S.Min.x * LinePxSize, Origin.y - S.Max.y * LinePxSize);
                        G.PlaneMax  = FVector2(Origin.x + S.Max.x * LinePxSize, Origin.y - S.Min.y * LinePxSize);
                        G.UVRect    = S.UV;
                        G.ColorPack = Color;
                    }
                }

                if (!Line.Location.IsSet())
                    PenY += (float)NumLines * DebugFont->GetLineHeight() * PxSize;
            }
        }

        View.DebugText.AtlasIndex    = (uint32)DebugAtlasID;
        View.DebugText.AtlasWidth    = DebugFont->GetAtlasWidth();
        View.DebugText.AtlasHeight   = DebugFont->GetAtlasHeight();
        View.DebugText.DistanceRange = DebugFont->GetDistanceRange();
        View.DebugText.FirstInstance = (uint32)FirstGlyph;
        View.DebugText.Count         = (uint32)(Glyphs.Num() - FirstGlyph);
    }
#endif

    void FDefaultSceneRenderer::ExtractDecals(FFrameData& Frame)
    {
        LUMINA_PROFILE_SECTION("Extract Decals");

        Frame.Primitives.DecalBatches.Reset();
        Frame.Primitives.DecalWorldTime = (float)World->GetTimeSinceWorldCreation();
        DecalMaterials.Reset();

        FSceneRecordContext Context;
        Context.DecalMaterials  = &DecalMaterials;
        Context.DecalParameters = &DecalParameters;
        DecalRecords.Set.Sync(Context);

        // A material recompiles, reloads or finishes streaming with no tick on the decal, so each record is checked against what it resolves to now.
        {
            const TSpan<const FDecalSource::FRecord> Records  = DecalRecords.Set.GetRecords();
            const TSpan<const ECS::FEntity>          Entities = DecalRecords.Set.GetEntities();
            for (int32 Index = 0; Index < Records.Num(); ++Index)
            {
                const FDecalSource::FRecord&         Record = Records[Index];
                const FDecalMaterialResolver::FState State  = DecalMaterials.Resolve(Record.Material);
                if (!State.bUsable || State.ShaderOwner != Record.ShaderOwner || State.SwitchKey != Record.SwitchKey || State.MaterialIndex != Record.BaseMaterialIndex)
                {
                    DecalRecords.Set.Touch(Entities[Index]);
                }
            }
        }
        SyncRecords(DecalRecords, Context, Frame);
        DecalParameters.Prune(DecalRecords.Set);

        const TSpan<const FDecalSource::FRecord> Records  = DecalRecords.Set.GetRecords();
        const TSpan<const ECS::FEntity>          Entities = DecalRecords.Set.GetEntities();
        uint64 OrderKey = HashExtractValue(Frame.ViewLayers.CullMask, (uint64)Records.Num());
        for (int32 Index = 0; Index < Records.Num(); ++Index)
        {
            const FDecalSource::FRecord& Record = Records[Index];
            OrderKey = HashExtractValue(Entities[Index].Value, HashExtractValue(Record.ShaderOwner, HashExtractValue(Record.SwitchKey, HashExtractValue(Record.SortOrder, HashExtractValue(Record.LayerBits, OrderKey)))));
        }

        if (OrderKey != DecalOrderKey || DecalOrder.bLost.exchange(false, std::memory_order_acq_rel))
        {
            DecalOrderKey = OrderKey;

            TVector<uint32>& Order = DecalOrderScratch;
            Order.Reset();
            for (int32 Index = 0; Index < Records.Num(); ++Index)
            {
                if (Frame.ViewLayers.Draws(SRenderLayerMask(Records[Index].LayerBits)))
                {
                    Order.Add((uint32)Index);
                }
            }

            // Sort order decides first, so materials interleave exactly, and runs of one material within an order still batch.
            Algo::StableSort(Order, [&](uint32 A, uint32 B)
            {
                if (Records[A].SortOrder != Records[B].SortOrder)
                {
                    return Records[A].SortOrder < Records[B].SortOrder;
                }
                if (Records[A].ShaderOwner != Records[B].ShaderOwner)
                {
                    return Records[A].ShaderOwner < Records[B].ShaderOwner;
                }
                return Records[A].SwitchKey < Records[B].SwitchKey;
            });

            DecalOrder.Upload.Reset();
            DecalOrder.Upload.Count = (uint32)Order.Num();
            DecalRuns.Reset();
            for (int32 Slot = 0; Slot < Order.Num(); ++Slot)
            {
                DecalOrder.Upload.Indices.Add((uint32)Slot);
                DecalOrder.Upload.Records.Add(Order[Slot]);

                CMaterial*   Owner = Records[Order[Slot]].ShaderOwner;
                const uint64 Key   = Records[Order[Slot]].SwitchKey;
                if (!DecalRuns.IsEmpty() && DecalRuns.Last().ShaderOwner == Owner && DecalRuns.Last().SwitchKey == Key)
                {
                    DecalRuns.Last().Count++;
                }
                else
                {
                    DecalRuns.Add(FDecalRun{ Owner, Key, (uint32)Slot, 1u });
                }
            }
        }

        // Shader handles are read every frame, since a recompile swaps them under an unchanged order.
        for (const FDecalRun& Run : DecalRuns)
        {
            FFrameData::FDecalBatch& Batch = Frame.Primitives.DecalBatches.EmplaceGetRef();
            Batch.Shaders.VertexShader = Run.ShaderOwner->GetStageForKey(EMaterialShaderStage::Vertex, Run.SwitchKey);
            Batch.Shaders.PixelShader  = Run.ShaderOwner->GetStageForKey(EMaterialShaderStage::Pixel, Run.SwitchKey);
            Batch.FirstInstance        = Run.First;
            Batch.Count                = Run.Count;
        }
    }

    void FDefaultSceneRenderer::ExtractWater(FFrameData& Frame)
    {
        LUMINA_PROFILE_SECTION("Extract Water");

        FSceneRecordContext Context;
        SyncRecords(WaterRecords, Context, Frame);

        Frame.Water.GridResolutions.Reset();
        Frame.Water.bUnderwaterActive = false;

        // The nearest surface above the camera is the largest local height still below the plane.
        const FVector3 CameraPos            = Frame.ViewVolume.GetViewPosition();
        float          BestUnderwaterLocalY = -1.0e30f;
        for (const FWaterSource::FRecord& Water : WaterRecords.Set.GetRecords())
        {
            Frame.Water.GridResolutions.Add(Water.Body.Surface.GridResolution);

            const FVector4 LocalCam = Water.Body.Surface.WorldToWater * FVector4(CameraPos, 1.0f);
            if (Math::Abs(LocalCam.x) <= 0.5f && Math::Abs(LocalCam.z) <= 0.5f && LocalCam.y < 0.0f && LocalCam.y > BestUnderwaterLocalY)
            {
                BestUnderwaterLocalY          = LocalCam.y;
                Frame.Water.bUnderwaterActive = true;
                Frame.Water.Underwater        = Water.Underwater;
            }
        }
    }
}
