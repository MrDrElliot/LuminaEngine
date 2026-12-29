#include "EditorPCH.h"
#include "GLTFImporter.h"

#include "MorphImport.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Containers/StringFormat.h"
#include "Core/Math/SIMD/PackHalf.h"
#include "Core/Math/Transform.h"
#include "Core/Progress/SlowTask.h"
#include "Core/Threading/Atomic.h"
#include "Formats/GltfFile.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Renderer/MeshData.h"
#include "Renderer/SkeletonResource.h"
#include "Renderer/Vertex.h"
#include "Renderer/VertexOps.h"
#include "Renderer/ViewVolume.h"
#include "SourceSceneBuilder.h"

namespace Lumina
{
    using namespace Import;
    using namespace Import::Mesh;

    namespace
    {
        // glTF is right handed with -X as right, so mirroring X keeps forward and up, as the FBX importer does.
        const FMatrix4 kMirrorX = Math::Scale(FMatrix4(1.0f), FVector3(-1.0f, 1.0f, 1.0f));

        FMatrix4 ToEngineSpace(const FMatrix4& Matrix)
        {
            return kMirrorX * Matrix * kMirrorX;
        }

        // Subtracting from or adding to zero, so no component comes out as a negative zero.
        FVector3 ToEngineSpace(const FVector3& Vector)
        {
            return FVector3(-Vector.x, Vector.y, Vector.z) + FVector3(0.0f);
        }

        FQuat ToEngineSpace(const FQuat& Rotation)
        {
            return FQuat(Rotation.w, Rotation.x, 0.0f - Rotation.y, 0.0f - Rotation.z);
        }

        FMatrix4 LocalMatrix(const FGltfFile::FNode& Node)
        {
            return ToEngineSpace(Node.bHasMatrix ? Node.Matrix
                : Math::Scale(Math::Translate(FMatrix4(1.0f), Node.Translation) * Math::ToMatrix4(Node.Rotation), Node.Scale));
        }

        FVector3 ReadColor(const FJsonValue& Value, float Default)
        {
            return FVector3(Value[0].AsFloat(Default), Value[1].AsFloat(Default), Value[2].AsFloat(Default));
        }

        // Works for one import, reading the parsed file into the scene the asset builders take.
        class FGltfConverter
        {
        public:

            FGltfConverter(const CGLTFImporter& InSettings, FGltfFile& InFile, FMeshImportData& InData, FStringView InPath, FScopedSlowTask* Progress)
                : Settings(InSettings)
                , File(InFile)
                , Root(InFile.Root())
                , Data(InData)
                , Path(InPath)
                , Scene(InData, InPath, Progress)
            {
            }

            bool Convert(FString& OutError)
            {
                ReadImages();
                ReadMaterials();

                Scene.Step(0.15f, "Discovering scene...");
                ReadScene();
                ReadSkins();
                HangBlendShapes();
                ReadAnimations();
                if (File.HasInvalidReference())
                {
                    OutError = FGltfFile::kInvalidReference;
                    return false;
                }

                Scene.Step(0.10f, "Reading geometry...");
                if (!ReadMeshes())
                {
                    OutError = FGltfFile::kAccessorPastEnd;
                    return false;
                }

                LOG_INFO("[glTF] '{}': {} nodes, {} mesh instances -> {} unique meshes, {} materials, {} images.",
                         Scene.SourceName(), Data.SourceNodeCount, Data.MeshInstances.Num(), Data.Resources.Num(), Data.Materials.Num(), Data.Images.Num());
                return true;
            }

        private:

            void ReadImages()
            {
                const TSpan<const FJsonValue> Images = Root["images"].AsArray();
                ImageSlots.SetNum(Images.Num(), Constants::kIndexNone);
                Data.Images.Reserve(Images.Num());

                for (int32 i = 0; i < Images.Num(); ++i)
                {
                    const FStringView Uri = Images[i]["uri"].AsString();

                    FSourceImage Image;
                    if (!Uri.IsEmpty() && !GltfUri::IsData(Uri))
                    {
                        Image.Key = FFixedString(Uri);
                        Image.ResolvedPath = Scene.PathBesideSource(GltfUri::DecodePath(Uri).View());
                        // Some exporters write a name that holds a percent sign without escaping it.
                        if (Uri.Contains('%') && !Paths::Exists(Image.ResolvedPath))
                        {
                            Image.ResolvedPath = Scene.PathBesideSource(Uri);
                        }
                        ImageSlots[i] = Scene.AddImage(Move(Image));
                        continue;
                    }

                    const FStringView Name = Images[i]["name"].AsString();
                    Image.Key = CleanSourceName(Name.IsEmpty() ? Scene.UnnamedSource("Image_", i).View() : Name);
                    if (GltfUri::IsData(Uri))
                    {
                        if (!GltfUri::DecodeData(Uri, Image.OwnedBytes))
                        {
                            LOG_WARN("[glTF] image {} has a data URI this importer cannot decode; skipping.", i);
                            continue;
                        }
                        Image.AdoptOwnedBytes();
                    }
                    else
                    {
                        const TSpan64<const uint8> Bytes = File.ViewBytes(File.Reference(Images[i]["bufferView"], Root["bufferViews"]));
                        Image.Bytes = TSpan<const uint8>(Bytes.GetData(), IntCastChecked<int32>(Bytes.Num()));
                    }

                    if (Image.Bytes.IsEmpty())
                    {
                        LOG_WARN("[glTF] image {} has no readable payload; skipping.", i);
                        continue;
                    }
                    ImageSlots[i] = Scene.AddImage(Move(Image));
                }
            }

