#include "EditorPCH.h"
#include "FbxObjects.h"

#include "Containers/Algorithm.h"
#include "Core/Math/Hash/Hash.h"
#include "TaskSystem/TaskSystem.h"

namespace Lumina::Import
{
    using EKind = FFbxObjects::EKind;

    namespace
    {
        struct FKindName
        {
            FStringView Type;
            // Left empty when every subtype of the type is alike.
            FStringView Subtype;
            EKind       Kind;
        };

        constexpr FKindName kKindNames[] =
        {
            { "NodeAttribute",      "Light",   EKind::Light },
            { "NodeAttribute",      "Camera",  EKind::Camera },
            { "NodeAttribute",      "",        EKind::Attribute },
            { "Geometry",           "Mesh",    EKind::Mesh },
            { "Geometry",           "Shape",   EKind::Shape },
            { "Geometry",           "",        EKind::Attribute },
            { "Deformer",           "Skin",    EKind::Skin },
            { "Deformer",           "Cluster", EKind::Cluster },
            { "Deformer",           "BlendShape",        EKind::Blend },
            { "Deformer",           "BlendShapeChannel", EKind::BlendChannel },
            { "Model",              "",        EKind::Node },
            { "Material",           "",        EKind::Material },
            { "Texture",            "",        EKind::Texture },
            { "LayeredTexture",     "",        EKind::LayeredTexture },
            { "Video",              "",        EKind::Video },
            { "AnimationStack",     "",        EKind::Clip },
            { "AnimationLayer",     "",        EKind::Layer },
            { "AnimationCurveNode", "",        EKind::AnimatedValue },
            { "AnimationCurve",     "",        EKind::Curve },
            { "Pose",               "",        EKind::Pose },
            { "Implementation",     "",        EKind::Shader },
            { "BindingTable",       "",        EKind::BindingTable },
        };

        EKind KindOf(FStringView Type, FStringView Subtype)
        {
            const FKindName* Found = Algo::FindIf(kKindNames, [=](const FKindName& Name) { return Name.Type == Type && (Name.Subtype.IsEmpty() || Name.Subtype == Subtype); });
            return Found != std::end(kKindNames) ? Found->Kind : EKind::Other;
        }

        // Fewer than this are done before other threads have woken up.
        constexpr uint32 kWorthSharing = 2048;

        FStringView WithoutPrefix(FStringView Name)
        {
            constexpr FStringView kPrefix = "Fbx";
            return Name.Len() > kPrefix.Len() && Name.StartsWith(kPrefix) ? Name.Mid(kPrefix.Len()) : Name;
        }

        // Older files list what a node and its attribute have together, so these tell the two apart.
        bool BelongsToNode(FStringView Property)
        {
            constexpr FStringView kFamilies[] =
            {
                "Geometric", "Lcl ", "MaxDamp", "MinDamp", "PreferedAngle", "Rotation", "Scaling", "Translation"
            };
            constexpr FStringView kNames[] =
            {
                "AxisLen", "DefaultAttributeIndex", "Freeze", "InheritType", "LODBox", "LookAtProperty", "NegativePercentShapeSupport",
                "PostRotation", "PreRotation", "QuaternionInterpolate", "Show", "UpVectorProperty", "Visibility", "Visibility Inheritance", "notes"
            };
            return Algo::AnyOf(kFamilies, [=](FStringView Family) { return Property.StartsWith(Family); })
                || Algo::AnyOf(kNames, [=](FStringView Name) { return Property == Name; });
        }
    }

    bool FFbxObjects::Read(FString& OutReason)
    {
        const int32 List = Document.Find(FFbxDocument::kRoot, "Objects");
        if (List == Constants::kIndexNone)
        {
            OutReason = "it is not an FBX file.";
            return false;
        }

        ReadDefinitions(Document.Find(FFbxDocument::kRoot, "Definitions"));
        const TVector<int32> Sources = Document.ListChildren(List);
        Objects.Reserve(Sources.Num() + 1);
        ById.Reserve(Sources.Num() + 1);
        Objects.AddDefaultedGetRef().Kind = EKind::Node;
        if (Document.Version() >= kFirstWithIds)
        {
            const int32 Scene = Document.Find(Document.Find(FFbxDocument::kRoot, "Documents"), "Document");
            ById.TryAdd(static_cast<uint64>(Document.Integer(Document.Find(Scene, "RootNode"))), kRoot);
        }
        else
        {
            ById.TryAdd(NameId(Document.IsBinary() ? FStringView("Scene\0\1Model", 12) : FStringView("Model::Scene")), kRoot);
        }

        AddObjects(Sources);
        ReadLinks(Document.ListChildren(Document.Find(FFbxDocument::kRoot, "Connections")));
        if (Document.Version() < kFirstWithIds)
        {
            ReadTakes(Document.Find(FFbxDocument::kRoot, "Takes"));
        }
        IndexLinks();
        return true;
    }

