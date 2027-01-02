#include "RuntimePCH.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Object/Class.h"
#include "Core/Object/Class/StructTraits.h"
#include "Core/Object/Field.h"
#include "Containers/Algorithm.h"
#include "Containers/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/PropertyHeader.h"
#include "Core/Serialization/NetArchive.h"
#include "Memory/Memory.h"
#include "Log/Log.h"

IMPLEMENT_INTRINSIC_CLASS(CStruct, CField, RUNTIME_API)

namespace Lumina::StructInternal
{
    bool IsHeaderSizeValid(FArchive& Ar, const FPropertyHeader& Header, int64 DataStartPos)
    {
        const int64 Total = Ar.TotalSize();
        if (Header.Size >= 0 && (Total <= 0 || Header.Size <= Total - DataStartPos))
        {
            return true;
        }
        LOG_ERROR("Archiver corrupted: property '{}' claims {} bytes with {} left", Header.Name, Header.Size, Total - DataStartPos);
        Ar.SetHasError(true);
        return false;
    }

    void ReadMasked(FNetArchive& Ar, const TVector<FNetField>& Fields, void* Data, const uint8* Mask)
    {
        for (int32 Index = 0; Index < Fields.Num() && !Ar.HasError(); ++Index)
        {
            if (Mask[Index >> 3] & (1u << (Index & 7)))
            {
                FProperty* const Property = Fields[Index].Property;
                Property->NetSerialize(Ar, Property->GetValuePtr<void>(Data));
            }
        }
    }
}

namespace Lumina
{
    bool CStruct::RequiresValueLifecycle() const
    {
        FStructOps* Ops = GetStructOps();
        return Ops != nullptr && (Ops->HasConstruct() || Ops->HasDestruct());
    }

    void CStruct::InitializeStruct(void* Dest) const
    {
        if (FStructOps* Ops = GetStructOps(); Ops && Ops->HasConstruct())
        {
            Ops->Construct(Dest);
        }
        else
        {
            Memory::Memzero(Dest, GetSize());
        }
    }

    void CStruct::DestroyStruct(void* Dest) const
    {
        if (FStructOps* Ops = GetStructOps(); Ops && Ops->HasDestruct())
        {
            Ops->Destruct(Dest);
        }
    }

    void CStruct::CopyStruct(void* Dest, const void* Src) const
    {
        if (FStructOps* Ops = GetStructOps(); Ops && Ops->HasCopy())
        {
            Ops->Copy(Dest, Src);
            return;
        }
        CopyProperties(Dest, Src);
    }

    void CStruct::RelocateStruct(void* Dest, void* Source) const
    {
        if (FStructOps* Ops = GetStructOps(); Ops && Ops->HasRelocate())
        {
            Ops->Relocate(Dest, Source);
            return;
        }
        InitializeStruct(Dest);
        CopyStruct(Dest, Source);
        DestroyStruct(Source);
    }

    bool CStruct::CompareStruct(const void* A, const void* B) const
    {
        if (FStructOps* Ops = GetStructOps(); Ops && Ops->HasEquality())
        {
            return Ops->Equals(A, B);
        }
        for (FProperty* Current : AllProperties)
        {
            if (!Current->Identical_InContainer(A, B))
            {
                return false;
            }
        }
        return true;
    }


    void CStruct::SetSuperStruct(CStruct* InSuper)
    {
        if (SuperStruct != nullptr)
        {
            SuperStruct->DerivedStructs.Remove(this);
        }

        SuperStruct = InSuper;
        if (SuperStruct != nullptr && !SuperStruct->DerivedStructs.Contains(this))
        {
            SuperStruct->DerivedStructs.Add(this);
        }
        RebuildBaseChain();
    }

    void CStruct::OnDestroy()
    {
        if (SuperStruct != nullptr)
        {
            SuperStruct->DerivedStructs.Remove(this);
        }
        Super::OnDestroy();
    }

    void CStruct::RebuildBaseChain()
    {
        // Relies on a type always being registered after the type it derives from.
        const SIZE_T SuperDepth = SuperStruct != nullptr ? SuperStruct->BaseChain.Num() : 0;

        BaseChain.Reset();
        BaseChain.Reserve(IntCastChecked<int32>(SuperDepth + 1));

        if (SuperStruct != nullptr)
        {
            BaseChain.Append(SuperStruct->BaseChain);
        }
        BaseChain.Add(this);
    }

    void CStruct::RegisterDependencies()
    {
        if (SuperStruct != nullptr)
        {
            SuperStruct->RegisterDependencies();
        }
    }

