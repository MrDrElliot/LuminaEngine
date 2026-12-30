#include "RuntimePCH.h"
#include "Networking/NetSchema.h"

#include "Containers/Vector.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Core/Reflection/Type/Properties/InstancedStructProperty.h"
#include "Core/Reflection/Type/Properties/MapProperty.h"
#include "Core/Reflection/Type/Properties/OptionalProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Core/Serialization/NetArchive.h"
#include "Networking/NetworkEvents.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/Components/Component.h"

namespace Lumina
{
    namespace NetSchemaInternal
    {
        void AddName(size_t& Digest, const FName& Name)
        {
            Hash::HashCombine(Digest, Name.GetStableHash());
            Hash::HashCombine(Digest, Name.GetNumber());
        }

        // Descends into nested types, with the structs it is inside of kept so one that holds itself ends.
        struct FWalker
        {
            size_t                  Digest = 0;
            TVector<const CStruct*> Inside;

            void AddType(const FProperty* Property)
            {
                if (Property == nullptr)
                {
                    return;
                }
                Hash::HashCombine(Digest, static_cast<size_t>(Property->GetType()));
                switch (Property->GetType())
                {
                case EPropertyTypeFlags::Struct:
                    AddFields(static_cast<const FStructProperty*>(Property)->GetStruct());
                    break;
                case EPropertyTypeFlags::Enum:
                    AddType(static_cast<const FEnumProperty*>(Property)->GetInnerProperty());
                    AddValues(static_cast<const FEnumProperty*>(Property)->GetEnum());
                    break;
                case EPropertyTypeFlags::Vector:
                    AddType(static_cast<const FArrayProperty*>(Property)->GetInternalProperty());
                    break;
                case EPropertyTypeFlags::Optional:
                    AddType(static_cast<const FOptionalProperty*>(Property)->GetInternalProperty());
                    break;
                case EPropertyTypeFlags::Map:
                    AddType(static_cast<const FMapProperty*>(Property)->GetKeyProperty());
                    AddType(static_cast<const FMapProperty*>(Property)->GetValueProperty());
                    break;
                case EPropertyTypeFlags::InstancedStruct:
                    AddChoices(static_cast<const FInstancedStructProperty*>(Property)->GetMetaStruct());
                    break;
                default:
                    break;
                }
            }

            // What a field that holds any struct under Base may turn out to be.
            void AddChoices(const CStruct* Base)
            {
                if (Base == nullptr)
                {
                    return;
                }
                AddName(Digest, Base->GetName());
                if (!Inside.Contains(Base))
                {
                    Inside.Add(Base);
                    Hash::HashCombine(Digest, SumOfDerived(*Base));
                    Inside.Pop();
                }
            }

            // A sum, since two peers may have registered the types in a different order.
            size_t SumOfDerived(const CStruct& Base) const
            {
                size_t Sum = 0;
                for (const CStruct* Derived : Base.GetDerivedStructs())
                {
                    FWalker Choice;
                    Choice.Inside = Inside;
                    Choice.AddFields(Derived);
                    Sum += Choice.Digest + SumOfDerived(*Derived);
                }
                return Sum;
            }

            // A value that moved would still read as a valid one, only the wrong one.
            void AddValues(const CEnum* Enum)
            {
                for (const TPair<FName, uint64>& Value : Enum->Names)
                {
                    AddName(Digest, Value.Key);
                    Hash::HashCombine(Digest, static_cast<size_t>(Value.Value));
                }
            }

            void AddField(const FProperty& Field)
            {
                AddName(Digest, Field.GetPropertyName());
                AddType(&Field);
            }

            void AddFields(const CStruct* Struct)
            {
                if (Struct == nullptr)
                {
                    return;
                }
                AddName(Digest, Struct->GetName());
                if (Inside.Contains(Struct))
                {
                    return;
                }
                Inside.Add(Struct);
                for (const FProperty* Field : Struct->GetProperties())
                {
                    if (Field->IsNetSerialized())
                    {
                        AddField(*Field);
                    }
                }
                Inside.Pop();
            }
        };

        // Which fields follow and whom they reach decide what the bytes of an update mean.
        void AddFollowers(FWalker& Walker, const CStruct* Struct)
        {
            for (const FNetField& Field : Struct->GetNetFields())
            {
                Walker.AddField(*Field.Property);
                Hash::HashCombine(Walker.Digest, static_cast<size_t>(Field.Audience));
            }
        }

        uint32 DigestOfStruct(const CStruct* Struct)
        {
            FWalker Walker;
            Walker.AddFields(Struct);
            AddFollowers(Walker, Struct);
            return static_cast<uint32>(Walker.Digest);
        }

        // Zero for a script that nothing of crosses the network, so a peer without it still agrees.
        uint32 DigestOfScript(const CClass* Class)
        {
            FWalker Walker;
            AddFollowers(Walker, Class);
            for (const FFunction* Function : Class->GetFunctions())
            {
                if (!Function->IsRpc())
                {
                    continue;
                }
                AddName(Walker.Digest, Function->GetFunctionName());
                Hash::HashCombine(Walker.Digest, static_cast<size_t>(Function->GetFunctionFlags() & EFunctionFlags::NetMask));
                for (const FProperty* Argument : Function->GetArguments())
                {
                    Walker.AddField(*Argument);
                }
            }
            if (Walker.Digest != 0)
            {
                AddName(Walker.Digest, Class->GetName());
            }
            return static_cast<uint32>(Walker.Digest);
        }
    }

    // Each part is a sum, since two peers may have registered the same types in a different order.
    FNetSchema FNetSchema::Build(uint32 Format)
    {
        using namespace NetSchemaInternal;

        FNetSchema Schema;
        Schema.Format = Format;

        ForEachComponentStruct([&Schema](CStruct* Struct)
        {
            if (Struct->IsChildOf(SNetMessage::StaticStruct()))
            {
                Schema.Messages += DigestOfStruct(Struct);
            }
            else if (Struct->GetComponentOps() != nullptr && Struct->IsReplicated())
            {
                Schema.Components += DigestOfStruct(Struct);
            }
        });
        CEntityScript::StaticClass()->ForEachSubclass([&](const CClass* Class)
        {
            Schema.Scripts += DigestOfScript(Class);
        });
        return Schema;
    }

    void FNetSchema::Serialize(FNetArchive& Ar)
    {
        Ar << Format;
        Ar << Components;
        Ar << Scripts;
        Ar << Messages;
    }

    uint32 FNetSchema::GetHash() const
    {
        size_t Digest = Format;
        Hash::HashCombine(Digest, Components);
        Hash::HashCombine(Digest, Scripts);
        Hash::HashCombine(Digest, Messages);
        return static_cast<uint32>(Digest);
    }

    FString FNetSchema::Difference(const FNetSchema& Other) const
    {
        FString Parts;
        auto Compare = [&Parts](uint32 Mine, uint32 Theirs, const char* Name)
        {
            if (Mine != Theirs)
            {
                Parts += Parts.IsEmpty() ? "" : ", ";
                Parts += Name;
            }
        };
        Compare(Format, Other.Format, "wire format");
        Compare(Components, Other.Components, "component fields");
        Compare(Scripts, Other.Scripts, "script Sync fields or RPCs");
        Compare(Messages, Other.Messages, "net messages");
        return Parts;
    }
}
