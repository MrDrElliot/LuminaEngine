#include "EditorPCH.h"
#include "GltfFile.h"

#include <meshoptimizer.h>

#include "Base64.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Memory/Memcpy.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

namespace Lumina::Import
{
    namespace
    {
        using EComponent = FGltfFile::EComponent;

        constexpr uint32 kGlbMagic      = 0x46546C67;
        constexpr uint32 kGlbJsonChunk  = 0x4E4F534A;
        constexpr uint32 kGlbDataChunk  = 0x004E4942;
        constexpr int64  kGlbHeaderSize = 12;
        constexpr int64  kGlbChunkSize  = 8;

        uint32 ReadWord(const uint8* Bytes)
        {
            uint32 Word;
            Memory::Memcpy(&Word, Bytes, sizeof(Word));
            return Word;
        }

        // A size or an offset, or -1 for a value that could be neither, which no range check then accepts.
        int64 ReadExtent(const FJsonValue& Value)
        {
            constexpr double kLargest = 1e15;
            const double Number = Value.IsNull() ? 0.0 : Value.AsDouble(-1.0);
            return Number >= 0.0 && Number <= kLargest ? static_cast<int64>(Number) : -1;
        }

        bool Fits(int64 Offset, int64 Size, int64 Available)
        {
            return Offset >= 0 && Size >= 0 && Offset <= Available && Size <= Available - Offset;
        }

        int32 ComponentSize(EComponent Component)
        {
            switch (Component)
            {
            case EComponent::Int8:
            case EComponent::Uint8:  return 1;
            case EComponent::Int16:
            case EComponent::Uint16: return 2;
            case EComponent::Uint32:
            case EComponent::Float:  return 4;
            default:                 return 0;
            }
        }

        int32 ComponentCount(FStringView Type)
        {
            struct FType
            {
                FStringView Name;
                int32       Components;
            };
            static constexpr FType kTypes[] = { { "SCALAR", 1 }, { "VEC2", 2 }, { "VEC3", 3 }, { "VEC4", 4 }, { "MAT2", 4 }, { "MAT3", 9 }, { "MAT4", 16 } };
            const FType* Found = Algo::FindIf(kTypes, [Type](const FType& Candidate) { return Candidate.Name == Type; });
            return Found != std::end(kTypes) ? Found->Components : 0;
        }

        template <typename TVisitor>
        void WithComponentType(EComponent Component, TVisitor&& Visit)
        {
            switch (Component)
            {
            case EComponent::Int8:   Visit(int8());   break;
            case EComponent::Uint8:  Visit(uint8());  break;
            case EComponent::Int16:  Visit(int16());  break;
            case EComponent::Uint16: Visit(uint16()); break;
            case EComponent::Uint32: Visit(uint32()); break;
            case EComponent::Float:  Visit(float());  break;
            }
        }

        template <typename T>
        T ReadComponent(const uint8* Bytes)
        {
            T Value;
            Memory::Memcpy(&Value, Bytes, sizeof(T));
            return Value;
        }

        void ConvertElements(EComponent Component, bool bNormalized, const uint8* Source, int32 Stride, int32 Count, int32 Components, float* Out, int32 Width)
        {
            WithComponentType(Component, [&]<typename T>(T)
            {
                const float Largest = bNormalized && std::is_integral_v<T> ? static_cast<float>(TNumericLimits<T>::Max()) : 1.0f;
                const float Lowest  = bNormalized && std::is_signed_v<T> && std::is_integral_v<T> ? -1.0f : TNumericLimits<float>::Lowest();
                for (int32 i = 0; i < Count; ++i, Source += Stride, Out += Width)
                {
                    for (int32 c = 0; c < Components; ++c)
                    {
                        const float Value = static_cast<float>(ReadComponent<T>(Source + c * sizeof(T))) / Largest;
                        Out[c] = Value < Lowest ? Lowest : Value;
                    }
                }
            });
        }

        uint32 ReadIndex(EComponent Component, const uint8* Bytes)
        {
            uint32 Index = 0;
            WithComponentType(Component, [&]<typename T>(T) { Index = static_cast<uint32>(static_cast<int64>(ReadComponent<T>(Bytes))); });
            return Index;
        }

        int32 HexDigit(char C)
        {
            return C >= '0' && C <= '9' ? C - '0' : C >= 'a' && C <= 'f' ? C - 'a' + 10 : C >= 'A' && C <= 'F' ? C - 'A' + 10 : Constants::kIndexNone;
        }