    bool CStruct::IsChildOfByWalk(const CStruct* Base) const
    {
        for (const CStruct* Temp = this; Temp; Temp = Temp->GetSuperStruct())
        {
            if (Temp == Base)
            {
                return true;
            }
        }
        return false;
    }

    void CStruct::Link()
    {
        // Own lists derived first, so no super has to link before this and FindFunction meets an override before its base.
        AllProperties.Reset();
        AllFunctions.Reset();
        for (const CStruct* Type = this; Type != nullptr; Type = Type->SuperStruct)
        {
            AllProperties.Append(Type->OwnProperties);
            AllFunctions.Append(Type->OwnFunctions);
        }

        TrivialCopyRuns.Reset();
        NonTrivialProperties.Reset();

        TVector<FProperty*> Trivial;
        for (FProperty* Property : AllProperties)
        {
            // An enum's own size is only known once its inner arrives, so one without it copies through its call.
            const bool bRawCopy = Property->IsTrivial() && Property->GetElementSize() != 0;
            (bRawCopy ? Trivial : NonTrivialProperties).Add(Property);
        }

        Algo::Sort(Trivial, [](const FProperty* A, const FProperty* B) { return A->Offset < B->Offset; });
        for (const FProperty* Property : Trivial)
        {
            if (!TrivialCopyRuns.IsEmpty() && TrivialCopyRuns.Last().Offset + TrivialCopyRuns.Last().Size == Property->Offset)
            {
                TrivialCopyRuns.Last().Size += (uint32)Property->GetElementSize();
            }
            else
            {
                TrivialCopyRuns.Emplace(Property->Offset, (uint32)Property->GetElementSize());
            }
        }

        LinkNetFields();
    }

    static FStringView SyncOptionOf(const FProperty* Property)
    {
        const FCStringView Sync = Property->GetMetadata("Sync");
        return FStringView(Sync.GetData(), Sync.Len());
    }

    static ENetAudience NetAudienceOf(const FProperty* Property)
    {
        const FStringView Option = SyncOptionOf(Property);
        return Option == "OwnerOnly" ? ENetAudience::OwnerOnly : Option == "SkipOwner" ? ENetAudience::SkipOwner : ENetAudience::Everyone;
    }

    void CStruct::LinkNetFields()
    {
        NetFields.Reset();
        NetWholeFields.Reset();

        const auto IsFollowed = [](const FProperty* Property) { return Property->IsSync() && SyncOptionOf(Property) != "Once"; };
        const auto IsPlain    = [](const FProperty* Property) { return Property->IsNetSerialized() && Property->IsSync() && SyncOptionOf(Property).IsEmpty(); };
        const bool bFollows   = HasMeta("Replicated") && GetMeta("Replicated") != "Once" && Algo::NoneOf(AllProperties, IsPlain);
        bNetAudiences = false;
        for (FProperty* Property : AllProperties)
        {
            if (!Property->IsNetSerialized())
            {
                continue;
            }
            if (const double Step = Property->GetMetadataNumber("Quantize").Get(0.0); Step > 0.0)
            {
                if (Property->GetType() == EPropertyTypeFlags::Float)       { static_cast<FFloatProperty*>(Property)->NetStep  = Step; }
                else if (Property->GetType() == EPropertyTypeFlags::Double) { static_cast<FDoubleProperty*>(Property)->NetStep = Step; }
            }
            const ENetAudience Audience = NetAudienceOf(Property);
            NetWholeFields.Emplace(Property, Audience);
            if (IsFollowed(Property) || (bFollows && !Property->IsSync()))
            {
                NetFields.Emplace(Property, Audience);
                bNetAudiences |= Audience != ENetAudience::Everyone;
            }
        }
        bNetReplicated = HasMeta("Replicated") || !NetFields.IsEmpty();
    }

    void CStruct::CopyProperties(void* Dest, const void* Src) const
    {
        for (const FCopyRun& Run : TrivialCopyRuns)
        {
            Memory::Memcpy(static_cast<uint8*>(Dest) + Run.Offset, static_cast<const uint8*>(Src) + Run.Offset, Run.Size);
        }
        for (const FProperty* Property : NonTrivialProperties)
        {
            Property->CopyCompleteValue_InContainer(Dest, Src);
        }
    }

    void CStruct::ResetMembers()
    {
        OwnProperties.Reset();
        AllProperties.Reset();
        OwnFunctions.Reset();
        AllFunctions.Reset();
        TrivialCopyRuns.Reset();
        NonTrivialProperties.Reset();
        NetFields.Reset();
        NetWholeFields.Reset();
    }

