#include "RuntimePCH.h"
#include "PrefabOverride.h"

#include "Containers/String.h"
#include "Containers/StringFormat.h"
#include "Core/Math/Math.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/ObjectArchiver.h"

namespace Lumina::PrefabOverride
{
    namespace
    {
        // Iterated without walking GetSuperStruct, since CStruct::Link already flattened the super into it.

        // An opaque struct has an empty property chain, so its bytes still copy through the leaf path.
        bool StructHasReflectedProperties(CStruct* Struct)
        {
            return Struct != nullptr && !Struct->GetProperties().IsEmpty();
        }

        // Such a component exposes no reflected leaf, so it is treated as one atomic leaf instead.
        bool HasSerializableLeaf(CStruct* Struct)
        {
            for (FProperty* Property : Struct->GetProperties())
            {
                if (Property->ShouldSerialize())
                {
                    return true;
                }
            }
            return false;
        }

        bool SerializeWholeValue(CStruct* Struct, const void* Value, TVector<uint8>& Out)
        {
            FStructOps* Ops = Struct->GetStructOps();
            if (Ops == nullptr || !Ops->HasSerializer())
            {
                return false;
            }
            FMemoryWriter Writer(Out);
            FObjectProxyArchiver Proxy(Writer, false);
            Ops->Serialize(Proxy, const_cast<void*>(Value));
            return true;
        }

        bool WholeValueDiffers(CStruct* Struct, const void* Instance, const void* Prefab)
        {
            FStructOps* Ops = Struct->GetStructOps();
            if (Ops != nullptr && Ops->HasEquality())
            {
                return !Ops->Equals(Instance, Prefab);
            }

            TVector<uint8> InstanceBytes;
            TVector<uint8> PrefabBytes;
            if (!SerializeWholeValue(Struct, Instance, InstanceBytes) || !SerializeWholeValue(Struct, Prefab, PrefabBytes))
            {
                return false;   // nothing comparable, so treat it as inherited rather than invent an override
            }
            return InstanceBytes != PrefabBytes;
        }

        void CopyWholeValue(CStruct* Struct, void* Dest, const void* Source)
        {
            if (FStructOps* Ops = Struct->GetStructOps(); Ops != nullptr && Ops->HasCopy())
            {
                Ops->Copy(Dest, Source);
            }
        }

        FString JoinPath(const FString& Prefix, const FName& Name)
        {
            if (Prefix.IsEmpty())
            {
                return FString(*Name);
            }
            return Prefix + "." + *Name;
        }

        // A list's length is an override of its own, spelled like a field of the list.
        constexpr FStringView kItemCount = "$Num";

        // A list changed in more places than this is one change, since a record per item would outweigh the list.
        constexpr int32 kMaxItemOverrides = 64;

        CStruct* StructWithFields(FProperty* Property)
        {
            CStruct* Struct = Property->GetType() == EPropertyTypeFlags::Struct ? static_cast<FStructProperty*>(Property)->GetStruct() : nullptr;
            return StructHasReflectedProperties(Struct) ? Struct : nullptr;
        }

        const FArrayProperty* AsList(FProperty* Property)
        {
            const FArrayProperty* List = Property->GetType() == EPropertyTypeFlags::Vector ? static_cast<const FArrayProperty*>(Property) : nullptr;
            return List != nullptr && List->GetOps() != nullptr && List->GetInternalProperty() != nullptr ? List : nullptr;
        }

        FString CountPath(const FString& List)
        {
            return List + "." + kItemCount;
        }

        FString ItemPath(const FString& List, int32 Index)
        {
            return Format("{}[{}]", List, Index);
        }

        // What a set of overridden paths says about one list.
        struct FListOverrides
        {
            THashSet<int32> Items;
            bool            bCount = false;
        };

        FListOverrides FindListOverrides(const THashSet<FName>& OverriddenPaths, const FString& List)
        {
            FListOverrides Found;
            for (const FName& Path : OverriddenPaths)
            {
                const FStringView Text(*Path);
                if (!Text.StartsWith(FStringView(List)))
                {
                    continue;
                }
                const FStringView Rest = Text.Mid(List.Len());
                if (Rest.StartsWith('['))
                {
                    Found.Items.Add(std::atoi(Rest.GetData() + 1));
                }
                else if (Rest.StartsWith('.') && Rest.Mid(1) == kItemCount)
                {
                    Found.bCount = true;
                }
            }
            return Found;
        }

        void CollectFields(CStruct* Struct, const void* Instance, const void* Prefab, const FString& Prefix, TVector<FName>& OutPaths);