        template <typename TOut>
        TOut ReadVector(const FJsonValue& Value, TOut Result)
        {
            for (int32 i = 0; i < static_cast<int32>(sizeof(TOut) / sizeof(float)); ++i)
            {
                Result[i] = Value[i].AsFloat(Result[i]);
            }
            return Result;
        }
    }

    bool GltfUri::DecodeData(FStringView Uri, TVector<uint8>& OutBytes)
    {
        constexpr FStringView kMarker = ";base64,";
        const int32 Marker = Uri.Find(kMarker);
        if (Marker == Constants::kIndexNone)
        {
            return false;
        }

        OutBytes.Reset();
        return AppendBase64(Uri.Mid(Marker + kMarker.Len()), OutBytes) && !OutBytes.IsEmpty();
    }

    FString GltfUri::DecodePath(FStringView Uri)
    {
        FString Path;
        Path.Reserve(Uri.Len());
        for (int32 i = 0; i < Uri.Len(); ++i)
        {
            const int32 High = Uri[i] == '%' && i + 2 < Uri.Len() ? HexDigit(Uri[i + 1]) : Constants::kIndexNone;
            const int32 Low  = High >= 0 ? HexDigit(Uri[i + 2]) : Constants::kIndexNone;
            if (Low >= 0)
            {
                Path.AppendChar(static_cast<char>(High * 16 + Low));
                i += 2;
            }
            else
            {
                Path.AppendChar(Uri[i]);
            }
        }
        return Path;
    }

    int32 FGltfFile::FPrimitive::Find(FStringView Semantic, int32 Set) const
    {
        const FAttribute* Found = Algo::FindIf(Attributes, [=](const FAttribute& Attribute) { return Attribute.Set == Set && Attribute.Semantic == Semantic; });
        return Found != Attributes.end() ? Found->Accessor : Constants::kIndexNone;
    }

    bool FGltfFile::Load(FStringView Path, FString& OutReason)
    {
        if (!Filesystem::ReadFile(File, Path))
        {
            OutReason = "the file could not be read.";
            return false;
        }
        if (!ParseContainer(OutReason) || !CheckRequiredExtensions(OutReason) || !LoadBuffers(Path, OutReason) || !LoadViews(OutReason))
        {
            return false;
        }

        const bool bAccessorsFit = LoadAccessors();
        LoadMeshes();
        if (!LoadNodes() || bInvalidReference)
        {
            OutReason = kInvalidReference;
            return false;
        }
        if (!bAccessorsFit)
        {
            OutReason = kAccessorPastEnd;
            return false;
        }
        return true;
    }

    bool FGltfFile::ParseContainer(FString& OutReason)
    {
        TSpan64<const uint8> Json(File.GetData(), File.Num());
        if (File.Num() >= 4 && ReadWord(File.GetData()) == kGlbMagic)
        {
            if (File.Num() < kGlbHeaderSize + kGlbChunkSize || ReadWord(File.GetData() + 8) > static_cast<uint64>(File.Num()))
            {
                OutReason = "the file is truncated.";
                return false;
            }

            const uint32 Version = ReadWord(File.GetData() + 4);
            if (Version != 2)
            {
                OutReason = Version < 2 ? "glTF 1.0 is not supported." : "it is not a glTF or GLB file.";
                return false;
            }

            int64 Offset = kGlbHeaderSize;
            for (const uint32 Expected : { kGlbJsonChunk, kGlbDataChunk })
            {
                if (File.Num() - Offset < kGlbChunkSize)
                {
                    break;
                }

                const int64 Length = ReadWord(File.GetData() + Offset);
                const uint32 Type = ReadWord(File.GetData() + Offset + 4);
                Offset += kGlbChunkSize;
                if (!Fits(Offset, Length, File.Num()) || Type != Expected)
                {
                    OutReason = Type != Expected ? "it is not a glTF or GLB file." : "the file is truncated.";
                    return false;
                }

                (Expected == kGlbJsonChunk ? Json : BinaryChunk) = TSpan64<const uint8>(File.GetData() + Offset, Length);
                Offset += Length;
            }
        }

        if (Json.Num() > TNumericLimits<int32>::Max())
        {
            OutReason = "its JSON is larger than 2 GB.";
            return false;
        }

        FStringView Text(reinterpret_cast<const char*>(Json.GetData()), static_cast<int32>(Json.Num()));
        if (Text.StartsWith("\xEF\xBB\xBF"))
        {
            Text = Text.Mid(3);
        }
        // Some exporters pad the JSON chunk with zeros rather than spaces.
        while (Text.EndsWith('\0'))
        {
            Text = Text.LeftChop(1);
        }

        if (Text.TrimStart().IsEmpty())
        {
            OutReason = "the file is truncated.";
            return false;
        }

        FJsonParseError Error;
        if (!FJsonValue::Parse(Text, Document, &Error))
        {
            OutReason = Format("its JSON is malformed, {}.", Error.Message);
            return false;
        }
        if (!Document.IsObject())
        {
            OutReason = "it is not a glTF or GLB file.";
            return false;
        }

        const FStringView AssetVersion = Document["asset"]["version"].AsString("2.0");
        if (AssetVersion.StartsWith('0') || AssetVersion.StartsWith('1'))
        {
            OutReason = "glTF 1.0 is not supported.";
            return false;
        }
        return true;
    }

