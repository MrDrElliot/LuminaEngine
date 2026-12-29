#include "EditorPCH.h"
#include "Tools/Import/MeshImporter.h"

#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Assets/Factories/Factory.h"
#include "Core/Serialization/Structured/JsonStructuredArchive.h"
#include "Log/Log.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/PostProcessComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"

namespace Lumina
{
    using namespace Import::Mesh;

    namespace
    {
        // Blender custom properties arrive as node extras naming collision, render, nav, tag, or a component.
        void ApplyNodeExtras(ECS::FRegistry& Registry, ECS::FEntity Entity, const FSourceSceneNode& Node,
                             CStaticMesh* Mesh, ESceneCollision DefaultCollision)
        {
            FJsonValue Extras = FJsonValue::MakeObject();
            if (!Node.Extras.IsEmpty())
            {
                if (!FJsonValue::Parse(Node.Extras.View(), Extras) || !Extras.IsObject())
                {
                    LOG_WARN("[Import] node '{}' has extras that are not a JSON object", Node.Name);
                    Extras = FJsonValue::MakeObject();
                }
            }

            const FStringView Name(*Node.Name);
            ESceneCollision Collision = Mesh != nullptr ? DefaultCollision : ESceneCollision::None;
            bool bRender = true;
            bool bTrigger = false;
            bool bNav = true;
            if (Name.StartsWith("UCX_"))
            {
                Collision = ESceneCollision::ConvexHull;
                bRender = false;
            }
            else if (Name.StartsWith("COL_"))
            {
                Collision = ESceneCollision::TriangleMesh;
                bRender = false;
            }

            auto IsTrue = [](const FJsonValue& Value)
            {
                return Value.IsBool() ? Value.AsBool() : Value.IsNumber() && Value.AsDouble() != 0.0;
            };

            for (const auto& [Key, Value] : Extras.Members())
            {
                if (Key == "collision" && Value.IsString())
                {
                    const FStringView Kind = Value.AsString();
                    bTrigger = Kind == "trigger";
                    Collision = Kind == "mesh" ? ESceneCollision::TriangleMesh
                              : (Kind == "convex" || bTrigger) ? ESceneCollision::ConvexHull
                              : ESceneCollision::None;
                }
                else if (Key == "render")
                {
                    bRender = IsTrue(Value);
                }
                else if (Key == "nav")
                {
                    bNav = IsTrue(Value);
                }
                else if (Key == "tag" && Value.IsString())
                {
                    ECS::Utils::SetEntityTag(Registry, Entity, FName(Value.AsCString()));
                }
                else if (CStruct* Component = FindComponentStruct(Key.View()))
                {
                    // A Blender custom property holds a nested object only when typed in Python, so a JSON string works too.
                    FJsonValue Fields = Value;
                    if (Value.IsString() && !FJsonValue::Parse(Value.AsString(), Fields))
                    {
                        Fields.Reset();
                    }
                    if (!Fields.IsObject())
                    {
                        LOG_WARN("[Import] node '{}' extra '{}' is not a JSON object", Node.Name, Key.View());
                        continue;
                    }
                    if (void* Data = Component->GetComponentOps()->Emplace(Registry, Entity))
                    {
                        FJsonStructuredArchive::LoadStruct(Fields, Component, Data);
                    }
                }
                else
                {
                    LOG_WARN("[Import] node '{}' extra '{}' names no component or import key", Node.Name, Key.View());
                }
            }

            if (Mesh == nullptr)
            {
                return;
            }
            if (!bRender)
            {
                Registry.Remove<SStaticMeshComponent>(Entity);
            }
            if (Collision == ESceneCollision::None)
            {
                return;
            }

            // Without a body from the extras, the collider brings its own static one.
            SMeshColliderComponent& Collider = Registry.GetOrEmplace<SMeshColliderComponent>(Entity);
            Collider.Mesh = Mesh;
            // Triangle meshes cannot simulate, so a body the extras made dynamic gets a hull instead.
            Collider.bConvex = Collision == ESceneCollision::ConvexHull || Registry.Get<ECS::Read<SRigidBodyComponent>>(Entity).BodyType == EBodyType::Dynamic;
            Collider.bIsTrigger = bTrigger;
            Collider.bAffectsNavigation = bNav && !bTrigger;
        }