    FFixedString CStruct::MakeDisplayName() const
    {
        const FStringView FullName = *GetName();
        if (const int32 Dot = FullName.FindLastOf('.'); Dot != Constants::kIndexNone)
        {
            return FFixedString(FullName.Mid(Dot + 1));
        }

        // A script type need not follow the prefix convention, so only a letter that is a prefix goes.
        const bool bPrefixed = FullName.Len() >= 2 && FStringView("CSF").Contains(FullName[0]) && !std::islower(static_cast<unsigned char>(FullName[1]));
        return FFixedString(FullName.Mid(bPrefixed ? 1 : 0));
    }
    
    FProperty* CStruct::GetProperty(const FName& Name) const
    {
        for (FProperty* Current : AllProperties)
        {
            if (Current->Name == Name)
            {
                return Current;
            }
        }

        // A name from before a rename resolves through the ';'-joined Aliases metadata, so saves and stored paths still find it.
        for (FProperty* Search : AllProperties)
        {
            if (!Search->HasMetadata("Aliases"))
            {
                continue;
            }
            const FCStringView Aliases = Search->GetMetadata("Aliases");
            const bool bAliasMatched = !StringUtils::ForEachPart(FStringView(Aliases.GetData(), Aliases.Len()), ';', [&](FStringView Alias)
            {
                return Alias.IsEmpty() || FName(Alias) != Name;
            });
            if (bAliasMatched)
            {
                return Search;
            }
        }

        return nullptr;
    }

    void CStruct::AddProperty(FProperty* Property)
    {
        OwnProperties.Add(Property);
    }

    void CStruct::AddFunction(FFunction* Function)
    {
        OwnFunctions.Add(Function);
    }

    void CStruct::RemoveFunction(FFunction* Function)
    {
        OwnFunctions.Remove(Function);
    }

    FFunction* CStruct::FindFunction(const FName& Name) const
    {
        // AllFunctions is derived-first, so the nearest declaration is the first match.
        for (FFunction* Current : AllFunctions)
        {
            if (Current->GetFunctionName() == Name)
            {
                return Current;
            }
        }

        return nullptr;
    }
    
    // Entities were saved as plain 32-bit numbers before they had a kind of their own, and the packed bits match.
    static bool IsEntityRetag(EPropertyTypeFlags PropertyType, EPropertyTypeFlags HeaderType)
    {
        const auto IsPacked32 = [](EPropertyTypeFlags Type)
        {
            return Type == EPropertyTypeFlags::Int32 || Type == EPropertyTypeFlags::UInt32;
        };
        return (PropertyType == EPropertyTypeFlags::Entity && IsPacked32(HeaderType))
            || (HeaderType == EPropertyTypeFlags::Entity && IsPacked32(PropertyType));
    }

    static bool ReadNumericValue(FArchive& Ar, EPropertyTypeFlags Type, double& OutValue)
    {
        switch (Type)
        {
        case EPropertyTypeFlags::Int8:   { int8   v; Ar << v; OutValue = v; return true; }
        case EPropertyTypeFlags::Int16:  { int16  v; Ar << v; OutValue = v; return true; }
        case EPropertyTypeFlags::Int32:  { int32  v; Ar << v; OutValue = v; return true; }
        case EPropertyTypeFlags::Int64:  { int64  v; Ar << v; OutValue = (double)v; return true; }
        case EPropertyTypeFlags::UInt8:  { uint8  v; Ar << v; OutValue = v; return true; }
        case EPropertyTypeFlags::UInt16: { uint16 v; Ar << v; OutValue = v; return true; }
        case EPropertyTypeFlags::UInt32: { uint32 v; Ar << v; OutValue = v; return true; }
        case EPropertyTypeFlags::UInt64: { uint64 v; Ar << v; OutValue = (double)v; return true; }
        case EPropertyTypeFlags::Float:  { float  v; Ar << v; OutValue = v; return true; }
        case EPropertyTypeFlags::Double: { Ar << OutValue; return true; }
        default:                         return false;
        }
    }

