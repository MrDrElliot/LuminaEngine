#pragma once

#include "FbxFile.h"
#include "FbxObjects.h"

namespace Lumina::Import
{
    // Degrees around each axis, turned in one of the six orders the format numbers.
    NODISCARD FDoubleQuat EulerToQuat(const FDVector3& Degrees, int32 Order);
    NODISCARD FDVector3 QuatToEuler(const FDoubleQuat& Rotation, int32 Order);

    // What the transform of a node is worked out from.
    enum class ENodeProperty : uint8
    {
        Translation,
        Rotation,
        Scaling,
        PreRotation,
        PostRotation,
        RotationOffset,
        RotationPivot,
        ScalingOffset,
        ScalingPivot,
        RotationOrder,
        RotationActive,
        RotationSpaceForLimitOnly,
        InheritType,
        GeometricTranslation,
        GeometricRotation,
        GeometricScaling,
        Count,
    };

    NODISCARD ENodeProperty FindNodeProperty(FStringView Name);

    struct FNodeProperties
    {
        FNodeProperties();

        NODISCARD const FDVector3& operator[](ENodeProperty Property) const { return Values[static_cast<int32>(Property)]; }
        NODISCARD FDVector3& operator[](ENodeProperty Property) { return Values[static_cast<int32>(Property)]; }

        NODISCARD int32 RotationOrder() const;
        NODISCARD bool HasPivots() const;

        // The translation is multiplied by ParentScale, for a node whose parent keeps its scale to itself.
        NODISCARD FDVector3 Translation(const FDVector3& ParentScale) const;
        NODISCARD FDoubleQuat Rotation() const;
        NODISCARD FFbxFile::FTransform Transform(const FDVector3& ParentScale) const;

        FDVector3 Values[static_cast<int32>(ENodeProperty::Count)];
    };

    struct FCurveKey
    {
        double Time       = 0.0;
        double Value      = 0.0;
        // How far the handles on either side reach, in seconds and in value.
        float  LeftTime   = 0.0f;
        float  LeftValue  = 0.0f;
        float  RightTime  = 0.0f;
        float  RightValue = 0.0f;

        enum class EShape : uint8
        {
            Hold,
            // Takes on the next key's value right away.
            HoldNext,
            Linear,
            Cubic,
        };
        EShape Shape = EShape::Hold;
    };

    struct FCurveEnd
    {
        enum class EMode : uint8
        {
            Hold,
            Slope,
            Repeat,
            RepeatMirrored,
            RepeatOnward,
        };
        EMode Mode  = EMode::Hold;
        int32 Count = Constants::kIndexNone;
    };

    struct FCurve
    {
        TVector<FCurveKey> Keys;
        FCurveEnd          Before;
        FCurveEnd          After;

        // Cursor remembers where the last time was found, which makes going through a curve in order quick.
        NODISCARD double Evaluate(double Time, double Default, double TicksPerSecond, int32& Cursor) const;

    private:

        NODISCARD double Between(double Time, int32& Cursor) const;
        NODISCARD double Beyond(double Time, double TicksPerSecond, int32& Cursor) const;
    };

    // Arrays of a document to decode, which is most of the work of loading one, so every thread takes part in it.
    class FArrayReads
    {
    public:

        explicit FArrayReads(const FFbxDocument& InDocument) : Document(InDocument) {}

        // Out has to stay where it is until Run is done, and is left empty when there is no such node.
        template <typename T>
        void Add(int32 Node, TVector<T>& Out)
        {
            if (Node != Constants::kIndexNone)
            {
                Reads.Add({ Document.ReadCost(Node), Node, &Out, [](const FFbxDocument& From, int32 At, void* Into) { return From.Read(At, *static_cast<TVector<T>*>(Into)); } });
            }
        }

        // Returns false when any of them is damaged.
        bool Run();

    private:

        struct FRead
        {
            int64 Cost;
            int32 Node;
            void* Out;
            bool (*Decode)(const FFbxDocument& From, int32 At, void* Into);
        };

        const FFbxDocument& Document;
        TVector<FRead>      Reads;
    };

    enum class ELayerMapping : uint8
    {
        None,
        Corner,
        Vertex,
        Face,
        Same,
    };

    // How a file gives out the values of a layer.
    struct FLayerSource
    {
        ELayerMapping  Mapping  = ELayerMapping::None;
        bool           bIndexed = false;
        TVector<int32> Indices;
    };

    // The arrays of a mesh that only matter while it is put together.
    struct FMeshArrays
    {
        FLayerSource   Normals;
        FLayerSource   UVs[2];
        FLayerSource   Colors;
        ELayerMapping  Materials      = ELayerMapping::None;
        bool           bEdgeSmoothing = false;
        bool           bFaceSmoothing = false;
        TVector<uint8> EdgeSmoothing;
        TVector<uint8> FaceSmoothing;
        // The corner each edge starts from.
        TVector<int32> Edges;
    };

