#include "EditorPCH.h"
#include "FBXImporter.h"

#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Math/Math.h"
#include "Core/Progress/SlowTask.h"
#include "FBXMeshBuilder.h"
#include "MorphImport.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Renderer/MeshData.h"
#include "Renderer/SkeletonResource.h"
#include "SourceSceneBuilder.h"

namespace Lumina
{
    using namespace Import::Mesh;
    using namespace Import;

    namespace
    {
        using EMap = FFbxFile::EMap;
        using FMap = FFbxFile::FMap;

        FFixedString PathLeaf(FStringView Path)
        {
            FFixedString Normalized(Path);
            Paths::Normalize(Normalized);
            return FFixedString(VFS::FileName(Normalized.View(), false));
        }

        // FBX has no masked flag, so alpha-tested foliage is told by name and can be overridden after.
        bool IsFoliageName(FStringView Name)
        {
            static constexpr FStringView kKeywords[] =
            {
                "leaf", "leaves", "foliage", "tree", "plant", "ivy", "bush",
                "grass", "branch", "fern", "hedge", "vine", "shrub", "flower"
            };

            FString Lower(Name);
            Lower.ToLower();
            return Algo::AnyOf(kKeywords, [&Lower](FStringView Keyword) { return Lower.Contains(Keyword); });
        }

        // Turns what is in the file's axes and units into the engine's. Below the top level, bones only take on the mirroring.
        struct FEngineBasis
        {
            FDoubleMatrix3 Axes;
            double         Meters;
            double         Handedness;
            FDoubleQuat    Turn;
            FDoubleMatrix4 ToEngine;
            FDoubleMatrix4 FromEngine;
            FDoubleMatrix4 Mirror;

            explicit FEngineBasis(const FFbxFile& File)
                : Axes(File.Axes)
                , Meters(File.UnitMeters)
                , Handedness(Math::Determinant(File.Axes) < 0.0 ? -1.0 : 1.0)
                , Turn(Math::ToQuat(FDoubleMatrix3(Axes[0] * Handedness, Axes[1], Axes[2])))
                , ToEngine(FDoubleMatrix3(Axes[0] * Meters, Axes[1] * Meters, Axes[2] * Meters))
                , FromEngine(Math::Transpose(Axes))
                , Mirror(1.0)
            {
                Mirror[0].x = Handedness;
            }

            FVector3 Direction(const FDVector3& V) const { return FVector3(Axes * V); }
            FQuat Orientation(const FDoubleQuat& Q) const { return Narrow(Q.w, Axes * FDVector3(Q.x, Q.y, Q.z) * Handedness); }
            FVector3 Scale(const FDVector3& S) const { return FVector3(Math::Abs(Axes * S)); }
            FMatrix4 World(const FDoubleMatrix4& M) const { return FMatrix4(ToEngine * M * FromEngine); }

            FMatrix4 InvBind(const FDoubleMatrix4& GeometryToBone) const { return FMatrix4(Mirror * GeometryToBone * FromEngine); }
            FMatrix4 BoneLocal(const FDoubleMatrix4& M, bool bTopLevel) const { return FMatrix4((bTopLevel ? ToEngine : Mirror) * M * Mirror); }
            FVector3 BoneTranslation(const FDVector3& T, bool bTopLevel) const { return FVector3(bTopLevel ? Axes * T * Meters : FDVector3(T.x * Handedness, T.y, T.z)); }
            FVector3 BoneScale(const FDVector3& S, bool bTopLevel) const { return FVector3(bTopLevel ? S * Meters : S); }
            FQuat BoneRotation(const FDoubleQuat& Q, bool bTopLevel) const
            {
                const FDoubleQuat Local(Q.w, Q.x, Q.y * Handedness, Q.z * Handedness);
                const FDoubleQuat Whole = bTopLevel ? Turn * Local : Local;
                return Narrow(Whole.w, FDVector3(Whole.x, Whole.y, Whole.z));
            }

        private:

            static FQuat Narrow(double W, const FDVector3& V)
            {
                return FQuat(static_cast<float>(W), static_cast<float>(V.x), static_cast<float>(V.y), static_cast<float>(V.z));
            }
        };