    bool FGltfFile::CheckRequiredExtensions(FString& OutReason) const
    {
        // An extension that only adds data can be ignored, but a required one changes what the rest of the file means.
        static constexpr FStringView kSupported[] =
        {
            "KHR_lights_punctual",
            "KHR_materials_emissive_strength",
            "KHR_materials_ior",
            "KHR_materials_specular",
            "KHR_materials_unlit",
            "KHR_mesh_quantization",
            "KHR_texture_transform",
            "KHR_texture_basisu",
            "EXT_texture_webp",
            "MSFT_texture_dds",
            "EXT_meshopt_compression",
        };

        FString Unsupported;
        for (const FJsonValue& Required : Document["extensionsRequired"].AsArray())
        {
            const FStringView Name = Required.AsString();
            if (!Name.IsEmpty() && !Algo::Contains(kSupported, Name))
            {
                Unsupported.Append(Unsupported.IsEmpty() ? "" : ", ").Append(Name);
            }
        }

        if (Unsupported.IsEmpty())
        {
            return true;
        }

        // Blender's Compression checkbox is what turns Draco on.
        const bool bDraco = Unsupported.Find("KHR_draco_mesh_compression") != Constants::kIndexNone;
        OutReason = Format("it needs extensions the importer does not support ({}).{}", Unsupported,
                           bDraco ? " Export from Blender again with Compression turned off." : "");
        return false;
    }

    bool FGltfFile::LoadBuffers(FStringView Path, FString& OutReason)
    {
        const TSpan<const FJsonValue> Sources = Document["buffers"].AsArray();
        Buffers.SetNum(Sources.Num());

        for (int32 i = 0; i < Buffers.Num(); ++i)
        {
            FBuffer& Buffer = Buffers[i];
            Buffer.Length = ReadExtent(Sources[i]["byteLength"]);

            const FStringView Uri = Sources[i]["uri"].AsString();
            FStringView Problem;
            if (GltfUri::IsData(Uri))
            {
                TVector<uint8> Decoded;
                Problem = GltfUri::DecodeData(Uri, Decoded) ? "" : "has a data URI that is not base64";
                Buffer.Owned.Append(Decoded.GetData(), Decoded.Num());
                Buffer.Bytes = TSpan64<const uint8>(Buffer.Owned.GetData(), Buffer.Owned.Num());
            }
            else if (!Uri.IsEmpty())
            {
                const FString File = GltfUri::DecodePath(Uri);
                Problem = Filesystem::ReadFile(Buffer.Owned, Paths::Combine(VFS::Parent(Path), File.View())) ? "" : "was not found";
                Buffer.Bytes = TSpan64<const uint8>(Buffer.Owned.GetData(), Buffer.Owned.Num());
            }
            else if (i == 0 && !BinaryChunk.IsEmpty())
            {
                Buffer.Bytes = BinaryChunk;
            }
            else
            {
                // A meshopt fallback buffer declares a size and carries nothing.
                continue;
            }

            if (Problem.IsEmpty() && !Fits(0, Buffer.Length, Buffer.Bytes.Num()))
            {
                Problem = "holds fewer bytes than the file says it does";
            }
            if (!Problem.IsEmpty())
            {
                const FStringView Name = Uri.IsEmpty() || GltfUri::IsData(Uri) ? FStringView("embedded") : Uri;
                OutReason = Format("buffer {} ({}) {}.", i, Name, Problem);
                return false;
            }
        }
        return true;
    }