        // Luminous efficacy at 555nm, the constant DCC exporters use to convert watts into lumens.
        constexpr float GLuminousEfficacy = 683.0f;

        // Steradians in a sphere; a point light's candela is its lumens spread over all of them.
        constexpr float GSphereSteradians = 4.0f * Math::Pi<float>();

        // SPointLightComponent's own default, which a relative source's strongest lamp maps onto.
        constexpr float GDefaultPunctualIntensity = 10.0f;

        float RelativeShare(float Intensity, float BrightestOfKind)
        {
            return (BrightestOfKind > 0.0f) ? Math::Clamp(Intensity / BrightestOfKind, 0.0f, 1.0f) : 1.0f;
        }

        bool IsSourceLight(ESourceNodeKind Kind)
        {
            return Kind == ESourceNodeKind::PointLight
                || Kind == ESourceNodeKind::SpotLight
                || Kind == ESourceNodeKind::DirectionalLight;
        }

        FVector3 SourceEmitDirection(const FSourceLight& Light)
        {
            const float LengthSq = Math::LengthSquared(Light.LocalDirection);
            return (LengthSq > Math::Epsilon<float>()) ? Math::Normalize(Light.LocalDirection) : FVector3(0.0f, 0.0f, -1.0f);
        }

        // File-local so the importer header does not have to pull in the component headers.
        void AddSceneEnvironment(ECS::FRegistry& Registry, ECS::FEntity Root, const FVector3& WorldColor)
        {
            // A flat fill, since a procedural atmosphere would add a sun and sky gradient nobody asked for.
            SEnvironmentComponent& Environment = Registry.Emplace<SEnvironmentComponent>(Root);
            Environment.bRenderSky   = true;
            Environment.SkyMode      = ESkyMode::SolidColor;
            Environment.SolidSkyColor = WorldColor;

            // Intensity carries the magnitude so the color stays a hue, and the component clamps it.
            const float Ambient = Math::Max(WorldColor.x, Math::Max(WorldColor.y, WorldColor.z));
            SSkyLightComponent& SkyLight = Registry.Emplace<SSkyLightComponent>(Root);
            SkyLight.bAffectsWorld  = true;
            SkyLight.bAmbientFromSky = false;
            SkyLight.AmbientColor   = (Ambient > 0.0f) ? (WorldColor / Ambient) : FVector3(1.0f);
            SkyLight.Intensity      = Math::Clamp(Ambient, 0.0f, 1.0f);

            // Without this the prefab inherits the host world's grade, which Lumina art-directs by default.
            SPostProcessComponent& PostProcess = Registry.Emplace<SPostProcessComponent>(Root);
            PostProcess.bEnabled        = true;
            PostProcess.bInfiniteExtent = true;
            // A default world ships a volume at priority 0 and ties resolve by iteration order, so outrank it.
            PostProcess.Priority        = 100;

            SPostProcessSettings& Settings = PostProcess.Settings;
            Settings.bEnabled             = true;
            Settings.ToneMapper           = EToneMapper::AGX;
            Settings.ExposureCompensation = 0.0f;
            Settings.bAutoExposure        = false;
            Settings.Temperature          = 0.0f;
            Settings.Tint                 = 0.0f;
            Settings.Contrast             = 1.0f;
            Settings.Saturation           = 1.0f;
            Settings.Gamma                = 1.0f;
            Settings.BloomIntensity       = 0.0f;
            Settings.VignetteIntensity    = 0.0f;
            Settings.ChromaticAberration  = 0.0f;
            Settings.FilmGrainIntensity   = 0.0f;
        }
    }

    float CMeshImporter::ConvertDirectionalIntensity(const FSourceLight& Light, float BrightestOfKind) const
    {
        const float Source = Light.Intensity * LightIntensityScale;
        if (LightUnits == ELightImportUnits::Raw)
        {
            return Source;
        }

        if (Light.Units == ESourceLightUnits::Relative)
        {
            return RelativeShare(Light.Intensity, BrightestOfKind) * DirectionalLightCalibration * LightIntensityScale;
        }

        // lux -> W/m^2 -> engine units.
        return (Source / GLuminousEfficacy) * DirectionalLightCalibration;
    }