        // Works for one import, reading the parsed file into the scene the asset builders take.
        class FFbxConverter
        {
        public:

            FFbxConverter(const CFBXImporter& InSettings, const FFbxFile& InFile, FMeshImportData& InData, FStringView Path, FScopedSlowTask* Progress)
                : Settings(InSettings)
                , File(InFile)
                , Data(InData)
                , Basis(InFile)
                , Builder(InData, Path, Progress)
            {
            }

            void Convert()
            {
                ReadImages();
                ReadMaterials();

                Builder.Step(0.15f, "Discovering scene...");
                ReadScene();
                CollectBones();
                if (!BoneNodes.IsEmpty())
                {
                    ReadSkeleton();
                }

                Builder.Step(0.10f, "Reading geometry...");
                ReadMeshes();
                for (const FFbxFile::FClip& Clip : File.Clips)
                {
                    ReadAnimation(Clip);
                }

                LOG_INFO("[FBX] '{}': {} nodes, {} mesh instances -> {} unique meshes, {} materials, {} images, {} bones, {} animations.",
                         Builder.SourceName(), Data.SourceNodeCount, Data.MeshInstances.Num(), Data.Resources.Num(), Data.Materials.Num(),
                         Data.Images.Num(), BoneNodes.Num(), Data.Animations.Num());
            }

        private:

            // In decreasing order of authority, recovering absolute, flattened and .fbm sidecar layouts.
            FFixedString ResolveOnDisk(const FFbxFile::FImage& Source, FStringView Leaf, FFixedString& OutTried) const
            {
                FFixedString Fbm(Builder.SourceName());
                Fbm.Append(".fbm");
                const FFixedString Candidates[] =
                {
                    FFixedString(Source.Path),
                    FFixedString(Source.SavedPath),
                    Builder.PathBesideSource(Leaf),
                    Builder.PathBesideSource(Paths::Combine(Fbm, Leaf).View()),
                    Builder.PathBesideSource(Paths::Combine("textures", Leaf).View()),
                };
                for (const FFixedString& Candidate : Candidates)
                {
                    if (Candidate.IsEmpty())
                    {
                        continue;
                    }
                    if (Paths::Exists(Candidate.View()))
                    {
                        return Candidate;
                    }
                    if (!OutTried.IsEmpty()) { OutTried.Append(", "); }
                    OutTried.Append(Candidate);
                }
                return FFixedString();
            }

            // Embedded payloads stay views into the parsed file, and ReleaseSourceData is what frees them.
            void ReadImages()
            {
                ImageSlots.SetNum(File.Images.Num(), Constants::kIndexNone);
                Data.Images.Reserve(File.Images.Num());
                for (int32 i = 0; i < File.Images.Num(); ++i)
                {
                    const FFbxFile::FImage& Source = File.Images[i];
                    const FFixedString      Leaf   = PathLeaf(Source.Path.View());

                    // The key drives the cook's filename color-space heuristic, so it wants to look like a filename.
                    FSourceImage Image;
                    Image.Key   = Leaf.IsEmpty() ? Builder.UnnamedSource("Image_", i) : Leaf;
                    Image.Bytes = Source.Content;
                    if (Image.Bytes.IsEmpty())
                    {
                        FFixedString Tried;
                        Image.ResolvedPath = ResolveOnDisk(Source, Leaf.View(), Tried);
                        if (Image.ResolvedPath.IsEmpty())
                        {
                            // Named loudly with the paths tried, since a default material looks like an untextured file.
                            LOG_WARN("[FBX] Texture '{}' is neither embedded nor on disk; the materials using it "
                                     "will import with the neutral default. Looked in: {}",
                                     Image.Key, Tried.IsEmpty() ? FFixedString("(no path in the file)") : Tried);
                            continue;
                        }
                    }
                    ImageSlots[i] = Data.Images.Num();
                    Data.Images.Add(Move(Image));
                }
            }

            int32 ResolveImage(const FMap& Map) const
            {
                return Map.Texture != Constants::kIndexNone ? ImageSlots[File.Textures[Map.Texture].Image] : Constants::kIndexNone;
            }

