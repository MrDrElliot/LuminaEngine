#pragma once

#include "FbxDocument.h"
#include "Containers/Span.h"
#include "Core/Math/Math.h"

namespace Lumina::Import
{
    // An FBX file in its own axes and units. Load checks every index into its lists, so only those of cluster vertices can miss.
    class EDITOR_API FFbxFile
    {
    public:

        struct EDITOR_API FTransform
        {
            FDVector3   Translation = FDVector3(0.0);
            FDoubleQuat Rotation    = FDoubleQuat(1.0, 0.0, 0.0, 0.0);
            FDVector3   Scale       = FDVector3(1.0);

            NODISCARD FDoubleMatrix4 ToMatrix() const;
        };

        // Parents come before their children, and the children of a node are next to each other. The first node is the root.
        struct FNode
        {
            FStringView    Name;
            int32          Parent     = Constants::kIndexNone;
            int32          FirstChild = 0;
            int32          ChildCount = 0;
            int32          Mesh       = Constants::kIndexNone;
            int32          Light      = Constants::kIndexNone;
            int32          Camera     = Constants::kIndexNone;
            FTransform     Local;
            FDoubleMatrix4 World      = FDoubleMatrix4(1.0);
        };

        enum class ELight : uint8
        {
            Point,
            Directional,
            Spot,
            Area,
            Volume,
        };

        struct FLight
        {
            FStringView Name;
            ELight      Kind       = ELight::Point;
            bool        bCasts     = true;
            FDVector3   Color      = FDVector3(1.0);
            double      Intensity  = 1.0;
            // Degrees across the whole cone.
            double      InnerAngle = 0.0;
            double      OuterAngle = 0.0;
            // In meters, and zero when nothing cuts the light off.
            double      Range      = 0.0;
        };

        struct FCamera
        {
            bool   bOrthographic = false;
            double OrthoWidth    = 0.0;
            // Degrees from top to bottom.
            double FieldOfView   = 0.0;
            double Near          = 0.0;
            double Far           = 0.0;
        };

        // A value for each corner. Corners holds which one a corner uses, and is empty when they simply follow each other.
        template <typename T>
        struct TLayer
        {
            TVector<T>     Values;
            TVector<int32> Corners;

            NODISCARD bool IsEmpty() const { return Values.IsEmpty(); }
            NODISCARD int32 ValueOf(int32 Corner) const { return Corners.IsEmpty() ? Corner : Corners[Corner]; }
        };

        struct FUVSet
        {
            FStringView Name;
            int32       Index = 0;
        };

        struct FMesh
        {
            FStringView        Name;
            TVector<FDVector3> Positions;
            // The position each corner uses. FaceEnds holds one past the last corner of each face.
            TVector<int32>     Corners;
            TVector<int32>     FaceEnds;
            // Which of the mesh's materials each face uses, empty when they all use the first.
            TVector<int32>     FaceMaterials;
            TVector<int32>     Materials;
            TLayer<FDVector3>  Normals;
            TLayer<FDVector2>  UVs[2];
            TLayer<FDVector4>  Colors;
            // Every set the mesh has, of which UVs holds the first two.
            TVector<FUVSet>    UVSets;
            // Only the first one moves anything.
            TVector<int32>     Skins;
            TVector<int32>     BlendChannels;
        };

        // A sculpted copy of a mesh, as offsets for the positions it moves. Load leaves Normals empty when they do not match.
        struct FShape
        {
            TVector<int32>     Positions;
            TVector<FDVector3> Offsets;
            TVector<FDVector3> Normals;
        };

        // What a slider drives, which is a shape or a run of them that it goes through. FullWeights has the percentage each is reached at.
        struct FBlendChannel
        {
            FStringView     Name;
            double          Percent = 0.0;
            TVector<int32>  Shapes;
            TVector<double> FullWeights;
        };

        // What moves with one bone. Weights go with Vertices one for one, and those the mesh does not have mean nothing.
        struct FCluster
        {
            int32           Bone            = Constants::kIndexNone;
            FDoubleMatrix4  GeometryToBone  = FDoubleMatrix4(1.0);
            FDoubleMatrix4  GeometryToWorld = FDoubleMatrix4(1.0);
            TVector<int32>  Vertices;
            TVector<double> Weights;
        };

        struct FSkin
        {
            TVector<int32> Clusters;
        };

        struct FImage
        {
            // Where it should be when the file was moved along with its images, and where it was when the file was saved.
            FString            Path;
            FStringView        SavedPath;
            TSpan<const uint8> Content;
            TVector<uint8>     DecodedContent;
        };

        struct FTexture
        {
            int32       Image         = Constants::kIndexNone;
            bool        bClampU       = false;
            bool        bHasTransform = false;
            FStringView UVSet;
            FVector2    Offset        = FVector2(0.0f);
            FVector2    Scale         = FVector2(1.0f);
            float       Rotation      = 0.0f;
        };

        enum class EMap : uint8
        {
            BaseColor,
            BaseFactor,
            Metalness,
            Roughness,
            Normal,
            Occlusion,
            EmissionColor,
            EmissionFactor,
            Opacity,
            SpecularFactor,
            SpecularIOR,
            CoatFactor,
            CoatRoughness,
            Count,
        };

        // Texture is one that has an image, found through whatever the file wraps it in.
        struct FMap
        {
            bool      bHasValue = false;
            FDVector3 Value     = FDVector3(0.0);
            int32     Texture   = Constants::kIndexNone;
        };

        struct FMaterial
        {
            FStringView Name;
            FMap        Maps[static_cast<int32>(EMap::Count)];
            // The roughness map holds how smooth the surface is instead.
            bool        bGlossiness  = false;
            bool        bEmission    = false;
            bool        bCoat        = false;
            bool        bDoubleSided = false;
            bool        bUnlit       = false;

            NODISCARD const FMap& operator[](EMap Map) const { return Maps[static_cast<int32>(Map)]; }
            NODISCARD FMap& operator[](EMap Map) { return Maps[static_cast<int32>(Map)]; }
        };

        template <typename T>
        struct TKeys
        {
            TVector<double> Times;
            TVector<T>      Values;
        };

        // The local transform of a node over time, in seconds from the start of the clip.
        struct FTrack
        {
            int32              Node = 0;
            TKeys<FDVector3>   Translation;
            TKeys<FDoubleQuat> Rotation;
            TKeys<FDVector3>   Scale;
        };

        // The percentage of a blend channel over time.
        struct FBlendTrack
        {
            int32         Channel = 0;
            TKeys<double> Percent;
        };

        struct FClip
        {
            FStringView          Name;
            double               Duration = 0.0;
            TVector<FTrack>      Tracks;
            TVector<FBlendTrack> BlendTracks;
        };

        bool Load(FStringView Path, FString& OutReason);

        TVector<FNode>         Nodes;
        TVector<FLight>        Lights;
        TVector<FCamera>       Cameras;
        TVector<FMesh>         Meshes;
        TVector<FSkin>         Skins;
        TVector<FCluster>      Clusters;
        TVector<FShape>        Shapes;
        TVector<FBlendChannel> BlendChannels;
        TVector<FImage>        Images;
        TVector<FTexture>      Textures;
        TVector<FMaterial>     Materials;
        TVector<FClip>         Clips;

        // Turns the file's axes into the engine's, mirroring them when the file is right-handed.
        FDoubleMatrix3     Axes = FDoubleMatrix3(1.0);
        double             UnitMeters = 0.01;

    private:

        // Owns every name and embedded image above.
        FFbxDocument       Document;
    };
}
