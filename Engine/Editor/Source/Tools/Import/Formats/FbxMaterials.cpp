#include "EditorPCH.h"
#include "FbxReader.h"

#include <cmath>
#include <numbers>

#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "Paths/Paths.h"

namespace Lumina::Import
{
    using EMap      = FFbxFile::EMap;
    using FMaterial = FFbxFile::FMaterial;

    namespace
    {
        enum class EConvert : uint8
        {
            None,
            // An exponent that grows the smoother the surface is.
            Shininess,
            Transparency,
            // Scales the value found so far.
            Multiply,
        };

        struct FMapName
        {
            FStringView Name;
            EMap        Map;
            EConvert    Convert = EConvert::None;
        };

        struct FFlagName
        {
            FStringView      Name;
            bool FMaterial::* Flag;
            // Set by a choice numbered 1 rather than by anything but zero.
            bool             bChoice = false;
        };

        // Later names win over earlier ones in all of these.
        constexpr FMapName kLambertMaps[] =
        {
            { "Diffuse", EMap::BaseColor }, { "DiffuseColor", EMap::BaseColor }, { "DiffuseFactor", EMap::BaseFactor },
            { "Emissive", EMap::EmissionColor }, { "EmissiveColor", EMap::EmissionColor }, { "EmissiveFactor", EMap::EmissionFactor },
            { "NormalMap", EMap::Normal },
        };

        constexpr FMapName kPhongMaps[] =
        {
            { "Diffuse", EMap::BaseColor }, { "DiffuseColor", EMap::BaseColor }, { "DiffuseFactor", EMap::BaseFactor },
            { "SpecularFactor", EMap::SpecularFactor },
            { "Shininess", EMap::Roughness, EConvert::Shininess }, { "ShininessExponent", EMap::Roughness, EConvert::Shininess },
            { "Emissive", EMap::EmissionColor }, { "EmissiveColor", EMap::EmissionColor }, { "EmissiveFactor", EMap::EmissionFactor },
            { "NormalMap", EMap::Normal },
        };

        constexpr FMapName kBlenderMaps[] =
        {
            { "DiffuseColor", EMap::BaseColor },
            { "TransparencyFactor", EMap::Opacity, EConvert::Transparency },
            { "EmissiveFactor", EMap::EmissionFactor }, { "EmissiveColor", EMap::EmissionColor },
            { "Shininess", EMap::Roughness, EConvert::Shininess }, { "ShininessExponent", EMap::Roughness, EConvert::Shininess },
            { "ReflectionFactor", EMap::Metalness },
            { "NormalMap", EMap::Normal },
        };

        constexpr FMapName kOslMaps[] =
        {
            { "base", EMap::BaseFactor }, { "base_color", EMap::BaseColor },
            { "specular_roughness", EMap::Roughness }, { "metalness", EMap::Metalness },
            { "specular", EMap::SpecularFactor }, { "specular_IOR", EMap::SpecularIOR },
            { "coat", EMap::CoatFactor }, { "coat_roughness", EMap::CoatRoughness },
            { "emission", EMap::EmissionFactor }, { "emission_color", EMap::EmissionColor },
            { "opacity", EMap::Opacity },
            { "NormalMap", EMap::Normal }, { "normalCamera", EMap::Normal },
        };

        constexpr FMapName kArnoldMaps[] =
        {
            { "base", EMap::BaseFactor }, { "baseColor", EMap::BaseColor },
            { "specularRoughness", EMap::Roughness }, { "metalness", EMap::Metalness },
            { "specular", EMap::SpecularFactor }, { "specularIOR", EMap::SpecularIOR },
            { "coat", EMap::CoatFactor }, { "coatRoughness", EMap::CoatRoughness },
            { "emission", EMap::EmissionFactor }, { "emissionColor", EMap::EmissionColor },
            { "opacity", EMap::Opacity },
            { "NormalMap", EMap::Normal }, { "normalCamera", EMap::Normal },
        };