            void MapSlot(const FMap& Map, EMaterialTextureSlot Slot, FMeshImportMaterial& Material) const
            {
                if (Map.Texture == Constants::kIndexNone)
                {
                    return;
                }
                const FFbxFile::FTexture& Texture = File.Textures[Map.Texture];

                // FBX wraps per axis and carries no filter mode, and U wins for the same reason it does in glTF.
                Material.Samplers[(size_t)Slot] = Texture.bClampU ? EImportSampler::LinearClamp : EImportSampler::LinearWrap;

                FTextureUVTransform& Out = Material.UVTransforms[(size_t)Slot];
                if (const uint32* Set = UVSetIndexByName.Find(Texture.UVSet); Set != nullptr && !Texture.UVSet.IsEmpty())
                {
                    Out.TexCoordSet = *Set;
                }
                if (Texture.bHasTransform)
                {
                    Out.Scale    = Texture.Scale;
                    Out.Rotation = Texture.Rotation;
                    Out.Offset   = Texture.Offset;
                }
            }

            static float MapReal(const FMap& Map, float Default) { return Map.bHasValue ? static_cast<float>(Map.Value.x) : Default; }
            static FVector3 MapColor(const FMap& Map, const FVector3& Default) { return Map.bHasValue ? FVector3(Map.Value) : Default; }