    int32 FFbxObjects::Add(FStringView Name, EKind Kind)
    {
        FObject& Object = Objects.AddDefaultedGetRef();
        Object.Name = Name;
        Object.Kind = Kind;
        return Objects.Num() - 1;
    }

    int32 FFbxObjects::AddSettings(int32 Node)
    {
        const int32 Object = Add({}, EKind::Other);
        Objects[Object].Properties = PropertyList(Node);
        return Object;
    }

    int32 FFbxObjects::Named(int32 Node, int32 Value) const
    {
        const bool   bHasIds = Document.Version() >= kFirstWithIds;
        const int32* Found   = ById.Find(bHasIds ? static_cast<uint64>(Document.Integer(Node, Value)) : NameId(Document.Text(Node, Value)));
        return Found != nullptr ? *Found : Constants::kIndexNone;
    }

    void FFbxObjects::Link(int32 From, int32 To, FStringView ToProperty)
    {
        Links.Add({ From, To, {}, ToProperty });
    }

    void FFbxObjects::AddObjects(const TVector<int32>& Sources)
    {
        TVector<FObject> Found(Sources.Num());
        Jobs::ParallelForOrSerial(static_cast<uint32>(Sources.Num()), kWorthSharing, [&](uint32 i) { Found[i] = Describe(Sources[i]); });

        const bool bHasIds = Document.Version() >= kFirstWithIds;
        for (const FObject& Each : Found)
        {
            const int32 Node = Each.Source;
            if (Node == Constants::kIndexNone)
            {
                continue;
            }
            const bool bCarries = !bHasIds && Document.Name(Node) == "Model" && ReadCarriedAttribute(Node);
            Objects.Add(Each);
            ById.TryAdd(bHasIds ? static_cast<uint64>(Document.Integer(Node)) : NameId(Document.Text(Node)), Objects.Num() - 1);
            if (bCarries)
            {
                Carried.TryAdd(Objects.Num() - 1, Objects.Num() - 2);
                Link(Objects.Num() - 2, Objects.Num() - 1);
            }
        }
    }

    // An object without a source is one that means nothing.
    FFbxObjects::FObject FFbxObjects::Describe(int32 Node) const
    {
        const bool bHasIds = Document.Version() >= kFirstWithIds;
        const int32 NameIndex = bHasIds ? 1 : 0;
        const TSpan<const FFbxDocument::FValue> Values = Document.Values(Node);
        if (Values.Num() < NameIndex + 2 || (bHasIds && !Document.IsNumber(Node, 0))
            || Values[NameIndex].Kind != FFbxDocument::EValue::Text || Values[NameIndex + 1].Kind != FFbxDocument::EValue::Text)
        {
            return {};
        }

        const FStringView Type    = Document.Name(Node);
        const FStringView Subtype = WithoutPrefix(Document.Text(Node, NameIndex + 1));
        FObject Object;
        Object.Name   = SplitName(Document.Text(Node, NameIndex)).Name;
        Object.Kind   = KindOf(Type, Subtype);
        Object.Source = Node;
        // Curves are most of what an animation has, and nothing asks for their properties.
        if (Object.Kind != EKind::Curve)
        {
            Object.Properties = PropertyList(Node);
            Object.Defaults   = FindDefaults(Type, Subtype);
        }
        return Object;
    }

