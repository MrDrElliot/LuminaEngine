#pragma once

#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Json/Json.h"
#include "Core/Math/Math.h"

namespace Lumina::Import
{
    namespace GltfUri
    {
        NODISCARD inline bool IsData(FStringView Uri) { return Uri.StartsWith("data:"); }

        // The payload a base64 data URI carries.
        EDITOR_API bool DecodeData(FStringView Uri, TVector<uint8>& OutBytes);

        // The file path a relative URI names, with its percent escapes undone.
        EDITOR_API FString DecodePath(FStringView Uri);
    }

    // A glTF or GLB file with its buffers loaded. Load checks every range and index the geometry uses, so reading it later is safe from any thread.
    class EDITOR_API FGltfFile
    {
    public:

        enum class EComponent : uint16
        {
            Int8   = 5120,
            Uint8  = 5121,
            Int16  = 5122,
            Uint16 = 5123,
            Uint32 = 5125,
            Float  = 5126,
        };

        static constexpr int32       kTriangles        = 4;
        static constexpr FStringView kInvalidReference = "it refers to parts the file does not have.";
        static constexpr FStringView kAccessorPastEnd  = "an accessor reads past the end of its buffer.";

        struct FAttribute
        {
            FStringView Semantic;
            int32       Set      = 0;
            int32       Accessor = Constants::kIndexNone;
        };

        // What one blend shape adds to a primitive's vertices, either of which it can do without.
        struct FTarget
        {
            int32 Positions = Constants::kIndexNone;
            int32 Normals   = Constants::kIndexNone;
        };

        struct EDITOR_API FPrimitive
        {
            // The accessor of one attribute, or kIndexNone when the primitive has none.
            NODISCARD int32 Find(FStringView Semantic, int32 Set = 0) const;

            int32               Mode     = kTriangles;
            int32               Indices  = Constants::kIndexNone;
            int32               Material = Constants::kIndexNone;
            TVector<FAttribute> Attributes;
            TVector<FTarget>    Targets;
        };

        struct FMesh
        {
            FStringView          Name;
            TVector<FPrimitive>  Primitives;
            // One for each blend shape, empty where the file has none.
            TVector<FStringView> TargetNames;
        };

        struct FNode
        {
            FStringView    Name;
            FVector3       Translation = FVector3(0.0f);
            FQuat          Rotation    = FQuat(1.0f, 0.0f, 0.0f, 0.0f);
            FVector3       Scale       = FVector3(1.0f);

            // Authored as a matrix, which then stands in for the three above.
            bool           bHasMatrix  = false;
            FMatrix4       Matrix      = FMatrix4(1.0f);

            int32          Parent      = Constants::kIndexNone;
            int32          Mesh        = Constants::kIndexNone;
            int32          Camera      = Constants::kIndexNone;
            int32          Light       = Constants::kIndexNone;
            TVector<int32> Children;
        };

        // OutReason says what is wrong with the file, for whoever asked to complete with its name.
        bool Load(FStringView Path, FString& OutReason);

        // Everything without a typed form here, such as materials and animations, is read from the document itself.
        NODISCARD const FJsonValue& Root() const { return Document; }
        NODISCARD const FJsonValue& Lights() const { return Document["extensions"]["KHR_lights_punctual"]["lights"]; }

        NODISCARD const TVector<FNode>& Nodes() const { return NodeList; }
        NODISCARD const TVector<FMesh>& Meshes() const { return MeshList; }

        // The index Value holds into List, or kIndexNone when it holds none. Past the end of List marks the file invalid.
        int32 Reference(const FJsonValue& Value, const FJsonValue& List);
        NODISCARD bool HasInvalidReference() const { return bInvalidReference; }

        // The bytes of a buffer view, empty when its buffer carries no data.
        NODISCARD TSpan64<const uint8> ViewBytes(int32 View) const;

        NODISCARD int32 Count(int32 Accessor) const { return Accessors[Accessor].Count; }
        NODISCARD int32 Components(int32 Accessor) const { return Accessors[Accessor].Components; }

        // Fills OutCount elements of Width floats each, zeroing whatever the accessor does not supply.
        void ReadFloats(int32 Accessor, float* Out, int32 OutCount, int32 Width) const;

        // Fills Count(Accessor) indices offset by BaseVertex, and returns false when one names a vertex past VertexCount.
        NODISCARD bool ReadIndices(int32 Accessor, uint32* Out, uint32 BaseVertex, uint32 VertexCount) const;

    private:

        struct FBuffer
        {
            TVector64<uint8>     Owned;
            TSpan64<const uint8> Bytes;
            int64                Length = 0;
        };

        struct FBufferView
        {
            TVector<uint8>       Decoded;
            TSpan64<const uint8> Bytes;
            int64                Length = 0;
            int32                Stride = 0;
        };

        struct FAccessor
        {
            const uint8* Data        = nullptr;
            int32        Stride      = 0;
            int32        Count       = 0;
            int32        Components  = 0;
            EComponent   Component   = EComponent::Float;
            bool         bNormalized = false;

            // Elements a sparse accessor replaces after the ones above are read.
            int32        SparseCount     = 0;
            EComponent   SparseComponent = EComponent::Uint16;
            const uint8* SparseIndices   = nullptr;
            const uint8* SparseValues    = nullptr;
        };

        bool ParseContainer(FString& OutReason);
        bool CheckRequiredExtensions(FString& OutReason) const;
        bool LoadBuffers(FStringView Path, FString& OutReason);
        bool LoadViews(FString& OutReason);
        bool DecodeMeshopt(const FJsonValue& Compression, int32 ViewIndex, FString& OutReason);
        bool LoadAccessors();
        void LoadMeshes();
        bool LoadNodes();

        // The start of Size bytes at Offset in View, or null with OutFits cleared when they run past its end.
        const uint8* Slice(int32 View, int64 Offset, int64 Size, bool& OutFits) const;

        TVector64<uint8>     File;
        TSpan64<const uint8> BinaryChunk;
        FJsonValue           Document;
        TVector<FBuffer>     Buffers;
        TVector<FBufferView> Views;
        TVector<FAccessor>   Accessors;
        TVector<FMesh>       MeshList;
        TVector<FNode>       NodeList;
        bool                 bInvalidReference = false;
    };
}