            void ReadMaterials()
            {
                // The engine carries two UV sets, so anything past set 1 clamps down onto it.
                for (const FFbxFile::FMesh& Mesh : File.Meshes)
                {
                    for (const FFbxFile::FUVSet& Set : Mesh.UVSets)
                    {
                        UVSetIndexByName.TryAdd(Set.Name, Math::Min<uint32>(static_cast<uint32>(Set.Index), 1u));
                    }
                }

                Data.Materials.Reserve(File.Materials.Num());
                for (int32 i = 0; i < File.Materials.Num(); ++i)
                {
                    const FFbxFile::FMaterial& Source = File.Materials[i];

                    FMeshImportMaterial Material;
                    Material.Name = Source.Name.IsEmpty() ? FString(Builder.UnnamedSource("Mat", i)) : FString(Source.Name);

                    // The file's Phong, Arnold, Max Physical and Blender materials all come as this one set of maps.
                    Material.BaseColorImage = ResolveImage(Source[EMap::BaseColor]);
                    Material.NormalImage    = ResolveImage(Source[EMap::Normal]);
                    Material.EmissiveImage  = ResolveImage(Source[EMap::EmissionColor]);
                    Material.OcclusionImage = ResolveImage(Source[EMap::Occlusion]);

                    // The packed form is only assumed when both channels genuinely name the same file.
                    const int32 MetallicImage  = ResolveImage(Source[EMap::Metalness]);
                    const int32 RoughnessImage = Source.bGlossiness ? Constants::kIndexNone : ResolveImage(Source[EMap::Roughness]);
                    if (MetallicImage != Constants::kIndexNone && MetallicImage == RoughnessImage)
                    {
                        Material.MetallicRoughnessImage = MetallicImage;
                    }
                    else
                    {
                        Material.MetallicImage  = MetallicImage;
                        Material.RoughnessImage = RoughnessImage;
                    }

                    // An FBX texture replaces its property's constant rather than tinting it the way a glTF factor does.
                    auto ScalarFactor = [](const FMap& Map, int32 Image, float Default) -> float
                    {
                        return (Image != Constants::kIndexNone) ? 1.0f : MapReal(Map, Default);
                    };

                    const int32 OpacityImage = ResolveImage(Source[EMap::Opacity]);
                    const float Opacity      = ScalarFactor(Source[EMap::Opacity], OpacityImage, 1.0f);

                    if (Material.BaseColorImage != Constants::kIndexNone)
                    {
                        Material.BaseColorFactor = FVector4(1.0f, 1.0f, 1.0f, Opacity);
                    }
                    else
                    {
                        const FVector3 BaseColor = MapColor(Source[EMap::BaseColor], FVector3(1.0f)) * MapReal(Source[EMap::BaseFactor], 1.0f);
                        Material.BaseColorFactor = FVector4(BaseColor.x, BaseColor.y, BaseColor.z, Opacity);
                    }

                    // No metalness value and no map means a dielectric, so a factor of 1 would import Phong as metal.
                    Material.MetallicFactor  = ScalarFactor(Source[EMap::Metalness], MetallicImage, 0.0f);
                    Material.RoughnessFactor = ScalarFactor(Source[EMap::Roughness], RoughnessImage, 0.5f);
                    if (Source.bGlossiness)
                    {
                        Material.RoughnessFactor = 1.0f - Material.RoughnessFactor;
                        if (Source[EMap::Roughness].Texture != Constants::kIndexNone)
                        {
                            LOG_WARN("[FBX] Material '{}' has a glossiness map, which the generated graph has no way to turn into "
                                     "roughness, so it is left out.", Material.Name);
                        }
                    }

                    const float EmissionFactor = MapReal(Source[EMap::EmissionFactor], 1.0f);
                    if (Material.EmissiveImage != Constants::kIndexNone)
                    {
                        // The map supplies the color; only the weight stays a constant.
                        Material.EmissiveColor = FVector3(EmissionFactor);
                    }
                    else
                    {
                        Material.EmissiveColor = Source.bEmission ? MapColor(Source[EMap::EmissionColor], FVector3(0.0f)) * EmissionFactor : FVector3(0.0f);
                    }

                    Material.IOR            = MapReal(Source[EMap::SpecularIOR], 1.5f);
                    Material.SpecularFactor = MapReal(Source[EMap::SpecularFactor], 1.0f);
                    if (Source.bCoat)
                    {
                        Material.ClearcoatFactor    = MapReal(Source[EMap::CoatFactor], 0.0f);
                        Material.ClearcoatRoughness = MapReal(Source[EMap::CoatRoughness], 0.0f);
                    }
                    Material.bTwoSided = Source.bDoubleSided;
                    Material.bUnlit    = Source.bUnlit;

                    // The engine clips on base-color alpha only, so say so rather than importing it opaque.
                    if (OpacityImage != Constants::kIndexNone)
                    {
                        Material.AlphaMode   = EImportAlphaMode::Mask;
                        Material.AlphaCutoff = 0.5f;

                        if (OpacityImage != Material.BaseColorImage)
                        {
                            LOG_WARN("[FBX] Material '{}' uses a separate opacity map, which the engine samples "
                                     "from base-color alpha instead. Imported as alpha-tested against the base "
                                     "color; if that alpha is opaque the mask has no effect.", Material.Name);
                        }
                    }
                    else if (Opacity < 0.999f)
                    {
                        Material.AlphaMode = EImportAlphaMode::Blend;
                    }
                    else if (IsFoliageName(Material.Name.View()) || (Material.BaseColorImage != Constants::kIndexNone && IsFoliageName(Data.Images[Material.BaseColorImage].Key.View())))
                    {
                        Material.AlphaMode   = EImportAlphaMode::Mask;
                        Material.AlphaCutoff = 0.5f;
                    }

                    MapSlot(Source[EMap::BaseColor],     EMaterialTextureSlot::BaseColor, Material);
                    MapSlot(Source[EMap::Normal],        EMaterialTextureSlot::Normal,    Material);
                    MapSlot(Source[EMap::EmissionColor], EMaterialTextureSlot::Emissive,  Material);
                    MapSlot(Source[EMap::Occlusion],     EMaterialTextureSlot::Occlusion, Material);
                    MapSlot(Source[EMap::Metalness],     EMaterialTextureSlot::Metallic,  Material);
                    if (!Source.bGlossiness)
                    {
                        MapSlot(Source[EMap::Roughness], EMaterialTextureSlot::Roughness, Material);
                    }
                    Material.Samplers[(size_t)EMaterialTextureSlot::MetallicRoughness] = Material.Samplers[(size_t)EMaterialTextureSlot::Roughness];
                    if (Material.MetallicRoughnessImage != Constants::kIndexNone)
                    {
                        Material.UVTransforms[(size_t)EMaterialTextureSlot::MetallicRoughness] = Material.UVTransforms[(size_t)EMaterialTextureSlot::Roughness];
                    }

                    Builder.AddMaterial(Move(Material), Settings.bDeduplicateMaterials);
                }
            }