    bool FGltfFile::LoadViews(FString& OutReason)
    {
        const FJsonValue& BufferList = Document["buffers"];
        const TSpan<const FJsonValue> Sources = Document["bufferViews"].AsArray();
        Views.SetNum(Sources.Num());

        for (int32 i = 0; i < Views.Num(); ++i)
        {
            FBufferView& View = Views[i];
            const int64 Offset = ReadExtent(Sources[i]["byteOffset"]);
            View.Length = ReadExtent(Sources[i]["byteLength"]);
            View.Stride = static_cast<int32>(Math::Clamp<int64>(ReadExtent(Sources[i]["byteStride"]), 0, TNumericLimits<int16>::Max()));

            if (const FJsonValue* Compression = Sources[i]["extensions"].Find("EXT_meshopt_compression"))
            {
                if (!DecodeMeshopt(*Compression, i, OutReason))
                {
                    return false;
                }
                continue;
            }

            const int32 Index = Reference(Sources[i]["buffer"], BufferList);
            if (Index == Constants::kIndexNone)
            {
                View.Length = 0;
                continue;
            }

            const FBuffer& Buffer = Buffers[Index];
            if (!Fits(Offset, View.Length, Buffer.Length))
            {
                OutReason = Format("buffer view {} reaches past the end of its buffer.", i);
                return false;
            }
            if (!Buffer.Bytes.IsEmpty())
            {
                View.Bytes = TSpan64<const uint8>(Buffer.Bytes.GetData() + Offset, View.Length);
            }
        }
        return true;
    }

    bool FGltfFile::DecodeMeshopt(const FJsonValue& Compression, int32 ViewIndex, FString& OutReason)
    {
        const int32 Index = Reference(Compression["buffer"], Document["buffers"]);
        if (Index == Constants::kIndexNone || Buffers[Index].Bytes.IsEmpty())
        {
            OutReason = Format("buffer view {} is compressed, and its source buffer holds no data.", ViewIndex);
            return false;
        }

        const int64 Offset = ReadExtent(Compression["byteOffset"]);
        const int64 Length = ReadExtent(Compression["byteLength"]);
        const int64 Stride = ReadExtent(Compression["byteStride"]);
        const int64 Count  = ReadExtent(Compression["count"]);
        if (!Fits(Offset, Length, Buffers[Index].Bytes.Num()))
        {
            OutReason = Format("buffer view {} reaches past the end of its buffer.", ViewIndex);
            return false;
        }

        const FStringView Mode   = Compression["mode"].AsString();
        const FStringView Filter = Compression["filter"].AsString("NONE");
        const bool bAttributes = Mode == "ATTRIBUTES";

        // meshoptimizer asserts on layouts it does not know, so they are refused here.
        const bool bStrideFits = bAttributes ? Stride > 0 && Stride <= 256 && Stride % 4 == 0 : Stride == 2 || Stride == 4;
        const bool bCountFits  = Mode == "TRIANGLES" ? Count >= 0 && Count % 3 == 0 : Mode == "INDICES" || bAttributes ? Count >= 0 : false;
        const bool bFilterFits = Filter == "NONE" || (Filter == "OCTAHEDRAL" && (Stride == 4 || Stride == 8))
                              || (Filter == "QUATERNION" && Stride == 8) || (Filter == "EXPONENTIAL" && Stride % 4 == 0);
        if (!bStrideFits || !bCountFits || !bFilterFits)
        {
            OutReason = Format("buffer view {} uses a meshopt layout the importer does not know (mode '{}', filter '{}', stride {}).", ViewIndex, Mode, Filter, Stride);
            return false;
        }
        if (Count > TNumericLimits<int32>::Max() / Stride)
        {
            OutReason = Format("buffer view {} decodes to more bytes than one buffer can hold.", ViewIndex);
            return false;
        }

        FBufferView& View = Views[ViewIndex];
        View.Decoded.SetNum(static_cast<int32>(Count * Stride));

        uint8* Out = View.Decoded.GetData();
        const uint8* Source = Buffers[Index].Bytes.GetData() + Offset;
        const int Result = bAttributes         ? meshopt_decodeVertexBuffer(Out, Count, Stride, Source, Length)
                         : Mode == "TRIANGLES" ? meshopt_decodeIndexBuffer(Out, Count, Stride, Source, Length)
                                               : meshopt_decodeIndexSequence(Out, Count, Stride, Source, Length);
        if (Result != 0)
        {
            OutReason = Format("buffer view {} could not be decompressed (meshopt error {}).", ViewIndex, Result);
            return false;
        }

        if (Filter == "OCTAHEDRAL")       { meshopt_decodeFilterOct(Out, Count, Stride); }
        else if (Filter == "QUATERNION")  { meshopt_decodeFilterQuat(Out, Count, Stride); }
        else if (Filter == "EXPONENTIAL") { meshopt_decodeFilterExp(Out, Count, Stride); }

        View.Bytes  = TSpan64<const uint8>(Out, View.Decoded.Num());
        View.Length = View.Decoded.Num();
        return true;
    }