            EImportSampler ReadSampler(const FJsonValue& Sampler) const
            {
                constexpr int32 kNearest        = 9728;
                constexpr int32 kClampToEdge    = 33071;
                constexpr int32 kMirroredRepeat = 33648;

                // Only the magnification filter separates point from linear, since the stock set is always trilinear.
                const bool bPoint = Sampler["magFilter"].AsInt32() == kNearest;

                // U wins, since a clamped and repeating pair is nearly always a gradient or atlas strip.
                switch (Sampler["wrapS"].AsInt32())
                {
                case kClampToEdge:    return bPoint ? EImportSampler::PointClamp : EImportSampler::LinearClamp;
                case kMirroredRepeat: return EImportSampler::LinearMirror;
                default:              return bPoint ? EImportSampler::PointWrap : EImportSampler::LinearWrap;
                }
            }

            // Fills Slot's mapping and filtering from a texture reference, and returns its image.
            int32 ReadTexture(const FJsonValue& Info, EMaterialTextureSlot Slot, FMeshImportMaterial& Out)
            {
                const FJsonValue& Transform = Info["extensions"]["KHR_texture_transform"];
                FTextureUVTransform& Mapping = Out.UVTransforms[static_cast<size_t>(Slot)];
                Mapping.TexCoordSet = static_cast<uint32>(Transform["texCoord"].AsInt32(Info["texCoord"].AsInt32()));
                Mapping.Offset      = FVector2(Transform["offset"][0].AsFloat(0.0f), Transform["offset"][1].AsFloat(0.0f));
                Mapping.Scale       = FVector2(Transform["scale"][0].AsFloat(1.0f), Transform["scale"][1].AsFloat(1.0f));
                Mapping.Rotation    = Transform["rotation"].AsFloat(0.0f);

                const FJsonValue& Textures = Root["textures"];
                const int32 Index = File.Reference(Info["index"], Textures);
                if (Index == Constants::kIndexNone)
                {
                    return Constants::kIndexNone;
                }

                const FJsonValue& Texture = Textures[Index];
                if (const int32 Sampler = File.Reference(Texture["sampler"], Root["samplers"]); Sampler != Constants::kIndexNone)
                {
                    Out.Samplers[static_cast<size_t>(Slot)] = ReadSampler(Root["samplers"][Sampler]);
                }

                const FJsonValue& Extensions = Texture["extensions"];
                for (const FJsonValue* Source : { &Texture["source"], &Extensions["KHR_texture_basisu"]["source"], &Extensions["EXT_texture_webp"]["source"] })
                {
                    if (const int32 Image = File.Reference(*Source, Root["images"]); Image != Constants::kIndexNone)
                    {
                        return ImageSlots[Image];
                    }
                }
                return Constants::kIndexNone;
            }

            // Reported per material, since glass importing as opaque plastic looks like a broken import.
            static void WarnAboutLostEffects(const FJsonValue& Extensions, FStringView MaterialName)
            {
                struct FEffect
                {
                    FStringView Extension;
                    FStringView Name;
                };
                static constexpr FEffect kEffects[] =
                {
                    { "KHR_materials_transmission", "transmission" },
                    { "KHR_materials_volume",       "volume" },
                    { "KHR_materials_sheen",        "sheen" },
                    { "KHR_materials_iridescence",  "iridescence" },
                    { "KHR_materials_anisotropy",   "anisotropy" },
                };

                FString Lost;
                for (const FEffect& Effect : kEffects)
                {
                    if (Extensions.Find(Effect.Extension) != nullptr)
                    {
                        Lost.Append(Lost.IsEmpty() ? "" : ", ").Append(Effect.Name);
                    }
                }
                if (!Lost.IsEmpty())
                {
                    LOG_WARN("[glTF] Material '{}' uses {}, which the engine's Lit shading model cannot represent. "
                             "Imported as standard metallic-roughness; those effects are lost.", MaterialName, Lost);
                }
            }

