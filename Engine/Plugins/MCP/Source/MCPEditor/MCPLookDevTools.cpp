#include "MCPLookDevTools.h"

#include "Agent/AgentEntityToken.h"
#include "Agent/AgentGameThread.h"
#include "Agent/AgentToolRegistry.h"
#include "Asset/AssetOps.h"
#include "Assets/AssetTypes/Foliage/GrassType.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Containers/Algorithm.h"
#include "Core/Engine/Engine.h"
#include "Core/Math/Math.h"
#include "Core/Threading/Thread.h"
#include "MCPEditorModule.h"
#include "MCPEditorSessionTools.h"
#include "MCPPackageTools.h"
#include "Paths/Paths.h"
#include "Platform/Time/PlatformTime.h"
#include "Session/SessionOps.h"
#include "Tools/PrimitiveManager/PrimitiveManager.h"
#include "UI/Tools/TerrainEditMode.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/GrassComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/World.h"

namespace Lumina::MCP
{
    // Cleans up against the fixture's own recorded world, since the caller's current scene world can be a different one.
    void ClearFixture(FLookDevFixtureState& State, int32& OutDestroyed)
    {
        if (CWorld* FixtureWorld = State.World.Get())
        {
            for (ECS::FEntity Entity : State.Entities)
            {
                if (FixtureWorld->IsValidEntity(Entity))
                {
                    FixtureWorld->DestroyEntity(Entity);
                    ++OutDestroyed;
                }
            }
            for (ECS::FEntity Sun : State.DisabledSuns)
            {
                if (FixtureWorld->IsValidEntity(Sun))
                {
                    FixtureWorld->GetEntityRegistry().Remove<SDisabledTag>(Sun);
                }
            }
        }
        State.World = nullptr;
        State.Entities.Reset();
        State.DisabledSuns.Reset();
    }

    namespace MCPLookDevToolsInternal
    {
        // Well clear of the welcome and starter scenes, which keep their props around the world origin.
        const FVector3 kOrigin(1000.0f, 0.0f, 0.0f);

        constexpr float kGroundSize      = 200.0f;
        constexpr float kGroundThickness = 1.0f;

        constexpr int32  kTerrainResolution = 65;
        constexpr float  kTerrainSize       = 32.0f;
        constexpr float  kTerrainCenterZ    = 26.0f;
        constexpr uint32 kGrassLayer        = 1;

        // Raised off the ground slab it overlaps, so the two never fight for depth.
        constexpr float kTerrainLift = 0.02f;

        constexpr float kGrassDensity  = 40.0f;
        constexpr float kGrassScaleMin = 0.10f;
        constexpr float kGrassScaleMax = 0.18f;

        constexpr int32  kMaxWarmupFrames   = 600;
        constexpr int32  kMaxFrameCount     = 120;
        constexpr double kFrameStallSeconds = 5.0;

        struct FLookDevProbe
        {
            const char* Name;
            TStrongObjectPtr<CStaticMesh> CPrimitiveManager::* Mesh;
            FVector3 Center;
            FVector3 Scale;
        };

        // Offsets from kOrigin, whose height is the ground's top; every primitive spans one meter at unit scale around its center.
        const FLookDevProbe kProbes[] =
        {
            { "LookDev Ground",    &CPrimitiveManager::CubeMesh,     FVector3(0.0f, -kGroundThickness * 0.5f, 0.0f), FVector3(kGroundSize, kGroundThickness, kGroundSize) },
            { "LookDev Cube 10cm", &CPrimitiveManager::CubeMesh,     FVector3(0.0f, 0.05f, 0.0f),   FVector3(0.1f) },
            { "LookDev Pole 5cm",  &CPrimitiveManager::CylinderMesh, FVector3(0.6f, 0.5f, 0.0f),    FVector3(0.05f, 1.0f, 0.05f) },
            { "LookDev Sphere",    &CPrimitiveManager::SphereMesh,   FVector3(-0.6f, 0.25f, 0.0f),  FVector3(0.5f) },
            { "LookDev Pole 10m",  &CPrimitiveManager::CylinderMesh, FVector3(0.0f, 5.0f, -4.0f),   FVector3(0.2f, 10.0f, 0.2f) },
            { "LookDev Overhang",  &CPrimitiveManager::CubeMesh,     FVector3(2.5f, 0.55f, 0.0f),   FVector3(1.5f, 0.1f, 1.0f) },
        };