        constexpr FMapName kShaderFxMaps[] =
        {
            { "color", EMap::BaseColor }, { "base_color", EMap::BaseColor },
            { "roughness", EMap::Roughness }, { "metallic", EMap::Metalness },
            { "normal", EMap::Normal },
            { "emissive_intensity", EMap::EmissionFactor }, { "emissive", EMap::EmissionColor },
            { "ao", EMap::Occlusion },
        };

        constexpr FMapName kMaxPhysicalMaps[] =
        {
            { "base_weight", EMap::BaseFactor }, { "base_color", EMap::BaseColor },
            { "roughness", EMap::Roughness }, { "metalness", EMap::Metalness },
            { "reflectivity", EMap::SpecularFactor }, { "trans_ior", EMap::SpecularIOR },
            { "coat", EMap::CoatFactor }, { "coating", EMap::CoatFactor },
            { "coat_rough", EMap::CoatRoughness }, { "coat_roughness", EMap::CoatRoughness },
            { "emission", EMap::EmissionFactor }, { "emit_color", EMap::EmissionColor },
            { "cutout", EMap::Opacity },
            { "bump", EMap::Normal }, { "bump_map_amt", EMap::Normal },
        };

        constexpr FMapName kOpenPbrMaps[] =
        {
            { "base_weight", EMap::BaseFactor }, { "base_color", EMap::BaseColor },
            { "specular_roughness", EMap::Roughness }, { "base_metalness", EMap::Metalness },
            { "specular_weight", EMap::SpecularFactor }, { "specular_ior", EMap::SpecularIOR },
            { "coat_weight", EMap::CoatFactor }, { "coat_roughness", EMap::CoatRoughness },
            { "emission_weight", EMap::EmissionFactor }, { "emission_luminance", EMap::EmissionFactor, EConvert::Multiply }, { "emission_color", EMap::EmissionColor },
            { "bump", EMap::Normal }, { "bump_map_amt", EMap::Normal },
            { "geometry_opacity", EMap::Opacity },
        };

        constexpr FMapName kMaxMetalMaps[] =
        {
            { "base_color", EMap::BaseColor }, { "baseColor", EMap::BaseColor },
            { "roughness", EMap::Roughness }, { "Roughness_Map", EMap::Roughness }, { "metalness", EMap::Metalness },
            { "ao", EMap::Occlusion }, { "norm", EMap::Normal },
            { "emit_color", EMap::EmissionColor }, { "opacity", EMap::Opacity },
        };

        constexpr FMapName kMaxGlossMaps[] =
        {
            { "base_color", EMap::BaseColor }, { "baseColor", EMap::BaseColor },
            { "glossiness", EMap::Roughness },
            { "ao", EMap::Occlusion }, { "norm", EMap::Normal },
            { "emit_color", EMap::EmissionColor }, { "opacity", EMap::Opacity },
        };

        constexpr FMapName kMaxGltfMaps[] =
        {
            { "main|baseColor", EMap::BaseColor },
            { "main|roughness", EMap::Roughness }, { "main|metalness", EMap::Metalness },
            { "main|normal", EMap::Normal }, { "main|ambientOcclusion", EMap::Occlusion },
            { "main|emission", EMap::EmissionColor }, { "main|emissionColor", EMap::EmissionColor },
            { "main|Alpha", EMap::Opacity },
            { "extension|clearcoat", EMap::CoatFactor }, { "extension|clearcoatRoughness", EMap::CoatRoughness },
            { "extension|specular", EMap::SpecularFactor }, { "extension|Specular", EMap::SpecularFactor },
            { "extension|indexOfRefraction", EMap::SpecularIOR },
        };