    static void SetConvertedNumericValue(const FProperty& Property, void* Data, double Value)
    {
        switch (Property.GetType())
        {
        case EPropertyTypeFlags::Int8:   Property.SetValue(Data, static_cast<int8>(Value)); break;
        case EPropertyTypeFlags::Int16:  Property.SetValue(Data, static_cast<int16>(Value)); break;
        case EPropertyTypeFlags::Int32:  Property.SetValue(Data, static_cast<int32>(Value)); break;
        case EPropertyTypeFlags::Int64:  Property.SetValue(Data, static_cast<int64>(Value)); break;
        case EPropertyTypeFlags::UInt8:  Property.SetValue(Data, static_cast<uint8>(Value)); break;
        case EPropertyTypeFlags::UInt16: Property.SetValue(Data, static_cast<uint16>(Value)); break;
        case EPropertyTypeFlags::UInt32: Property.SetValue(Data, static_cast<uint32>(Value)); break;
        case EPropertyTypeFlags::UInt64: Property.SetValue(Data, static_cast<uint64>(Value)); break;
        case EPropertyTypeFlags::Float:  Property.SetValue(Data, static_cast<float>(Value)); break;
        case EPropertyTypeFlags::Double: Property.SetValue(Data, Value); break;
        default:                         break;
        }
    }
    
    void CStruct::SerializeProperties(FArchive& Ar, void* Data) const
    {
        if (StructOps && StructOps->HasSerializer())
        {
            StructOps->Serialize(Ar, Data);
            return;
        }
        
        if (Ar.IsWriting())
        {
            uint32 NumProperties = 0;
            int64 NumPropertiesWritePos = Ar.Tell();
            Ar << NumProperties;
            
            for (FProperty* Current : AllProperties)
            {
                if (!Current->ShouldSerialize())
                {
                    continue;
                }
                // Editor-only properties are absent in shipped packages.
                if (Ar.IsCooking() && Current->IsEditorOnly())
                {
                    continue;
                }

                FPropertyHeader Header;
                Header.Type = Current->GetType();
                Header.Name = Current->GetPropertyName();

                // placeholder rewritten with the final size, so nothing in the header may be variable length
                int64 HeaderPosition = Ar.Tell();
                Ar << Header;
                int64 AfterHeaderPosition = Ar.Tell();

                void* ValuePtr = Current->GetValuePtr<void>(Data);

                const FCStringView Bundles = Current->GetMetadata("Bundle");
                const FStringView OuterBundles = Bundles.IsEmpty() ? FStringView() : Ar.SetSoftReferenceBundles(FStringView(Bundles.GetData(), Bundles.Len()));
                const bool bEditorOnly = Current->IsEditorOnly();
                const bool bOuterEditorOnly = bEditorOnly && Ar.SetEditorOnlyReferences(true);
                Current->Serialize(Ar, ValuePtr);
                if (bEditorOnly)
                {
                    Ar.SetEditorOnlyReferences(bOuterEditorOnly);
                }
                if (!Bundles.IsEmpty())
                {
                    Ar.SetSoftReferenceBundles(OuterBundles);
                }

                int64 DataEndPosition = Ar.Tell();
                Header.Size = (int32)(DataEndPosition - AfterHeaderPosition);

                Ar.Seek(HeaderPosition);
                Ar << Header;
            
                Ar.Seek(DataEndPosition);

                NumProperties++;
            }

            int64 Pos = Ar.Tell();
            Ar.Seek(NumPropertiesWritePos);
            Ar << NumProperties;
            Ar.Seek(Pos);

        }
        else if (Ar.IsReading())
        {
            uint32 NumProperties = 0;
            Ar << NumProperties;

            if (NumProperties > Ar.GetMaxSerializeSize() || !Ar.CanHoldCount(NumProperties))
            {
                LOG_ERROR("Archiver corrupted: struct claims {} serialized properties (max {})", NumProperties, Ar.GetMaxSerializeSize());
                Ar.SetHasError(true);
                return;
            }

            int32 NextInOrder = 0;
            for (uint32 i = 0; i < NumProperties && !Ar.HasError(); ++i)
            {
                FPropertyHeader Header;
                Ar << Header;
        
                int64 DataStartPos = Ar.Tell();
                if (!StructInternal::IsHeaderSizeValid(Ar, Header, DataStartPos))
                {
                    return;
                }
        
                FProperty* FoundProperty = nullptr;

                // O(1) fast path assuming order is unchanged.
                if (NextInOrder < AllProperties.Num() && AllProperties[NextInOrder]->GetPropertyName() == Header.Name)
                {
                    FoundProperty = AllProperties[NextInOrder];
                    ++NextInOrder;
                }

                // Reordered or renamed since it was saved.
                if (FoundProperty == nullptr)
                {
                    FoundProperty = GetProperty(Header.Name);
                }

                if (FoundProperty)
                {
                    if (!FoundProperty->ShouldSerialize())
                    {
                        LOG_WARN("Property '{}' in struct '{}' that was previously serialized, is not marked transient. Skipping.", Header.Name.ToString(), GetName());
                        Ar.Seek(DataStartPos + Header.Size);
                        continue;
                    }
                    
                    if (FoundProperty->GetType() == Header.Type)
                    {
                        void* ValuePtr = FoundProperty->GetValuePtr<void>(Data);
                        FoundProperty->Serialize(Ar, ValuePtr);
                    }
                    else if (IsEntityRetag(FoundProperty->GetType(), Header.Type))
                    {
                        FoundProperty->Serialize(Ar, FoundProperty->GetValuePtr<void>(Data));
                    }
                    else if (IsPropertyNumeric(FoundProperty->GetType()) && IsPropertyNumeric(Header.Type))
                    {
                        double OldValue = 0.0;
                        if (!ReadNumericValue(Ar, Header.Type, OldValue))
                        {
                            LOG_ERROR("Failed to read numeric value for property '{}'", Header.Name);
                        }
                        else if (IsValueValidForType(OldValue, FoundProperty->GetType()))
                        {
                            SetConvertedNumericValue(*FoundProperty, Data, OldValue);

                            LOG_WARN("Property '{}' in struct '{}' type changed from '{}' to '{}', converted value to new type.",
                            Header.Name, GetName(), PropertyTypeToString(Header.Type), PropertyTypeToString(FoundProperty->GetType()));
                        }
                        else
                        {
                            LOG_WARN("Property '{}' in struct '{}' type changed from '{}' to '{}', but the value cannot fit in the new type.",
                            Header.Name, GetName(), PropertyTypeToString(Header.Type), PropertyTypeToString(FoundProperty->GetType()));
                        }
                    }
                    else
                    {
                        LOG_WARN("Property '{}' in struct '{}' type changed from '{}' to '{}', which do not convert; it keeps its default.",
                            Header.Name, GetName(), PropertyTypeToString(Header.Type), PropertyTypeToString(FoundProperty->GetType()));
                    }
                }
                else
                {
                    LOG_WARN("Property '{}' of type '{}' not found in struct '{}', skipping", Header.Name.ToString(), PropertyTypeToString(Header.Type), GetName());
                }
        
                Ar.Seek(DataStartPos + Header.Size);
            }
        }
    }