    struct FClusterArrays
    {
        TVector<double> Transform;
        TVector<double> TransformLink;
    };

    struct FCurveArrays
    {
        TVector<int64> Times;
        TVector<float> Values;
        TVector<int32> Flags;
        TVector<int32> Repeats;
        TVector<float> Data;
        // The same numbers for the texts that write them as whole numbers with the bits of a float.
        TVector<int32> DataBits;
    };

    // Fills an FFbxFile from its document.
    class FFbxReader
    {
    public:

        FFbxReader(FFbxFile& InFile, const FFbxDocument& InDocument, FStringView InPath, FString& InReason);

        bool Read();

    private:

        using EKind = FFbxObjects::EKind;

        // A node of the file before it has its place in the tree, in the same order as FFbxFile::Nodes once it does.
        struct FNodeSource
        {
            int32           Object         = Constants::kIndexNone;
            FNodeProperties Properties;
            // The child that holds this node's scale, so children that do not inherit it can stay out of it.
            int32           ScaleHelper    = Constants::kIndexNone;
            // The ancestor whose scale a node takes on when its parent's scale does not reach it.
            int32           ScaleSource    = Constants::kIndexNone;
            int32           Parent         = Constants::kIndexNone;
            int32           FirstChild     = Constants::kIndexNone;
            int32           NextSibling    = Constants::kIndexNone;
            int32           GeometryHelper = Constants::kIndexNone;
            int32           Depth          = 0;
            bool            bGeometryHelper = false;
            bool            bScaleHelper    = false;
            bool            bUnscaledChildren = false;
            bool            bVisited        = false;
        };

        struct FAnimatedValue
        {
            FDVector3 Default   = FDVector3(0.0);
            int32     Curves[3] = { Constants::kIndexNone, Constants::kIndexNone, Constants::kIndexNone };
        };

        class FClipBaker;

        bool Fail(FStringView Why);
        void NumberItems();
        NODISCARD int32& ItemOf(int32 Object) { return Items[Object]; }

        void ReadSettings();
        void ReadExporter();

        void ReadNodeProperties();
        void AddNodeProperties(int32 List, FNodeProperties& Properties) const;
        bool ReadNodes();
        void LinkSourceNodes();
        void AddGeometryHelpers();
        void AddScaleHelpers();
        void AddScaleHelper(int32 Node);
        NODISCARD bool HasConstantScale(int32 Node) const;
        void RedirectLinksToHelpers();
        bool SortNodes();
        void PlaceNodes();
        void ReadLight(int32 Object);
        void ReadCamera(int32 Object);

        void CollectMesh(int32 Object);
        bool ReadMeshes();
        // What a mesh uses of a kind, or else what the first node that shows it does.
        NODISCARD TVector<int32> HeldByMesh(int32 Object, EKind Kind) const;
        void CollectCluster(int32 Object);
        bool ReadSkins();
        void CollectShape(int32 Object);
        bool ReadBlendShapes();
        NODISCARD FDoubleMatrix4 FindBindPose(int32 Bone) const;

        struct FShaderModel;
        struct FShaderBinding
        {
            FStringView ShaderProperty;
            FStringView MaterialProperty;
        };

        void ReadTextures();
        void ReadTexturePlacement(int32 Object, FFbxFile::FTexture& Texture) const;
        // The first texture with an image among those a texture is made of, itself included.
        NODISCARD int32 FindImageTexture(int32 Object, TVector<int32>& Visited) const;
        void LinkMeshTextures();
        void ReadMaterials();
        NODISCARD const FShaderModel& FindShaderModel(int32 Object, int32 Shader) const;
        void ReadMaterial(int32 Object);

        bool ReadCurves();
        NODISCARD bool ReadCurve(int32 Source, FCurve& Curve) const;
        NODISCARD bool ReadCurveArrays(int32 Source, FCurveArrays& Arrays) const;
        NODISCARD bool ReadTakeCurve(int32 Source, FCurve& Curve) const;
        void ReadAnimatedValues();
        void ReadClips();
        NODISCARD FDVector2 FindClipRange(int32 Object) const;

        FFbxFile&               File;
        const FFbxDocument&     Document;
        FStringView             Path;
        FString&                Reason;
        FFbxObjects             Objects;
        FArrayReads             Reads;

        // Where each object went in the list of its kind.
        TVector<int32>          Items;
        TVector<FNodeSource>    NodeSources;
        TVector<FCurve>         Curves;
        TVector<FAnimatedValue> AnimatedValues;
        TVector<FMeshArrays>    MeshArrays;
        TVector<FClusterArrays> ClusterArrays;

        double                  OriginalUnitMeters = 0.01;
        double                  TicksPerSecond     = 46186158000.0;
        // Such as 41200 for Blender 4.12, and zero for any other exporter.
        int32                   BlenderVersion     = 0;
    };
}