        // Alpha-tested hedge pairs at three ranges, spread wider as they come nearer so GrassGrazing sees each one past the nearer ones.
        struct FLookDevHedge
        {
            float Depth;
            float HalfGap;
        };
        const FLookDevHedge kHedges[] = { { 20.0f, 6.5f }, { 30.0f, 4.5f }, { 45.0f, 2.0f } };
        const FVector3 kHedgeScale(3.0f, 2.0f, 0.02f);
        constexpr float kHedgeCenterY = 1.0f;

        // The leaf pattern's mean opacity, which ordinary mips fade it to, a little under the default 0.333 clip, as sparse leaves are.
        constexpr float kLeafMeanOpacity = 0.317f;
        // The clip itself, which coverage-preserving mips fade it to so the alpha test keeps the leaves it passed up close.
        constexpr float kLeafCoverageOpacity = 0.333f;

        // In the gap GrassGrazing sees between the 20 m and 30 m hedges, and in FarVista's view ahead of the 30 m pair.
        const FVector3 kGlossyProbeCenter(-5.5f, 0.75f, 24.0f);
        constexpr float kGlossyProbeScale = 1.5f;
        const FVector3 kClearcoatProbeCenter(-3.0f, 0.75f, 24.0f);

        const FVector3 kPointLightOffset(1.2f, 1.2f, 1.0f);
        const FVector3 kSpotLightOffset(-1.5f, 2.5f, 1.5f);
        const FVector3 kSpotLightTarget(-0.6f, 0.0f, 0.0f);

        struct FLookDevPreset
        {
            const char* Name;
            FVector3 Eye;
            FVector3 Target;
        };

        const FLookDevPreset kPresets[] =
        {
            { "ContactClose", FVector3(0.35f, 0.18f, 0.55f), FVector3(0.0f, 0.05f, 0.0f) },
            { "Overhang",     FVector3(2.5f, 0.35f, 2.2f),   FVector3(2.5f, 0.05f, 0.0f) },
            { "GrassGrazing", FVector3(0.0f, 0.3f, 11.0f),   FVector3(0.0f, 0.1f, 30.0f) },
            { "FarVista",     FVector3(-30.0f, 12.0f, 45.0f), FVector3(0.0f, 2.0f, 0.0f) },
        };

        FString ValidateBuild(const SLookDevBuildParams& In)
        {
            if (!(In.SunElevationDegrees > 0.0f && In.SunElevationDegrees <= 90.0f))
            {
                return Lumina::Format("SunElevationDegrees is {}, but has to be above 0 and at most 90.", In.SunElevationDegrees);
            }
            return {};
        }

        FString ValidateCapture(const SLookDevCaptureParams& In, TVector<const FLookDevPreset*>& OutPresets)
        {
            FString LeafReason;
            if (!AssetOps::IsValidLeafName(FStringView(In.Label), &LeafReason))
            {
                return Lumina::Format("Label '{}' cannot name a folder. {}", In.Label, LeafReason);
            }
            if (In.WarmupFrames < 0 || In.WarmupFrames > kMaxWarmupFrames)
            {
                return Lumina::Format("WarmupFrames is {}, but has to be 0 to {}.", In.WarmupFrames, kMaxWarmupFrames);
            }
            if (In.FrameCount < 1 || In.FrameCount > kMaxFrameCount)
            {
                return Lumina::Format("FrameCount is {}, but has to be 1 to {}.", In.FrameCount, kMaxFrameCount);
            }

            if (In.Presets.IsEmpty())
            {
                for (const FLookDevPreset& Preset : kPresets)
                {
                    OutPresets.Add(&Preset);
                }
            }
            for (const FString& Name : In.Presets)
            {
                const FLookDevPreset* Found = Algo::FindIf(kPresets, [&Name](const FLookDevPreset& Preset) { return Name.EqualsIgnoreCase(Preset.Name); });
                if (Found == std::end(kPresets))
                {
                    return Lumina::Format("No preset is named '{}'. Use ContactClose, Overhang, GrassGrazing or FarVista.", Name);
                }
                OutPresets.Add(Found);
            }
            return {};
        }

