#pragma once

#include "ConstructObjectParams.h"
#include "ObjectFlags.h"
#include "ObjectHandleTyped.h"
#include "PropertyFlags.h"
#include "Core/Reflection/ReflectionDesc.h"
#include "Containers/FunctionRef.h"
#include "Containers/Vector.h"
#include "Core/LuminaMacros.h"
#include "Platform/GenericPlatform.h"



namespace Lumina
{
    struct FStructOps;
    class CPackage;
    class CStruct;
    class CObjectBase;
    class CEnum;
    class CObject;
    class CClass;
    class FProperty;
    struct FPropertyOwner;
}

namespace Lumina
{

    RUNTIME_API CObject* StaticAllocateObject(const FConstructCObjectParams& Params);

    // Memory only, so it never loads, and null for an object of another class when Class is given.
    RUNTIME_API CObject* FindObjectImpl(const FGuid& ObjectGUID);
    RUNTIME_API CObject* FindObjectImpl(const FGuid& ObjectGUID, const CClass* Class);
    RUNTIME_API CObject* FindObjectImpl(const FName& Name, CClass* Class);

    // The object, read from its file with its hard dependencies when not in memory, and null when no file holds it or it is of another class.
    RUNTIME_API CObject* StaticLoadObject(const FGuid& GUID, const CClass* Class = nullptr);
    RUNTIME_API CObject* StaticLoadObject(FStringView Path, const CClass* Class = nullptr);

    RUNTIME_API FFixedString SanitizeObjectName(FStringView Name);

    RUNTIME_API bool IsValid(const CObjectBase* Obj);
    
    template<Concept::IsACObject T>
    T* FindObject(const FGuid& GUID)
    {
        if constexpr (std::is_same_v<T, CObject>)
        {
            return FindObjectImpl(GUID);
        }
        else
        {
            return static_cast<T*>(FindObjectImpl(GUID, T::StaticClass()));
        }
    }

    template<Concept::IsACObject T>
    T* FindObject(const FName& Name)
    {
        return static_cast<T*>(FindObjectImpl(Name, T::StaticClass()));
    }

    template<Concept::IsACObject T>
    T* FindObject(CClass& Class, const FName& Name)
    {
        return static_cast<T*>(FindObjectImpl(Name, &Class));
    }

    template<Concept::IsACObject T>
    T* LoadObject(const FGuid& GUID)
    {
        return static_cast<T*>(StaticLoadObject(GUID, T::StaticClass()));
    }

    template<Concept::IsACObject T>
    T* LoadObject(FStringView Path)
    {
        return static_cast<T*>(StaticLoadObject(Path, T::StaticClass()));
    }

    // Alive with nothing holding it, for an object whose owner arrives later, as a package export's does.
    RUNTIME_API CObject* NewObjectUnowned(CClass* InClass, CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None);

    [[nodiscard]] RUNTIME_API TStrongObjectPtr<CObject> NewObject(CClass* InClass, CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None);

    // Seeds the new object's reflected properties from Template rather than from the class CDO.
    [[nodiscard]] RUNTIME_API TStrongObjectPtr<CObject> NewObjectFromTemplate(const CObject* Template, CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None);

    RUNTIME_API void GetObjectsWithPackage(const CPackage* Package, TVector<CObject*>& OutObjects);


    template<Concept::IsAConcreteCObject T>
    T* NewObjectUnowned(CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None)
    {
        return static_cast<T*>(NewObjectUnowned(T::StaticClass(), Package, Name, GUID, Flags));
    }

    template<Concept::IsACObject T>
    T* NewObjectUnowned(CClass* InClass, CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None)
    {
        return static_cast<T*>(NewObjectUnowned(InClass, Package, Name, GUID, Flags));
    }

    template<Concept::IsAConcreteCObject T>
    [[nodiscard]] TStrongObjectPtr<T> NewObject(EObjectFlags Flags)
    {
        return TStrongObjectPtr<T>(NewObjectUnowned<T>(nullptr, NAME_None, FGuid::New(), Flags));
    }
    