            void ReadMaterials()
            {
                const TSpan<const FJsonValue> Materials = Root["materials"].AsArray();
                Data.Materials.Reserve(Materials.Num());

                for (int32 i = 0; i < Materials.Num(); ++i)
                {
                    const FJsonValue& Source     = Materials[i];
                    const FJsonValue& Extensions = Source["extensions"];
                    const FJsonValue& Surface    = Source["pbrMetallicRoughness"];
                    const FJsonValue& Clearcoat  = Extensions["KHR_materials_clearcoat"];
                    const FStringView Name       = Source["name"].AsString();
                    const FStringView AlphaMode  = Source["alphaMode"].AsString();

                    FMeshImportMaterial Material;
                    Material.Name            = Name.IsEmpty() ? FString(Scene.UnnamedSource("Mat", i)) : FString(Name);
                    Material.BaseColorFactor = FVector4(ReadColor(Surface["baseColorFactor"], 1.0f), Surface["baseColorFactor"][3].AsFloat(1.0f));
                    Material.MetallicFactor  = Surface["metallicFactor"].AsFloat(1.0f);
                    Material.RoughnessFactor = Surface["roughnessFactor"].AsFloat(1.0f);
                    Material.EmissiveColor   = ReadColor(Source["emissiveFactor"], 0.0f) * Extensions["KHR_materials_emissive_strength"]["emissiveStrength"].AsFloat(1.0f);

                    Material.BaseColorImage         = ReadTexture(Surface["baseColorTexture"], EMaterialTextureSlot::BaseColor, Material);
                    Material.MetallicRoughnessImage = ReadTexture(Surface["metallicRoughnessTexture"], EMaterialTextureSlot::MetallicRoughness, Material);
                    Material.NormalImage            = ReadTexture(Source["normalTexture"], EMaterialTextureSlot::Normal, Material);
                    Material.OcclusionImage         = ReadTexture(Source["occlusionTexture"], EMaterialTextureSlot::Occlusion, Material);
                    Material.EmissiveImage          = ReadTexture(Source["emissiveTexture"], EMaterialTextureSlot::Emissive, Material);

                    Material.AlphaMode         = AlphaMode == "MASK" ? EImportAlphaMode::Mask : AlphaMode == "BLEND" ? EImportAlphaMode::Blend : EImportAlphaMode::Opaque;
                    Material.AlphaCutoff       = Source["alphaCutoff"].AsFloat(0.5f);
                    Material.bTwoSided         = Source["doubleSided"].AsBool();
                    Material.bUnlit            = Extensions.Find("KHR_materials_unlit") != nullptr;
                    Material.NormalScale       = Source["normalTexture"]["scale"].AsFloat(1.0f);
                    Material.OcclusionStrength = Source["occlusionTexture"]["strength"].AsFloat(1.0f);

                    Material.IOR                = Extensions["KHR_materials_ior"]["ior"].AsFloat(1.5f);
                    Material.SpecularFactor     = Extensions["KHR_materials_specular"]["specularFactor"].AsFloat(1.0f);
                    Material.ClearcoatFactor    = Clearcoat["clearcoatFactor"].AsFloat(0.0f);
                    Material.ClearcoatRoughness = Clearcoat["clearcoatRoughnessFactor"].AsFloat(0.0f);

                    WarnAboutLostEffects(Extensions, Material.Name.View());
                    Scene.AddMaterial(Move(Material), Settings.bDeduplicateMaterials);
                }
            }

            void ReadLight(int32 Node, int32 Index)
            {
                const FJsonValue& Source = File.Lights()[Index];
                const FStringView Type = Source["type"].AsString();
                const ESourceNodeKind Kind = Type == "directional" ? ESourceNodeKind::DirectionalLight
                                           : Type == "point"       ? ESourceNodeKind::PointLight
                                           : Type == "spot"        ? ESourceNodeKind::SpotLight : ESourceNodeKind::Empty;

                FSourceLight Light;
                Light.Color          = ReadColor(Source["color"], 1.0f);
                Light.Intensity      = Source["intensity"].AsFloat(1.0f);
                Light.Range          = Source["range"].AsFloat(0.0f);
                Light.InnerConeAngle = Source["spot"]["innerConeAngle"].AsFloat(0.0f);
                Light.OuterConeAngle = Source["spot"]["outerConeAngle"].AsFloat(Math::Radians(45.0f));
                Scene.AddLight(Node, SourceNameOr(Source["name"].AsString(), "Light", Index), Kind, Light);
            }

            static FSourceCamera ReadCamera(const FJsonValue& Source)
            {
                FSourceCamera Camera;
                const FJsonValue* Orthographic = Source.Find("orthographic");
                const FJsonValue& Lens = Orthographic != nullptr ? *Orthographic : Source["perspective"];
                Camera.bOrthographic = Orthographic != nullptr;
                // Half the width in the file, where the engine's spans the whole viewport.
                Camera.OrthoWidth    = Lens["xmag"].AsFloat(0.0f) * 2.0f;
                Camera.YFov          = Lens["yfov"].AsFloat(Camera.YFov);
                Camera.ZNear         = Lens["znear"].AsFloat(Camera.ZNear);
                Camera.ZFar          = Lens["zfar"].AsFloat(0.0f);
                return Camera;
            }

            int32 AddSceneNode(int32 Index, int32 Parent, const FMatrix4& World)
            {
                const FGltfFile::FNode& Source = File.Nodes()[Index];

                FSourceSceneNode Node;
                Node.Name        = SourceNameOr(Source.Name, "Node", Index);
                Node.ParentIndex = Parent;
                if (Source.bHasMatrix)
                {
                    // glTF requires a node matrix to split into these three, so nothing is lost.
                    const FTransform Local(LocalMatrix(Source));
                    Node.Translation = Local.GetLocation();
                    Node.Rotation    = Local.GetRotation();
                    Node.Scale       = Local.GetScale();
                }
                else
                {
                    Node.Translation = ToEngineSpace(Source.Translation);
                    Node.Rotation    = ToEngineSpace(Source.Rotation);
                    Node.Scale       = Source.Scale;
                }
                if (const FJsonValue* Extras = Root["nodes"][Index].Find("extras"))
                {
                    Node.Extras = Extras->ToString();
                }
                if (Source.Camera != Constants::kIndexNone && Source.Mesh == Constants::kIndexNone && Source.Light == Constants::kIndexNone)
                {
                    Node.Kind   = ESourceNodeKind::Camera;
                    Node.Camera = ReadCamera(Root["cameras"][Source.Camera]);
                }

                const int32 Added = Scene.AddNode(Move(Node));
                NodeVisitOrder.Add(Index);
                if (Source.Mesh != Constants::kIndexNone)
                {
                    Scene.PlaceMesh(Added, Source.Mesh, World);
                }
                if (Source.Light != Constants::kIndexNone)
                {
                    ReadLight(Added, Source.Light);
                }
                return Added;
            }