    FFbxObjects::FTypeAndName FFbxObjects::SplitName(FStringView TypeAndName) const
    {
        // The two parts are the other way around in a binary file.
        const FStringView Separator = Document.IsBinary() ? FStringView("\0\1", 2) : FStringView("::");
        const int32       Split     = TypeAndName.Find(Separator);
        if (Split == Constants::kIndexNone)
        {
            return { {}, TypeAndName };
        }
        const FStringView First  = TypeAndName.Left(Split);
        const FStringView Second = TypeAndName.Mid(Split + Separator.Len());
        return Document.IsBinary() ? FTypeAndName{ Second, First } : FTypeAndName{ First, Second };
    }

    // Returns whether there is one, which is then the last object.
    bool FFbxObjects::ReadCarriedAttribute(int32 Node)
    {
        const FTypeAndName Holder  = SplitName(Document.Text(Node));
        const FStringView  Subtype = WithoutPrefix(Document.Text(Node, 1));
        const bool bUntoldMesh = Subtype.IsEmpty() && Document.Find(Node, "Vertices") != Constants::kIndexNone && Document.Find(Node, "PolygonVertexIndex") != Constants::kIndexNone;
        if ((Subtype.IsEmpty() || Subtype == "Model") && !bUntoldMesh && Holder.Type == "Model")
        {
            return false;
        }

        const EKind Kind = bUntoldMesh || Subtype == "Mesh" ? EKind::Mesh : Subtype == "Light" ? EKind::Light : Subtype == "Camera" ? EKind::Camera : EKind::Attribute;
        const FStringView AttributeName = Document.Text(Document.Find(Node, "NodeAttributeName"));
        const FStringView OwnName       = SplitName(AttributeName).Name;
        const int32 Attribute = Add(OwnName.IsEmpty() ? Holder.Name : OwnName, Kind);
        Objects[Attribute].Source     = Node;
        Objects[Attribute].Properties = PropertyList(Node);
        if (!AttributeName.IsEmpty() && AttributeName != Document.Text(Node))
        {
            ById.TryAdd(NameId(AttributeName), Attribute);
        }
        return true;
    }

    void FFbxObjects::ReadLinks(const TVector<int32>& Sources)
    {
        TVector<FLink> Found(Sources.Num());
        Jobs::ParallelForOrSerial(static_cast<uint32>(Sources.Num()), kWorthSharing, [&](uint32 i) { Found[i] = ReadLink(Sources[i]); });
        Links.Reserve(Links.Num() + Found.Num());
        for (const FLink& Link : Found)
        {
            if (Link.From != Constants::kIndexNone)
            {
                Links.Add(Link);
            }
        }
    }

    // A link from kIndexNone is one that means nothing.
    FFbxObjects::FLink FFbxObjects::ReadLink(int32 Node) const
    {
        constexpr FLink kNothing = { Constants::kIndexNone, Constants::kIndexNone, {}, {} };
        const FStringView Type = Document.Text(Node);
        const bool bFromProperty = Type == "PO" || Type == "PP";
        const bool bToProperty   = Type == "OP" || Type == "PP";
        if (Type != "OO" && !bFromProperty && !bToProperty)
        {
            return kNothing;
        }

        const auto Resolve = [&](int32 Value, FStringView Property) -> int32
        {
            const int32  Found     = Named(Node, Value);
            const int32* Attribute = !Property.IsEmpty() && !BelongsToNode(Property) ? Carried.Find(Found) : nullptr;
            return Attribute != nullptr ? *Attribute : Found;
        };
        const int32 To = bFromProperty ? 3 : 2;
        FLink Link;
        Link.FromProperty = bFromProperty ? Document.Text(Node, 2) : FStringView();
        Link.ToProperty   = bToProperty ? Document.Text(Node, To + 1) : FStringView();
        Link.From         = Resolve(1, Link.FromProperty);
        Link.To           = Resolve(To, Link.ToProperty);

        // Some exporters hang things that are not nodes from the root, where they mean nothing.
        const bool bKnown = Link.From != Constants::kIndexNone && Link.To != Constants::kIndexNone;
        if (!bKnown || (Link.To == kRoot && Objects[Link.From].Kind != EKind::Node))
        {
            return kNothing;
        }

        // Older files hang the skin from the node instead of from the mesh it carries.
        const int32* Mesh = Objects[Link.From].Kind == EKind::Skin ? Carried.Find(Link.To) : nullptr;
        Link.To = Mesh != nullptr ? *Mesh : Link.To;
        return Link;
    }

