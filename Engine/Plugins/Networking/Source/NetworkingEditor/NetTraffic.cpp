#include "NetTraffic.h"

#include "World/ECS/Registry.h"

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Math/Math.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/PropertyValue.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetPrefabs.h"
#include "Net/NetPropertyDelivery.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Networking/NetMessages.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "Scripting/ScriptNet.h"
#include "Scripting/ScriptableObject.h"
#include "Systems/NetworkSystem.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/NameComponent.h"

namespace Lumina
{
    namespace
    {
        struct FMessageInfo
        {
            ENetTrafficUse Use;
            const char*    Name;
        };

        FMessageInfo InfoOf(ENetMessage Type)
        {
            switch (Type)
            {
            case ENetMessage::TransformSnapshot:
            case ENetMessage::ClientTransform: return { ENetTrafficUse::Movement,   "Movement" };
            case ENetMessage::PropertyUpdate:
            case ENetMessage::PropertyPacket:  return { ENetTrafficUse::Components, "Component changes" };
            case ENetMessage::SpawnEntity:     return { ENetTrafficUse::Spawns,     "Spawns" };
            case ENetMessage::DespawnEntity:   return { ENetTrafficUse::Spawns,     "Despawns" };
            case ENetMessage::TearOffEntity:   return { ENetTrafficUse::Spawns,     "Tear-offs" };
            case ENetMessage::LoadSubLevel:
            case ENetMessage::UnloadSubLevel:
            case ENetMessage::SubLevelReady:   return { ENetTrafficUse::Spawns,     "Streamed levels" };
            case ENetMessage::EventMessage:    return { ENetTrafficUse::Messages,   "Messages" };
            case ENetMessage::ScriptRpc:       return { ENetTrafficUse::Calls,      "Script calls" };
            case ENetMessage::MoveCommands:
            case ENetMessage::MoveAck:         return { ENetTrafficUse::Prediction, "Predicted moves" };
            case ENetMessage::ObjectExport:
            case ENetMessage::AssetExport:
            case ENetMessage::NameExport:      return { ENetTrafficUse::Upkeep,     "Names and references" };
            case ENetMessage::PropertyAck:
            case ENetMessage::PropertyFence:
            case ENetMessage::StateRequest:    return { ENetTrafficUse::Upkeep,     "Acknowledgements" };
            case ENetMessage::OwnershipUpdate: return { ENetTrafficUse::Upkeep,     "Ownership" };
            case ENetMessage::SimStart:
            case ENetMessage::SimInput:
            case ENetMessage::SimChecksum:     return { ENetTrafficUse::Upkeep,     "Simulation" };
            case ENetMessage::AssignPeerId:
            case ENetMessage::Welcome:
            case ENetMessage::ClientReady:
            case ENetMessage::Transfer:        return { ENetTrafficUse::Upkeep,     "Joining" };
            }
            return { ENetTrafficUse::Upkeep, "Unknown" };
        }

        // Crate_12 and Crate_7 are both a Crate.
        FName WithoutNumber(const FName& Name)
        {
            const FString     Text = Name.ToString();
            const FStringView View(Text);
            const int32       Last = View.FindLastNotOf("0123456789_ ");
            return Last == Constants::kIndexNone ? Name : FName(View.Left(Last + 1));
        }

        FName DescribeEntity(const ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const SNameComponent* Named = Registry.TryGet<ECS::Read<SNameComponent>>(Entity);
            const FName Own = Named != nullptr && !Named->Name.IsNone() ? WithoutNumber(Named->Name) : FName("Unnamed");

            const auto PrefabOf = [&](ECS::FEntity Of) -> const CPrefab*
            {
                const SPrefabInstanceComponent* Instance = Of != ECS::NullEntity ? Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Of) : nullptr;
                return Instance != nullptr ? Instance->SourcePrefab.Get() : nullptr;
            };
            const CPrefab* Prefab = PrefabOf(Entity);
            if (Prefab == nullptr)
            {
                return Own;
            }
            const bool bPart = PrefabOf(Registry.GetHierarchy().GetParent(Entity)) == Prefab;
            return bPart ? FName(Format("{} / {}", *Prefab->GetName(), *Own)) : Prefab->GetName();
        }