        constexpr FFlagName kMaxPhysicalFlags[] = { { "roughness_inv", &FMaterial::bGlossiness } };
        constexpr FFlagName kMaxPbrFlags[]      = { { "useGlossiness", &FMaterial::bGlossiness, true } };
        constexpr FFlagName kMaxGltfFlags[]     = { { "main|DoubleSided", &FMaterial::bDoubleSided }, { "extension|enableClearCoat", &FMaterial::bCoat }, { "extension|unlit", &FMaterial::bUnlit } };
    }

    // The names one kind of material has for the maps the importer reads.
    struct FFbxReader::FShaderModel
    {
        TSpan<const FMapName>  Maps;
        bool                   bEmission = false;
        bool                   bCoat     = false;
        // Goes before every name, and these two around the names of textures.
        FStringView            Prefix;
        FStringView            TexturePrefix;
        FStringView            TextureSuffix;
        TSpan<const FFlagName> Flags;
    };

    namespace
    {
        FStringView FirstText(const FFbxDocument& Document, int32 Node, FStringView Name, FStringView OlderName)
        {
            const FStringView Text = Document.Text(Document.Find(Node, Name));
            return Text.IsEmpty() ? Document.Text(Document.Find(Node, OlderName)) : Text;
        }

        bool IsDrivePath(FStringView Path)
        {
            return Path.Len() > 1 && Path[1] == ':';
        }

        // Folder and Relative as one path, without the parts that lead back up.
        FString PathFrom(FStringView Folder, FStringView Relative)
        {
            FString Rest(Relative);
            FString Base(Folder);
            Paths::Normalize(Rest);
            Paths::Normalize(Base);
            if (IsDrivePath(Rest))
            {
                return Rest;
            }

            constexpr FStringView kUp = "../";
            FStringView Left = Rest;
            FStringView Down = Paths::TrimTrailingSeparators(Base);
            while (Left.StartsWith('/'))
            {
                Left = Left.Mid(1);
            }
            while (Left.StartsWith(kUp) && Down.Contains('/') && !Down.EndsWith(".."))
            {
                Down = Down.Left(Down.FindLastOf('/'));
                Left = Left.Mid(kUp.Len());
            }
            FString Whole(Down);
            Whole += "/";
            Whole += Left;
            return Whole;
        }

        // The way from the folder of one file to another on the same drive, or nothing when there is none.
        FString RelativeTo(FStringView From, FStringView To)
        {
            FString Base(From);
            FString Target(To);
            Paths::Normalize(Base);
            Paths::Normalize(Target);
            const int32 LastFolder = Base.FindLastOf('/');
            if (Target.IsEmpty() || LastFolder == Constants::kIndexNone || Base[0] != Target[0])
            {
                return {};
            }

            int32 Shared = 0;
            for (int32 i = 0; i <= LastFolder && i < Target.Len() && Base[i] == Target[i]; ++i)
            {
                Shared = Base[i] == '/' ? i + 1 : Shared;
            }
            FString Relative;
            for (int32 i = Shared; i <= LastFolder; ++i)
            {
                Relative += Base[i] == '/' ? "../" : "";
            }
            Relative += Target.View().Mid(Shared);
            return Relative;
        }
    }

    void FFbxReader::ReadTextures()
    {
        const int32       SceneInfo = Document.Find(Document.Find(FFbxDocument::kRoot, "FBXHeaderExtension"), "SceneInfo");
        const FStringView SavedAs   = SceneInfo != Constants::kIndexNone ? Objects.Text(Objects.AddSettings(SceneInfo), "DocumentUrl") : FStringView();
        const FString     Folder    = Paths::Parent(Path);

        THashMap<FStringView, int32> ImageBySavedPath;
        THashMap<FStringView, int32> ImageByRelative;
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind != EKind::Texture)
            {
                continue;
            }
            const int32       Source   = Objects[Object].Source;
            const FStringView Saved    = FirstText(Document, Source, "Filename", "FileName");
            const FStringView Relative = FirstText(Document, Source, "RelativeFilename", "RelativeFileName");
            FFbxFile::FTexture& Texture = File.Textures[ItemOf(Object)];
            ReadTexturePlacement(Object, Texture);
            if (Saved.IsEmpty() && Relative.IsEmpty())
            {
                continue;
            }