    void CStruct::SkipSerializedProperties(FArchive& Ar)
    {
        uint32 NumProperties = 0;
        Ar << NumProperties;
        if (NumProperties > Ar.GetMaxSerializeSize() || !Ar.CanHoldCount(NumProperties))
        {
            LOG_ERROR("Archiver corrupted: skipped struct claims {} serialized properties", NumProperties);
            Ar.SetHasError(true);
            return;
        }

        for (uint32 Index = 0; Index < NumProperties && !Ar.HasError(); ++Index)
        {
            FPropertyHeader Header;
            Ar << Header;
            const int64 DataStartPos = Ar.Tell();
            if (!StructInternal::IsHeaderSizeValid(Ar, Header, DataStartPos))
            {
                return;
            }
            Ar.Seek(DataStartPos + Header.Size);
        }
    }

    void CStruct::SerializeProperties(IStructuredArchive::FRecord& Record, void* Data, void const* Defaults) const
    {
        for (FProperty* Current : AllProperties)
        {
            if (!Current->ShouldSerialize())
            {
                continue;
            }

            void* ValuePtr = Current->GetValuePtr<void>(Data);
            const void* DefPtr = Defaults ? Current->GetValuePtr<void>(Defaults) : nullptr;
            Current->SerializeItem(Record.EnterField(Current->GetPropertyName()), ValuePtr, DefPtr);
        }
    }

    bool CStruct::NetSerializeCustom(FNetArchive& Ar, void* Data) const
    {
        if (StructOps && StructOps->HasNetSerializer())
        {
            StructOps->NetSerialize(Ar, Data);
            return true;
        }
        return false;
    }

    void CStruct::NetSerializeAll(FNetArchive& Ar, void* Data) const
    {
        // A struct that opts into custom/tight net packing (e.g. a quantized math type) handles itself.
        if (NetSerializeCustom(Ar, Data) || !Ar.EnterStruct())
        {
            return;
        }

        // No Sync filter here, since the struct is serialized as a unit.
        for (FProperty* Current : AllProperties)
        {
            if (Current->IsNetSerialized() && !Ar.HasError())
            {
                Current->NetSerialize(Ar, Current->GetValuePtr<void>(Data));
            }
        }
        Ar.LeaveStruct();
    }