            void ReadScene()
            {
                struct FPending
                {
                    int32    Node;
                    int32    Parent;
                    FMatrix4 ParentWorld;
                };

                const TVector<FGltfFile::FNode>& Nodes = File.Nodes();
                Data.SceneNodes.Reserve(Nodes.Num());
                Data.MeshInstances.Reserve(Nodes.Num());

                const FJsonValue& Scenes = Root["scenes"];
                const int32 Default = Math::Max(File.Reference(Root["scene"], Scenes), 0);
                TVector<FPending> Stack;
                for (int32 s = 0; s < Scenes.Num(); ++s)
                {
                    if (!Settings.bImportAllScenes && s != Default)
                    {
                        continue;
                    }

                    for (const FJsonValue& Top : Scenes[s]["nodes"].AsArray())
                    {
                        if (const int32 Node = File.Reference(Top, Root["nodes"]); Node != Constants::kIndexNone)
                        {
                            Stack.Emplace(Node, Constants::kIndexNone, FMatrix4(1.0f));
                        }
                    }

                    while (!Stack.IsEmpty())
                    {
                        const FPending Entry = Stack.Last();
                        Stack.Pop();

                        const FMatrix4 World = Entry.ParentWorld * LocalMatrix(Nodes[Entry.Node]);
                        const int32 Added = AddSceneNode(Entry.Node, Entry.Parent, World);
                        for (const int32 Child : Nodes[Entry.Node].Children)
                        {
                            Stack.Emplace(Child, Added, World);
                        }
                    }
                }

                // Meshes made of the same accessors and materials are one mesh, which is settled without reading a vertex.
                Scene.FinishScene(File.Meshes().Num(), Settings.bDeduplicateMeshes, [this](int32 Mesh, FSourceKey& Key)
                {
                    for (const FGltfFile::FPrimitive& Primitive : File.Meshes()[Mesh].Primitives)
                    {
                        Key.Append({ static_cast<uint32>(Primitive.Mode), static_cast<uint32>(Primitive.Indices),
                                     static_cast<uint32>(Scene.MaterialSlot(Primitive.Material)), static_cast<uint32>(Primitive.Attributes.Num()) });
                        for (const FGltfFile::FTarget& Target : Primitive.Targets)
                        {
                            Key.Append({ static_cast<uint32>(Target.Positions), static_cast<uint32>(Target.Normals) });
                        }
                        for (const FGltfFile::FAttribute& Attribute : Primitive.Attributes)
                        {
                            const uint64 Semantic = Containers::HashBytes(Attribute.Semantic.GetData(), static_cast<size_t>(Attribute.Semantic.Len()));
                            Key.Append({ static_cast<uint32>(Semantic), static_cast<uint32>(Semantic >> 32), static_cast<uint32>(Attribute.Set), static_cast<uint32>(Attribute.Accessor) });
                        }
                    }
                });
            }

            FMatrix4 WorldMatrix(int32 Node) const
            {
                FMatrix4 World(1.0f);
                for (; Node != Constants::kIndexNone; Node = File.Nodes()[Node].Parent)
                {
                    World = LocalMatrix(File.Nodes()[Node]) * World;
                }
                return World;
            }

            void ReadSkins()
            {
                const TSpan<const FJsonValue> Skins = Root["skins"].AsArray();
                Data.Skeletons.Reserve(Skins.Num());
                for (int32 s = 0; s < Skins.Num(); ++s)
                {
                    TVector<int32> Joints;
                    // A mesh is bound by the first skeleton, so what hangs from a node looks its bones up there as well.
                    THashMap<int32, int32> OtherJoints;
                    THashMap<int32, int32>& NodeToJoint = s == 0 ? NodeToBone : OtherJoints;
                    for (const FJsonValue& Joint : Skins[s]["joints"].AsArray())
                    {
                        if (const int32 Node = File.Reference(Joint, Root["nodes"]); Node != Constants::kIndexNone)
                        {
                            NodeToJoint.TryAdd(Node, Joints.Num());
                            Joints.Add(Node);
                        }
                    }

                    // Joints past the matrices the file supplies bind at identity.
                    TVector<FMatrix4> InverseBind(Joints.Num(), FMatrix4(1.0f));
                    if (const int32 Accessor = File.Reference(Skins[s]["inverseBindMatrices"], Root["accessors"]); Accessor != Constants::kIndexNone)
                    {
                        const int32 Supplied = Math::Min(File.Count(Accessor), Joints.Num());
                        File.ReadFloats(Accessor, reinterpret_cast<float*>(InverseBind.GetData()), Supplied, 16);
                    }

                    TUniquePtr<FSkeletonResource> Skeleton = MakeUnique<FSkeletonResource>();
                    Skeleton->Name = SourceNameOr(Skins[s]["name"].AsString(), "Skeleton", s);
                    Skeleton->Bones.Reserve(Joints.Num());
                    for (int32 j = 0; j < Joints.Num(); ++j)
                    {
                        const FGltfFile::FNode& Node = File.Nodes()[Joints[j]];
                        const int32* Parent = NodeToJoint.Find(Node.Parent);

                        FSkeletonResource::FBoneInfo& Bone = Skeleton->Bones.AddDefaultedGetRef();
                        Bone.Name           = SourceNameOr(Node.Name, "Bone", Joints[j]);
                        Bone.ParentIndex    = Parent != nullptr ? *Parent : Constants::kIndexNone;
                        Bone.LocalTransform = LocalMatrix(Node);
                        Bone.InvBindMatrix  = ToEngineSpace(InverseBind[j]);

                        // glTF applies every ancestor of a joint, joint or not, so an axis-fix armature above the root joint lands on that bone.
                        if (Parent == nullptr && Node.Parent != Constants::kIndexNone)
                        {
                            const FTransform World(WorldMatrix(Node.Parent));
                            Bone.LocalTransform = World.GetMatrix() * Bone.LocalTransform;
                            RootJointParents.TryAdd(Joints[j], World);
                        }
                        Skeleton->BoneNameToIndex[Bone.Name] = j;
                    }

                    Skeleton->BuildBindPoseCache();
                    Data.Skeletons.Add(Move(Skeleton));
                }
            }