    float CMeshImporter::ConvertPunctualIntensity(const FSourceLight& Light, float BrightestOfKind) const
    {
        const float Source = Light.Intensity * LightIntensityScale;
        if (LightUnits == ELightImportUnits::Raw)
        {
            return Source;
        }

        if (Light.Units == ESourceLightUnits::Relative)
        {
            return RelativeShare(Light.Intensity, BrightestOfKind) * GDefaultPunctualIntensity * LightIntensityScale;
        }

        // candela -> lumens -> watts -> engine units.
        const float Watts = (Source * GSphereSteradians) / GLuminousEfficacy;
        return Watts * PunctualLightCalibration;
    }

    TStrongObjectPtr<CPrefab> CMeshImporter::BuildScenePrefab(const FFixedString& PackagePath, FStringView PrefabName,
                                             const TVector<CMesh*>& ResourceToMesh) const
    {
        const TVector<FSourceSceneNode>& Nodes = SourceData.SceneNodes;
        if (Nodes.IsEmpty())
        {
            return nullptr;
        }

        // Dropping the rest keeps an exporter's empty grouping nodes from becoming thousands of entities.
        TVector<uint8> bKeep(Nodes.Num(), 0);
        for (int32 i = 0; i < Nodes.Num(); ++i)
        {
            // An empty with user properties is a marker the author placed on purpose, such as a spawn point.
            if (Nodes[i].Kind == ESourceNodeKind::Empty && Nodes[i].Extras.IsEmpty())
            {
                continue;
            }
            // Cameras are always parsed, so a declined camera import drops them here rather than leaving a shell.
            if (Nodes[i].Kind == ESourceNodeKind::Camera && !bImportCameras)
            {
                continue;
            }
            if (IsSourceLight(Nodes[i].Kind) && !bImportLights)
            {
                continue;
            }
            for (int32 Walk = (int32)i; Walk != Constants::kIndexNone && bKeep[Walk] == 0; Walk = Nodes[Walk].ParentIndex)
            {
                bKeep[Walk] = 1;
            }
        }

        size_t KeptCount = 0;
        for (uint8 Keep : bKeep)
        {
            KeptCount += Keep;
        }
        if (KeptCount == 0)
        {
            return nullptr;
        }

        TStrongObjectPtr<CPrefab> Prefab = CFactory::CreateNewOf<CPrefab>(PackagePath);
        if (Prefab == nullptr)
        {
            return nullptr;
        }
        Prefab->SetFlag(OF_NeedsPostLoad);

        ECS::FRegistry& Registry = Prefab->Registry;

        auto MakeEntity = [&Registry](const FName& Name, const FTransform& Transform) -> ECS::FEntity
        {
            const ECS::FEntity Entity = Registry.Create();
            Registry.Emplace<SNameComponent>(Entity, Name);
            Registry.Emplace<STransformComponent>(Entity, Transform);
            Registry.Emplace<SPrefabComponent>(Entity).StableID = ECS::Utils::NewStableID();
            return Entity;
        };

        // A prefab instantiates from a single root, so a source with several top-level nodes gets one.
        size_t RootCount = 0;
        for (int32 i = 0; i < Nodes.Num(); ++i)
        {
            if (bKeep[i] != 0 && Nodes[i].ParentIndex == Constants::kIndexNone)
            {
                ++RootCount;
            }
        }

        ECS::FEntity SharedRoot = ECS::NullEntity;
        if (RootCount != 1)
        {
            SharedRoot = MakeEntity(FName(FFixedString(PrefabName.GetData(), PrefabName.Len())), FTransform());
        }

        TVector<ECS::FEntity> NodeEntities;
        NodeEntities.SetNum(Nodes.Num(), ECS::NullEntity);

        // A directional light stores a world vector rather than deriving one from its transform.
        TVector<FQuat> WorldRotations(Nodes.Num(), FQuat(1.0f, 0.0f, 0.0f, 0.0f));

        bool   bClaimedActiveCamera = false;
        uint32 LightsImported       = 0;

        // A relative source states no absolute unit, so its own brightest light of each kind sets the scale.
        float BrightestDirectional = 0.0f;
        float BrightestPunctual    = 0.0f;
        for (const FSourceSceneNode& Node : Nodes)
        {
            if (Node.Light.Units != ESourceLightUnits::Relative)
            {
                continue;
            }
            if (Node.Kind == ESourceNodeKind::DirectionalLight)
            {
                BrightestDirectional = Math::Max(BrightestDirectional, Node.Light.Intensity);
            }
            else if (IsSourceLight(Node.Kind))
            {
                BrightestPunctual = Math::Max(BrightestPunctual, Node.Light.Intensity);
            }
        }

        for (int32 i = 0; i < Nodes.Num(); ++i)
        {
            const FSourceSceneNode& Node = Nodes[i];

            WorldRotations[i] = (Node.ParentIndex != Constants::kIndexNone)
                ? WorldRotations[Node.ParentIndex] * Node.Rotation
                : Node.Rotation;

            if (bKeep[i] == 0)
            {
                continue;
            }

            FTransform Transform;
            Transform.SetLocation(Node.Translation);
            Transform.SetScale(Node.Scale);

            if (Node.Kind == ESourceNodeKind::Camera && bImportCameras)
            {
                // A glTF camera looks down local -Z, so yawing 180 frames the same view rather than the opposite.
                Transform.SetRotation(Node.Rotation * FQuat(FVector3(0.0f, Math::Pi<float>(), 0.0f)));
            }
            else if (Node.Kind == ESourceNodeKind::SpotLight && bImportLights)
            {
                // A spot lights along the entity's +Z, so the source's own emit axis has to be turned onto it.
                Transform.SetRotation(Node.Rotation * Math::RotationBetween(FVector3(0.0f, 0.0f, 1.0f), SourceEmitDirection(Node.Light)));
            }
            else
            {
                Transform.SetRotation(Node.Rotation);
            }

            const ECS::FEntity Entity = MakeEntity(Node.Name, Transform);
            NodeEntities[i] = Entity;

            const ECS::FEntity Parent = (Node.ParentIndex != Constants::kIndexNone) ? NodeEntities[Node.ParentIndex] : SharedRoot;
            if (Parent != ECS::NullEntity)
            {
                Registry.AttachChild(Entity, Parent);
            }

            switch (Node.Kind)
            {
            case ESourceNodeKind::Mesh:
                {
                    if (Node.MeshSlot < 0 || (size_t)Node.MeshSlot >= static_cast<size_t>(SourceData.MeshSlots.Num()))
                    {
                        break;
                    }
                    const FSourceMeshSlot& Slot = SourceData.MeshSlots[Node.MeshSlot];

                    auto MeshAt = [&ResourceToMesh](int32 Index) -> CMesh*
                    {
                        return (Index >= 0 && (size_t)Index < static_cast<size_t>(ResourceToMesh.Num())) ? ResourceToMesh[Index] : nullptr;
                    };

                    CStaticMesh* Static = Cast<CStaticMesh>(MeshAt(Slot.StaticResource));
                    if (Static != nullptr)
                    {
                        Registry.Emplace<SStaticMeshComponent>(Entity).StaticMesh = Static;
                    }
                    ApplyNodeExtras(Registry, Entity, Node, Static, SceneCollision);
                    if (CSkeletalMesh* Skinned = Cast<CSkeletalMesh>(MeshAt(Slot.SkinnedResource)))
                    {
                        // The bones already put the mesh where its first node is, so an entity under each node takes that back out.
                        const auto Placed = Algo::FindIf(SourceData.MeshInstances, [&Node](const FSourceMeshInstance& Instance) { return (int32)Instance.SlotIndex == Node.MeshSlot; });
                        const FMatrix4 World = Placed != SourceData.MeshInstances.end() ? Placed->WorldTransform : FMatrix4(1.0f);
                        ECS::FEntity Holder = Entity;
                        if (World != FMatrix4(1.0f))
                        {
                            Holder = MakeEntity(FName(FormatAs<FFixedString>("{}_Skin", Node.Name)), FTransform(Math::Inverse(World)));
                            Registry.AttachChild(Holder, Entity);
                        }
                        Registry.Emplace<SSkeletalMeshComponent>(Holder).SkeletalMesh = Skinned;
                    }
                    break;
                }

            case ESourceNodeKind::PointLight:
                {
                    if (!bImportLights)
                    {
                        break;
                    }

                    SPointLightComponent& Light = Registry.Emplace<SPointLightComponent>(Entity);
                    Light.LightColor = Node.Light.Color;
                    Light.Intensity  = ConvertPunctualIntensity(Node.Light, BrightestPunctual);
                    // glTF range 0 means unbounded, which a clustered renderer cannot express.
                    if (Node.Light.Range > 0.0f)
                    {
                        Light.Attenuation = Node.Light.Range;
                    }
                    ++LightsImported;
                    break;
                }

            case ESourceNodeKind::SpotLight:
                {
                    if (!bImportLights)
                    {
                        break;
                    }

                    SSpotLightComponent& Light = Registry.Emplace<SSpotLightComponent>(Entity);
                    Light.LightColor      = Node.Light.Color;
                    Light.Intensity       = ConvertPunctualIntensity(Node.Light, BrightestPunctual);
                    Light.InnerConeAngle  = Math::Degrees(Node.Light.InnerConeAngle);
                    Light.OuterConeAngle  = Math::Degrees(Node.Light.OuterConeAngle);
                    if (Node.Light.Range > 0.0f)
                    {
                        Light.Attenuation = Node.Light.Range;
                    }
                    ++LightsImported;
                    break;
                }

            case ESourceNodeKind::DirectionalLight:
                {
                    if (!bImportLights)
                    {
                        break;
                    }

                    SDirectionalLightComponent& Light = Registry.Emplace<SDirectionalLightComponent>(Entity);
                    Light.Color     = Node.Light.Color;
                    Light.Intensity = ConvertDirectionalIntensity(Node.Light, BrightestDirectional);
                    // The engine stores the TO-LIGHT vector, which is the reverse of where the source emits.
                    Light.Direction = Math::Normalize(Math::Rotate(WorldRotations[i], -SourceEmitDirection(Node.Light)));
                    ++LightsImported;
                    break;
                }

            case ESourceNodeKind::Camera:
                {
                    // A camera node kept only because a mesh hangs off it still reaches this switch.
                    if (!bImportCameras)
                    {
                        break;
                    }

                    SCameraComponent& Camera = Registry.Emplace<SCameraComponent>(Entity);
                    Camera.FOV       = Math::Degrees(Node.Camera.YFov);
                    Camera.NearPlane = Node.Camera.ZNear;
                    if (Node.Camera.ZFar > Node.Camera.ZNear)
                    {
                        Camera.FarPlane = Node.Camera.ZFar;
                    }

                    // Only the first camera claims activation, so a multi-camera source does not fight on spawn.
                    Camera.bAutoActivate = !bClaimedActiveCamera;
                    bClaimedActiveCamera = true;

                    if (Node.Camera.bOrthographic && Node.Camera.OrthoWidth > 0.0f)
                    {
                        Camera.SetOrthographic(Node.Camera.OrthoWidth);
                    }
                    Camera.ApplyCameraProperties();
                    break;
                }

            default:
                break;
            }

            if (Node.Kind != ESourceNodeKind::Mesh)
            {
                ApplyNodeExtras(Registry, Entity, Node, nullptr, ESceneCollision::None);
            }
        }

        if (bCreateSceneEnvironment)
        {
            // The instantiation root is the one entity guaranteed to exist for the life of the instance.
            ECS::FEntity EnvironmentRoot = SharedRoot;
            if (EnvironmentRoot == ECS::NullEntity)
            {
                for (int32 i = 0; i < Nodes.Num(); ++i)
                {
                    if (NodeEntities[i] != ECS::NullEntity && Nodes[i].ParentIndex == Constants::kIndexNone)
                    {
                        EnvironmentRoot = NodeEntities[i];
                        break;
                    }
                }
            }

            if (EnvironmentRoot != ECS::NullEntity)
            {
                AddSceneEnvironment(Registry, EnvironmentRoot, WorldColor);
            }
        }

        LOG_INFO("[Import] scene prefab '{}': {} entities from {} source nodes, {} light(s); relative anchors sun={} punctual={}",
                 *PackagePath, KeptCount + (SharedRoot != ECS::NullEntity ? 1 : 0), Nodes.Num(), LightsImported,
                 BrightestDirectional, BrightestPunctual);

        return Prefab;
    }
}
