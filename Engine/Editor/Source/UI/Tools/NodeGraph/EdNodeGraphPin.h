#pragma once

#include "imgui.h"
#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Core/Math/Color.h"
#include "Memory/SmartPtr.h"
#include "Containers/Name.h"
#include "GraphEditor.h"

namespace Lumina
{
    class CEdGraphNode;
    class CObject;
    class FProperty;
    struct FGraphPinType;

    // A connection point on a node, owned by that node and rebuilt with it, so never saved on its own.
    class EDITOR_API FEdNodeGraphPin
    {
    public:

        friend class CEdNodeGraph;
        friend class CEdGraphNode;

        FEdNodeGraphPin()
            : PinID(0)
            , bSingleInput(0)
            , bInputPin(0)
            , bDrawPinEditor(false)
            , bHidePinDuringConnection(true)
            , bDisabled(false)
        {}

        virtual ~FEdNodeGraphPin() = default;

        FEdNodeGraphPin(const FEdNodeGraphPin&) = delete;
        FEdNodeGraphPin& operator=(const FEdNodeGraphPin&) = delete;

        // Pins carry no reflected class, so each pin type answers with the address of its own tag for PinCast.
        static const void* StaticPinKind();
        virtual const void* GetPinKind() const { return StaticPinKind(); }
        
        // Draws the bound member's editor on an unwired input.
        virtual void DrawPin();

        // True for a compact inline editor on an unconnected input, which the draw loop right-aligns into a column.
        virtual bool HasInlineEditor() const;

        // The owning node's member that holds this pin's value while no wire drives it.
        void BindDefaultProperty(FProperty* Property) { DefaultProperty = Property; }
        FProperty* GetDefaultProperty() const { return DefaultProperty; }

        // What a compiler bakes in for an unconnected pin, zero when the pin binds no member.
        float ReadFloatDefault() const;
        int32 ReadIntDefault() const;
        bool ReadBoolDefault() const;
        CObject* ReadObjectDefault() const;
        
        void SetPinName(const FString& Name) { PinName = Name; }
        const FString& GetPinName() const { return PinName; }

        // Shown under the name and type when the pin is hovered.
        void SetPinTooltip(const FString& Tooltip) { PinTooltip = Tooltip; }
        const FString& GetPinTooltip() const { return PinTooltip; }

        // Names a type the graph's schema declares, which then supplies the pin's color, shape and connection rule.
        void SetSchemaType(FName Type) { SchemaType = Type; }

        // A wildcard pin answers with the type wired to its group, none while nothing is.
        FName GetSchemaType() const;

        // Untyped pins of one group on a node all take the type of whatever is wired to any of them.
        void SetWildcardGroup(FName Group) { WildcardGroup = Group; }
        FName GetWildcardGroup() const { return WildcardGroup; }

        // Null for an untyped pin, or one whose node is in no graph yet.
        const FGraphPinType* FindSchemaType() const;

        bool ShouldHideDuringConnection() const { return bHidePinDuringConnection; }
        void SetHideDuringConnection(bool bHide) { bHidePinDuringConnection = bHide; }
        
        virtual uint32 GetPinColor() const;
        virtual bool IsExecutionPin() const;
        virtual EGraphPinShape GetPinShape() const;

        // What the tooltip calls the value this pin carries, empty for an untyped pin.
        virtual FString GetPinTypeName() const;
        void SetPinColor(uint32 Color) { PinColor = Color;}
                
        void AddConnection(FEdNodeGraphPin* Pin) { Connections.Add(Pin); }
        void RemoveConnection(FEdNodeGraphPin* Pin);
        FORCEINLINE TVector<FEdNodeGraphPin*> GetConnections() const { return Connections; }
        FORCEINLINE FEdNodeGraphPin* GetConnection(int32 Index) const { return Connections[Index]; }
        void DisconnectFrom(FEdNodeGraphPin* OtherPin);
        void ClearConnections();

        bool IsSingleInput() const { return bSingleInput; }
        bool HasConnection() const { return !Connections.IsEmpty(); }
        uint32 GetPinGUID() const { return PinID; }
        CEdGraphNode* GetOwningNode() const { return OwningNode; }

        bool ShouldDrawEditor() const { return bDrawPinEditor; }
        void SetShouldDrawEditor(bool bNew) { bDrawPinEditor = bNew; }

        // Disabled pins draw faded and reject new connections, while existing connections are preserved.
        bool IsDisabled() const { return bDisabled; }
        void SetDisabled(bool bNew) { bDisabled = bNew; }
        
        template<typename T>
        requires(std::is_base_of_v<CEdGraphNode, T>)
        T* GetOwningNode()
        {
            return static_cast<T*>(GetOwningNode());
        }

        template<typename T>
        requires(std::is_base_of_v<FEdNodeGraphPin, T>)
        T* GetConnection(int32 Index)
        {
            return static_cast<T*>(Connections[Index]);
        }

        template<typename T>
        requires(std::is_base_of_v<FEdNodeGraphPin, T>)
        bool IsA() const
        {
            return std::is_same_v<T, FEdNodeGraphPin> || GetPinKind() == T::StaticPinKind();
        }
        
    
    public:

        FString                         PinName;
        FString                         PinTooltip;
        FName                           SchemaType;
        FName                           WildcardGroup;
        uint32                          PinColor = IM_COL32(255, 255, 255, 255);

        /** Stable per-pin id, hashed from the owning node's name + pin name + direction. 32-bit: a
            16-bit space collided on large graphs and mis-restored links on load. */
        uint32                          PinID;
        
        TVector<FEdNodeGraphPin*>       Connections;
        
        CEdGraphNode*                   OwningNode = nullptr;
        uint8                           bSingleInput:1;
        uint8                           bInputPin:1;
        uint8                           bDrawPinEditor:1;
        uint8                           bHidePinDuringConnection:1;
        uint8                           bDisabled:1;

    private:

        void* GetDefaultValuePtr() const;
        void DrawEnumButton(void* Value);

        FProperty* DefaultProperty = nullptr;
        bool       bExecutionPin = false;
    };

    template<typename T>
    requires(std::is_base_of_v<FEdNodeGraphPin, T>)
    T* PinCast(FEdNodeGraphPin* Pin)
    {
        return Pin != nullptr && Pin->IsA<T>() ? static_cast<T*>(Pin) : nullptr;
    }

    template<typename T>
    requires(std::is_base_of_v<FEdNodeGraphPin, T>)
    const T* PinCast(const FEdNodeGraphPin* Pin)
    {
        return Pin != nullptr && Pin->IsA<T>() ? static_cast<const T*>(Pin) : nullptr;
    }
}