            // Makes a bone of a node and of everything above it that is not one yet.
            int32 AddNodeBone(FSkeletonResource& Skeleton, int32 Node)
            {
                if (Node == Constants::kIndexNone)
                {
                    return Constants::kIndexNone;
                }
                if (const int32* Known = NodeToBone.Find(Node))
                {
                    return *Known;
                }

                const int32 Parent = AddNodeBone(Skeleton, File.Nodes()[Node].Parent);
                const int32 Index  = Skeleton.Bones.Num();
                FSkeletonResource::FBoneInfo& Bone = Skeleton.Bones.AddDefaultedGetRef();
                Bone.Name           = SourceNameOr(File.Nodes()[Node].Name, "Bone", Node);
                Bone.ParentIndex    = Parent;
                Bone.LocalTransform = LocalMatrix(File.Nodes()[Node]);
                Bone.InvBindMatrix  = Math::Inverse(WorldMatrix(Node));
                Skeleton.BoneNameToIndex[Bone.Name] = Index;
                NodeToBone.TryAdd(Node, Index);
                return Index;
            }

            // Every mesh that has blend shapes but no skin hangs from the node that places it.
            void HangBlendShapes()
            {
                HangsFrom.SetNum(File.Meshes().Num(), Constants::kIndexNone);
                for (const int32 Index : Scene.UniqueMeshes())
                {
                    const FGltfFile::FMesh& Mesh = File.Meshes()[Index];
                    const bool  bNeedsBone = Settings.bImportBlendShapes && !Mesh.TargetNames.IsEmpty() && !Algo::AnyOf(Mesh.Primitives, IsSkinned);
                    const int32 Placed     = bNeedsBone ? Scene.FirstPlacement(Index) : Constants::kIndexNone;
                    if (Placed == Constants::kIndexNone)
                    {
                        continue;
                    }
                    if (Data.Skeletons.IsEmpty())
                    {
                        Data.Skeletons.AddGetRef(MakeUnique<FSkeletonResource>())->Name = FName(*(FString(Scene.SourceName()) + "_Skeleton"));
                    }
                    HangsFrom[Index] = NodeVisitOrder[Placed];
                    AddNodeBone(*Data.Skeletons[0], HangsFrom[Index]);
                    Data.Skeletons[0]->BuildBindPoseCache();
                }
            }

            TVector<FName> MorphNames(const FGltfFile::FMesh& Mesh) const
            {
                FMorphTargetSet Named;
                TVector<FName>  Names;
                for (int32 t = 0; t < Mesh.TargetNames.Num(); ++t)
                {
                    Names.Add(Named.MakeUniqueName(MorphTargetName(Mesh.TargetNames[t], static_cast<uint32>(t))));
                    Named.Targets.AddDefaultedGetRef().Name = Names.Last();
                }
                return Names;
            }

            void ReadAnimations()
            {
                const TSpan<const FJsonValue> Animations = Root["animations"].AsArray();
                Data.Animations.Reserve(Animations.Num());
                for (const FJsonValue& Animation : Animations)
                {
                    TUniquePtr<FAnimationResource> Clip = MakeUnique<FAnimationResource>();
                    Clip->Name = FName(Animation["name"].AsString());
                    Clip->Channels.Reserve(Animation["channels"].Num());
                    for (const FJsonValue& Channel : Animation["channels"].AsArray())
                    {
                        ReadChannel(Channel, Animation["samplers"], *Clip);
                    }
                    Data.Animations.Add(Move(Clip));
                }
            }

