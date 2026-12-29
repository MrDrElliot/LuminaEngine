#pragma once
#include "Containers/Function.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Memory/SmartPtr.h"
#include "Core/Reflection/PropertyCustomization/PropertyEditContext.h"
#include "Core/Reflection/Type/LuminaTypes.h"

namespace Lumina
{
    class FArrayProperty;
    class FMapProperty;

    class RUNTIME_API FPropertyHandle
    {
    public:

        FPropertyHandle(void* InContainerPtr, FProperty* InProperty, int32 InIndex = 0);
        FPropertyHandle(void* InContainerPtr, void* InDefaultContainerPtr, FProperty* InProperty, int32 InIndex = 0);

        /** Array-element handle; ContainerPtr is the array instance (resolved via GetAt per access,
         *  so it survives reallocation), InProperty is the element property. */
        FPropertyHandle(FArrayProperty* InOwnerArray, void* InArrayPtr, void* InDefaultArrayPtr, FProperty* InElementProperty, int32 InIndex);

        /** Map-entry handle; ContainerPtr is the map instance, resolved by iteration Index each access. bInIsKey
         *  selects the key or value slot of that pair; InProperty is the key or value property accordingly. */
        FPropertyHandle(FMapProperty* InOwnerMap, void* InMapPtr, void* InDefaultMapPtr, FProperty* InProperty, int32 InIndex, bool bInIsKey);

        /** Resolves to the property's value (the member itself, or the live array element). Null container yields null. */
        void* GetValuePtr() const;

        /** As GetValuePtr but against the default container; null when no default is plumbed. */
        void* GetDefaultValuePtr() const;

        /** Accessor-aware typed read/write for plain members; direct (no accessor) for array elements. */
        template<std::copyable T>
        void GetValue(T* OutValue) const
        {
            if (OwnerArray != nullptr || OwnerMap != nullptr)
            {
                if (const void* Ptr = GetValuePtr())
                {
                    *OutValue = *static_cast<const T*>(Ptr);
                }
            }
            else
            {
                Property->GetValue(ContainerPtr, OutValue, Index);
            }
        }

        template<std::copyable T>
        void SetValue(const T& InValue) const
        {
            if (OwnerArray != nullptr || OwnerMap != nullptr)
            {
                if (void* Ptr = GetValuePtr())
                {
                    *static_cast<T*>(Ptr) = InValue;
                }
            }
            else
            {
                Property->SetValue(ContainerPtr, InValue, Index);
            }
        }

        // The same for a value whose type only Property knows. Out and In are constructed values of that type.
        void ReadValue(void* Out) const;
        void WriteValue(const void* In) const;

        /** False if no default container plumbed (e.g. struct edited without a CDO). */
        bool DiffersFromDefault() const;

        /** No-op without default. Caller handles change notifications. */
        void ResetToDefault();

        bool HasDefault() const { return DefaultContainerPtr != nullptr; }

        // Why Candidate, a value of the property's type, is refused here by the property's EditValidate function. Empty when allowed, and for array and map entries.
        FString CheckValue(const void* Candidate) const;

        // The same for the value held now.
        FString CheckCurrentValue() const;

        void* ContainerPtr;
        void* DefaultContainerPtr = nullptr;
        FProperty* Property;

        // The type ContainerPtr points at when the drawer knows it, which can derive from the struct that declares Property.
        const CStruct* ContainerStruct = nullptr;
        int32 Index = 0;

        /** Non-null marks this as an array element; ContainerPtr is then the array instance. */
        FArrayProperty* OwnerArray = nullptr;

        /** Non-null marks this as a map entry; ContainerPtr is then the map instance, addressed by Index. */
        FMapProperty* OwnerMap = nullptr;
        /** For a map entry, true resolves the key slot, false the value slot. */
        bool bMapKey = false;
    };

    enum class EPropertyChangeOp : uint8
    {
        None,
        Updated,
        Started,
        Finished,
    };

    // Brackets dirty frames into one edit session, since only Finished reaches FinishChangeCallback.
    class FPropertyEditSession
    {
    public:

        // bInteractionActive is a held drag or an open popup; false closes the session on the next frame, as a click or a pick wants.
        EPropertyChangeOp Advance(bool bDirty, bool bInteractionActive = false)
        {
            if (bDirty)
            {
                if (bOpen)
                {
                    return EPropertyChangeOp::Updated;
                }
                bOpen = true;
                return EPropertyChangeOp::Started;
            }

            if (bOpen && !bInteractionActive)
            {
                bOpen = false;
                return EPropertyChangeOp::Finished;
            }

            return EPropertyChangeOp::None;
        }

    private:

        bool bOpen = false;
    };
    
    // What a details search is looking for.
    struct FPropertySearch
    {
        FStringView Text;
        // Only what differs from its default.
        bool        bOnlyChanged = false;

        bool IsActive() const { return bOnlyChanged || !Text.IsEmpty(); }
    };

    struct RUNTIME_API IPropertyTypeCustomization : TSharedFromThis<IPropertyTypeCustomization>
    {
    public:

        virtual ~IPropertyTypeCustomization() = default;

        virtual EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args) = 0;
        
        EPropertyChangeOp UpdateAndDraw(const TSharedPtr<FPropertyHandle>& Property, const FPropertyDrawArgs& Args);

        virtual void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>& Property) = 0;

        virtual void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>& Property) = 0;

        // Narrows what DrawProperty shows to the details search, and reports whether anything is left.
        virtual bool ApplySearch(const TSharedPtr<FPropertyHandle>& Property, const FPropertySearch& Search) { return true; }

        // Value editors stop at a set width so they stay beside their label, and a wide one such as a curve takes the whole row instead.
        virtual bool FillsRow() const { return false; }

        // Names for the lines of a value drawn on several, one frame high each, which the panel shows where a heading already names the property.
        virtual TSpan<const FCStringView> GetLineNames() const { return {}; }

        // Whether one of those lines differs from the default, and puts just that one back.
        virtual bool LineDiffers(const FPropertyHandle& Property, int32 Line) const { return false; }
        virtual void ResetLine(const FPropertyHandle& Property, int32 Line) {}

        // Set by the panel while those names are beside the value, so it need not mark the lines itself.
        bool bLinesNamed = false;

        // Set by the panel. One whose own widgets write while it draws calls this before the first write, so undo keeps the old value.
        TFunction<void()> OpenEdit;
    };
    
    class RUNTIME_API FPropertyCustomizationRegistry
    {
    public:
        using PropertyCustomizationRegisterFn = TFunction<TSharedPtr<IPropertyTypeCustomization>()>;

        
        void RegisterPropertyCustomization(const FName& Name, PropertyCustomizationRegisterFn Callback);
        void UnregisterPropertyCustomization(const FName& Name);

        bool IsTypeRegistered(const FName& Name);
        
        #if USING(WITH_DEV_UI)
        // What draws Property in place of its default editor, or null. The class it names comes first, then one covering its type.
        TSharedPtr<IPropertyTypeCustomization> FindForProperty(const FProperty& Property) const;

        // The same for every value of a struct or enum, which is also how a whole struct or component is drawn.
        TSharedPtr<IPropertyTypeCustomization> FindForType(const CField& Type) const;
        #endif

    private:

        THashMap<FName, PropertyCustomizationRegisterFn> RegisteredProperties;
    };
}