    // Older files keep animation as takes, which become the same objects newer files have.
    void FFbxObjects::ReadTakes(int32 Takes)
    {
        if (Takes == Constants::kIndexNone)
        {
            return;
        }
        for (const int32 Take : Document.Children(Takes))
        {
            if (Document.Name(Take) != "Take")
            {
                continue;
            }
            const int32 Clip = Add(Document.Text(Take), EKind::Clip);
            Objects[Clip].Source = Take;
            const int32 Layer = Add({}, EKind::Layer);
            Link(Layer, Clip);

            for (const int32 Model : Document.Children(Take))
            {
                const int32* Target = Document.Name(Model) == "Model" ? ById.Find(NameId(Document.Text(Model))) : nullptr;
                if (Target == nullptr)
                {
                    continue;
                }
                for (const int32 Channel : Document.Children(Model))
                {
                    const FStringView Property = Document.Name(Channel) == "Channel" ? Document.Text(Channel) : FStringView();
                    if (Property != "Transform")
                    {
                        ReadChannel(Channel, *Target, Layer, Property);
                        continue;
                    }
                    for (const int32 Part : Document.Children(Channel))
                    {
                        const FStringView Name = Document.Name(Part) == "Channel" ? Document.Text(Part) : FStringView();
                        ReadChannel(Part, *Target, Layer, Name == "T" ? "Lcl Translation" : Name == "R" ? "Lcl Rotation" : Name == "S" ? "Lcl Scaling" : "");
                    }
                }
            }
        }
    }

    void FFbxObjects::ReadChannel(int32 Channel, int32 Target, int32 Layer, FStringView Property)
    {
        const auto HoldsCurve = [this](int32 Node) { return Document.Find(Node, "Key") != Constants::kIndexNone || Document.Find(Node, "Default") != Constants::kIndexNone; };
        TInlineVector<int32, 3> Parts;
        if (Property.IsEmpty())
        {
            return;
        }
        if (HoldsCurve(Channel))
        {
            Parts.Add(Channel);
        }
        else
        {
            for (const int32 Part : Document.Children(Channel))
            {
                if (Parts.Num() < 3 && Document.Name(Part) == "Channel" && HoldsCurve(Part))
                {
                    Parts.Add(Part);
                }
            }
        }
        if (Parts.IsEmpty())
        {
            return;
        }

        const int32 Value = Add(Property, EKind::AnimatedValue);
        Objects[Value].Source = Channel;
        Link(Value, Layer);
        const int32* Attribute = BelongsToNode(Property) ? nullptr : Carried.Find(Target);
        Link(Value, Attribute != nullptr ? *Attribute : Target, Property);
        for (const int32 Part : Parts)
        {
            const int32 Curve = Add({}, EKind::Curve);
            Objects[Curve].Source = Part;
            Link(Curve, Value, Document.Text(Part));
        }
    }

    void FFbxObjects::IndexLinks()
    {
        IndexBy(Into, &FLink::To);
        IndexBy(OutOf, &FLink::From);
    }

    void FFbxObjects::IndexBy(FLinkIndex& Index, int32 FLink::* End) const
    {
        Index.First.Reset();
        Index.First.SetNum(Objects.Num() + 1, 0);
        for (const FLink& Link : Links)
        {
            ++Index.First[Link.*End + 1];
        }
        for (int32 i = 1; i < Index.First.Num(); ++i)
        {
            Index.First[i] += Index.First[i - 1];
        }

        TVector<int32> Next = Index.First;
        Index.Links.SetNum(Links.Num());
        for (int32 i = 0; i < Links.Num(); ++i)
        {
            Index.Links[Next[Links[i].*End]++] = i;
        }
    }

    int32 FFbxObjects::FirstInto(int32 To, EKind Kind, FStringView ToProperty) const
    {
        int32 Found = Constants::kIndexNone;
        ForEachInto(To, [&](const FLink& Link)
        {
            const bool bMatches = Found == Constants::kIndexNone && Link.FromProperty.IsEmpty() && Link.ToProperty == ToProperty && Objects[Link.From].Kind == Kind;
            Found = bMatches ? Link.From : Found;
        });
        return Found;
    }