        void CollectValue(FProperty* Property, const void* Instance, const void* Prefab, const FString& Path, TVector<FName>& OutPaths)
        {
            if (CStruct* Inner = StructWithFields(Property))
            {
                CollectFields(Inner, Instance, Prefab, Path, OutPaths);
                return;
            }
            if (Property->Identical(Instance, Prefab))
            {
                return;
            }

            if (const FArrayProperty* List = AsList(Property))
            {
                TVector<FName> Items;
                const int32 Num = List->Num(Instance);
                const int32 PrefabNum = List->Num(Prefab);
                if (Num != PrefabNum)
                {
                    Items.Emplace(*CountPath(Path));
                }
                for (int32 Index = 0; Index < Num && Items.Num() <= kMaxItemOverrides; ++Index)
                {
                    if (Index < PrefabNum)
                    {
                        CollectValue(List->GetInternalProperty(), List->GetAt(const_cast<void*>(Instance), Index), List->GetAt(const_cast<void*>(Prefab), Index),
                            ItemPath(Path, Index), Items);
                    }
                    else
                    {
                        Items.Emplace(*ItemPath(Path, Index));
                    }
                }
                if (!Items.IsEmpty() && Items.Num() <= kMaxItemOverrides)
                {
                    OutPaths.Append(Items);
                    return;
                }
            }
            OutPaths.Emplace(*Path);
        }

        void CollectFields(CStruct* Struct, const void* Instance, const void* Prefab, const FString& Prefix, TVector<FName>& OutPaths)
        {
            for (FProperty* Property : Struct->GetProperties())
            {
                if (Property->ShouldSerialize())
                {
                    CollectValue(Property, Property->GetValuePtr<void>(Instance), Property->GetValuePtr<void>(Prefab), JoinPath(Prefix, Property->Name), OutPaths);
                }
            }
        }

        enum class ETake : uint8
        {
            Overridden,
            Inherited,
        };

        void CopyFields(CStruct* Struct, void* Dest, const void* Source, const FString& Prefix, const THashSet<FName>& OverriddenPaths, ETake Take);

        void CopyValue(FProperty* Property, void* Dest, const void* Source, const FString& Path, const THashSet<FName>& OverriddenPaths, ETake Take)
        {
            // A recorded path covers everything beneath it, such as an item the prefab did not have or a list recorded whole.
            if (OverriddenPaths.Contains(FName(*Path)))
            {
                if (Take == ETake::Overridden)
                {
                    Property->CopyCompleteValue(Dest, Source);
                }
                return;
            }
            if (CStruct* Inner = StructWithFields(Property))
            {
                CopyFields(Inner, Dest, Source, Path, OverriddenPaths, Take);
                return;
            }

            const FArrayProperty* List = AsList(Property);
            const FListOverrides Changed = List != nullptr ? FindListOverrides(OverriddenPaths, Path) : FListOverrides();
            if (Changed.Items.IsEmpty() && !Changed.bCount)
            {
                if (Take == ETake::Inherited)
                {
                    Property->CopyCompleteValue(Dest, Source);
                }
                return;
            }

            const int32 Had = List->Num(Dest);
            if (Changed.bCount == (Take == ETake::Overridden))
            {
                List->SetNum(Dest, List->Num(Source));
            }
            FProperty* Item = List->GetInternalProperty();
            const int32 Shared = Math::Min(List->Num(Dest), List->Num(Source));
            for (int32 Index = 0; Index < Shared; ++Index)
            {
                void* DestItem = List->GetAt(Dest, Index);
                const void* SourceItem = List->GetAt(const_cast<void*>(Source), Index);
                if (Index < Had && Changed.Items.Contains(Index))
                {
                    CopyValue(Item, DestItem, SourceItem, ItemPath(Path, Index), OverriddenPaths, Take);
                }
                else if (Index >= Had || Take == ETake::Inherited)
                {
                    Item->CopyCompleteValue(DestItem, SourceItem);
                }
            }
        }

        void CopyFields(CStruct* Struct, void* Dest, const void* Source, const FString& Prefix, const THashSet<FName>& OverriddenPaths, ETake Take)
        {
            for (FProperty* Property : Struct->GetProperties())
            {
                if (Property->ShouldSerialize())
                {
                    CopyValue(Property, Property->GetValuePtr<void>(Dest), Property->GetValuePtr<void>(Source), JoinPath(Prefix, Property->Name), OverriddenPaths, Take);
                }
            }
        }

