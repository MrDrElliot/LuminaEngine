#pragma once

#include "Containers/HashTable.h"
#include "Core/Math/Math.h"
#include "FbxDocument.h"

namespace Lumina::Import
{
    // The objects of an FBX document with their properties, and the links between them. Object 0 is the root node.
    class FFbxObjects
    {
    public:

        enum class EKind : uint8
        {
            Other,
            Node,
            // Anything a node can carry that is not a mesh, a light or a camera.
            Attribute,
            Mesh,
            Light,
            Camera,
            Skin,
            Cluster,
            Blend,
            BlendChannel,
            Shape,
            Pose,
            Material,
            Texture,
            LayeredTexture,
            Video,
            Shader,
            BindingTable,
            Clip,
            Layer,
            AnimatedValue,
            Curve,
        };

        struct FObject
        {
            FStringView Name;
            EKind       Kind       = EKind::Other;
            // Where the document describes it, which older files do for a node and what it carries at once.
            int32       Source     = Constants::kIndexNone;
            int32       Properties = Constants::kIndexNone;
            int32       Defaults   = Constants::kIndexNone;
        };

        struct FLink
        {
            int32       From = 0;
            int32       To   = 0;
            FStringView FromProperty;
            FStringView ToProperty;
        };

        static constexpr int32 kRoot = 0;

        // From this version on objects have ids of their own, where older files refer to them by name.
        static constexpr int32 kFirstWithIds = 7000;

        explicit FFbxObjects(const FFbxDocument& InDocument) : Document(InDocument) {}

        bool Read(FString& OutReason);

        int32 Add(FStringView Name, EKind Kind);
        // An object with the properties of a node of the document that is not one of its objects.
        int32 AddSettings(int32 Node);
        void Link(int32 From, int32 To, FStringView ToProperty = {});

        // Sorts the links by what they lead to and come from, which everything below needs.
        void IndexLinks();

        NODISCARD int32 Num() const { return Objects.Num(); }
        NODISCARD const FObject& operator[](int32 Object) const { return Objects[Object]; }
        NODISCARD static bool IsAttribute(EKind Kind) { return Kind >= EKind::Attribute && Kind <= EKind::Camera; }

        // Calls Visit with each link in the order the file has them.
        template <typename TVisitor>
        void ForEachInto(int32 To, TVisitor&& Visit) const { ForEach(Into, To, Visit); }
        template <typename TVisitor>
        void ForEachFrom(int32 From, TVisitor&& Visit) const { ForEach(OutOf, From, Visit); }

        // The object a value of the document names, or kIndexNone.
        NODISCARD int32 Named(int32 Node, int32 Value) const;

        // The first object of a kind linked to another, through a property when one is named.
        NODISCARD int32 FirstInto(int32 To, EKind Kind, FStringView ToProperty = {}) const;
        NODISCARD int32 FirstFrom(int32 From, EKind Kind) const;

        // The entry of a property in the document, from the object itself or else from the defaults of its type.
        NODISCARD int32 Property(int32 Object, FStringView Name) const;
        NODISCARD bool Has(int32 Object, FStringView Name) const { return Property(Object, Name) != Constants::kIndexNone; }
        NODISCARD double Real(int32 Object, FStringView Name, double Default) const;
        NODISCARD int64 Integer(int32 Object, FStringView Name, int64 Default) const;
        NODISCARD FStringView Text(int32 Object, FStringView Name) const;

        // The numbers of a property entry, zero past the last one it has.
        NODISCARD FDVector3 EntryVector(int32 Entry) const;
        NODISCARD int64 EntryInteger(int32 Entry) const;

        const FFbxDocument& Document;
        TVector<FLink>      Links;

    private:

        struct FLinkIndex
        {
            TVector<int32> First;
            TVector<int32> Links;
        };

        struct FTypeAndName
        {
            FStringView Type;
            FStringView Name;
        };

        // The properties every object of a type starts out with.
        struct FDefinition
        {
            FStringView Type;
            FStringView Subtype;
            int32       Properties;
            bool        bAnyKind;
        };

        template <typename TVisitor>
        void ForEach(const FLinkIndex& Index, int32 Object, TVisitor&& Visit) const
        {
            for (int32 i = Index.First[Object]; i < Index.First[Object + 1]; ++i)
            {
                Visit(Links[Index.Links[i]]);
            }
        }

        NODISCARD uint64 NameId(FStringView TypeAndName) const;
        NODISCARD int32 PropertyList(int32 Node) const;
        NODISCARD int32 FirstValue(int32 Entry) const;
        NODISCARD int32 FindEntry(int32 List, FStringView Name) const;
        NODISCARD int32 FindDefaults(FStringView Type, FStringView Subtype) const;

        void ReadDefinitions(int32 List);
        void AddObjects(const TVector<int32>& Sources);
        NODISCARD FObject Describe(int32 Node) const;
        NODISCARD FTypeAndName SplitName(FStringView TypeAndName) const;
        bool ReadCarriedAttribute(int32 Node);
        void ReadLinks(const TVector<int32>& Sources);
        NODISCARD FLink ReadLink(int32 Node) const;
        void ReadTakes(int32 Takes);
        void ReadChannel(int32 Channel, int32 Target, int32 Layer, FStringView Property);
        void IndexBy(FLinkIndex& Index, int32 FLink::* End) const;

        TVector<FDefinition>    Definitions;
        TVector<FObject>        Objects;
        THashMap<uint64, int32> ById;
        // What a node of an older file carries, since links name both by the node.
        THashMap<int32, int32>  Carried;
        FLinkIndex              Into;
        FLinkIndex              OutOf;
    };
}