            void ReadChannel(const FJsonValue& Source, const FJsonValue& Samplers, FAnimationResource& Clip)
            {
                using EPath = FAnimationChannel::ETargetPath;

                const FStringView Target = Source["target"]["path"].AsString();
                const int32 Node    = File.Reference(Source["target"]["node"], Root["nodes"]);
                const int32 Sampler = File.Reference(Source["sampler"], Samplers);
                const bool  bWeights = Target == "weights";
                if (Node == Constants::kIndexNone || Sampler == Constants::kIndexNone || (!bWeights && Target != "translation" && Target != "rotation" && Target != "scale"))
                {
                    return;
                }

                const int32 Times  = File.Reference(Samplers[Sampler]["input"], Root["accessors"]);
                const int32 Values = File.Reference(Samplers[Sampler]["output"], Root["accessors"]);
                if (Times == Constants::kIndexNone || Values == Constants::kIndexNone)
                {
                    return;
                }

                // A cubic key is stored as its incoming tangent, value and outgoing tangent.
                const bool  bCubic = Samplers[Sampler]["interpolation"].AsString() == "CUBICSPLINE";
                const int32 Stride = bCubic ? 3 : 1;
                if (bWeights)
                {
                    ReadWeights(File.Nodes()[Node].Mesh, Times, Values, bCubic, Clip);
                    return;
                }

                const int32 Keys   = Math::Min(File.Count(Times), File.Count(Values) / Stride);
                if (Keys == 0)
                {
                    return;
                }

                const EPath TargetPath = Target == "translation" ? EPath::Translation : Target == "rotation" ? EPath::Rotation : EPath::Scale;
                const int32 Width = TargetPath == EPath::Rotation ? 4 : 3;
                TVector<float> Raw(Keys * Stride * Width);
                File.ReadFloats(Values, Raw.GetData(), Keys * Stride, Width);

                FAnimationChannel Channel;
                Channel.TargetBone = SourceNameOr(File.Nodes()[Node].Name, "Bone", Node);
                Channel.TargetPath = TargetPath;
                Channel.Timestamps.SetNum(Keys);
                File.ReadFloats(Times, Channel.Timestamps.GetData(), Keys, 1);

                // A root joint's keys take its non-joint parent as the bone did, each channel on its own since that parent scales uniformly.
                const FTransform* RootParent = RootJointParents.Find(Node);
                const FTransform Parent = RootParent != nullptr ? *RootParent : FTransform();
                for (int32 i = 0; i < Keys; ++i)
                {
                    const float* Key = Raw.GetData() + (i * Stride + (bCubic ? 1 : 0)) * Width;
                    switch (TargetPath)
                    {
                    case EPath::Translation:
                        Channel.Translations.Add(Parent.GetLocation() + Parent.GetRotation() * (Parent.GetScale() * ToEngineSpace(FVector3(Key[0], Key[1], Key[2]))));
                        break;
                    case EPath::Rotation:
                        Channel.Rotations.Add(Parent.GetRotation() * ToEngineSpace(FQuat(Key[3], Key[0], Key[1], Key[2])));
                        break;
                    default:
                        Channel.Scales.Add(Parent.GetScale() * FVector3(Key[0], Key[1], Key[2]));
                        break;
                    }
                }

                Clip.Duration = Math::Max(Clip.Duration, Channel.Timestamps.Last());
                Clip.Channels.Add(Move(Channel));
            }

            // Every key holds a weight for each blend shape in turn, and a cubic one has all of its tangents around them.
            void ReadWeights(int32 Mesh, int32 TimesAccessor, int32 ValuesAccessor, bool bCubic, FAnimationResource& Clip) const
            {
                const TVector<FName> Names  = Mesh != Constants::kIndexNone && Settings.bImportBlendShapes ? MorphNames(File.Meshes()[Mesh]) : TVector<FName>();
                const int32          Shapes = Names.Num();
                const int32          Stride = Shapes * (bCubic ? 3 : 1);
                const int32          Keys   = Shapes > 0 ? Math::Min(File.Count(TimesAccessor), File.Count(ValuesAccessor) / Stride) : 0;
                if (Keys == 0)
                {
                    return;
                }

                TVector<float> Times(Keys);
                TVector<float> Values(Keys * Stride);
                TVector<float> Weights(Keys);
                File.ReadFloats(TimesAccessor, Times.GetData(), Keys, 1);
                File.ReadFloats(ValuesAccessor, Values.GetData(), Keys * Stride, 1);
                for (int32 Shape = 0; Shape < Shapes; ++Shape)
                {
                    for (int32 Key = 0; Key < Keys; ++Key)
                    {
                        Weights[Key] = Values[Key * Stride + (bCubic ? Shapes : 0) + Shape];
                    }
                    AddMorphCurve(Clip, Names[Shape], Times, Weights);
                }
                Clip.Duration = Math::Max(Clip.Duration, Times.Last());
            }

            bool ReadMeshes()
            {
                for (const int32 Mesh : Scene.UniqueMeshes())
                {
                    Data.bHasVertexColors |= Algo::AnyOf(File.Meshes()[Mesh].Primitives, [](const FGltfFile::FPrimitive& Primitive)
                    {
                        return IsGeometry(Primitive) && Primitive.Find("COLOR") != Constants::kIndexNone;
                    });
                }

                TAtomic<bool> bIndicesFit{true};
                Scene.BuildMeshes([this](int32 Mesh) { return File.Meshes()[Mesh].Name; },
                    [&](int32 Index, FStringView MeshName, FMeshResource& Static, FMeshResource& Skinned)
                    {
                        const FGltfFile::FMesh& Mesh = File.Meshes()[Index];
                        const int32 Hangs = HangsFrom[Index];
                        ReserveMesh(Mesh, Static, Skinned, Hangs != Constants::kIndexNone);

                        const TVector<FName> Shapes = Settings.bImportBlendShapes ? MorphNames(Mesh) : TVector<FName>();
                        TVector<float> Scratch;
                        for (const FGltfFile::FPrimitive& Primitive : Mesh.Primitives)
                        {
                            if (!IsGeometry(Primitive))
                            {
                                continue;
                            }

                            FMeshResource& Resource = IsSkinned(Primitive) || Hangs != Constants::kIndexNone ? Skinned : Static;
                            FFixedString SurfaceName(MeshName);
                            if (Mesh.Primitives.Num() > 1)
                            {
                                SurfaceName.Append("_").Append(Format("{}", Resource.GetNumSurfaces()));
                            }
                            if (!ReadPrimitive(Primitive, SurfaceName, Shapes, Resource, Scratch))
                            {
                                bIndicesFit = false;
                            }
                        }
                        if (Hangs != Constants::kIndexNone && Skinned.GetNumVertices() > 0)
                        {
                            BindToBone(Skinned, *NodeToBone.Find(Hangs), WorldMatrix(Hangs));
                        }
                    });
                return bIndicesFit;
            }