        // Follows a stored path through a type, and through Value as well when there is one.
        struct FPathWalk
        {
            CStruct*              Struct = nullptr;
            const void*           Value = nullptr;
            const FArrayProperty* List = nullptr;
            FString               Canonical;
            bool                  bMissingItem = false;

            bool Step(FStringView Segment)
            {
                if (List != nullptr && Segment == kItemCount)
                {
                    Canonical = CountPath(Canonical);
                    return true;
                }

                const int32 Bracket = Segment.Find('[');
                const FStringView Field = Bracket == Constants::kIndexNone ? Segment : Segment.Left(Bracket);
                FProperty* Property = Struct != nullptr ? Struct->GetProperty(FName(Field)) : nullptr;
                if (Property == nullptr)
                {
                    return false;
                }
                Canonical = JoinPath(Canonical, Property->Name);
                Value = Value != nullptr ? Property->GetValuePtr<void>(Value) : nullptr;
                List = AsList(Property);

                FStringView Items = Segment.Mid(Field.Len());
                while (Items.StartsWith('['))
                {
                    if (List == nullptr)
                    {
                        return false;
                    }
                    const int32 Index = std::atoi(Items.GetData() + 1);
                    if (Value != nullptr && Index >= List->Num(Value))
                    {
                        bMissingItem = true;
                        return false;
                    }
                    Canonical = ItemPath(Canonical, Index);
                    Value = Value != nullptr ? List->GetAt(const_cast<void*>(Value), Index) : nullptr;
                    Property = List->GetInternalProperty();
                    List = AsList(Property);
                    Items = Items.Mid(Items.Find(']') + 1);
                }
                Struct = StructWithFields(Property);
                return true;
            }

            bool Run(const FName& Path)
            {
                const FString Text = Path.ToString();
                return StringUtils::ForEachPart(FStringView(Text), '.', [&](FStringView Segment) { return Step(Segment); });
            }
        };
    }

    FName CanonicalPath(const FName& ComponentType, const FName& Path)
    {
        FPathWalk Walk;
        Walk.Struct = FindObject<CStruct>(ComponentType);
        return Path != WholeValuePath() && Walk.Run(Path) ? FName(*Walk.Canonical) : Path;
    }

    bool NamesMissingItem(CStruct* Struct, const void* Value, const FName& Path)
    {
        FPathWalk Walk;
        Walk.Struct = Struct;
        Walk.Value = Value;
        Walk.Run(Path);
        return Walk.bMissingItem;
    }

    FName ListOfItemCount(const FName& Path)
    {
        const FStringView Text(*Path);
        return Text.EndsWith(kItemCount) ? FName(Text.Left(Text.Len() - kItemCount.Len() - 1)) : FName();
    }

    const FName& WholeValuePath()
    {
        // Not a legal identifier, so it can never collide with a real property path.
        static const FName Path("$Whole");
        return Path;
    }

    void CollectOverriddenLeaves(CStruct* Struct, const void* Instance, const void* Prefab, TVector<FName>& OutPaths)
    {
        if (Struct == nullptr || Instance == nullptr || Prefab == nullptr)
        {
            return;
        }

        if (!HasSerializableLeaf(Struct))
        {
            if (WholeValueDiffers(Struct, Instance, Prefab))
            {
                OutPaths.Add(WholeValuePath());
            }
            return;
        }

        CollectFields(Struct, Instance, Prefab, FString(), OutPaths);
    }

    void ApplyInheritedLeaves(CStruct* Struct, void* Instance, const void* Prefab, const THashSet<FName>& OverriddenPaths)
    {
        if (Struct == nullptr || Instance == nullptr || Prefab == nullptr)
        {
            return;
        }

        if (!HasSerializableLeaf(Struct))
        {
            if (!OverriddenPaths.Contains(WholeValuePath()))
            {
                CopyWholeValue(Struct, Instance, Prefab);
            }
            return;
        }

        CopyFields(Struct, Instance, Prefab, FString(), OverriddenPaths, ETake::Inherited);
    }

    void ApplyOverriddenLeaves(CStruct* Struct, void* Dest, const void* Authored, const THashSet<FName>& OverriddenPaths)
    {
        if (Struct == nullptr || Dest == nullptr || Authored == nullptr)
        {
            return;
        }

        if (!HasSerializableLeaf(Struct))
        {
            if (OverriddenPaths.Contains(WholeValuePath()))
            {
                CopyWholeValue(Struct, Dest, Authored);
            }
            return;
        }

        CopyFields(Struct, Dest, Authored, FString(), OverriddenPaths, ETake::Overridden);
    }
}