            void ReadLight(int32 Node, int32 Index)
            {
                const FFbxFile::FLight& Source = File.Lights[Index];

                // An area or volume light has no engine equivalent, so it lands as the point light it surrounds.
                const ESourceNodeKind Kind = Source.Kind == FFbxFile::ELight::Directional ? ESourceNodeKind::DirectionalLight
                                           : Source.Kind == FFbxFile::ELight::Spot        ? ESourceNodeKind::SpotLight
                                                                                          : ESourceNodeKind::PointLight;

                FSourceLight Light;
                Light.Color     = FVector3(Source.Color);
                Light.Intensity = static_cast<float>(Source.Intensity);
                Light.Range     = static_cast<float>(Source.Range);

                // FBX intensity is a percentage against whatever renderer authored the file, so only its ratios carry over.
                Light.Units     = ESourceLightUnits::Relative;

                // FBX cone angles span the whole cone; the engine measures from the axis, so they are halved.
                Light.InnerConeAngle = Math::Radians(static_cast<float>(Source.InnerAngle) * 0.5f);
                Light.OuterConeAngle = Math::Radians(static_cast<float>(Source.OuterAngle) * 0.5f);
                Light.LocalDirection = Basis.Direction(FDVector3(0.0, -1.0, 0.0));

                Builder.AddLight(Node, SourceNameOr(Source.Name, "Light", static_cast<uint32>(Index)), Source.bCasts ? Kind : ESourceNodeKind::Empty, Light);
            }

            static FSourceCamera ReadCamera(const FFbxFile::FCamera& Source)
            {
                FSourceCamera Camera;
                Camera.bOrthographic = Source.bOrthographic;
                if (Camera.bOrthographic)
                {
                    Camera.OrthoWidth = static_cast<float>(Source.OrthoWidth);
                }
                else
                {
                    Camera.YFov = Math::Radians(static_cast<float>(Source.FieldOfView));
                }
                Camera.ZNear = static_cast<float>(Source.Near);
                Camera.ZFar  = static_cast<float>(Source.Far);
                return Camera;
            }

            // The first node is the scene's implicit container, so its children are the ones at the top.
            static bool IsTopLevel(const FFbxFile::FNode& Node) { return Node.Parent <= 0; }