    const uint8* FGltfFile::Slice(int32 View, int64 Offset, int64 Size, bool& OutFits) const
    {
        if (View == Constants::kIndexNone)
        {
            return nullptr;
        }
        if (!Fits(Offset, Size, Views[View].Length))
        {
            OutFits = false;
            return nullptr;
        }
        return Views[View].Bytes.IsEmpty() ? nullptr : Views[View].Bytes.GetData() + Offset;
    }

    bool FGltfFile::LoadAccessors()
    {
        const FJsonValue& ViewList = Document["bufferViews"];
        const TSpan<const FJsonValue> Sources = Document["accessors"].AsArray();
        Accessors.SetNum(Sources.Num());

        bool bAllFit = true;
        for (int32 i = 0; i < Accessors.Num(); ++i)
        {
            const FJsonValue& Source = Sources[i];
            const int64 Count = ReadExtent(Source["count"]);
            if (!Fits(0, Count, TNumericLimits<int32>::Max()))
            {
                bAllFit = false;
                continue;
            }

            FAccessor& Accessor = Accessors[i];
            Accessor.Count       = static_cast<int32>(Count);
            Accessor.Component   = static_cast<EComponent>(Source["componentType"].AsInt32());
            Accessor.Components  = ComponentCount(Source["type"].AsString());
            Accessor.bNormalized = Source["normalized"].AsBool();

            const int32 ElementSize = Accessor.Components * ComponentSize(Accessor.Component);
            const int32 View = Reference(Source["bufferView"], ViewList);
            Accessor.Stride = View != Constants::kIndexNone && Views[View].Stride > 0 ? Views[View].Stride : ElementSize;
            if (Count > 0)
            {
                Accessor.Data = Slice(View, ReadExtent(Source["byteOffset"]), (Count - 1) * Accessor.Stride + ElementSize, bAllFit);
            }

            if (const FJsonValue* Sparse = Source.Find("sparse"))
            {
                const FJsonValue& Indices = (*Sparse)["indices"];
                const FJsonValue& Values  = (*Sparse)["values"];
                const int64 SparseCount = ReadExtent((*Sparse)["count"]);
                Accessor.SparseComponent = static_cast<EComponent>(Indices["componentType"].AsInt32());
                if (!Fits(0, SparseCount, Count))
                {
                    bAllFit = false;
                    continue;
                }

                Accessor.SparseIndices = Slice(Reference(Indices["bufferView"], ViewList), ReadExtent(Indices["byteOffset"]),
                                               SparseCount * ComponentSize(Accessor.SparseComponent), bAllFit);
                Accessor.SparseValues  = Slice(Reference(Values["bufferView"], ViewList), ReadExtent(Values["byteOffset"]),
                                               SparseCount * ElementSize, bAllFit);
                if (Accessor.SparseIndices == nullptr || Accessor.SparseValues == nullptr)
                {
                    continue;
                }

                Accessor.SparseCount = static_cast<int32>(SparseCount);
                for (int32 s = 0; s < Accessor.SparseCount; ++s)
                {
                    bAllFit &= ReadIndex(Accessor.SparseComponent, Accessor.SparseIndices + s * ComponentSize(Accessor.SparseComponent)) < static_cast<uint32>(Accessor.Count);
                }
            }
        }
        return bAllFit;
    }