        FVector3 SunDirection(float ElevationDegrees, float AzimuthDegrees)
        {
            const float Elevation = Math::Radians(ElevationDegrees);
            const float Azimuth   = Math::Radians(AzimuthDegrees);
            return FVector3(Math::Cos(Elevation) * Math::Sin(Azimuth), Math::Sin(Elevation), Math::Cos(Elevation) * Math::Cos(Azimuth));
        }

        // Copies the default terrain material's compiled shaders, so the grass needs no graph compile and no package.
        TStrongObjectPtr<CMaterial> MakeGrassTerrainMaterial(FString& OutReason)
        {
            const CMaterial* Default = CMaterial::GetDefaultTerrainMaterial();
            if (Default == nullptr || Default->Stages.IsEmpty())
            {
                OutReason = "The default terrain material has no compiled shaders to copy, so the patch has no grass.";
                return {};
            }

            TStrongObjectPtr<CGrassType> Grass = NewObject<CGrassType>(OF_Transient);
            Grass->Mesh     = CPrimitiveManager::Get().ConeMesh;
            Grass->Density  = kGrassDensity;
            Grass->ScaleMin = kGrassScaleMin;
            Grass->ScaleMax = kGrassScaleMax;

            // The cone sits on its center, so half its height lifts it out of the ground.
            Grass->ZOffset  = (kGrassScaleMin + kGrassScaleMax) * 0.25f;

            TStrongObjectPtr<CMaterial> Material = NewObject<CMaterial>(OF_Transient);
            Material->MaterialType = EMaterialType::Terrain;
            Material->Stages       = Default->Stages;
            SGrassOutput& Output   = Material->GrassOutputs.EmplaceGetRef();
            Output.GrassType  = Grass;
            Output.LayerIndex = kGrassLayer;
            Material->PostLoad();
            return Material;
        }

        TStrongObjectPtr<CMaterial> MakeTransientMaterial(const char* Name, const FString& Inputs, EBlendMode BlendMode)
        {
            TStrongObjectPtr<CMaterial> Material(CMaterial::CreateBuiltinMaterial(Name, Inputs, {}, BlendMode));
            if (Material.IsValid())
            {
                Material->RemoveFromRoot();
            }
            return Material;
        }