            int32 AddSceneNode(int32 Index, int32 Parent)
            {
                const FFbxFile::FNode& Source = File.Nodes[Index];
                const double           Size   = IsTopLevel(Source) ? Basis.Meters : 1.0;

                FSourceSceneNode Node;
                Node.Name        = SourceNameOr(Source.Name, "Node", static_cast<uint32>(Index));
                Node.ParentIndex = Parent;
                Node.Translation = Basis.Direction(Source.Local.Translation * Size);
                Node.Rotation    = Basis.Orientation(Source.Local.Rotation);
                Node.Scale       = Basis.Scale(Source.Local.Scale * Size);
                if (Source.Camera != Constants::kIndexNone && Source.Mesh == Constants::kIndexNone && Source.Light == Constants::kIndexNone)
                {
                    Node.Kind   = ESourceNodeKind::Camera;
                    Node.Camera = ReadCamera(File.Cameras[Source.Camera]);
                }

                const int32 Added = Builder.AddNode(Move(Node));
                if (Source.Mesh != Constants::kIndexNone)
                {
                    Builder.PlaceMesh(Added, Source.Mesh, Basis.World(Source.World));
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
                    int32 Node;
                    int32 Parent;
                };

                Data.SceneNodes.Reserve(File.Nodes.Num());
                Data.MeshInstances.Reserve(File.Nodes.Num());
                NodeVisitOrder.Reserve(File.Nodes.Num());

                TVector<FPending> Stack;
                const auto PushChildren = [&](int32 Node, int32 Added)
                {
                    const FFbxFile::FNode& Source = File.Nodes[Node];
                    for (int32 Child = Source.FirstChild; Child < Source.FirstChild + Source.ChildCount; ++Child)
                    {
                        Stack.Add({ Child, Added });
                    }
                };
                PushChildren(0, Constants::kIndexNone);
                while (!Stack.IsEmpty())
                {
                    const FPending Entry = Stack.Last();
                    Stack.Pop();
                    NodeVisitOrder.Add(Entry.Node);
                    PushChildren(Entry.Node, AddSceneNode(Entry.Node, Entry.Parent));
                }

                // Instances already share a mesh in the file, so this only catches doubly-emitted geometry.
                Builder.FinishScene(File.Meshes.Num(), Settings.bDeduplicateMeshes, [this](int32 Index, FSourceKey& Key)
                {
                    // Counts, material assignment and a position hash, specific enough that two meshes never collapse.
                    const FFbxFile::FMesh& Mesh = File.Meshes[Index];
                    const uint64 PositionHash = Hash::XXHash::GetHash64(Mesh.Positions.GetData(), static_cast<size_t>(Mesh.Positions.Num()) * sizeof(FDVector3), 0);
                    Key.Append({ (uint32)Mesh.Positions.Num(), (uint32)Mesh.Corners.Num(), (uint32)Mesh.FaceEnds.Num(), (uint32)Mesh.Skins.Num(), (uint32)PositionHash, (uint32)(PositionHash >> 32) });
                    for (const int32 Material : Mesh.Materials)
                    {
                        Key.Add(static_cast<uint32>(Material));
                    }
                    // Alike at rest says nothing about how two meshes bend.
                    if (!Mesh.BlendChannels.IsEmpty())
                    {
                        Key.Add(static_cast<uint32>(Index));
                    }
                });
            }

            // Every ancestor goes in too, since an FK chain that skips a node poses everything below it wrong.
            void CollectBones()
            {
                NodeToBone.SetNum(File.Nodes.Num(), Constants::kIndexNone);
                TVector<bool> bBone(File.Nodes.Num(), false);
                const auto AddWithAncestors = [&](int32 Node)
                {
                    for (; Node > 0 && !bBone[Node]; Node = File.Nodes[Node].Parent)
                    {
                        bBone[Node] = true;
                    }
                };
                for (const FFbxFile::FCluster& Cluster : File.Clusters)
                {
                    AddWithAncestors(Cluster.Bone);
                }

                HangsFrom.SetNum(File.Meshes.Num(), Constants::kIndexNone);
                for (const int32 Mesh : Builder.UniqueMeshes())
                {
                    const bool  bNeedsBone = Settings.bImportBlendShapes && !File.Meshes[Mesh].BlendChannels.IsEmpty() && File.Meshes[Mesh].Skins.IsEmpty();
                    const int32 Placed     = bNeedsBone ? Builder.FirstPlacement(Mesh) : Constants::kIndexNone;
                    if (Placed != Constants::kIndexNone)
                    {
                        HangsFrom[Mesh] = NodeVisitOrder[Placed];
                        AddWithAncestors(HangsFrom[Mesh]);
                    }
                }

                // Cape joints, twist helpers and attachment nulls skin to nothing, so only this reaches them.
                if (Settings.bImportUnskinnedBones)
                {
                    TVector<bool> bReached(File.Nodes.Num(), false);
                    for (int32 Node = 1; Node < File.Nodes.Num(); ++Node)
                    {
                        // Going past a node that is skipped would orphan whatever hangs below it.
                        const FFbxFile::FNode& Source = File.Nodes[Node];
                        const bool bPlain = Source.Mesh == Constants::kIndexNone && Source.Camera == Constants::kIndexNone && Source.Light == Constants::kIndexNone;
                        bReached[Node] = (bPlain && bReached[Source.Parent]) || (bBone[Node] && !bBone[Source.Parent]);
                        bBone[Node]    = bBone[Node] || bReached[Node];
                    }
                }

                // Emitted parents-before-children, which BuildBindPoseCache and every FK pass assume.
                for (const int32 Node : NodeVisitOrder)
                {
                    if (bBone[Node])
                    {
                        NodeToBone[Node] = BoneNodes.Num();
                        BoneNodes.Add(Node);
                    }
                }
            }