        TSpan<const TStrongObjectPtr<CEntityScript>> ScriptsOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            const SEntityScriptComponent* Component = Registry.IsValid(Entity) ? Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity) : nullptr;
            return Component != nullptr ? TSpan<const TStrongObjectPtr<CEntityScript>>(Component->Scripts.GetData(), Component->Scripts.Num())
                                        : TSpan<const TStrongObjectPtr<CEntityScript>>();
        }

        // The function an id stands for, or the Sync field an owner wrote.
        FName NameOfCall(const CClass* Class, uint32 RpcId)
        {
            for (const FFunction* Function : Class->GetFunctions())
            {
                if (Function->IsRpc() && ScriptNet::RpcIdOf(Format("{}.{}", *Class->GetName(), *Function->GetFunctionName())) == RpcId)
                {
                    return Function->GetFunctionName();
                }
            }
            for (const FNetField& Field : Class->GetNetFields())
            {
                const FString Written = Format("{}.{}#", *Class->GetName(), *Field.Property->GetPropertyName());
                if (ScriptNet::RpcIdOf(Written + "sync") == RpcId || ScriptNet::RpcIdOf(Written + "correct") == RpcId)
                {
                    return Field.Property->GetPropertyName();
                }
            }
            return "Unknown";
        }

        // Reads a packet the way the peer it is for does, into values thrown away at once, and puts down where its bits went.
        class FPacketReader
        {
        public:

            FPacketReader(FNetTraffic& InTraffic, ECS::FRegistry& InRegistry, FNetWorldState& InState, uint32 Connection, bool bSent)
                : Traffic(InTraffic)
                , Registry(InRegistry)
                , State(InState)
            {
                Key.Connection = Connection;
                Key.bSent      = bSent;
            }

            void ReadPacket(const uint8* Data, SIZE_T Size)
            {
                SIZE_T Framed = 0;
                Net::ForEachFramedMessage(Data, Size, [&](const uint8* Message, SIZE_T MessageSize)
                {
                    Framed += MessageSize + kFrameBytes;
                    ReadMessage(Message, MessageSize);
                });

                FNetTrafficKey Packet;
                Packet.Connection = Key.Connection;
                Packet.bSent      = Key.bSent;
                Traffic.Add(Packet, (Size - Framed) * 8, 1);
            }

        private:

            static constexpr SIZE_T kFrameBytes = sizeof(uint16);

            void Put(int64 Bits, uint32 Count)
            {
                Traffic.Add(Key, static_cast<uint64>(Bits), Count);
                Told += Bits;
            }

            // Read names the part, which gets every bit that went to none of its fields.
            template<typename TFunc>
            void ReadPart(FNetArchive& Ar, TFunc&& Read)
            {
                const int64 Start     = Ar.TellBits();
                const int64 ToldStart = Told;
                const FName Part = Read();
                Key.Part  = Part;
                Key.Field = FName();
                Put(Ar.TellBits() - Start - (Told - ToldStart), 1);
            }

            void ReadField(FNetArchive& Ar, FProperty& Property, bool bWholeBytes)
            {
                const int64 Start = Ar.TellBits();
                const FPropertyValue Value(Property);
                Property.NetSerialize(Ar, Value.Data());
                if (bWholeBytes) { Ar.AlignToByte(); }
                Key.Field = Property.GetPropertyName();
                Put(Ar.TellBits() - Start, 1);
            }

            void ReadMasked(FNetArchive& Ar, TSpan<const FNetField> Fields)
            {
                TVector<uint8> Mask;
                Mask.SetNum((static_cast<int32>(Fields.Num()) + 7) / 8, uint8(0));
                if (!Mask.IsEmpty()) { Ar.Serialize(Mask.GetData(), static_cast<int64>(Mask.Num())); }
                for (int32 Index = 0; Index < static_cast<int32>(Fields.Num()) && !Ar.HasError(); ++Index)
                {
                    if (Mask[Index >> 3] & (1u << (Index & 7))) { ReadField(Ar, *Fields[Index].Property, true); }
                }
            }

            void ReadWhole(FNetArchive& Ar, const CStruct* Type)
            {
                const FComponentOps* Ops = Type->GetComponentOps();
                void* const Value = Ops->New();
                if (Value == nullptr)
                {
                    return;
                }
                if (!Type->NetSerializeCustom(Ar, Value))
                {
                    Ar.AlignToByte();
                    ReadMasked(Ar, Type->GetNetWholeFields());
                }
                Ar.AlignToByte();
                Ops->Delete(Value);
            }

            void ReadComponent(FNetArchive& Ar, bool bSpawn)
            {
                ReadPart(Ar, [&]() -> FName
                {
                    const uint32 Encoded = ReadVarUInt(Ar);
                    const uint32 Index   = Encoded >> Net::kNewsBits;
                    if (Ar.HasError() || Index >= static_cast<uint32>(State.ReplTypes.ByIndex.Num()))
                    {
                        Ar.SetHasError(true);
                        return "Unknown";
                    }
                    const CStruct* Type = State.ReplTypes.ByIndex[Index].Struct;
                    Key.Part = Type->GetName();
                    const Net::EComponentNews News = static_cast<Net::EComponentNews>(Encoded & ((1u << Net::kNewsBits) - 1u));
                    if (News == Net::EComponentNews::Whole)              { ReadWhole(Ar, Type); }
                    if (News != Net::EComponentNews::Removed && !bSpawn) { ReadMasked(Ar, Type->GetNetFields()); }
                    return Type->GetName();
                });
            }

            void BindReferences(FNetArchive& Ar)
            {
                const FNetObjectMap& Objects = Key.bSent ? State.OutObjects : State.InObjects;
                const FNetNameMap&   Names   = Key.bSent ? State.OutNames : State.InNames;
                Ar.NetIndexToObject = [&Objects](uint32 Index) -> CObject*
                {
                    const FGuid* Guid = Objects.IndexToGuid.Find(Index);
                    return Guid != nullptr ? FindObject<CObject>(*Guid) : nullptr;
                };
                Ar.NetIndexToName = [&Names](uint32 Index, FName& Out)
                {
                    const FName* Name = Names.IndexToName.Find(Index);
                    Out = Name != nullptr ? *Name : FName();
                };
                Ar.NetIndexToDocumentRef = [](uint32, SUIDocumentRef&) {};
                Ar.NetGUIDToEntity       = [](uint32 Guid) { return Guid; };
            }

            void ReadPoses(FNetArchive& Ar)
            {
                Key.Part = "Poses";
                int64 Last = Ar.TellBits();
                NetworkSystemInternal::ReadPoseRuns(Ar, [&](uint32 Guid, NetworkSystemInternal::FNetReceivedPose&)
                {
                    Key.Entity = Traffic.EntityKind(Registry, State, Guid);
                    Put(Ar.TellBits() - Last, 1);
                    Last = Ar.TellBits();
                });
                Key.Entity = FName();
            }

            void ReadUpdate(FNetArchive& Ar)
            {
                const uint32 Guid = Net::ReadNetGuid(Ar);
                Key.Entity = Traffic.EntityKind(Registry, State, Guid);
                BindReferences(Ar);

                const uint32 Header = ReadVarUInt(Ar);
                for (uint32 Left = Header >> Net::kUpdateNewsBits; Left > 0 && !Ar.HasError(); --Left) { ReadComponent(Ar, false); }
                if (Header & Net::UpdateNews_Parent) { Net::ReadNetGuid(Ar); }

                const TSpan<const TStrongObjectPtr<CEntityScript>> Scripts = ScriptsOf(Registry, State.GuidTable.Find(SNetGUID{ Guid }));
                for (uint32 Left = (Header & Net::UpdateNews_Scripts) ? ReadVarUInt(Ar) : 0u; Left > 0 && !Ar.HasError(); --Left)
                {
                    ReadPart(Ar, [&]() -> FName
                    {
                        const uint32 Index = ReadVarUInt(Ar);
                        if (Ar.HasError() || Index >= Scripts.Num() || Scripts[Index] == nullptr)
                        {
                            Ar.SetHasError(true);
                            return "Unknown";
                        }
                        Key.Part = Scripts[Index]->GetClass()->GetName();
                        ReadMasked(Ar, Scripts[Index]->GetClass()->GetNetFields());
                        return Scripts[Index]->GetClass()->GetName();
                    });
                }
            }

            void ReadScriptState(FNetArchive& Ar, const CClass* Class)
            {
                ReadPart(Ar, [&]() -> FName
                {
                    Key.Part = Class->GetName();
                    for (const FNetField& Field : Class->GetNetWholeFields())
                    {
                        bool bHere = true;
                        if (Field.Audience != ENetAudience::Everyone) { Ar.SerializeBit(bHere); }
                        if (Ar.HasError()) { break; }
                        if (bHere) { ReadField(Ar, *Field.Property, false); }
                    }
                    return Class->GetName();
                });
            }

            void ReadSpawned(FNetArchive& Ar, const FNetSpawnNodes& Part, ECS::FEntity Node)
            {
                uint8 News = 0;
                Ar << News;
                for (uint32 Left = (News & Net::SpawnNews_Components) ? ReadVarUInt(Ar) : 0u; Left > 0 && !Ar.HasError(); --Left)
                {
                    ReadComponent(Ar, true);
                }
                if (News & Net::SpawnNews_Tags)
                {
                    ReadPart(Ar, [&]() -> FName
                    {
                        for (uint32 Left = ReadVarUInt(Ar); Left > 0 && !Ar.HasError(); --Left)
                        {
                            FName Tag;
                            Ar.SerializeName(Tag);
                        }
                        return "Tags";
                    });
                }

                TVector<const CClass*> Classes;
                if (News & Net::SpawnNews_Scripts)
                {
                    ReadPart(Ar, [&]() -> FName
                    {
                        for (uint32 Left = ReadVarUInt(Ar); Left > 0 && !Ar.HasError(); --Left)
                        {
                            FName Name;
                            Ar.NetIndexToName(ReadVarUInt(Ar), Name);
                            Classes.Add(Name.IsNone() ? nullptr : FScriptableRegistry::ResolveClass(Name));
                        }
                        return "Scripts";
                    });
                }
                else if (Part.Layout != nullptr)
                {
                    for (const TStrongObjectPtr<CEntityScript>& Script : ScriptsOf(Part.Prefab->Registry, Node))
                    {
                        Classes.Add(Script != nullptr ? Script->GetClass() : nullptr);
                    }
                }
                for (int32 Index = 0; (News & Net::SpawnNews_ScriptStates) && Index < Classes.Num() && !Ar.HasError(); ++Index)
                {
                    if (Classes[Index] != nullptr) { ReadScriptState(Ar, Classes[Index]); }
                }
            }

            void ReadSpawn(FNetArchive& Ar)
            {
                const uint32 Guid = Net::ReadNetGuid(Ar);
                ReadVarUInt(Ar);
                Net::ReadNetGuid(Ar);
                NetQuantize::FQuantizedVector Place;
                NetQuantize::FQuantizedQuat   Turn;
                Place.Read(Ar);
                Turn.Read(Ar);
                Place.Read(Ar);

                BindReferences(Ar);
                FNetSpawnNodes Part;
                const bool bRead = Net::ReadSpawnPart(Ar, State, Guid, Part);
                Key.Entity = Part.Prefab != nullptr ? Part.Prefab->GetName() : Traffic.EntityKind(Registry, State, Guid);
                for (const FNetArrival& Arrival : Part.Named)
                {
                    if (!bRead || Ar.HasError()) { break; }
                    ReadSpawned(Ar, Part, Arrival.Entity);
                }
            }

            void ReadEvent(FNetArchive& Ar)
            {
                ReadPart(Ar, [&]() -> FName
                {
                    uint32 WireId = 0;
                    Ar.SerializeBits(&WireId, 32);
                    const ECS::FComponentTypeID Type = Scripting::FManagedTypeRegistry::Get().GetNetMessages().FindByWireId(WireId);
                    if (Ar.HasError() || Type == ECS::InvalidComponentTypeID)
                    {
                        return "Unknown";
                    }
                    const ECS::FComponentTypeInfo& Info = ECS::FComponentTypeRegistry::Get().GetInfo(Type);
                    const CStruct* Struct = Info.GetStruct();
                    const FName    Name   = Struct != nullptr ? Struct->GetName() : FName(Info.Name);
                    Key.Part = Name;
                    if (Struct != nullptr)
                    {
                        for (FProperty* Property : Struct->GetProperties())
                        {
                            if (Property->IsNetSerialized() && !Ar.HasError()) { ReadField(Ar, *Property, false); }
                        }
                    }
                    Ar.Seek(Ar.TotalSize());
                    return Name;
                });
            }

            void ReadCall(FNetArchive& Ar)
            {
                const uint32 Guid = Net::ReadNetGuid(Ar);
                Key.Entity = Traffic.EntityKind(Registry, State, Guid);

                const int64 Start = Ar.TellBits();
                FScriptRpcCall Call;
                Call.Serialize(Ar);
                const TSpan<const TStrongObjectPtr<CEntityScript>> Scripts = ScriptsOf(Registry, State.GuidTable.Find(SNetGUID{ Guid }));
                const CClass* Class = Call.ScriptIndex < Scripts.Num() && Scripts[Call.ScriptIndex] != nullptr ? Scripts[Call.ScriptIndex]->GetClass() : nullptr;
                Key.Part = Class != nullptr ? FName(Format("{}.{}", *Class->GetName(), *NameOfCall(Class, Call.RpcId))) : FName("Unknown");
                Put(Ar.TellBits() - Start, 1);
            }

            void ReadMessage(const uint8* Message, SIZE_T Size)
            {
                if (Size == 0)
                {
                    return;
                }
                const ENetMessage  Type = static_cast<ENetMessage>(Message[0]);
                const FMessageInfo Info = InfoOf(Type);
                Key.Use     = Info.Use;
                Key.Message = Info.Name;
                Key.Entity  = FName();
                Key.Part    = FName();
                Key.Field   = FName();
                if (Type == ENetMessage::PropertyPacket)
                {
                    uint32 Seq = 0;
                    const SIZE_T Start = NetProperties::ReadPacketHeader(Message, Size, Seq);
                    const SIZE_T Body  = Start > 0 ? Size - Start : 0;
                    Traffic.Add(Key, (kFrameBytes + Size - Body) * 8, 0);
                    Net::ForEachFramedMessage(Message + Start, Body, [&](const uint8* Inner, SIZE_T InnerSize) { ReadMessage(Inner, InnerSize); });
                    return;
                }

                Told = 0;
                FNetArchive Ar(Message, Size);
                uint8 TypeByte = 0;
                Ar << TypeByte;
                switch (Type)
                {
                case ENetMessage::TransformSnapshot:
                {
                    uint32 Seq   = 0;
                    double At    = 0.0;
                    uint16 Poses = 0;
                    Ar << Seq << At << Poses;
                    ReadPoses(Ar);
                    break;
                }
                case ENetMessage::ClientTransform: ReadPoses(Ar); break;
                case ENetMessage::PropertyUpdate:  ReadUpdate(Ar); break;
                case ENetMessage::SpawnEntity:     ReadSpawn(Ar); break;
                case ENetMessage::EventMessage:    ReadEvent(Ar); break;
                case ENetMessage::ScriptRpc:       ReadCall(Ar); break;
                case ENetMessage::DespawnEntity:
                {
                    uint16 Count = 0;
                    Ar << Count;
                    Key.Entity = Traffic.EntityKind(Registry, State, Net::ReadNetGuid(Ar));
                    break;
                }
                case ENetMessage::TearOffEntity: Key.Entity = Traffic.EntityKind(Registry, State, Net::ReadNetGuid(Ar)); break;
                default: break;
                }

                Key.Part  = FName();
                Key.Field = FName();
                Put(Math::Max(static_cast<int64>((Size + kFrameBytes) * 8) - Told, int64(0)), 1);
            }

            FNetTraffic&    Traffic;
            ECS::FRegistry& Registry;
            FNetWorldState& State;
            FNetTrafficKey  Key;

            // Bits of the message being read that are already put down.
            int64           Told = 0;
        };

        void SortRows(FNetTrafficRow& Row)
        {
            Algo::Sort(Row.Rows, [](const FNetTrafficRow& A, const FNetTrafficRow& B) { return A.Bits > B.Bits; });
            for (FNetTrafficRow& Child : Row.Rows) { SortRows(Child); }
        }

        FNetTrafficRow& RowNamed(FNetTrafficRow& Parent, const FName& Name, ENetTrafficUse Use)
        {
            const int32 Index = Algo::IndexOfIf(Parent.Rows, [&](const FNetTrafficRow& Row) { return Row.Name == Name; });
            if (Index != Constants::kIndexNone)
            {
                return Parent.Rows[Index];
            }
            FNetTrafficRow& Row = Parent.Rows.EmplaceGetRef();
            Row.Name = Name;
            Row.Use  = Use;
            return Row;
        }

        struct FTrafficText
        {
            double  Seconds;
            uint64  AllBits;
            uint64  MinBits;
            FString Out;

            void AddLine(FStringView Name, int32 Depth, uint64 Bits, uint32 Count)
            {
                if (Bits < MinBits)
                {
                    return;
                }
                Out += Format("{:<56} {:>12} {:>5.1f}%", *FString(Format("{:>{}}{}", "", Depth * 2, Name)), *NetTraffic::FormatRate(Bits / 8.0 / Seconds), 100.0 * Bits / AllBits);
                if (Count > 0) { Out += Format(" {:>8.1f}/s {:>8.1f} B", Count / Seconds, Bits / 8.0 / Count); }
                Out += "\n";
            }

            void AddRows(const FNetTrafficRow& Row, int32 Depth)
            {
                for (const FNetTrafficRow& Child : Row.Rows)
                {
                    AddLine(*Child.Name, Depth, Child.Bits, Child.Count);
                    AddRows(Child, Depth + 1);
                }
                if (Depth > 0 && !Row.Rows.IsEmpty()) { AddLine(NetTraffic::kOwnBits, Depth, Row.OwnBits, Row.Count); }
            }
        };
    }

    uint64 GetTypeHash(const FNetTrafficKey& Key)
    {
        size_t Hash = (static_cast<size_t>(Key.Connection) << 1) | (Key.bSent ? 1u : 0u);
        for (const FName* Name : { &Key.Message, &Key.Entity, &Key.Part, &Key.Field })
        {
            Hash::HashCombine(Hash, GetTypeHash(*Name));
        }
        return Hash;
    }

    void FNetTraffic::Record(ECS::FRegistry& Registry, FNetWorldState& State, uint32 Connection, bool bSent, const void* Data, SIZE_T Size)
    {
        if (!bPaused)
        {
            FPacketReader(*this, Registry, State, Connection, bSent).ReadPacket(static_cast<const uint8*>(Data), Size);
        }
    }

    void FNetTraffic::Add(const FNetTrafficKey& Key, uint64 Bits, uint32 Count)
    {
        int32 Index = 0;
        if (const int32* Known = KeyToIndex.Find(Key))
        {
            Index = *Known;
        }
        else
        {
            Index = Keys.Num();
            KeyToIndex.Add(Key, Index);
            Keys.Add(Key);
            Current.EmplaceGetRef();
        }
        Current[Index].Bits  += Bits;
        Current[Index].Count += Count;
    }

    void FNetTraffic::Advance(double Now)
    {
        // A wait longer than the whole history, such as at a breakpoint, leaves none of it worth keeping.
        if (bPaused || CurrentStart < 0.0 || Now - CurrentStart > kMoments * kMomentSeconds)
        {
            CurrentStart = Now;
            return;
        }
        while (Now - CurrentStart >= kMomentSeconds)
        {
            FNetTrafficMoment& Moment = Moments.EmplaceGetRef();
            for (int32 Index = 0; Index < Current.Num(); ++Index)
            {
                if (Current[Index].Bits > 0 || Current[Index].Count > 0)
                {
                    Moment.Entries.Emplace(Index, Current[Index]);
                    Current[Index] = {};
                }
            }
            CurrentStart += kMomentSeconds;
        }
        if (Moments.Num() > kMoments)
        {
            Moments.RemoveAt(0, Moments.Num() - kMoments);
        }
    }

    void FNetTraffic::Clear()
    {
        Keys.Reset();
        KeyToIndex.Empty();
        Current.Reset();
        Moments.Reset();
        CurrentStart = -1.0;
    }

    FName FNetTraffic::EntityKind(ECS::FRegistry& Registry, const FNetWorldState& State, uint32 Guid)
    {
        if (KindsState != &State || KindsMapSerial != State.MapSerial)
        {
            EntityKinds.Empty();
            KindsState     = &State;
            KindsMapSerial = State.MapSerial;
        }
        if (const FName* Known = EntityKinds.Find(Guid))
        {
            return *Known;
        }
        const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
        if (Entity == ECS::NullEntity || !Registry.IsValid(Entity))
        {
            return "Not here";
        }
        const FName Kind = DescribeEntity(Registry, Entity);
        EntityKinds.Add(Guid, Kind);
        return Kind;
    }

    TVector<uint32> FNetTraffic::GetConnections() const
    {
        TVector<uint32> Connections;
        for (const FNetTrafficKey& Key : Keys)
        {
            if (!Connections.Contains(Key.Connection)) { Connections.Add(Key.Connection); }
        }
        Algo::Sort(Connections);
        return Connections;
    }

    FNetTrafficRow FNetTraffic::BreakDown(const FNetTrafficView& View) const
    {
        TVector<FNetTrafficTally> Sums;
        Sums.SetNum(Keys.Num());
        for (int32 Moment = Math::Max(View.First, 0); Moment <= View.Last && Moment < Moments.Num(); ++Moment)
        {
            for (const FNetTrafficMoment::FEntry& Entry : Moments[Moment].Entries)
            {
                Sums[Entry.Key].Bits  += Entry.Tally.Bits;
                Sums[Entry.Key].Count += Entry.Tally.Count;
            }
        }

        FNetTrafficRow Root;
        for (int32 Index = 0; Index < Keys.Num(); ++Index)
        {
            const FNetTrafficKey&   Key = Keys[Index];
            const FNetTrafficTally& Sum = Sums[Index];
            if (!View.Takes(Key) || (Sum.Bits == 0 && Sum.Count == 0))
            {
                continue;
            }

            TInlineVector<FName, 4> Path;
            if (!Key.Message.IsNone() && View.Group == ENetTrafficGroup::Entity) { Path.Add(Key.Entity.IsNone() ? FName("No entity") : Key.Entity); }
            if (!Key.Message.IsNone() && View.Group == ENetTrafficGroup::Player) { Path.Add(FName(Format("Player {}", Key.Connection))); }
            for (const FName& Step : { Key.Message, Key.Part, Key.Field })
            {
                if (Step.IsNone()) { break; }
                Path.Add(Step);
            }

            FNetTrafficRow* Row = &Root;
            Row->Bits += Sum.Bits;
            for (const FName& Step : Path)
            {
                Row = &RowNamed(*Row, Step, Key.Use);
                Row->Bits += Sum.Bits;
            }
            Row->OwnBits += Sum.Bits;
            Row->Count   += Sum.Count;
        }
        SortRows(Root);
        return Root;
    }

    const char* NetTraffic::NameOf(ENetTrafficUse Use)
    {
        switch (Use)
        {
        case ENetTrafficUse::Movement:   return "Movement";
        case ENetTrafficUse::Components: return "Component changes";
        case ENetTrafficUse::Spawns:     return "Spawns and despawns";
        case ENetTrafficUse::Messages:   return "Messages";
        case ENetTrafficUse::Calls:      return "Script calls";
        case ENetTrafficUse::Prediction: return "Predicted moves";
        default:                         return "Everything else";
        }
    }

    FString NetTraffic::FormatRate(double BytesPerSecond)
    {
        if (BytesPerSecond < 1000.0)
        {
            return Format("{:.0f} B/s", BytesPerSecond);
        }
        const double Kilobytes = BytesPerSecond / 1024.0;
        return Kilobytes < 1000.0 ? Format("{:.1f} KB/s", Kilobytes) : Format("{:.2f} MB/s", Kilobytes / 1024.0);
    }

    FString NetTraffic::Describe(const FNetTrafficRow& Root, double Seconds, double MinShare)
    {
        FTrafficText Text{ Seconds, Math::Max(Root.Bits, uint64(1)), static_cast<uint64>(Root.Bits * MinShare) + 1, {} };
        Text.Out = Format("{} in {:.0f} packets a second over {:.1f} s\n", *FormatRate(Root.Bits / 8.0 / Seconds), Root.Count / Seconds, Seconds);
        Text.AddRows(Root, 0);
        return Move(Text.Out);
    }
}
