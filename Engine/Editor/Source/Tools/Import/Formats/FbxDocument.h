#pragma once

#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"

namespace Lumina::Import
{
    // The tree of named nodes and values an FBX file is made of, whether it was saved as binary or as text.
    class EDITOR_API FFbxDocument
    {
    public:

        enum class EValue : uint8
        {
            Integer,
            Real,
            Text,
            // Elements in the file's own encoding, which Read decodes.
            Array,
        };

        // Left without defaults, like FNode, so that a big file does not clear its lists before filling them.
        struct FValue
        {
            union
            {
                int64       Integer;
                double      Real;
                const char* Bytes;
            };
            // The length of a text, or of an array written as one. The element count of a binary array.
            uint32 Size;
            EValue Kind;
            char   Element;
        };

        struct FNode
        {
            const char* Name;
            int32       NameLength;
            int32       FirstValue;
            int32       ValueCount;
            // One past the last descendant, which is the next sibling when there is one.
            int32       End;
        };

        struct FChildIterator
        {
            const FNode* Nodes;
            int32        Node;

            int32 operator*() const { return Node; }
            FChildIterator& operator++() { Node = Nodes[Node].End; return *this; }
            bool operator!=(const FChildIterator& Other) const { return Node != Other.Node; }
        };

        struct FChildRange
        {
            const FNode* Nodes;
            int32        Parent;

            FChildIterator begin() const { return { Nodes, Parent + 1 }; }
            FChildIterator end() const { return { Nodes, Nodes[Parent].End }; }
        };

        static constexpr int32 kRoot = 0;

        // Takes over the bytes of a file. OutReason says what is wrong with them.
        bool Parse(TVector<uint8>&& Bytes, FString& OutReason);

        // Such as 7400 for a file of version 7.4.
        NODISCARD int32 Version() const { return FileVersion; }
        NODISCARD bool IsBinary() const { return bBinary; }

        NODISCARD FStringView Name(int32 Node) const { return FStringView(Nodes[Node].Name, Nodes[Node].NameLength); }
        NODISCARD FChildRange Children(int32 Node) const { return { Nodes.GetData(), Node }; }

        // The same as a list, to share out between threads.
        NODISCARD TVector<int32> ListChildren(int32 Parent) const;

        // The first child of that name, or kIndexNone. A Parent of kIndexNone has no children.
        NODISCARD int32 Find(int32 Parent, FStringView ChildName) const;

        NODISCARD TSpan<const FValue> Values(int32 Node) const;

        // One value of a node, or the default when it is missing or of another kind. Numbers convert between the two kinds.
        NODISCARD FStringView Text(int32 Node, int32 Index = 0) const;
        NODISCARD int64 Integer(int32 Node, int32 Index = 0, int64 Default = 0) const;
        NODISCARD double Real(int32 Node, int32 Index = 0, double Default = 0.0) const;
        NODISCARD bool IsNumber(int32 Node, int32 Index) const;

        // Every number a node holds, as an array or value by value, for a vector one after another. Returns false for one that is damaged. Safe from any thread.
        template <typename T>
        bool Read(int32 Node, TVector<T>& Out) const;

        // Roughly how many bytes Read has to go through, to share the work out evenly.
        NODISCARD int64 ReadCost(int32 Node) const;

        // The bytes embedded in a node, decoded into Scratch when the file is a text.
        TSpan<const uint8> ReadBytes(int32 Node, TVector<uint8>& Scratch) const;

    private:

        class FBinaryParser;
        class FTextParser;

        TVector<uint8>  File;
        TVector<FNode>  Nodes;
        TVector<FValue> ValueList;
        int32           FileVersion = 0;
        bool            bBinary     = false;
    };
}