            FName BoneName(int32 Node) const { return SourceNameOr(File.Nodes[Node].Name, "Bone", static_cast<uint32>(Node)); }

            void ReadSkeleton()
            {
                TUniquePtr<FSkeletonResource> Skeleton = MakeUnique<FSkeletonResource>();
                Skeleton->Name = FName(*(FString(Builder.SourceName()) + "_Skeleton"));
                Skeleton->Bones.SetNum(BoneNodes.Num());

                // A clustered bone's FK times InvBind is the skin's geometry-to-world, so every other bone must match it.
                const auto FirstSkin = Algo::FindIf(File.Skins, [](const FFbxFile::FSkin& Skin) { return !Skin.Clusters.IsEmpty(); });
                const FDoubleMatrix4 SkinGeometryToWorld = FirstSkin != File.Skins.end() ? File.Clusters[FirstSkin->Clusters[0]].GeometryToWorld : FDoubleMatrix4(1.0);

                for (int32 BoneIndex = 0; BoneIndex < BoneNodes.Num(); ++BoneIndex)
                {
                    const FFbxFile::FNode& Node = File.Nodes[BoneNodes[BoneIndex]];

                    FSkeletonResource::FBoneInfo& Bone = Skeleton->Bones[BoneIndex];
                    Bone.Name           = BoneName(BoneNodes[BoneIndex]);
                    Bone.LocalTransform = Basis.BoneLocal(Node.Local.ToMatrix(), IsTopLevel(Node));
                    Bone.InvBindMatrix  = Basis.InvBind(Math::Inverse(Node.World) * SkinGeometryToWorld);
                    Bone.ParentIndex    = NodeToBone[Node.Parent];
                    Skeleton->BoneNameToIndex[Bone.Name] = BoneIndex;
                }

                for (const int32 Node : HangsFrom)
                {
                    if (Node != Constants::kIndexNone)
                    {
                        Skeleton->Bones[NodeToBone[Node]].InvBindMatrix = Math::Inverse(Basis.BoneLocal(File.Nodes[Node].World, true));
                    }
                }

                for (const FFbxFile::FSkin& Skin : File.Skins)
                {
                    for (const int32 Index : Skin.Clusters)
                    {
                        const FFbxFile::FCluster& Cluster = File.Clusters[Index];
                        if (Cluster.Bone > 0)
                        {
                            Skeleton->Bones[NodeToBone[Cluster.Bone]].InvBindMatrix = Basis.InvBind(Cluster.GeometryToBone);
                        }
                    }
                }

                Skeleton->BuildBindPoseCache();
                Data.Skeletons.Add(Move(Skeleton));
            }

            void ReadMeshes()
            {
                for (const int32 Mesh : Builder.UniqueMeshes())
                {
                    Data.bHasVertexColors |= !File.Meshes[Mesh].Colors.IsEmpty();
                }

                Builder.BuildMeshes([this](int32 Mesh) { return File.Meshes[Mesh].Name; },
                    [this](int32 Index, FStringView MeshName, FMeshResource& Static, FMeshResource& Skinned)
                    {
                        const FFbxFile::FMesh& Mesh = File.Meshes[Index];
                        const int32    Node     = HangsFrom[Index];
                        const bool     bSkinned = (!Mesh.Skins.IsEmpty() && !BoneNodes.IsEmpty()) || Node != Constants::kIndexNone;
                        FMeshResource& Resource = bSkinned ? Skinned : Static;
                        BuildFbxMesh(File, Mesh, NodeToBone, MeshName, bSkinned && Settings.bImportBlendShapes,
                                     [this](int32 Material) { return Builder.MaterialSlot(Material); }, Resource);
                        if (Node != Constants::kIndexNone)
                        {
                            BindToBone(Resource, NodeToBone[Node], Basis.World(File.Nodes[Node].World));
                        }
                    });
            }