            static bool IsGeometry(const FGltfFile::FPrimitive& Primitive)
            {
                return Primitive.Mode == FGltfFile::kTriangles && Primitive.Find("POSITION") != Constants::kIndexNone;
            }

            static bool IsSkinned(const FGltfFile::FPrimitive& Primitive)
            {
                return Primitive.Find("JOINTS") != Constants::kIndexNone && Primitive.Find("WEIGHTS") != Constants::kIndexNone;
            }

            void ReserveMesh(const FGltfFile::FMesh& Mesh, FMeshResource& Static, FMeshResource& Skinned, bool bAllSkinned) const
            {
                for (FMeshResource* Resource : { &Static, &Skinned })
                {
                    int32 Vertices = 0;
                    int32 Indices  = 0;
                    for (const FGltfFile::FPrimitive& Primitive : Mesh.Primitives)
                    {
                        if (IsGeometry(Primitive) && (bAllSkinned || IsSkinned(Primitive)) == Resource->bSkinnedMesh)
                        {
                            const int32 Count = File.Count(Primitive.Find("POSITION"));
                            Vertices += Count;
                            Indices  += Primitive.Indices != Constants::kIndexNone ? File.Count(Primitive.Indices) : Count;
                        }
                    }
                    Resource->ReserveVertices(Vertices);
                    Resource->Indices.Reserve(Indices);
                }
            }

            void ReadUVs(int32 Accessor, uint32* Out, int32 Count, TVector<float>& Scratch) const
            {
                Scratch.SetNum(Count * 2);
                File.ReadFloats(Accessor, Scratch.GetData(), Count, 2);
                SIMD::PackHalf2x16Array(Scratch.GetData(), Out, static_cast<uint32>(Count));
            }

            void ReadTargets(const FGltfFile::FPrimitive& Primitive, const TVector<FName>& Shapes, int32 Base, int32 Count, FMeshResource& Resource) const
            {
                FMorphTargetSet Morphs;
                Morphs.NumVertices = static_cast<uint32>(Count);
                TVector<FVector3> Positions(Count);
                TVector<FVector3> Normals(Count);
                const auto Read = [&](int32 Accessor, TVector<FVector3>& Out)
                {
                    Algo::Fill(Out, FVector3(0.0f));
                    if (Accessor != Constants::kIndexNone)
                    {
                        File.ReadFloats(Accessor, &Out[0].x, Count, 3);
                    }
                };

                for (int32 t = 0; t < Math::Min(Primitive.Targets.Num(), Shapes.Num()); ++t)
                {
                    Read(Primitive.Targets[t].Positions, Positions);
                    Read(Primitive.Targets[t].Normals, Normals);
                    TVector<FMorphOffset> Offsets;
                    for (int32 i = 0; i < Count; ++i)
                    {
                        if (Positions[i] != FVector3(0.0f) || Normals[i] != FVector3(0.0f))
                        {
                            Offsets.Add({ static_cast<uint32>(i), ToEngineSpace(Positions[i]), ToEngineSpace(Normals[i]) });
                        }
                    }
                    FMorphTarget& Target = Morphs.Targets.AddDefaultedGetRef();
                    Target.Name = Shapes[t];
                    Target.Frames.AddDefaultedGetRef().Pack(Move(Offsets));
                }
                Resource.Morphs.Append(Morphs, static_cast<uint32>(Base));
            }