        // Leaf blobs in UV whose contrast fades as a cell shrinks to two pixels, the way a texture's mips do, toward SettleOpacity.
        TStrongObjectPtr<CMaterial> MakeLeafMaterial(const char* Name, float SettleOpacity)
        {
            return MakeTransientMaterial(Name, Lumina::Format(R"(
    FMaterialPixelInputs Material = DefaultMaterialInputs();
    float2 _LeafCells = UV0 * float2(160.0, 80.0);
    float2 _LeafFootprint = (abs(UV0_DDX) + abs(UV0_DDY)) * float2(160.0, 80.0);
    float _LeafDetail = saturate(1.0 - 2.0 * max(_LeafFootprint.x, _LeafFootprint.y));
    float _LeafAlpha = saturate(2.0 * sin(6.2831853 * _LeafCells.x) * sin(6.2831853 * _LeafCells.y));
    Material.Diffuse = float3(0.08, 0.25, 0.04);
    Material.Roughness = 0.7;
    Material.Opacity = lerp({:.3f}, _LeafAlpha, _LeafDetail);
)", SettleOpacity), EBlendMode::Masked);
        }

        // Unfiltered ripples a few pixels wide at range, so the near-mirror highlight sparkles unless specular is anti-aliased.
        TStrongObjectPtr<CMaterial> MakeGlossyRippleMaterial()
        {
            return MakeTransientMaterial("LookDevGlossyRipples", R"(
    FMaterialPixelInputs Material = DefaultMaterialInputs();
    float2 _RipplePhase = 6.2831853 * UV0 * float2(96.0, 48.0);
    Material.Diffuse = float3(0.9, 0.9, 0.92);
    Material.Metallic = 1.0;
    Material.Roughness = 0.05;
    Material.Normal = normalize(float3(0.6 * cos(_RipplePhase.x), 0.6 * cos(_RipplePhase.y), 1.0));
)", EBlendMode::Opaque);
        }

        // Shares the ripple normal with MakeGlossyRippleMaterial, so the clearcoat lobe sparkles while the base lobe stays clean.
        TStrongObjectPtr<CMaterial> MakeGlossyClearcoatMaterial()
        {
            return MakeTransientMaterial("LookDevGlossyClearcoat", R"(
    FMaterialPixelInputs Material = DefaultMaterialInputs();
    float2 _RipplePhase = 6.2831853 * UV0 * float2(96.0, 48.0);
    Material.Diffuse = float3(0.02, 0.02, 0.03);
    Material.Metallic = 0.0;
    Material.Roughness = 0.4;
    Material.Clearcoat = 1.0;
    Material.ClearcoatRoughness = 0.05;
    Material.Normal = normalize(float3(0.6 * cos(_RipplePhase.x), 0.6 * cos(_RipplePhase.y), 1.0));
)", EBlendMode::Opaque);
        }

        void SpawnMesh(FLookDevFixtureState& State, CWorld* World, const char* Name, CStaticMesh* Mesh, const FTransform& Transform, CMaterial* Material = nullptr)
        {
            const ECS::FEntity Entity = World->ConstructEntity(Name, Transform);
            SStaticMeshComponent& Component = World->EmplaceComponent<SStaticMeshComponent>(Entity);
            Component.SetStaticMesh(Mesh);
            if (Material != nullptr)
            {
                Component.SetMaterialAtSlot(Material, 0);
            }
            State.Entities.Add(Entity);
        }

        void BuildMaterialProbes(FLookDevFixtureState& State, CWorld* World)
        {
            if (!State.MippedLeaves.IsValid())
            {
                State.MippedLeaves    = MakeLeafMaterial("LookDevLeavesMipped", kLeafMeanOpacity);
                State.CoverageLeaves  = MakeLeafMaterial("LookDevLeavesCoverage", kLeafCoverageOpacity);
                State.GlossyRipples   = MakeGlossyRippleMaterial();
                State.GlossyClearcoat = MakeGlossyClearcoatMaterial();
            }

            CPrimitiveManager& Primitives = CPrimitiveManager::Get();
            for (const FLookDevHedge& Hedge : kHedges)
            {
                const auto Card = [&Hedge](float X) { return FTransform(kOrigin + FVector3(X, kHedgeCenterY, Hedge.Depth), FVector3(0.0f), kHedgeScale); };
                SpawnMesh(State, World, "LookDev Leaves Mipped", Primitives.CubeMesh.Get(), Card(-Hedge.HalfGap), State.MippedLeaves.Get());
                SpawnMesh(State, World, "LookDev Leaves Coverage", Primitives.CubeMesh.Get(), Card(Hedge.HalfGap), State.CoverageLeaves.Get());
            }

            SpawnMesh(State, World, "LookDev Glossy Ripples", Primitives.SphereMesh.Get(),
                FTransform(kOrigin + kGlossyProbeCenter, FVector3(0.0f), FVector3(kGlossyProbeScale)), State.GlossyRipples.Get());

            SpawnMesh(State, World, "LookDev Glossy Clearcoat", Primitives.SphereMesh.Get(),
                FTransform(kOrigin + kClearcoatProbeCenter, FVector3(0.0f), FVector3(kGlossyProbeScale)), State.GlossyClearcoat.Get());
        }

        ECS::FEntity BuildTerrainPatch(CWorld* World, CMaterial* GrassMaterial)
        {
            const ECS::FEntity Entity = FTerrainEditMode::CreateDefaultTerrain(World);
            if (Entity == ECS::NullEntity)
            {
                return Entity;
            }
            World->GetComponent<SNameComponent>(Entity).Name = "LookDev Terrain";
            World->SetEntityLocation(Entity, kOrigin + FVector3(0.0f, kTerrainLift, kTerrainCenterZ));

            STerrainComponent& Terrain = World->GetComponent<STerrainComponent>(Entity);
            Terrain.Resolution    = kTerrainResolution;
            Terrain.TileWorldSize = kTerrainSize;

            const int32 Samples = kTerrainResolution * kTerrainResolution;
            const TVector<float> Heights(Samples, 0.0f);
            TVector<uint8> Weights(Samples * Terrain.Layers.Num(), uint8(0));
            for (int32 i = 0; i < Samples; ++i)
            {
                Weights[kGrassLayer * Samples + i] = 255;
            }
            Terrain.SetStore(FTerrainStore::CreateFromArrays(kTerrainResolution, Heights, Weights, Terrain.Layers.Num()));

            if (GrassMaterial != nullptr)
            {
                Terrain.Material = GrassMaterial;
                World->EmplaceComponent<SGrassComponent>(Entity);
            }
            return Entity;
        }

        ECS::FEntity SpawnLight(CWorld* World, const char* Name, const FVector3& Offset, const FVector3& Target)
        {
            const FVector3 Location = kOrigin + Offset;
            FTransform Transform(Location);
            Transform.SetRotation(Math::FindLookAtRotation(kOrigin + Target, Location));
            return World->ConstructEntity(Name, Transform);
        }

        void BuildFixture(const SLookDevBuildParams& In, FLookDevFixtureState& State, CWorld* World, CMaterial* GrassMaterial)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            State.World = World;

            World->View<ECS::Read<SDirectionalLightComponent>>().ForEach([&](ECS::FEntity Entity, const SDirectionalLightComponent&)
            {
                if (!Registry.HasAll<SDisabledTag>(Entity))
                {
                    State.DisabledSuns.Add(Entity);
                }
            });
            for (ECS::FEntity Sun : State.DisabledSuns)
            {
                Registry.Emplace<SDisabledTag>(Sun);
            }

            for (const FLookDevProbe& Probe : kProbes)
            {
                SpawnMesh(State, World, Probe.Name, (CPrimitiveManager::Get().*Probe.Mesh).Get(), FTransform(kOrigin + Probe.Center, FVector3(0.0f), Probe.Scale));
            }

            State.Entities.Add(BuildTerrainPatch(World, GrassMaterial));
            BuildMaterialProbes(State, World);

            const ECS::FEntity Sun = World->ConstructEntity("LookDev Sun", FTransform(kOrigin + FVector3(0.0f, 5.0f, 0.0f)));
            World->EmplaceComponent<SDirectionalLightComponent>(Sun).Direction = SunDirection(In.SunElevationDegrees, In.SunAzimuthDegrees);
            State.Entities.Add(Sun);

            const ECS::FEntity Point = SpawnLight(World, "LookDev Point Light", kPointLightOffset, FVector3(0.0f));
            SPointLightComponent& PointLight = World->EmplaceComponent<SPointLightComponent>(Point);
            PointLight.Intensity    = 5.0f;
            PointLight.Attenuation  = 6.0f;
            PointLight.bCastShadows = true;
            State.Entities.Add(Point);

            const ECS::FEntity Spot = SpawnLight(World, "LookDev Spot Light", kSpotLightOffset, kSpotLightTarget);
            SSpotLightComponent& SpotLight = World->EmplaceComponent<SSpotLightComponent>(Spot);
            SpotLight.Intensity    = 20.0f;
            SpotLight.Attenuation  = 8.0f;
            SpotLight.bCastShadows = true;
            State.Entities.Add(Spot);
        }