    bool FNetFieldValues::IsSame(uint32 Field, const FNetFieldValues& Other) const
    {
        return BitsOf(Field) == Other.BitsOf(Field) && Algo::Equal(Of(Field), Other.Of(Field));
    }

    void FNetFieldValues::AddFrom(const FNetFieldValues& Other, uint32 Field)
    {
        const TSpan<const uint8> Value = Other.Of(Field);
        Ends.Add(static_cast<uint32>(Bytes.Num()) * 8u + Other.BitsOf(Field));
        Bytes.Append(Value.GetData(), static_cast<int32>(Value.Num()));
    }

    void FNetFieldValues::Write(FNetArchive& Ar, uint32 Field) const
    {
        Ar.SerializeBits(const_cast<uint8*>(Of(Field).GetData()), BitsOf(Field));
    }

    void CStruct::NetSerializeSyncFlat(const FNetArchive& HookSource, void* Data, FNetFieldValues& Out) const
    {
        Out.Reset();
        FNetArchive Writer(Out.Bytes);
        Writer.CopyReferenceHooks(HookSource);
        for (const FNetField& Field : NetFields)
        {
            Writer.AlignToByte();
            Field.Property->NetSerialize(Writer, Field.Property->GetValuePtr<void>(Data));
            Out.Ends.Add(static_cast<uint32>(Writer.TellBits()));
        }
    }

    void CStruct::NetWriteAllDelta(FNetArchive& Ar, void* Data, void* Defaults, ENetRecipient To) const
    {
        if (NetSerializeCustom(Ar, Data))
        {
            return;
        }

        static thread_local TVector<uint8> Mask;
        static thread_local TVector<uint8> Changed;
        static thread_local TVector<uint8> Current;
        static thread_local TVector<uint8> Default;
        const uint32 Count = static_cast<uint32>(NetWholeFields.Num());
        Mask.Init(0, (Count + 7) / 8);
        Changed.Reset();
        FNetArchive ChangedWriter(Changed);

        for (uint32 Index = 0; Index < Count; ++Index)
        {
            const FNetField& Field = NetWholeFields[Index];
            if (!Field.Reaches(To))
            {
                continue;
            }
            const auto Flatten = [&Ar, Property = Field.Property](void* Source, TVector<uint8>& Out)
            {
                Out.Reset();
                FNetArchive Writer(Out);
                Writer.CopyReferenceHooks(Ar);
                Property->NetSerialize(Writer, Property->GetValuePtr<void>(Source));
                return static_cast<uint32>(Writer.TellBits());
            };
            const uint32 Bits = Flatten(Data, Current);
            if (Bits != Flatten(Defaults, Default) || !Algo::Equal(Current, Default))
            {
                Mask[Index >> 3] |= static_cast<uint8>(1u << (Index & 7));
                ChangedWriter.SerializeBits(Current.GetData(), Bits);
            }
        }

        Ar.SerializeFieldMask(Mask, Count);
        Ar.SerializeBits(Changed.GetData(), static_cast<uint32>(ChangedWriter.TellBits()));
    }

    void CStruct::NetReadAllDelta(FNetArchive& Ar, void* Data) const
    {
        if (NetSerializeCustom(Ar, Data))
        {
            return;
        }

        static thread_local TVector<uint8> Mask;
        const uint32 Count = static_cast<uint32>(NetWholeFields.Num());
        Mask.Init(0, (Count + 7) / 8);
        Ar.SerializeFieldMask(Mask, Count);
        StructInternal::ReadMasked(Ar, NetWholeFields, Data, Mask.GetData());
    }

    void CStruct::NetSerializeWhole(FNetArchive& Ar, void* Data, ENetRecipient To) const
    {
        for (const FNetField& Field : NetWholeFields)
        {
            bool bSent = Field.Reaches(To);
            if (Field.Audience != ENetAudience::Everyone)
            {
                Ar.SerializeBit(bSent);
            }
            if (Ar.HasError())
            {
                return;
            }
            if (bSent)
            {
                Field.Property->NetSerialize(Ar, Field.Property->GetValuePtr<void>(Data));
            }
        }
    }

    void CStruct::NetReadSyncMasked(FNetArchive& Ar, void* Data, const uint8* Mask) const
    {
        StructInternal::ReadMasked(Ar, NetFields, Data, Mask);
    }
}