            // Appends one primitive as a surface, and returns false when its indices leave its vertices.
            bool ReadPrimitive(const FGltfFile::FPrimitive& Primitive, const FFixedString& SurfaceName, const TVector<FName>& Shapes, FMeshResource& Resource, TVector<float>& Scratch) const
            {
                const int32 Position = Primitive.Find("POSITION");
                const int32 Count    = File.Count(Position);
                const int32 Base     = Resource.GetNumVertices();
                const int32 First    = Resource.GetNumIndices();
                if (Count == 0)
                {
                    return true;
                }
                Resource.ResizeVertices(Base + Count);

                FVector3* const Positions = Resource.Positions.GetData() + Base;
                File.ReadFloats(Position, &Positions->x, Count, 3);
                for (int32 i = 0; i < Count; ++i)
                {
                    Positions[i] = ToEngineSpace(Positions[i]);
                }

                uint32* const Normals = Resource.Normals.GetData() + Base;
                if (const int32 Accessor = Primitive.Find("NORMAL"); Accessor != Constants::kIndexNone)
                {
                    Scratch.SetNum(Count * 3);
                    File.ReadFloats(Accessor, Scratch.GetData(), Count, 3);
                    FVector3* const Vectors = reinterpret_cast<FVector3*>(Scratch.GetData());
                    for (int32 i = 0; i < Count; ++i)
                    {
                        Vectors[i] = Math::Normalize(ToEngineSpace(Vectors[i]));
                    }
                    VertexOps::PackNormals(Vectors, Normals, static_cast<size_t>(Count));
                }
                else
                {
                    Algo::Fill(Normals, Normals + Count, PackNormal(FViewVolume::UpAxis));
                }

                uint32* const UVs  = Resource.UVs.GetData() + Base;
                uint32* const UVs1 = Resource.UVs1.GetData() + Base;
                if (const int32 Accessor = Primitive.Find("TEXCOORD"); Accessor != Constants::kIndexNone)
                {
                    ReadUVs(Accessor, UVs, Count, Scratch);
                }
                if (const int32 Accessor = Primitive.Find("TEXCOORD", 1); Accessor != Constants::kIndexNone)
                {
                    ReadUVs(Accessor, UVs1, Count, Scratch);
                }
                else
                {
                    // A material asking for set 1 then renders like set 0 rather than one texel.
                    Memory::Memcpy(UVs1, UVs, static_cast<size_t>(Count) * sizeof(uint32));
                }

                uint32* const Colors = Resource.Colors.GetData() + Base;
                if (const int32 Accessor = Primitive.Find("COLOR"); Accessor != Constants::kIndexNone)
                {
                    const bool bHasAlpha = File.Components(Accessor) >= 4;
                    Scratch.SetNum(Count * 4);
                    File.ReadFloats(Accessor, Scratch.GetData(), Count, 4);
                    for (int32 i = 0; i < Count; ++i)
                    {
                        const float* Color = Scratch.GetData() + i * 4;
                        Colors[i] = PackColor(FVector4(Color[0], Color[1], Color[2], bHasAlpha ? Color[3] : 1.0f));
                    }
                }
                else
                {
                    Algo::Fill(Colors, Colors + Count, 0xFFFFFFFFu);
                }

                if (Resource.bSkinnedMesh)
                {
                    ReadTargets(Primitive, Shapes, Base, Count, Resource);
                }
                if (IsSkinned(Primitive))
                {
                    Scratch.SetNum(Count * 4);
                    File.ReadFloats(Primitive.Find("JOINTS"), Scratch.GetData(), Count, 4);
                    for (int32 i = 0; i < Count * 4; ++i)
                    {
                        Resource.JointIndices[Base + i / 4][i % 4] = static_cast<uint16>(Math::Clamp(static_cast<int32>(Scratch[i]), 0, kMaxJointIndex));
                    }

                    // Weights only sum to one across every set, but using WEIGHTS_1 pulls those vertices toward the origin.
                    File.ReadFloats(Primitive.Find("WEIGHTS"), Scratch.GetData(), Count, 4);
                    for (int32 i = 0; i < Count; ++i)
                    {
                        const float* Weight = Scratch.GetData() + i * 4;
                        Resource.JointWeights[Base + i] = PackSkinWeights(FVector4(Weight[0], Weight[1], Weight[2], Weight[3]));
                    }
                }

                const int32 IndexCount = Primitive.Indices != Constants::kIndexNone ? File.Count(Primitive.Indices) : Count;
                Resource.Indices.SetNum(First + IndexCount);
                uint32* const Indices = Resource.Indices.GetData() + First;

                bool bIndicesFit = true;
                if (Primitive.Indices != Constants::kIndexNone)
                {
                    bIndicesFit = File.ReadIndices(Primitive.Indices, Indices, static_cast<uint32>(Base), static_cast<uint32>(Count));
                }
                else
                {
                    Algo::Iota(Indices, Indices + IndexCount, static_cast<uint32>(Base));
                }

                // Mirroring turns every triangle inside out, so swapping two corners faces it forward again.
                for (int32 i = 0; i + 2 < IndexCount; i += 3)
                {
                    std::swap(Indices[i + 1], Indices[i + 2]);
                }

                FGeometrySurface& Surface = Resource.GeometrySurfaces.EmplaceGetRef();
                Surface.ID            = SurfaceName;
                Surface.StartIndex    = static_cast<uint32>(First);
                Surface.IndexCount    = static_cast<uint32>(IndexCount);
                Surface.MaterialIndex = Scene.MaterialSlot(Primitive.Material);
                return bIndicesFit;
            }

            const CGLTFImporter&        Settings;
            FGltfFile&                  File;
            const FJsonValue&           Root;
            FMeshImportData&            Data;
            FStringView                 Path;
            FSourceSceneBuilder         Scene;

            TVector<int32>              ImageSlots;
            THashMap<int32, FTransform> RootJointParents;
            TVector<int32>              NodeVisitOrder;
            // The bones of the first skeleton.
            THashMap<int32, int32>      NodeToBone;
            // The node each mesh with blend shapes but no skin hangs from, which is a bone as well.
            TVector<int32>              HangsFrom;
        };
    }

    void CGLTFImporter::ReleaseSourceData()
    {
        // Source data first, since its image spans point into the file.
        CMeshImporter::ReleaseSourceData();
        SourceFile.reset();
    }

    bool CGLTFImporter::ParseMeshSource(const FImportRequest& Request, FMeshImportData& OutData, FString& OutError, FScopedSlowTask* Progress)
    {
        if (Progress)
        {
            Progress->UpdateMessage("Parsing glTF...");
        }

        const FStringView Path = Request.SourcePath.View();
        SourceFile = MakeUnique<FGltfFile>();
        return SourceFile->Load(Path, OutError) && FGltfConverter(*this, *SourceFile, OutData, Path, Progress).Convert(OutError);
    }
}