        Agent::FToolResult BuildLookDevScene(const SLookDevBuildParams& In, SLookDevBuildResult& Out)
        {
            if (const FString Invalid = ValidateBuild(In); !Invalid.IsEmpty())
            {
                return Agent::FToolResult::Error(Invalid);
            }

            FString SceneError;
            CWorld* World = SessionOps::GetSceneWorld(SceneError);
            FLookDevFixtureState* State = FMCPEditorModule::GetLookDevFixture();
            if (World == nullptr || State == nullptr)
            {
                return Agent::FToolResult::Error(SceneError.IsEmpty() ? FString("The MCP editor module is not running.") : SceneError);
            }
            if (SessionOps::IsSceneTargetSimulating())
            {
                return Agent::FToolResult::Error("Stop play-in-editor first.");
            }

            FString GrassReason;
            const TStrongObjectPtr<CMaterial> GrassMaterial = MakeGrassTerrainMaterial(GrassReason);

            int32 Cleared = 0;
            SessionOps::RunTransacted("Build Look-dev Fixture (agent)", [&]()
            {
                ClearFixture(*State, Cleared);
                BuildFixture(In, *State, World, GrassMaterial.Get());
            }, SceneError);

            ECS::FRegistry& Registry = World->GetEntityRegistry();
            for (ECS::FEntity Entity : State->Entities)
            {
                SEntityInfo& Info = Out.Entities.EmplaceGetRef();
                Info.Id   = Agent::FEntityTokens::Mint(Registry, Entity);
                Info.Name = FString(*World->GetEntityName(Entity).ToString());
            }
            Out.bGrass = GrassMaterial.IsValid();

            return Agent::FToolResult::Ok(Lumina::Format("Built {} look-dev entities after clearing {}. {}",
                Out.Entities.Num(), Cleared, Out.bGrass ? FString("The terrain patch grows GPU grass.") : GrassReason));
        }