    void FGltfFile::LoadMeshes()
    {
        const FJsonValue& AccessorList = Document["accessors"];
        const FJsonValue& MaterialList = Document["materials"];
        const TSpan<const FJsonValue> Sources = Document["meshes"].AsArray();
        MeshList.SetNum(Sources.Num());

        for (int32 i = 0; i < MeshList.Num(); ++i)
        {
            FMesh& Mesh = MeshList[i];
            Mesh.Name = Sources[i]["name"].AsString();

            const TSpan<const FJsonValue> Primitives = Sources[i]["primitives"].AsArray();
            Mesh.Primitives.SetNum(Primitives.Num());
            for (int32 p = 0; p < Primitives.Num(); ++p)
            {
                const FJsonValue& Source = Primitives[p];
                FPrimitive& Primitive = Mesh.Primitives[p];
                Primitive.Mode     = Source["mode"].AsInt32(kTriangles);
                Primitive.Indices  = Reference(Source["indices"], AccessorList);
                Primitive.Material = Reference(Source["material"], MaterialList);

                bool bSameLength = true;
                for (const FJsonMember& Member : Source["attributes"].Members())
                {
                    const int32 Accessor = Reference(Member.Value, AccessorList);
                    if (Accessor == Constants::kIndexNone)
                    {
                        continue;
                    }

                    const FStringView Name = Member.Key.View();
                    const int32 Underscore = Name.Find('_');
                    FAttribute& Attribute = Primitive.Attributes.AddDefaultedGetRef();
                    Attribute.Semantic = Underscore == Constants::kIndexNone ? Name : Name.Left(Underscore);
                    Attribute.Set      = Underscore == Constants::kIndexNone ? 0 : atoi(Name.GetData() + Underscore + 1);
                    Attribute.Accessor = Accessor;
                    bSameLength &= Count(Accessor) == Count(Primitive.Attributes[0].Accessor);
                }
                for (const FJsonValue& Target : Source["targets"].AsArray())
                {
                    Primitive.Targets.Add({ Reference(Target["POSITION"], AccessorList), Reference(Target["NORMAL"], AccessorList) });
                }
                Mesh.TargetNames.SetNum(Math::Max(Mesh.TargetNames.Num(), Primitive.Targets.Num()));
                if (!bSameLength)
                {
                    LOG_WARN("[glTF] mesh {} ('{}') has vertex attributes of different lengths, so some of its vertices import without them.", i, Mesh.Name);
                }
            }

            const TSpan<const FJsonValue> Names = Sources[i]["extras"]["targetNames"].AsArray();
            for (int32 t = 0; t < Math::Min(Names.Num(), Mesh.TargetNames.Num()); ++t)
            {
                Mesh.TargetNames[t] = Names[t].AsString();
            }
        }
    }

    bool FGltfFile::LoadNodes()
    {
        const FJsonValue& Sources = Document["nodes"];
        const FJsonValue& Meshes  = Document["meshes"];
        const FJsonValue& Cameras = Document["cameras"];
        NodeList.SetNum(Sources.Num());

        for (int32 i = 0; i < NodeList.Num(); ++i)
        {
            const FJsonValue& Source = Sources[i];
            FNode& Node = NodeList[i];
            Node.Name        = Source["name"].AsString();
            Node.Translation = ReadVector(Source["translation"], Node.Translation);
            Node.Scale       = ReadVector(Source["scale"], Node.Scale);
            const FVector4 Rotation = ReadVector(Source["rotation"], FVector4(0.0f, 0.0f, 0.0f, 1.0f));
            Node.Rotation    = FQuat(Rotation.w, Rotation.x, Rotation.y, Rotation.z);

            const TSpan<const FJsonValue> Matrix = Source["matrix"].AsArray();
            Node.bHasMatrix = Matrix.Num() == 16;
            for (int32 m = 0; m < 16 && Node.bHasMatrix; ++m)
            {
                Node.Matrix[m / 4][m % 4] = Matrix[m].AsFloat();
            }

            Node.Mesh   = Reference(Source["mesh"], Meshes);
            Node.Camera = Reference(Source["camera"], Cameras);
            Node.Light  = Reference(Source["extensions"]["KHR_lights_punctual"]["light"], Lights());

            for (const FJsonValue& Child : Source["children"].AsArray())
            {
                const int32 ChildIndex = Reference(Child, Sources);
                if (ChildIndex == Constants::kIndexNone || NodeList[ChildIndex].Parent != Constants::kIndexNone)
                {
                    return false;
                }
                NodeList[ChildIndex].Parent = i;
                Node.Children.Add(ChildIndex);
            }
        }

        // Every node hangs below a root unless some of them form a loop.
        TVector<int32> Pending;
        for (int32 i = 0; i < NodeList.Num(); ++i)
        {
            if (NodeList[i].Parent == Constants::kIndexNone)
            {
                Pending.Add(i);
            }
        }
        for (int32 Visited = 0; Visited < Pending.Num(); ++Visited)
        {
            Pending.Append(NodeList[Pending[Visited]].Children);
        }
        return Pending.Num() == NodeList.Num();
    }