    int32 FFbxObjects::FirstFrom(int32 From, EKind Kind) const
    {
        int32 Found = Constants::kIndexNone;
        ForEachFrom(From, [&](const FLink& Link)
        {
            const bool bMatches = Found == Constants::kIndexNone && Link.FromProperty.IsEmpty() && Link.ToProperty.IsEmpty() && Objects[Link.To].Kind == Kind;
            Found = bMatches ? Link.To : Found;
        });
        return Found;
    }

    uint64 FFbxObjects::NameId(FStringView TypeAndName) const
    {
        return Hash::XXHash::GetHash64(TypeAndName.GetData(), static_cast<size_t>(TypeAndName.Len()));
    }

    int32 FFbxObjects::PropertyList(int32 Node) const
    {
        const int32 List = Document.Find(Node, "Properties70");
        return List != Constants::kIndexNone ? List : Document.Find(Node, "Properties60");
    }

    // The last entry of a name wins.
    int32 FFbxObjects::FindEntry(int32 List, FStringView Name) const
    {
        int32 Found = Constants::kIndexNone;
        if (List != Constants::kIndexNone)
        {
            for (const int32 Entry : Document.Children(List))
            {
                Found = Document.Text(Entry) == Name ? Entry : Found;
            }
        }
        return Found;
    }

    void FFbxObjects::ReadDefinitions(int32 List)
    {
        for (const int32 Node : Document.ListChildren(List))
        {
            const FStringView Type = Document.Text(Node);
            if (Document.Name(Node) != "ObjectType" || Algo::AnyOf(Definitions, [=](const FDefinition& Other) { return Other.Type == Type; }))
            {
                continue;
            }
            const int32 Template = Document.Find(Node, "PropertyTemplate");
            const bool  bAnyKind = Type == "Material" || Type == "Model" || Type == "AnimationStack" || Type == "AnimationLayer";
            Definitions.Add({ Type, WithoutPrefix(Document.Text(Template)), PropertyList(Template), bAnyKind });
        }
    }

    int32 FFbxObjects::FindDefaults(FStringView Type, FStringView Subtype) const
    {
        const auto Found = Algo::FindIf(Definitions, [=](const FDefinition& Definition) { return Definition.Type == Type; });
        return Found != Definitions.end() && (Found->bAnyKind || Found->Subtype == Subtype) ? Found->Properties : Constants::kIndexNone;
    }

    int32 FFbxObjects::Property(int32 Object, FStringView Name) const
    {
        const int32 Own = FindEntry(Objects[Object].Properties, Name);
        return Own != Constants::kIndexNone ? Own : FindEntry(Objects[Object].Defaults, Name);
    }

    // A name, its type and flags come first, and newer files add a second type.
    int32 FFbxObjects::FirstValue(int32 Entry) const
    {
        return Document.Name(Entry) == "P" ? 4 : 3;
    }

    double FFbxObjects::Real(int32 Object, FStringView Name, double Default) const
    {
        const int32 Entry = Property(Object, Name);
        return Entry != Constants::kIndexNone ? Document.Real(Entry, FirstValue(Entry)) : Default;
    }

    int64 FFbxObjects::Integer(int32 Object, FStringView Name, int64 Default) const
    {
        const int32 Entry = Property(Object, Name);
        return Entry != Constants::kIndexNone ? EntryInteger(Entry) : Default;
    }

    FStringView FFbxObjects::Text(int32 Object, FStringView Name) const
    {
        const int32 Entry = Property(Object, Name);
        if (Entry == Constants::kIndexNone)
        {
            return {};
        }
        const int32 First = FirstValue(Entry);
        return Document.Text(Entry, Document.IsNumber(Entry, First) ? First + 1 : First);
    }

    FDVector3 FFbxObjects::EntryVector(int32 Entry) const
    {
        const int32 First = FirstValue(Entry);
        FDVector3 Value(0.0);
        for (int32 i = 0; i < 3 && Document.IsNumber(Entry, First + i); ++i)
        {
            Value[i] = Document.Real(Entry, First + i);
        }
        return Value;
    }

    int64 FFbxObjects::EntryInteger(int32 Entry) const
    {
        return Document.Integer(Entry, FirstValue(Entry));
    }
}