        Agent::FToolResult ClearLookDevScene(const SPackageEmptyParams&, SDestroyEntitiesResult& Out)
        {
            FString SceneError;
            CWorld* World = SessionOps::GetSceneWorld(SceneError);
            FLookDevFixtureState* State = FMCPEditorModule::GetLookDevFixture();
            if (World == nullptr || State == nullptr)
            {
                return Agent::FToolResult::Error(SceneError.IsEmpty() ? FString("The MCP editor module is not running.") : SceneError);
            }

            SessionOps::RunTransacted("Clear Look-dev Fixture (agent)", [&]() { ClearFixture(*State, Out.Destroyed); }, SceneError);
            return Agent::FToolResult::Ok(Lumina::Format("Removed {} look-dev entities.", Out.Destroyed));
        }

        uint64 CurrentFrame()
        {
            return Global::GEngine->GetUpdateContext().GetFrame();
        }

        // Fails only when the editor stops presenting frames, so a long warmup on a slow machine still finishes.
        bool WaitForFrame(uint64 Target, int32 GateTimeout)
        {
            uint64 Last = 0;
            double StallDeadline = PlatformTime::Seconds() + kFrameStallSeconds;
            while (true)
            {
                uint64 Now = 0;
                if (Agent::FGameThreadGate::Run([&Now] { Now = CurrentFrame(); }, GateTimeout) != Agent::EGameThreadResult::Ran)
                {
                    return false;
                }
                if (Now >= Target)
                {
                    return true;
                }
                if (Now != Last)
                {
                    Last = Now;
                    StallDeadline = PlatformTime::Seconds() + kFrameStallSeconds;
                }
                else if (PlatformTime::Seconds() > StallDeadline)
                {
                    return false;
                }
                Threading::Sleep(1);
            }
        }

        Agent::FToolResult PlaceCamera(const FLookDevPreset& Preset)
        {
            const FLookDevFixtureState* State = FMCPEditorModule::GetLookDevFixture();
            if (State == nullptr || State->Entities.IsEmpty())
            {
                return Agent::FToolResult::Error("There is no look-dev fixture. Run lookdev.build_scene first.");
            }
            if (FindGameWorld() != nullptr)
            {
                return Agent::FToolResult::Error("Stop play-in-editor first, or the capture shows the game instead of the fixture.");
            }

            const FVector3 Eye    = kOrigin + Preset.Eye;
            const FVector3 Target = kOrigin + Preset.Target;
            SSceneCameraParams Camera;
            Camera.Action   = ESceneCameraAction::Set;
            Camera.Location = { Eye.x, Eye.y, Eye.z };
            Camera.Target   = { Target.x, Target.y, Target.z };
            SSceneCameraResult Ignored;
            return SceneCameraSet(Camera, Ignored);
        }