            void ReadAnimation(const FFbxFile::FClip& Source)
            {
                using EPath = FAnimationChannel::ETargetPath;

                TUniquePtr<FAnimationResource> Clip = MakeUnique<FAnimationResource>();
                Clip->Name     = Source.Name.IsEmpty() ? FName("Animation") : FName(Source.Name);
                Clip->Duration = static_cast<float>(Source.Duration);
                Clip->Channels.Reserve(Source.Tracks.Num() * 3);
                for (const FFbxFile::FTrack& Track : Source.Tracks)
                {
                    const bool  bTopLevel = IsTopLevel(File.Nodes[Track.Node]);
                    const FName Bone      = BoneName(Track.Node);
                    const auto  AddChannel = [&](EPath Path, const auto& Keys, auto FAnimationChannel::* Values, auto&& Convert)
                    {
                        if (Keys.Times.IsEmpty())
                        {
                            return;
                        }
                        FAnimationChannel& Channel = Clip->Channels.AddDefaultedGetRef();
                        Channel.TargetBone = Bone;
                        Channel.TargetPath = Path;
                        Channel.Timestamps.Reserve(Keys.Times.Num());
                        (Channel.*Values).Reserve(Keys.Times.Num());
                        for (int32 i = 0; i < Keys.Times.Num(); ++i)
                        {
                            Channel.Timestamps.Add(static_cast<float>(Keys.Times[i]));
                            (Channel.*Values).Add(Convert(Keys.Values[i]));
                        }
                    };
                    AddChannel(EPath::Translation, Track.Translation, &FAnimationChannel::Translations, [&](const FDVector3& T) { return Basis.BoneTranslation(T, bTopLevel); });
                    AddChannel(EPath::Rotation, Track.Rotation, &FAnimationChannel::Rotations, [&](const FDoubleQuat& Q) { return Basis.BoneRotation(Q, bTopLevel); });
                    AddChannel(EPath::Scale, Track.Scale, &FAnimationChannel::Scales, [&](const FDVector3& S) { return Basis.BoneScale(S, bTopLevel); });
                }
                for (const FFbxFile::FBlendTrack& Track : Source.BlendTracks)
                {
                    TVector<float> Times;
                    TVector<float> Weights;
                    for (int32 i = 0; Settings.bImportBlendShapes && i < Track.Percent.Times.Num(); ++i)
                    {
                        Times.Add(static_cast<float>(Track.Percent.Times[i]));
                        Weights.Add(static_cast<float>(Track.Percent.Values[i] / 100.0));
                    }
                    if (!Times.IsEmpty())
                    {
                        AddMorphCurve(*Clip, MorphTargetName(File.BlendChannels[Track.Channel].Name, static_cast<uint32>(Track.Channel)), Times, Weights);
                    }
                }
                if (!Clip->Channels.IsEmpty() || !Clip->Curves.IsEmpty())
                {
                    Data.Animations.Add(Move(Clip));
                }
            }

            const CFBXImporter&           Settings;
            const FFbxFile&               File;
            FMeshImportData&              Data;
            FEngineBasis                  Basis;
            FSourceSceneBuilder           Builder;

            TVector<int32>                ImageSlots;
            THashMap<FStringView, uint32> UVSetIndexByName;
            TVector<int32>                NodeVisitOrder;     // parents before children
            TVector<int32>                NodeToBone;
            TVector<int32>                BoneNodes;
            // The node each mesh with blend shapes but no skin hangs from, which is a bone as well.
            TVector<int32>                HangsFrom;
        };
    }

    void CFBXImporter::ReleaseSourceData()
    {
        // Source data first, since its image spans point into the file.
        CMeshImporter::ReleaseSourceData();
        SourceFile.reset();
    }

    bool CFBXImporter::ParseMeshSource(const FImportRequest& Request, FMeshImportData& OutData, FString& OutError, FScopedSlowTask* Progress)
    {
        if (Progress)
        {
            Progress->UpdateMessage("Parsing FBX...");
        }

        const FStringView Path = Request.SourcePath.View();
        SourceFile = MakeUnique<FFbxFile>();
        if (!SourceFile->Load(Path, OutError))
        {
            return false;
        }
        FFbxConverter(*this, *SourceFile, OutData, Path, Progress).Convert();
        return true;
    }
}
