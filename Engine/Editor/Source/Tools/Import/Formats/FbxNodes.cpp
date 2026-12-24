#include "EditorPCH.h"
#include "FbxReader.h"

#include <cmath>
#include <numbers>

#include "Containers/Algorithm.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import
{
    namespace
    {
        constexpr double kScaleTolerance = 0.001;

        // Rounds away the noise a conversion between units leaves.
        double RoundToPowerOfTen(double Value)
        {
            constexpr double kNoise = 9.5367431640625e-7;
            if (Value <= 0.0)
            {
                return Value;
            }
            const double Nearest = std::pow(10.0, std::round(std::log10(Value)));
            return std::abs(Value - Nearest) <= Nearest * kNoise ? Nearest : Value;
        }

        double SumOfAbs(const FDVector3& V)
        {
            return std::abs(V.x) + std::abs(V.y) + std::abs(V.z);
        }

        bool IgnoresParentScale(const FNodeProperties& Properties)
        {
            const double Type = Properties[ENodeProperty::InheritType].x;
            return Type == 0.0 || Type == 2.0;
        }

        // Takes on the scale of every ancestor one axis at a time, without the shear that comes with turning it.
        bool ScalesByAxis(const FNodeProperties& Properties)
        {
            return Properties[ENodeProperty::InheritType].x == 0.0;
        }

        int32 ReadDigits(FStringView& Text)
        {
            constexpr int32 kLargest = 9999;
            int32 Number = 0;
            while (!Text.IsEmpty() && Text[0] >= '0' && Text[0] <= '9')
            {
                Number = Number < kLargest ? Number * 10 + (Text[0] - '0') : Number;
                Text = Text.Mid(1);
            }
            return Number;
        }
    }

    // Blender signs its files with its own version and then, after the last dash, the version of the exporter itself.
    void FFbxReader::ReadExporter()
    {
        FStringView Creator = Document.Text(Document.Find(Document.Find(FFbxDocument::kRoot, "FBXHeaderExtension"), "Creator"));
        if (!Creator.StartsWith("Blender") || !Creator.Contains('-'))
        {
            return;
        }
        for (int32 Part = 0; Part < 2 && Creator.Contains('-'); ++Part)
        {
            Creator = Creator.Mid(Creator.Find('-') + 1);
        }

        Creator = Creator.TrimStart();
        for (int32 Part = 0; Part < 3; ++Part)
        {
            BlenderVersion = BlenderVersion * 100 + ReadDigits(Creator);
            Creator = Creator.StartsWith('.') ? Creator.Mid(1) : Creator;
        }
    }

    void FFbxReader::ReadSettings()
    {
        int32 Settings = Document.Find(FFbxDocument::kRoot, "GlobalSettings");
        Settings = Settings != Constants::kIndexNone ? Settings : Document.Find(Document.Find(FFbxDocument::kRoot, "Objects"), "GlobalSettings");
        const int32 Object = Settings != Constants::kIndexNone ? Objects.AddSettings(Settings) : FFbxObjects::kRoot;

        const double Unit = Objects.Real(Object, "UnitScaleFactor", 1.0);
        File.UnitMeters    = RoundToPowerOfTen(Unit * 0.01);
        OriginalUnitMeters = RoundToPowerOfTen(Objects.Real(Object, "OriginalUnitScaleFactor", Unit) * 0.01);
        File.UnitMeters    = File.UnitMeters > 0.0 ? File.UnitMeters : 1.0;

        // The engine has X pointing the other way from the format's right.
        constexpr FDVector3 kEngineAxes[] = { FDVector3(-1.0, 0.0, 0.0), FDVector3(0.0, 1.0, 0.0), FDVector3(0.0, 0.0, 1.0) };
        constexpr FStringView kNames[]     = { "CoordAxis", "UpAxis", "FrontAxis" };
        constexpr FStringView kSignNames[] = { "CoordAxisSign", "UpAxisSign", "FrontAxisSign" };
        FDoubleMatrix3 Axes(0.0);
        for (int32 i = 0; i < 3; ++i)
        {
            const int64 Axis = Objects.Integer(Object, kNames[i], 3);
            const int64 Sign = Objects.Integer(Object, kSignNames[i], 2);
            if (Axis >= 0 && Axis < 3)
            {
                Axes[static_cast<int32>(Axis)] = kEngineAxes[i] * (Sign > 0 ? 1.0 : -1.0);
            }
        }
        File.Axes = std::abs(Math::Determinant(Axes)) == 1.0 ? Axes : FDoubleMatrix3(1.0);

        // Newer files can count time in finer steps than every version before them did.
        const int32 Header     = Document.Find(FFbxDocument::kRoot, "FBXHeaderExtension");
        const int32 Definition = Document.Find(Document.Find(Header, "OtherFlags"), "TCDefinition");
        constexpr int32 kFirstWithDefinition = 8000;
        constexpr int32 kFirstHeaderWithDefinition = 1004;
        constexpr int64 kOldDefinition = 127;
        const bool bDefined = Definition != Constants::kIndexNone && Document.Integer(Document.Find(Header, "FBXHeaderVersion")) >= kFirstHeaderWithDefinition;
        if (bDefined ? Document.Integer(Definition) != kOldDefinition : Document.Version() >= kFirstWithDefinition)
        {
            TicksPerSecond = 141120000.0;
        }
    }

    void FFbxReader::AddNodeProperties(int32 List, FNodeProperties& Properties) const
    {
        if (List == Constants::kIndexNone)
        {
            return;
        }
        for (const int32 Entry : Document.Children(List))
        {
            const ENodeProperty Property = FindNodeProperty(Document.Text(Entry));
            if (Property != ENodeProperty::Count)
            {
                Properties[Property] = Objects.EntryVector(Entry);
            }
        }
    }

    void FFbxReader::ReadNodeProperties()
    {
        for (int32 Object = 0; Object < Objects.Num(); ++Object)
        {
            if (Objects[Object].Kind == EKind::Node)
            {
                NodeSources[ItemOf(Object)].Object = Object;
            }
        }

        // Every node but the root is of one type, so they all start out the same.
        FNodeProperties Defaults;
        if (NodeSources.Num() > 1)
        {
            AddNodeProperties(Objects[NodeSources[1].Object].Defaults, Defaults);
        }
        constexpr uint32 kWorthSharing = 128;
        Jobs::ParallelFor(static_cast<uint32>(NodeSources.Num()) - 1, [&](uint32 i)
        {
            FNodeSource& Node = NodeSources[i + 1];
            Node.Properties = Defaults;
            AddNodeProperties(Objects[Node.Object].Properties, Node.Properties);
        }, kWorthSharing);
    }

    bool FFbxReader::ReadNodes()
    {
        ReadNodeProperties();
        LinkSourceNodes();
        const int32 OwnNodes = NodeSources.Num();
        AddGeometryHelpers();
        AddScaleHelpers();
        if (NodeSources.Num() > OwnNodes)
        {
            RedirectLinksToHelpers();
            Objects.IndexLinks();
        }
        if (!SortNodes())
        {
            return Fail("its nodes are their own ancestors.");
        }
        PlaceNodes();
        return true;
    }

    void FFbxReader::LinkSourceNodes()
    {
        for (const FFbxObjects::FLink& Link : Objects.Links)
        {
            const bool bNodes = Link.FromProperty.IsEmpty() && Link.ToProperty.IsEmpty() && Objects[Link.From].Kind == EKind::Node && Objects[Link.To].Kind == EKind::Node;
            if (!bNodes)
            {
                continue;
            }
            FNodeSource& Child  = NodeSources[ItemOf(Link.From)];
            FNodeSource& Parent = NodeSources[ItemOf(Link.To)];
            if (Child.Parent == Constants::kIndexNone)
            {
                Child.Parent      = ItemOf(Link.To);
                Child.NextSibling = Parent.FirstChild;
                Parent.FirstChild = ItemOf(Link.From);
            }
            Parent.bUnscaledChildren |= Link.To != FFbxObjects::kRoot && IgnoresParentScale(Child.Properties);
        }
    }

    // A geometric transform moves what a node carries but not its children, so what it carries goes on a child of its own.
    void FFbxReader::AddGeometryHelpers()
    {
        for (int32 i = 0, Count = NodeSources.Num(); i < Count; ++i)
        {
            const FNodeProperties& Source = NodeSources[i].Properties;
            const FDVector3 Translation = Source[ENodeProperty::GeometricTranslation];
            const FDVector3 Rotation    = Source[ENodeProperty::GeometricRotation];
            const FDVector3 Scaling     = Source[ENodeProperty::GeometricScaling];
            if (Translation == FDVector3(0.0) && Rotation == FDVector3(0.0) && Scaling == FDVector3(1.0))
            {
                continue;
            }

            NodeSources[i].GeometryHelper = NodeSources.Num();
            FNodeSource& Helper = NodeSources.AddDefaultedGetRef();
            Helper.bGeometryHelper = true;
            Helper.Object = Objects.Add({}, EKind::Node);
            Helper.Properties[ENodeProperty::Translation] = Translation;
            Helper.Properties[ENodeProperty::Rotation]    = Rotation;
            Helper.Properties[ENodeProperty::Scaling]     = Scaling;
            Items.Add(NodeSources.Num() - 1);
            Objects.Link(Helper.Object, NodeSources[i].Object);
        }
    }

    // A node some of whose children stay out of its scale keeps the scale on a child of its own, with the children that do take it.
    void FFbxReader::AddScaleHelpers()
    {
        constexpr double kSmallestScale = 0.01;
        for (int32 i = 0, Count = NodeSources.Num(); i < Count; ++i)
        {
            const FNodeSource& Node = NodeSources[i];
            const FDVector3 Scale = Node.Properties[ENodeProperty::Scaling];
            if (!Node.bUnscaledChildren || Node.ScaleHelper != Constants::kIndexNone
                || (SumOfAbs(Scale - FDVector3(1.0)) < kScaleTolerance && std::abs(Scale.x) > kSmallestScale && HasConstantScale(i)))
            {
                continue;
            }

            AddScaleHelper(i);
            int32 Next = NodeSources[i].FirstChild;
            while (Next != Constants::kIndexNone)
            {
                const int32 Child = Next;
                const bool bReached = NodeSources[Child].Parent == i ? ScalesByAxis(NodeSources[Child].Properties) : IgnoresParentScale(NodeSources[Child].Properties);
                Next = Constants::kIndexNone;
                if (bReached && !NodeSources[Child].bVisited)
                {
                    NodeSources[Child].bVisited = true;
                    AddScaleHelper(Child);
                    Next = NodeSources[Child].FirstChild;
                }
                for (int32 Up = Child; Next == Constants::kIndexNone && Up != i; Up = NodeSources[Up].Parent)
                {
                    Next = NodeSources[Up].NextSibling;
                }
            }
        }
    }

    void FFbxReader::AddScaleHelper(int32 Node)
    {
        if (NodeSources[Node].ScaleHelper != Constants::kIndexNone)
        {
            return;
        }
        NodeSources[Node].ScaleHelper = NodeSources.Num();
        FNodeSource& Helper = NodeSources.AddDefaultedGetRef();
        Helper.bScaleHelper = true;
        Helper.Object = Objects.Add({}, EKind::Node);
        Helper.Properties[ENodeProperty::Scaling] = NodeSources[Node].Properties[ENodeProperty::Scaling];
        NodeSources[Node].Properties[ENodeProperty::Scaling] = FDVector3(1.0);
        Items.Add(NodeSources.Num() - 1);
        Objects.Link(Helper.Object, NodeSources[Node].Object);
    }

    bool FFbxReader::HasConstantScale(int32 Node) const
    {
        bool bConstant = true;
        const FDVector3 Scale = NodeSources[Node].Properties[ENodeProperty::Scaling];
        Objects.ForEachInto(NodeSources[Node].Object, [&](const FFbxObjects::FLink& Link)
        {
            if (!Link.FromProperty.IsEmpty() || Link.ToProperty != "Lcl Scaling" || Objects[Link.From].Kind != EKind::AnimatedValue)
            {
                return;
            }
            const FAnimatedValue& Value = AnimatedValues[Items[Link.From]];
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                bConstant &= std::abs(Value.Default[Axis] - Scale[Axis]) < kScaleTolerance;
                if (Value.Curves[Axis] != Constants::kIndexNone)
                {
                    bConstant &= Algo::AllOf(Curves[Value.Curves[Axis]].Keys, [&](const FCurveKey& Key) { return std::abs(Key.Value - Scale[Axis]) < kScaleTolerance; });
                }
            }
        });
        return bConstant;
    }

    void FFbxReader::RedirectLinksToHelpers()
    {
        for (FFbxObjects::FLink& Link : Objects.Links)
        {
            const EKind From = Objects[Link.From].Kind;
            if (Objects[Link.To].Kind == EKind::Node)
            {
                const FNodeSource& Node = NodeSources[ItemOf(Link.To)];
                if (FFbxObjects::IsAttribute(From) && Node.GeometryHelper != Constants::kIndexNone)
                {
                    Link.To = NodeSources[Node.GeometryHelper].Object;
                    continue;
                }

                const FNodeSource* Child = From == EKind::Node ? &NodeSources[ItemOf(Link.From)] : nullptr;
                const bool bTakesScale = Child != nullptr ? !Child->bScaleHelper && !IgnoresParentScale(Child->Properties)
                                                          : From != EKind::AnimatedValue || Link.ToProperty == "Lcl Scaling";
                if (Node.ScaleHelper != Constants::kIndexNone && bTakesScale)
                {
                    Link.To = NodeSources[Node.ScaleHelper].Object;
                }
            }
            else if (From == EKind::Node && Objects[Link.To].Kind == EKind::Cluster && NodeSources[ItemOf(Link.From)].ScaleHelper != Constants::kIndexNone)
            {
                Link.From = NodeSources[NodeSources[ItemOf(Link.From)].ScaleHelper].Object;
            }
        }
    }

    // Puts parents before their children and brothers next to each other, which is the order everything else counts on.
    bool FFbxReader::SortNodes()
    {
        const int32 Count = NodeSources.Num();
        for (FNodeSource& Node : NodeSources)
        {
            Node.Parent = Node.Object != FFbxObjects::kRoot ? FFbxObjects::kRoot : Constants::kIndexNone;
        }
        for (int32 i = 0; i < Count; ++i)
        {
            Objects.ForEachInto(NodeSources[i].Object, [&](const FFbxObjects::FLink& Link)
            {
                if (Link.FromProperty.IsEmpty() && Link.ToProperty.IsEmpty() && Objects[Link.From].Kind == EKind::Node)
                {
                    NodeSources[ItemOf(Link.From)].Parent = i;
                }
            });
        }
        for (FNodeSource& Node : NodeSources)
        {
            for (int32 Up = Node.Parent; Up != Constants::kIndexNone; Up = NodeSources[Up].Parent)
            {
                if (++Node.Depth > Count)
                {
                    return false;
                }
                if (NodeSources[Up].Depth > 0)
                {
                    Node.Depth += NodeSources[Up].Depth;
                    break;
                }
            }
        }

        // Compared from the first member to the last.
        struct FRank
        {
            int32 Depth;
            int32 ParentObject;
            bool  bNoGeometryHelper;
            bool  bNoScaleHelper;
            int32 Object;
            int32 Node;

            auto operator<=>(const FRank&) const = default;
        };
        TVector<FRank> Order;
        Order.Reserve(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            const FNodeSource& Node = NodeSources[i];
            Order.Add({ Node.Depth, Node.Parent != Constants::kIndexNone ? NodeSources[Node.Parent].Object : 0, !Node.bGeometryHelper, !Node.bScaleHelper, Node.Object, i });
        }
        Algo::Sort(Order);

        TVector<int32> Place(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            Place[Order[i].Node] = i;
        }
        const auto Moved = [&Place](int32 Node) { return Node != Constants::kIndexNone ? Place[Node] : Node; };
        TVector<FNodeSource> Sorted;
        Sorted.Reserve(Count);
        for (const FRank& Rank : Order)
        {
            FNodeSource& Source = Sorted.AddGetRef(NodeSources[Rank.Node]);
            Source.Parent         = Moved(Source.Parent);
            Source.ScaleHelper    = Moved(Source.ScaleHelper);
            Source.GeometryHelper = Moved(Source.GeometryHelper);
            ItemOf(Source.Object) = Sorted.Num() - 1;
        }
        NodeSources = Move(Sorted);
        return true;
    }

    void FFbxReader::PlaceNodes()
    {
        File.Nodes.SetNum(NodeSources.Num());
        for (int32 i = 1; i < NodeSources.Num(); ++i)
        {
            FNodeSource&     Source = NodeSources[i];
            FNodeSource&     Above  = NodeSources[Source.Parent];
            FFbxFile::FNode& Node   = File.Nodes[i];
            FFbxFile::FNode& Parent = File.Nodes[Source.Parent];
            Node.Name   = Objects[Source.Object].Name;
            Node.Parent = Source.Parent;
            Parent.FirstChild = Parent.ChildCount++ == 0 ? i : Parent.FirstChild;

            const bool bIgnoresScale = !Source.bScaleHelper && !Source.bGeometryHelper && IgnoresParentScale(Source.Properties);
            Source.ScaleSource = !bIgnoresScale ? Constants::kIndexNone : ScalesByAxis(Source.Properties) ? Source.Parent : Above.ScaleSource;

            const auto ScaleOf = [this](int32 Owner) { return Owner != Constants::kIndexNone && NodeSources[Owner].ScaleHelper != Constants::kIndexNone ? File.Nodes[NodeSources[Owner].ScaleHelper].Local.Scale : FDVector3(1.0); };
            Node.Local = Source.Properties.Transform(ScaleOf(Source.Parent));
            if (Source.bScaleHelper)
            {
                Node.Local.Scale = Node.Local.Scale * ScaleOf(Above.ScaleSource);
            }
            Node.World = Parent.World * Node.Local.ToMatrix();

            Objects.ForEachInto(Source.Object, [&](const FFbxObjects::FLink& Link)
            {
                if (!Link.FromProperty.IsEmpty() || !Link.ToProperty.IsEmpty())
                {
                    return;
                }
                const EKind Kind = Objects[Link.From].Kind;
                Node.Mesh   = Kind == EKind::Mesh ? ItemOf(Link.From) : Node.Mesh;
                Node.Light  = Kind == EKind::Light ? ItemOf(Link.From) : Node.Light;
                Node.Camera = Kind == EKind::Camera ? ItemOf(Link.From) : Node.Camera;
            });
        }
    }

    void FFbxReader::ReadLight(int32 Object)
    {
        FFbxFile::FLight& Light = File.Lights[ItemOf(Object)];
        Light.Name = Objects[Object].Name;
        const int64 Type = Objects.Integer(Object, "LightType", 0);
        Light.Kind      = Type >= 0 && Type <= static_cast<int64>(FFbxFile::ELight::Volume) ? static_cast<FFbxFile::ELight>(Type) : FFbxFile::ELight::Point;
        Light.bCasts    = Objects.Integer(Object, "CastLight", 1) != 0;
        Light.Color     = Objects.Has(Object, "Color") ? Objects.EntryVector(Objects.Property(Object, "Color")) : Light.Color;
        Light.Intensity = Objects.Real(Object, "Intensity", 100.0) / 100.0;
        Light.InnerAngle = Objects.Real(Object, "InnerAngle", Objects.Real(Object, "HotSpot", 0.0));
        Light.OuterAngle = Objects.Real(Object, "OuterAngle", Objects.Real(Object, "ConeAngle", Objects.Real(Object, "Cone angle", 0.0)));
        if (Objects.Integer(Object, "EnableFarAttenuation", 0) != 0)
        {
            Light.Range = Objects.Real(Object, "FarAttenuationEnd", 0.0) * OriginalUnitMeters;
        }
    }

    void FFbxReader::ReadCamera(int32 Object)
    {
        enum class EAperture : int64 { Both, Horizontal, Vertical, FocalLength };
        enum class EGateFit : int64 { None, Vertical, Horizontal, Fill, Overscan, Stretch };
        enum class EAspect : int64 { Window, Ratio, Resolution, Width, Height };
        // Width and height in inches of the film each format numbers from 1.
        constexpr FDVector2 kFilms[] =
        {
            FDVector2(1.0, 1.0),     FDVector2(0.404, 0.295), FDVector2(0.493, 0.292), FDVector2(0.864, 0.630), FDVector2(0.816, 0.612), FDVector2(0.980, 0.735),
            FDVector2(0.825, 0.446), FDVector2(0.864, 0.732), FDVector2(2.066, 0.906), FDVector2(1.485, 0.991), FDVector2(2.080, 1.480), FDVector2(2.772, 2.072),
        };
        constexpr int64  kAnamorphic       = 7;
        constexpr double kMillimetersPerInch = 25.4;
        constexpr double kRadians          = std::numbers::pi / 180.0;

        const auto Choice = [&](FStringView Name, int64 Default, int64 Largest)
        {
            const int64 Value = Objects.Integer(Object, Name, Default);
            return Value >= 0 && Value <= Largest ? Value : Default;
        };
        const auto Real = [&](FStringView Name, double Default) { return Objects.Real(Object, Name, Default); };

        FFbxFile::FCamera& Camera = File.Cameras[ItemOf(Object)];
        Camera.bOrthographic = Choice("CameraProjectionType", 0, 1) == 1;
        Camera.Near = Real("NearPlane", 0.0);
        Camera.Far  = Real("FarPlane", 0.0);

        const int64 Format = Choice("ApertureFormat", 0, static_cast<int64>(std::size(kFilms)) - 1);
        FDVector2 Film(Real("FilmWidth", kFilms[Format].x), Real("FilmHeight", kFilms[Format].y));
        FDVector2 Aspect(Real("AspectWidth", Real("AspectW", 0.0)), Real("AspectHeight", Real("AspectH", 0.0)));
        const FDVector2 Frame = Film.x > 0.0 && Film.y > 0.0 ? Film : FDVector2(1.0);
        if (Aspect.x <= 0.0 && Aspect.y <= 0.0)
        {
            Aspect = FDVector2(Film.x > 0.0 ? Film.x : 1.0, Film.y > 0.0 ? Film.y : 1.0);
        }
        else if (Aspect.x <= 0.0)
        {
            Aspect.x = Aspect.y / Frame.y * Frame.x;
        }
        else if (Aspect.y <= 0.0)
        {
            Aspect.y = Aspect.x / Frame.x * Frame.y;
        }
        Film.y *= Real("FilmSqueezeRatio", Format == kAnamorphic ? 2.0 : 1.0);

        const EAspect AspectMode = static_cast<EAspect>(Choice("AspectRatioMode", 0, static_cast<int64>(EAspect::Height)));
        const double Ratio     = AspectMode == EAspect::Width ? 1.0 / Aspect.y : AspectMode == EAspect::Height ? Aspect.x : Aspect.x / Aspect.y;
        const double FilmRatio = Film.x / Film.y;
        EGateFit Fit = static_cast<EGateFit>(Choice("GateFit", 0, static_cast<int64>(EGateFit::Stretch)));
        Fit = Fit == EGateFit::Fill ? (Ratio > FilmRatio ? EGateFit::Horizontal : EGateFit::Vertical)
            : Fit == EGateFit::Overscan ? (Ratio < FilmRatio ? EGateFit::Horizontal : EGateFit::Vertical) : Fit;

        // Blender writes how wide the view is, where everything else writes a zoom on a view of 30 units.
        constexpr double kViewSize = 30.0;
        const double Extent = Real("OrthoZoom", 1.0) * (BlenderVersion > 0 ? 1.0 : kViewSize);
        Camera.OrthoWidth = Fit == EGateFit::Vertical ? Extent * Ratio : Extent;

        const double Angle = Real("FieldOfView", 0.0);
        switch (static_cast<EAperture>(Choice("ApertureMode", static_cast<int64>(EAperture::Vertical), static_cast<int64>(EAperture::FocalLength))))
        {
        case EAperture::Both:       Camera.FieldOfView = Real("FieldOfViewY", 0.0); break;
        case EAperture::Vertical:   Camera.FieldOfView = Angle; break;
        case EAperture::Horizontal: Camera.FieldOfView = std::atan(std::tan(Angle * kRadians * 0.5) / Ratio) / kRadians * 2.0; break;
        case EAperture::FocalLength:
        {
            const double Height = Fit == EGateFit::Horizontal ? Film.x / Ratio : Film.y;
            Camera.FieldOfView = std::atan(Height * kMillimetersPerInch / Real("FocalLength", 0.0) * 0.5) / kRadians * 2.0;
            break;
        }
        }
    }
}