    template<Concept::IsAConcreteCObject T>
    [[nodiscard]] TStrongObjectPtr<T> NewObject(CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None)
    {
        return TStrongObjectPtr<T>(NewObjectUnowned<T>(Package, Name, GUID, Flags));
    }

    template<Concept::IsACObject T>
    [[nodiscard]] TStrongObjectPtr<T> NewObject(CClass* InClass, CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None)
    {
        return TStrongObjectPtr<T>(NewObjectUnowned<T>(InClass, Package, Name, GUID, Flags));
    }

    template<Concept::IsACObject T>
    [[nodiscard]] TStrongObjectPtr<T> NewObjectFromTemplate(const T* Template, CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None)
    {
        const TStrongObjectPtr<CObject> Made = NewObjectFromTemplate(static_cast<const CObject*>(Template), Package, Name, GUID, Flags);
        return TStrongObjectPtr<T>(static_cast<T*>(Made.Get()));
    }

    // The root set is the owner, so the plain pointer stays good until RemoveFromRoot.
    template<Concept::IsACObject T>
    T* NewRootedObject(CClass* InClass = T::StaticClass(), CPackage* Package = nullptr, const FName& Name = NAME_None, const FGuid& GUID = FGuid::New(), EObjectFlags Flags = OF_None)
    {
        const TStrongObjectPtr<T> Made = NewObject<T>(InClass, Package, Name, GUID, Flags);
        if (Made)
        {
            Made->AddToRoot();
        }
        return Made.Get();
    }

    template<Concept::IsACObject T>
    T* GetMutableDefault()
    {
        return T::StaticClass()->template GetDefaultObject<T>();
    }

    template<Concept::IsACObject T>
    const T* GetDefault()
    {
        return T::StaticClass()->template GetDefaultObject<T>();
    }
    

    // The kind a name spells, for a file that stored types as text, None if it spells nothing.
    RUNTIME_API EPropertyTypeFlags PropertyTypeFromName(const FName& TypeName);

    // Whether Value survives a conversion into Type, which is what gates a numeric property's migration.
    RUNTIME_API bool IsValueValidForType(double Value, EPropertyTypeFlags Type);
    RUNTIME_API bool IsPropertyNumeric(EPropertyTypeFlags Type);

    // A number held at the width it was read, so converting between integer kinds never rounds through a double.
    struct FNumericValue
    {
        enum class EKind : uint8 { Signed, Unsigned, Float };

        EKind   Kind = EKind::Signed;
        int64   Signed = 0;
        uint64  Unsigned = 0;
        double  Float = 0.0;
    };

    // Bytes a numeric kind occupies, or zero for anything else.
    NODISCARD RUNTIME_API uint32 GetNumericSize(EPropertyTypeFlags Type);
    RUNTIME_API bool ReadNumber(EPropertyTypeFlags Type, const void* Memory, FNumericValue& Out);

    // False, leaving Memory untouched, when the value does not fit Type.
    RUNTIME_API bool WriteNumber(EPropertyTypeFlags Type, void* Memory, const FNumericValue& Value);

    // Builds the property and every inner its type describes, attached wherever Owner says.
    RUNTIME_API FProperty* ConstructProperty(const FPropertyOwner& Owner, const FPropertyDesc& Desc);

    RUNTIME_API void InitializeAndCreateFProperties(CStruct* Outer, const FPropertyDesc* Properties, uint32 NumProperties);
    RUNTIME_API void InitializeAndCreateFFunctions(CStruct* Outer, const FFunctionDesc* Functions, uint32 NumFunctions);

    // Builds each described function and its parameters in Arena, passing each one that is consistent to Sink.
    RUNTIME_API void CreateFFunctions(FPropertyArena& Arena, CStruct* Owner, const FFunctionDesc* Functions, uint32 NumFunctions,
                                      TFunctionRef<void(FFunction*)> Sink);

    RUNTIME_API void ConstructCClass(CClass** OutClass, const FClassDesc& Desc);
    RUNTIME_API void ConstructCEnum(CEnum** OutEnum, const FEnumDesc& Desc);
    RUNTIME_API void ConstructCStruct(CStruct** OutStruct, const FStructDesc& Desc);
    
}