    int32 FGltfFile::Reference(const FJsonValue& Value, const FJsonValue& List)
    {
        const int64 Index = Value.AsInt64(Constants::kIndexNone);
        if (Index < 0)
        {
            return Constants::kIndexNone;
        }
        if (Index >= List.Num())
        {
            bInvalidReference = true;
            return Constants::kIndexNone;
        }
        return static_cast<int32>(Index);
    }

    TSpan64<const uint8> FGltfFile::ViewBytes(int32 View) const
    {
        return View != Constants::kIndexNone ? Views[View].Bytes : TSpan64<const uint8>();
    }

    void FGltfFile::ReadFloats(int32 Index, float* Out, int32 OutCount, int32 Width) const
    {
        const FAccessor& Accessor = Accessors[Index];
        const int32 Elements   = Math::Min(OutCount, Accessor.Count);
        const int32 Components = Math::Min(Width, Accessor.Components);
        const size_t Total     = static_cast<size_t>(OutCount) * Width * sizeof(float);

        const bool bPacked = Accessor.Data != nullptr && Accessor.Component == EComponent::Float
                          && Components == Width && Accessor.Stride == Width * static_cast<int32>(sizeof(float));
        const size_t Copied = bPacked ? static_cast<size_t>(Elements) * Width * sizeof(float) : 0;
        if (bPacked)
        {
            Memory::Memcpy(Out, Accessor.Data, Copied);
        }
        Memory::Memset(reinterpret_cast<uint8*>(Out) + Copied, 0, Total - Copied);
        if (!bPacked && Accessor.Data != nullptr)
        {
            ConvertElements(Accessor.Component, Accessor.bNormalized, Accessor.Data, Accessor.Stride, Elements, Components, Out, Width);
        }

        const int32 IndexSize   = ComponentSize(Accessor.SparseComponent);
        const int32 ElementSize = Accessor.Components * ComponentSize(Accessor.Component);
        for (int32 s = 0; s < Accessor.SparseCount; ++s)
        {
            const int32 Target = static_cast<int32>(ReadIndex(Accessor.SparseComponent, Accessor.SparseIndices + s * IndexSize));
            if (Target < Elements)
            {
                ConvertElements(Accessor.Component, Accessor.bNormalized, Accessor.SparseValues + static_cast<int64>(s) * ElementSize, 0, 1, Components, Out + static_cast<int64>(Target) * Width, Width);
            }
        }
    }

    bool FGltfFile::ReadIndices(int32 Index, uint32* Out, uint32 BaseVertex, uint32 VertexCount) const
    {
        const FAccessor& Accessor = Accessors[Index];
        if (Accessor.Data != nullptr)
        {
            WithComponentType(Accessor.Component, [&]<typename T>(T)
            {
                for (int32 i = 0; i < Accessor.Count; ++i)
                {
                    Out[i] = static_cast<uint32>(static_cast<int64>(ReadComponent<T>(Accessor.Data + static_cast<int64>(i) * Accessor.Stride)));
                }
            });
        }
        else
        {
            Memory::Memset(Out, 0, static_cast<size_t>(Accessor.Count) * sizeof(uint32));
        }

        const int32 IndexSize = ComponentSize(Accessor.SparseComponent);
        const int32 ValueSize = Accessor.Components * ComponentSize(Accessor.Component);
        for (int32 s = 0; s < Accessor.SparseCount; ++s)
        {
            Out[ReadIndex(Accessor.SparseComponent, Accessor.SparseIndices + s * IndexSize)] = ReadIndex(Accessor.Component, Accessor.SparseValues + static_cast<int64>(s) * ValueSize);
        }

        uint32 Highest = 0;
        for (int32 i = 0; i < Accessor.Count; ++i)
        {
            Highest = Math::Max(Highest, Out[i]);
            Out[i] += BaseVertex;
        }
        return Accessor.Count == 0 || Highest < VertexCount;
    }
}
