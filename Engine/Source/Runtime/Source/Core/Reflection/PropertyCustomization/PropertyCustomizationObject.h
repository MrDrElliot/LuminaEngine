#pragma once

#include "Containers/Name.h"
#include "Containers/String.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectMacros.h"
#include "Memory/SmartPtr.h"
#include "PropertyCustomizationObject.generated.h"

namespace Lumina
{
    class CField;
    class FProperty;
    struct IPropertyTypeCustomization;

    // Draws a value in the details panel with ImGui. Derive it in C++ or C# and declare a property named Value of the type it edits.
    REFLECT(Scriptable)
    class RUNTIME_API CPropertyCustomization : public CObject
    {
        GENERATED_BODY()

    public:

        // Draws Value and writes an edit back to it. The editor commits the change, so undo and change events work as for any value.
        FUNCTION()
        virtual void Draw() {}

        // True to draw every value of Value's struct or enum, not only the properties naming this class. Asked on a new instance.
        FUNCTION()
        virtual bool CustomizesType() { return false; }

        // True for a wide value such as a curve, which takes the whole row instead of stopping at the usual width.
        FUNCTION()
        virtual bool FillsRow() { return false; }

        // The property being drawn, or none when Value is a whole struct or component.
        FUNCTION()
        FName GetPropertyName() const;

        // What the property's declaration gives for a specifier such as ClampMax, empty when it gives none.
        FUNCTION()
        FString GetPropertyMetadata(const FString& Specifier) const;

        FUNCTION()
        bool IsReadOnly() const { return bReadOnly; }

        // Stops this instance from drawing again and shows Reason in its place.
        FUNCTION(ScriptInternal)
        void SetFault(const FString& Reason) { Fault = Reason; }

        const FString& GetFault() const { return Fault; }

        // Set by the details panel before each Draw.
        void SetDrawnProperty(const FProperty* InProperty, bool bInReadOnly);

    private:

        const FProperty* Property = nullptr;
        FString          Fault;
        bool             bReadOnly = false;
    };

    #if USING(WITH_DEV_UI)
    // Finds the CPropertyCustomization class for a value and wraps it as the details panel's own kind of customization.
    namespace ObjectCustomization
    {
        // What Class edits a value in, or null when it declares no Value of the type Property holds.
        RUNTIME_API FProperty* FindValueFor(const CClass& Class, const FProperty& Property);

        // The class Property names with Customization. Null when it names none, or one that cannot draw it, which is logged.
        TSharedPtr<IPropertyTypeCustomization> MakeNamedBy(const FProperty& Property);

        // The struct or enum a property holds, or null for any other kind.
        const CField* StructOrEnumOf(const FProperty& Property);

        // The class that covers every value of a struct or enum.
        TSharedPtr<IPropertyTypeCustomization> MakeForType(const CField& Type);
    }
    #endif
}