        // Off the game thread, since it waits for frames the game thread has to render.
        Agent::FToolResult CaptureLookDev(const SLookDevCaptureParams& In, SLookDevCaptureResult& Out)
        {
            TVector<const FLookDevPreset*> Presets;
            if (const FString Invalid = ValidateCapture(In, Presets); !Invalid.IsEmpty())
            {
                return Agent::FToolResult::Error(Invalid);
            }

            const FFixedString Folder = Paths::Combine(Paths::Parent(Paths::GetEngineDirectory()), "Saved/LumiShots", In.Label);
            const int32 GateTimeout = Agent::FGameThreadGate::GetDefaultTimeoutMilliseconds();
            const Agent::FToolResult GateMissed = Agent::FToolResult::Error("The game thread did not pick up the capture.");
            const Agent::FToolResult Stalled = Agent::FToolResult::Error("The editor stopped presenting frames, which a minimized window does.");

            for (const FLookDevPreset* Preset : Presets)
            {
                Agent::FToolResult Step = GateMissed;
                uint64 Frame = 0;
                (void)Agent::FGameThreadGate::Run([&] { Step = PlaceCamera(*Preset); Frame = CurrentFrame(); }, GateTimeout);
                if (Step.bIsError)
                {
                    return Step;
                }

                for (int32 Index = 0; Index < In.FrameCount; ++Index)
                {
                    if (!WaitForFrame(Frame + (Index == 0 ? In.WarmupFrames : 1), GateTimeout))
                    {
                        return Stalled;
                    }

                    SScreenshotParams Shot;
                    const FFixedString Path = Paths::Combine(Folder, Lumina::Format("{}_{}.png", Preset->Name, Index));
                    Shot.OutputPath = FString(Path.GetData(), Path.Len());
                    SScreenshotResult Saved;
                    Step = GateMissed;
                    (void)Agent::FGameThreadGate::Run([&] { Step = CaptureEditorScene(Shot, Saved); Frame = CurrentFrame(); }, GateTimeout);
                    if (Step.bIsError)
                    {
                        return Step;
                    }
                    Out.Paths.Add(Saved.Path);
                }
            }

            return Agent::FToolResult::Ok(Lumina::Format("Wrote {} frames to {}.", Out.Paths.Num(), Folder));
        }
    }

    using namespace MCPLookDevToolsInternal;

    void RegisterLookDevTools(FStringView Owner)
    {
        Agent::FToolRegistry& Registry = Agent::FToolRegistry::Get();

        Registry.Register<SLookDevBuildParams, SLookDevBuildResult>(
            Owner, "lookdev.build_scene",
            "Build a transient shadow and grass test bed far from the origin: ground, small and tall probes, an overhang, a grass "
            "terrain patch, alpha-tested leaf cards, a glossy normal-mapped sphere, a sun and shadowing point and spot lights. Replaces the last one; nothing is saved.",
            Agent::EToolEffect::Mutating, Agent::EToolThread::GameThread, &BuildLookDevScene);

        Registry.Register<SPackageEmptyParams, SDestroyEntitiesResult>(
            Owner, "lookdev.clear",
            "Remove the look-dev fixture and turn the scene's own suns back on.",
            Agent::EToolEffect::Mutating, Agent::EToolThread::GameThread, &ClearLookDevScene);

        Registry.Register<SLookDevCaptureParams, SLookDevCaptureResult>(
            Owner, "lookdev.capture",
            "Aim the editor camera at each look-dev preset, wait WarmupFrames, then write FrameCount consecutive frames to "
            "Saved/LumiShots/<Label>/<Preset>_<n>.png.",
            Agent::EToolEffect::Mutating, Agent::EToolThread::Any, &CaptureLookDev);
    }
}