            Texture.Image = !Saved.IsEmpty() ? ImageBySavedPath.FindOrAdd(Saved, File.Images.Num()) : ImageByRelative.FindOrAdd(Relative, File.Images.Num());
            if (Texture.Image == File.Images.Num())
            {
                File.Images.AddDefaulted();
            }
            FFbxFile::FImage& Image = File.Images[Texture.Image];
            if (Image.Path.IsEmpty())
            {
                const FString Way = !Relative.IsEmpty() ? FString(Relative) : RelativeTo(SavedAs, Saved);
                Image.Path      = !Way.IsEmpty() ? PathFrom(Folder, Way) : FString(Saved);
                Image.SavedPath = Saved;
            }
            const int32 Video   = Objects.FirstInto(Object, EKind::Video);
            const int32 Content = Video != Constants::kIndexNone ? Document.Find(Objects[Video].Source, "Content") : Video;
            if (Image.Content.IsEmpty() && Content != Constants::kIndexNone)
            {
                Image.Content = Document.ReadBytes(Content, Image.DecodedContent);
            }
        }
    }

    void FFbxReader::ReadTexturePlacement(int32 Object, FFbxFile::FTexture& Texture) const
    {
        constexpr int64 kClamp = 1;
        const auto Vector = [&](FStringView Name, double Default)
        {
            const int32 Entry = Objects.Property(Object, Name);
            return Entry != Constants::kIndexNone ? Objects.EntryVector(Entry) : FDVector3(Default);
        };
        Texture.bClampU = Objects.Integer(Object, "WrapModeU", 0) == kClamp;
        Texture.UVSet   = Objects.Text(Object, "UVSet");

        const FDVector3 Offset   = Vector("Translation", 0.0);
        const FDVector3 Rotation = Vector("Rotation", 0.0);
        const FDVector3 Scale    = Vector("Scaling", 1.0);
        Texture.bHasTransform = Offset != FDVector3(0.0) || Rotation != FDVector3(0.0) || Scale != FDVector3(1.0);
        if (!Texture.bHasTransform)
        {
            return;
        }

        // The file says how to place the texture, and sampling it goes the other way.
        const FDVector3   ScalePivot = Vector("TextureScalingPivot", 0.0);
        const FDVector3   TurnPivot  = Vector("TextureRotationPivot", 0.0);
        const FDoubleQuat Turn       = EulerToQuat(Rotation, 0);
        const FFbxFile::FTransform Placement = { Turn * (ScalePivot - ScalePivot * Scale - TurnPivot) + TurnPivot + Offset, Turn, Scale };
        const FDoubleMatrix4 Sampling = Math::Inverse(Placement.ToMatrix());
        Texture.Scale    = FVector2(static_cast<float>(std::hypot(Sampling[0].x, Sampling[0].y)), static_cast<float>(std::hypot(Sampling[1].x, Sampling[1].y)));
        Texture.Rotation = static_cast<float>(std::atan2(Sampling[0].y, Sampling[0].x));
        Texture.Offset   = FVector2(static_cast<float>(Sampling[3].x), static_cast<float>(Sampling[3].y));
    }

    int32 FFbxReader::FindImageTexture(int32 Object, TVector<int32>& Visited) const
    {
        if (Objects[Object].Kind == EKind::Texture && File.Textures[Items[Object]].Image != Constants::kIndexNone)
        {
            return Items[Object];
        }
        if (Algo::Contains(Visited, Object))
        {
            return Constants::kIndexNone;
        }
        Visited.Add(Object);

        // The layers of a texture come before what its settings refer to.
        int32 Found = Constants::kIndexNone;
        for (const bool bLayers : { true, false })
        {
            Objects.ForEachInto(Object, [&](const FFbxObjects::FLink& Link)
            {
                const EKind Kind = Objects[Link.From].Kind;
                if (Found == Constants::kIndexNone && Link.ToProperty.IsEmpty() == bLayers && (Kind == EKind::Texture || Kind == EKind::LayeredTexture))
                {
                    Found = FindImageTexture(Link.From, Visited);
                }
            });
        }
        return Found;
    }

    // Older files say which texture each face has on the mesh, which goes to the materials those faces use.
    void FFbxReader::LinkMeshTextures()
    {
        constexpr FStringView kLayer    = "LayerElement";
        constexpr FStringView kTextures = "Textures";
        struct FUse
        {
            int32       Material;
            int32       Texture;
            FStringView Property;
        };

        TVector<bool> bTextured(Objects.Num(), false);
        for (const FFbxObjects::FLink& Link : Objects.Links)
        {
            const EKind Kind = Objects[Link.From].Kind;
            bTextured[Link.To] = bTextured[Link.To] || ((Kind == EKind::Texture || Kind == EKind::LayeredTexture) && !Link.ToProperty.IsEmpty());
        }

        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind != EKind::Mesh)
            {
                continue;
            }
            const FFbxFile::FMesh& Mesh      = File.Meshes[ItemOf(Object)];
            const TVector<int32>   Materials = HeldByMesh(Object, EKind::Material);
            const TVector<int32>   Textures  = HeldByMesh(Object, EKind::Texture);
            TVector<FUse> Uses;
            for (const int32 Layer : Document.Children(Objects[Object].Source))
            {
                const FStringView Name = Document.Name(Layer);
                FStringView Property = Name == "LayerElementTexture" ? FStringView("Diffuse") : FStringView();
                if (Name.StartsWith(kLayer) && Name.EndsWith(kTextures) && Name.Len() > kLayer.Len() + kTextures.Len())
                {
                    Property = Name.Mid(kLayer.Len(), Name.Len() - kLayer.Len() - kTextures.Len());
                    Property = Property.EndsWith('_') ? Property.Left(Property.Len() - 1) : Property;
                }
                const int32 Mapping = Document.Find(Layer, "MappingInformationType");
                if (Property.IsEmpty() || Mapping == Constants::kIndexNone)
                {
                    continue;
                }

                const auto Use = [&](int32 Material, int32 Texture)
                {
                    const bool bNew = Uses.IsEmpty() || Uses.Last().Material != Material || Uses.Last().Texture != Texture;
                    if (bNew && Texture >= 0 && Texture < Textures.Num())
                    {
                        Uses.Add({ Material, Texture, Property });
                    }
                };
                TVector<int32> FaceTextures;
                const int32 List = Document.Find(Layer, "TextureId");
                if (List != Constants::kIndexNone && !Document.Read(List, FaceTextures))
                {
                    continue;
                }
                if (Document.Text(Mapping) == "AllSame")
                {
                    for (int32 Material = 0; Material < Materials.Num(); ++Material)
                    {
                        Use(Material, FaceTextures.IsEmpty() ? 0 : FaceTextures[0]);
                    }
                }
                else if (!Materials.IsEmpty())
                {
                    for (int32 Face = 0; Face < Math::Min(FaceTextures.Num(), Mesh.FaceEnds.Num()); ++Face)
                    {
                        Use(Mesh.FaceMaterials.IsEmpty() ? 0 : Mesh.FaceMaterials[Face], FaceTextures[Face]);
                    }
                }
            }

            Algo::StableSort(Uses, [](const FUse& A, const FUse& B) { return A.Material != B.Material ? A.Material < B.Material : A.Texture < B.Texture; });
            for (const FUse& Use : Uses)
            {
                if (!bTextured[Materials[Use.Material]])
                {
                    Objects.Link(Textures[Use.Texture], Materials[Use.Material], Use.Property);
                }
            }
            for (const FUse& Use : Uses)
            {
                bTextured[Materials[Use.Material]] = true;
            }
        }
    }

    void FFbxReader::ReadMaterials()
    {
        if (Document.Version() < FFbxObjects::kFirstWithIds)
        {
            LinkMeshTextures();
        }
        Objects.IndexLinks();
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind == EKind::Material)
            {
                ReadMaterial(Object);
            }
        }
    }

    const FFbxReader::FShaderModel& FFbxReader::FindShaderModel(int32 Object, int32 Shader) const
    {
        static constexpr FShaderModel kLambert     = { kLambertMaps, true };
        static constexpr FShaderModel kPhong       = { kPhongMaps, true };
        static constexpr FShaderModel kBlender     = { kBlenderMaps, true };
        static constexpr FShaderModel kArnold      = { kArnoldMaps, false, true };
        static constexpr FShaderModel kOsl         = { kOslMaps, false, true };
        static constexpr FShaderModel kShaderFx    = { kShaderFxMaps, true, false, "", "TEX_", "_map" };
        static constexpr FShaderModel kMaxPhysical = { kMaxPhysicalMaps, false, true, "3dsMax|Parameters|", "", "_map", kMaxPhysicalFlags };
        static constexpr FShaderModel kOpenPbr     = { kOpenPbrMaps, false, true, "3dsMax|Parameters|", "", "_map" };
        static constexpr FShaderModel kMaxGltf     = { kMaxGltfMaps, true, false, "3dsMax|", "", "Map", kMaxGltfFlags };
        static constexpr FShaderModel kMaxMetal    = { kMaxMetalMaps, false, false, "3dsMax|main|", "", "_map", kMaxPbrFlags };
        static constexpr FShaderModel kMaxGloss    = { kMaxGlossMaps, false, false, "3dsMax|main|", "", "_map", kMaxPbrFlags };

        if (Shader != Constants::kIndexNone)
        {
            const FStringView Api = Objects.Text(Shader, "RenderAPI");
            return Api == "ARNOLD_SHADER_ID" ? kArnold : Api == "OSL" ? kOsl : Api == "SFX_PBS_SHADER" ? kShaderFx : kPhong;
        }

        constexpr int32 kFirstBlenderWithPbr = 41200;
        const FStringView Shading  = Document.Text(Document.Find(Objects[Object].Source, "ShadingModel"));
        const bool        bLambert = Shading == "lambert" || Shading == "Lambert";
        if (BlenderVersion >= kFirstBlenderWithPbr && Document.IsBinary())
        {
            return kBlender;
        }
        if (bLambert || Shading == "phong" || Shading == "Phong")
        {
            return bLambert ? kLambert : kPhong;
        }

        // Materials of 3ds Max are told apart by the class that made them.
        const uint64 Class = static_cast<uint64>(static_cast<uint32>(Objects.Integer(Object, "3dsMax|ClassIDa", 0))) << 32 | static_cast<uint32>(Objects.Integer(Object, "3dsMax|ClassIDb", 0));
        switch (Class)
        {
        case 0x3d6b1cecdeadc001: return kMaxPhysical;
        case 0xf1551e3337fb1337: return kOpenPbr;
        case 0x3842019245fe4e1b: return kMaxGltf;
        case 0xd00f1e00be77e500: return kMaxMetal;
        case 0xd00f1e0001dbad33: return kMaxGloss;
        default:                 return kPhong;
        }
    }

    void FFbxReader::ReadMaterial(int32 Object)
    {
        const int32         Shader   = Objects.FirstFrom(Object, EKind::Shader);
        const FShaderModel& Model    = FindShaderModel(Object, Shader);
        FMaterial&          Material = File.Materials[ItemOf(Object)];
        Material.Name      = Objects[Object].Name;
        Material.bEmission = Model.bEmission;
        Material.bCoat     = Model.bCoat;

        // A shader can go by names of its own, with a table that says which property of the material each one is.
        TVector<FShaderBinding> Bindings;
        if (Shader != Constants::kIndexNone)
        {
            Objects.ForEachInto(Shader, [&](const FFbxObjects::FLink& Link)
            {
                if (Objects[Link.From].Kind != EKind::BindingTable)
                {
                    return;
                }
                for (const int32 Entry : Document.Children(Objects[Link.From].Source))
                {
                    const FStringView From = Document.Text(Entry, 1);
                    const FStringView To   = Document.Text(Entry, 3);
                    if (From == "FbxPropertyEntry" && To == "FbxSemanticEntry")
                    {
                        Bindings.Add({ Document.Text(Entry, 2), Document.Text(Entry, 0) });
                    }
                    else if (From == "FbxSemanticEntry" && To == "FbxPropertyEntry")
                    {
                        Bindings.Add({ Document.Text(Entry, 0), Document.Text(Entry, 2) });
                    }
                }
            });
        }
        const auto ForEachProperty = [&](FStringView Before, FStringView Name, FStringView After, auto&& Visit)
        {
            FString Whole(Model.Prefix);
            Whole += Before;
            Whole += Name;
            Whole += After;
            bool bBound = false;
            for (const FShaderBinding& Binding : Bindings)
            {
                if (Binding.ShaderProperty == Whole)
                {
                    bBound = true;
                    Visit(Binding.MaterialProperty);
                }
            }
            if (!bBound)
            {
                Visit(Whole.View());
            }
        };
        const auto FindValue = [&](FStringView Property)
        {
            const int32 Entry = Objects.Property(Object, Property);
            return Entry != Constants::kIndexNone && Document.Text(Entry, 1) != "Reference" ? Entry : Constants::kIndexNone;
        };
        const auto ReadTexture = [&](FStringView Property, FFbxFile::FMap& Map)
        {
            bool bFound = false;
            Objects.ForEachInto(Object, [&](const FFbxObjects::FLink& Link)
            {
                const EKind Kind = Objects[Link.From].Kind;
                if (!bFound && Link.ToProperty == Property && (Kind == EKind::Texture || Kind == EKind::LayeredTexture))
                {
                    TVector<int32> Visited;
                    bFound      = true;
                    Map.Texture = FindImageTexture(Link.From, Visited);
                }
            });
        };

        if (!Model.TextureSuffix.IsEmpty())
        {
            for (const FMapName& Name : Model.Maps)
            {
                ForEachProperty(Model.TexturePrefix, Name.Name, Model.TextureSuffix, [&](FStringView Property) { ReadTexture(Property, Material[Name.Map]); });
            }
        }
        for (const FMapName& Name : Model.Maps)
        {
            FFbxFile::FMap& Map = Material[Name.Map];
            ForEachProperty({}, Name.Name, {}, [&](FStringView Property)
            {
                ReadTexture(Property, Map);
                const int32 Entry = FindValue(Property);
                if (Entry == Constants::kIndexNone)
                {
                    return;
                }
                const FDVector3 Value = Objects.EntryVector(Entry);
                switch (Name.Convert)
                {
                case EConvert::None:         Map.Value = Value; break;
                case EConvert::Transparency: Map.Value = FDVector3(1.0 - Value.x); break;
                case EConvert::Multiply:     Map.Value.x *= Value.x; break;
                case EConvert::Shininess:    Map.Value = FDVector3(Value.x >= 0.0 ? Math::Max(1.0 - std::sqrt(Value.x) * 0.1, 0.0) : 0.0); break;
                }
                Map.bHasValue = true;
            });
        }
        for (const FFlagName& Flag : Model.Flags)
        {
            ForEachProperty({}, Flag.Name, {}, [&](FStringView Property)
            {
                const int32 Entry = FindValue(Property);
                if (Entry != Constants::kIndexNone)
                {
                    const double Value = Objects.EntryVector(Entry).x;
                    Material.*Flag.Flag = Flag.bChoice ? Value >= 0.5 && Value <= 1.5 : Value != 0.0;
                }
            });
        }
    }
}
