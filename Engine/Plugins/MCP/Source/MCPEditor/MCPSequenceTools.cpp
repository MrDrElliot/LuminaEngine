#include "MCPSequenceTools.h"
#include "MCPSceneTools.h"
#include "MCPServer.h"
#include "World/ECS/Registry.h"

#include "Agent/AgentAssetResolve.h"
#include "Agent/AgentEntityToken.h"
#include "Agent/AgentObjectEdit.h"
#include "Agent/AgentPropertyPath.h"
#include "Agent/AgentToolMarshal.h"
#include "Agent/AgentToolRegistry.h"
#include "Agent/AgentToolSchema.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Audio/SoundBase.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Sequence/Sequence.h"
#include "Assets/Factories/Factory.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Paths/Paths.h"
#include "Session/SessionOps.h"
#include "Tools/Screenshot/MovieCapture.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/SequencePlayerComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/World.h"
#include "World/WorldManager.h"

#include <functional>

namespace Lumina::MCP
{
    namespace MCPSequenceToolsInternal
    {
        struct FSequenceTrackType
        {
            const char* Name;
            CStruct*    (*Type)();
            bool        bNeedsBinding;
            const char* Description;
        };

        const FSequenceTrackType GSequenceTrackTypes[] =
        {
            { "Transform",    &SSequenceTrack_Transform::StaticStruct,    true,  "Keys the binding's Location, Rotation (pitch, yaw, roll degrees) and Scale." },
            { "CameraCut",    &SSequenceTrack_CameraCut::StaticStruct,    false, "Which camera binding is live over each time range, with optional blends." },
            { "Event",        &SSequenceTrack_Event::StaticStruct,        false, "Named moments gameplay reacts to through World.GetSequences().ConsumeEvents." },
            { "Property",     &SSequenceTrack_Property::StaticStruct,     true,  "A curve driving one reflected number on one component, such as SCameraComponent FOV." },
            { "Audio",        &SSequenceTrack_Audio::StaticStruct,        false, "Sounds started as the playhead passes them, at the binding when there is one." },
            { "Fade",         &SSequenceTrack_Fade::StaticStruct,         false, "Fades the whole picture toward Color, holding across cuts." },
            { "TimeDilation", &SSequenceTrack_TimeDilation::StaticStruct, false, "World time scale for slow motion while the edit keeps real time." },
            { "LookAt",       &SSequenceTrack_LookAt::StaticStruct,       true,  "Aims the binding at another binding or a fixed point, optionally pulling focus." },
            { "CameraShake",  &SSequenceTrack_CameraShake::StaticStruct,  false, "A looping drift over the live view for a handheld feel, scaled by Intensity." },
        };

        const FSequenceTrackType* FindSequenceTrackType(FStringView Name)
        {
            for (const FSequenceTrackType& Type : GSequenceTrackTypes)
            {
                if (Name == Type.Name)
                {
                    return &Type;
                }
            }
            return nullptr;
        }

        FString SequenceTrackTypeName(const FSequenceTrack* Track)
        {
            for (const FSequenceTrackType& Type : GSequenceTrackTypes)
            {
                if (Track->GetScriptStruct() == Type.Type())
                {
                    return Type.Name;
                }
            }
            return FString(*Track->GetScriptStruct()->GetName().ToString());
        }

        const char* SequenceBindingKindName(ESequenceBindingKind Kind)
        {
            switch (Kind)
            {
                case ESequenceBindingKind::Spawn:  return "Spawn";
                case ESequenceBindingKind::Camera: return "Camera";
                default:                           return "Possess";
            }
        }

        int32 FindSequenceBinding(const CSequence* Sequence, FStringView Name)
        {
            for (int32 Index = 0; Index < Sequence->Bindings.Num(); ++Index)
            {
                if (Sequence->Bindings[Index].Name.ToString() == Name)
                {
                    return Index;
                }
            }
            return Constants::kIndexNone;
        }

        // A binding by name or by index, where empty means none.
        bool ParseSequenceBinding(const CSequence* Sequence, const FString& Text, int32& Out, FString& OutError)
        {
            Out = Constants::kIndexNone;
            if (Text.IsEmpty())
            {
                return true;
            }

            Out = FindSequenceBinding(Sequence, FStringView(Text));
            if (Out != Constants::kIndexNone)
            {
                return true;
            }

            char* End = nullptr;
            const long Parsed = std::strtol(*Text, &End, 10);
            if (End != nullptr && *End == '\0' && Parsed >= 0 && Parsed < (long)Sequence->Bindings.Num())
            {
                Out = (int32)Parsed;
                return true;
            }

            OutError = Lumina::Format("The sequence has no binding '{}'. sequence.describe lists them.", Text);
            return false;
        }

        FString SequenceBindingName(const CSequence* Sequence, int32 Index)
        {
            return Index >= 0 && Index < Sequence->Bindings.Num() ? FString(*Sequence->Bindings[Index].Name.ToString()) : FString();
        }

        bool CheckSequenceTrack(const CSequence* Sequence, int32 Track, FString& OutError)
        {
            if (Track < 0 || Track >= Sequence->Tracks.Num() || !Sequence->Tracks[Track].IsValid())
            {
                OutError = Lumina::Format("Track {} does not exist. This sequence has {} track(s).", Track, Sequence->Tracks.Num());
                return false;
            }
            return true;
        }

        FSequenceTrack* NewSequenceTrack(CSequence* Sequence, CStruct* Type, int32 Binding)
        {
            FSequenceTrack& Track = Sequence->Tracks.AddDefaultedGetRef();
            Track.InitializeAs(Type);
            Track->BindingIndex = Binding;
            return &Track;
        }

        template<std::derived_from<SSequenceTrack> T>
        T* FindSequenceTrack(CSequence* Sequence, int32 Binding, int32* OutIndex = nullptr)
        {
            for (int32 Index = 0; Index < (int32)Sequence->Tracks.Num(); ++Index)
            {
                T* Track = TrackCast<T>(&Sequence->Tracks[Index]);
                if (Track != nullptr && Track->BindingIndex == Binding)
                {
                    if (OutIndex != nullptr)
                    {
                        *OutIndex = Index;
                    }
                    return Track;
                }
            }
            return nullptr;
        }

        template<std::derived_from<SSequenceTrack> T>
        T* FindOrAddSequenceTrack(CSequence* Sequence, int32 Binding, int32& OutIndex)
        {
            if (T* Existing = FindSequenceTrack<T>(Sequence, Binding, &OutIndex))
            {
                return Existing;
            }
            OutIndex = (int32)Sequence->Tracks.Num();
            return TrackCast<T>(NewSequenceTrack(Sequence, T::StaticStruct(), Binding));
        }

        bool ParseSequenceJson(const FString& Text, FJsonValue& Out, FString& OutError)
        {
            if (!FJsonValue::Parse(Text, Out))
            {
                OutError = Lumina::Format("'{}' is not valid JSON.", Text);
                return false;
            }
            return true;
        }

        bool ReadSequenceVector(const FJsonValue& Value, FVector3& Out)
        {
            if (Value.IsArray() && Value.Num() == 3 && Value[0].IsNumber() && Value[1].IsNumber() && Value[2].IsNumber())
            {
                Out = FVector3(Value[0].AsFloat(), Value[1].AsFloat(), Value[2].AsFloat());
                return true;
            }
            if (Value["X"].IsNumber() && Value["Y"].IsNumber() && Value["Z"].IsNumber())
            {
                Out = FVector3(Value["X"].AsFloat(), Value["Y"].AsFloat(), Value["Z"].AsFloat());
                return true;
            }
            return false;
        }

        bool ParseSequenceInterp(FStringView Text, ECurveInterpMode& Out)
        {
            if (Text.IsEmpty() || Text == "Cubic")  { Out = ECurveInterpMode::Cubic; return true; }
            if (Text == "Linear")                 { Out = ECurveInterpMode::Linear; return true; }
            if (Text == "Constant")               { Out = ECurveInterpMode::Constant; return true; }
            return false;
        }

        void KeySequenceCurve(SKeyedCurve& Curve, float Time, float Value, ECurveInterpMode Mode)
        {
            const int32 Index = Curve.UpdateOrAddKey(Time, Value);
            Curve.Keys[Index].InterpMode = Mode;
        }

        void KeySequenceVector(SSequenceVectorCurve& Curve, float Time, const FVector3& Value, ECurveInterpMode Mode)
        {
            Curve.bEnabled = true;
            KeySequenceCurve(Curve.X.Curve, Time, Value.x, Mode);
            KeySequenceCurve(Curve.Y.Curve, Time, Value.y, Mode);
            KeySequenceCurve(Curve.Z.Curve, Time, Value.z, Mode);
        }

        void FinishSequenceVector(SSequenceVectorCurve& Curve, bool bAngles)
        {
            if (bAngles)
            {
                Curve.UnwindAngles();
            }
            Curve.X.Curve.ComputeAutoTangents();
            Curve.Y.Curve.ComputeAutoTangents();
            Curve.Z.Curve.ComputeAutoTangents();
        }

        FVector3 SequenceLookAtEuler(const FVector3& From, const FVector3& To)
        {
            return Math::Degrees(Math::YawFirstEulerAngles(Math::FindLookAtRotation(To, From)));
        }

        CWorld* RequireSequenceGameWorld(FString& OutError)
        {
            CWorld* World = FindGameWorld();
            if (World == nullptr)
            {
                OutError = "No game is playing. Start one with editor.play first, since sequences run in the game world.";
            }
            return World;
        }

        template<typename TFunc>
        void ForEachSequencePlayer(CWorld* World, const CSequence* Only, TFunc&& Visit)
        {
            TVector<ECS::FEntity> Players;
            auto View = World->View<SSequencePlayerComponent>();
            for (ECS::FEntity Entity : View)
            {
                const SSequencePlayerComponent& Player = View.Get<SSequencePlayerComponent>(Entity);
                if (Only == nullptr || Player.Sequence.Get() == Only)
                {
                    Players.Add(Entity);
                }
            }
            for (ECS::FEntity Entity : Players)
            {
                Visit(Entity);
            }
        }

        FString DescribeSequenceTrackValues(FSequenceTrack* Track, bool bSummary)
        {
            FJsonValue Values;
            if (!Agent::WriteStruct(Track->GetScriptStruct(), Track->GetMutableMemory(), Values).IsValid() || !Values.IsObject())
            {
                return FString();
            }

            if (bSummary)
            {
                // A curve reads as its key count and range, which is what matters when surveying a long edit.
                std::function<void(FJsonValue&)> Collapse = [&Collapse](FJsonValue& Node)
                {
                    if (!Node.IsObject())
                    {
                        return;
                    }
                    if (const FJsonValue& Keys = Node["Keys"]; Keys.IsArray())
                    {
                        FJsonValue Summary = FJsonValue::MakeObject({ { "KeyCount", Keys.Num() } });
                        if (!Keys.IsEmpty())
                        {
                            Summary.Set("From", Keys[0].GetValue("Time", 0.0f));
                            Summary.Set("To", Keys[Keys.Num() - 1].GetValue("Time", 0.0f));
                        }
                        Node = Move(Summary);
                        return;
                    }
                    for (FJsonMember& Entry : Node.Members())
                    {
                        Collapse(Entry.Value);
                    }
                };
                Collapse(Values);
            }
            return Values.ToString();
        }

        // With Ground set a key's heights are above the terrain, so a shot can be placed without knowing the island's elevation.
        void GroundSequencePoint(FVector3& Point, bool bGround)
        {
            if (bGround)
            {
                Point.y += GroundOrZero(GroundHeightAt(Point.x, Point.z));
            }
        }

        void FillMovieStatus(const MovieCapture::FStatus& Status, SMovieStatusResult& Out)
        {
            Out.bActive       = Status.bActive;
            Out.bFinished     = Status.bFinished;
            Out.FramesWritten = (int32)Status.FramesWritten;
            Out.FrameCount    = (int32)Status.FrameCount;
            Out.OutputPath    = Status.OutputPath;
            Out.PngDirectory  = Status.PngDirectory;
            Out.SourceWidth   = (int32)Status.SourceWidth;
            Out.SourceHeight  = (int32)Status.SourceHeight;
            Out.Error         = Status.Error;
            Out.bAudio        = Status.bAudio;
        }

        FString SequenceAddBinding(const SSequenceBindingParams& In, SSequenceIndexResult& Out)
        {
            CSequence* Sequence = nullptr;
            FString Error;
            if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error))
            {
                return Error;
            }
            if (In.Name.IsEmpty())
            {
                return "A binding needs a name.";
            }
            if (FindSequenceBinding(Sequence, FStringView(In.Name)) != Constants::kIndexNone)
            {
                return Lumina::Format("The sequence already has a binding named '{}'.", In.Name);
            }

            SSequenceBinding Binding;
            Binding.Name = FName(*In.Name);
            if (In.Kind == "Spawn")
            {
                Binding.Kind = ESequenceBindingKind::Spawn;
                CObject* Asset = nullptr;
                if (!Agent::ResolveAssetObject(FStringView(In.Prefab), Asset, Error) || Cast<CPrefab>(Asset) == nullptr)
                {
                    return Error.IsEmpty() ? FString("Prefab has to name a prefab asset.") : Error;
                }
                Binding.SpawnPrefab = Cast<CPrefab>(Asset);
            }
            else if (In.Kind == "Camera")
            {
                Binding.Kind = ESequenceBindingKind::Camera;
            }
            else if (!In.Kind.IsEmpty() && In.Kind != "Possess")
            {
                return "Kind has to be Possess, Spawn or Camera.";
            }

            Out.Index = Sequence->Bindings.Num();
            Sequence->Bindings.Add(Binding);
            MarkAssetDirty(Sequence);
            return {};
        }

        FString SequenceRemoveBinding(const SSequenceBindingParams& In, SSequenceIndexResult& Out)
        {
            CSequence* Sequence = nullptr;
            FString Error;
            int32 Removed = Constants::kIndexNone;
            if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error) || !ParseSequenceBinding(Sequence, In.Binding, Removed, Error))
            {
                return Error;
            }
            if (Removed == Constants::kIndexNone)
            {
                return "Name the binding to remove.";
            }

            const auto Renumber = [Removed](int32& Index)
            {
                if (Index > Removed)
                {
                    --Index;
                }
            };

            for (int32 Index = Sequence->Tracks.Num() - 1; Index >= 0; --Index)
            {
                FSequenceTrack* Track = &Sequence->Tracks[Index];
                if (!Track->IsValid() || (*Track)->BindingIndex == Removed)
                {
                    Sequence->Tracks.RemoveAt(Index);
                    continue;
                }
                Renumber((*Track)->BindingIndex);

                if (SSequenceTrack_CameraCut* Cuts = TrackCast<SSequenceTrack_CameraCut>(Track))
                {
                    for (int32 Cut = Cuts->Cuts.Num() - 1; Cut >= 0; --Cut)
                    {
                        if (Cuts->Cuts[Cut].BindingIndex == Removed)
                        {
                            Cuts->Cuts.RemoveAt(Cut);
                            continue;
                        }
                        Renumber(Cuts->Cuts[Cut].BindingIndex);
                    }
                }
                else if (SSequenceTrack_LookAt* LookAt = TrackCast<SSequenceTrack_LookAt>(Track))
                {
                    if (LookAt->TargetBindingIndex == Removed)
                    {
                        LookAt->TargetBindingIndex = Constants::kIndexNone;
                    }
                    Renumber(LookAt->TargetBindingIndex);
                }
            }

            Sequence->Bindings.RemoveAt(Removed);
            MarkAssetDirty(Sequence);
            Out.Index = Removed;
            return {};
        }

        FString SequenceAddTrack(const SSequenceTrackParams& In, SSequenceIndexResult& Out)
        {
            CSequence* Sequence = nullptr;
            FString Error;
            int32 Binding = Constants::kIndexNone;
            if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error) || !ParseSequenceBinding(Sequence, In.Binding, Binding, Error))
            {
                return Error;
            }

            const FSequenceTrackType* Type = FindSequenceTrackType(FStringView(In.Type));
            if (Type == nullptr)
            {
                return Lumina::Format("'{}' is not a track type. sequence.track_types lists them.", In.Type);
            }
            if (Type->bNeedsBinding && Binding == Constants::kIndexNone)
            {
                return Lumina::Format("A {} track drives a binding, so name one.", Type->Name);
            }

            FSequenceTrack* Track = NewSequenceTrack(Sequence, Type->Type(), Binding);
            Out.Index = Sequence->Tracks.Num() - 1;

            if (!In.Settings.IsEmpty())
            {
                FJsonValue Settings;
                if (!ParseSequenceJson(In.Settings, Settings, Error))
                {
                    Sequence->Tracks.Pop();
                    return Error;
                }
                if (!Settings.IsObject() && !Settings.IsNull())
                {
                    Sequence->Tracks.Pop();
                    return "Settings has to be a JSON object of property paths.";
                }
                for (const FJsonMember& Entry : Settings.Members())
                {
                    const Agent::FObjectEditResult Edit = Agent::SetObjectProperty(
                        Track->GetScriptStruct(), Track->GetMutableMemory(), Sequence, Entry.Key.View(), Entry.Value, "Set Track Property (agent)");
                    if (!Edit.IsValid())
                    {
                        Sequence->Tracks.Pop();
                        return Edit.Error;
                    }
                }
            }

            MarkAssetDirty(Sequence);
            return {};
        }

        FString SequenceRemoveTrack(const SSequenceTrackParams& In, SSequenceIndexResult& Out)
        {
            CSequence* Sequence = nullptr;
            FString Error;
            if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error))
            {
                return Error;
            }

            if (In.Track < 0)
            {
                Out.Index = Sequence->Tracks.Num();
                Sequence->Tracks.Reset();
                MarkAssetDirty(Sequence);
                return {};
            }

            if (!CheckSequenceTrack(Sequence, In.Track, Error))
            {
                return Error;
            }
            Sequence->Tracks.RemoveAt(In.Track);
            MarkAssetDirty(Sequence);
            Out.Index = In.Track;
            return {};
        }

        int32 AddSequenceCut(CSequence* Sequence, int32 Camera, float Start, float End, float BlendTime)
        {
            int32 TrackIndex = Constants::kIndexNone;
            SSequenceTrack_CameraCut* Track = FindOrAddSequenceTrack<SSequenceTrack_CameraCut>(Sequence, Constants::kIndexNone, TrackIndex);

            // A new shot takes over its range, trimming or dropping the cuts it lands on.
            TVector<SSequenceCameraCut> Kept;
            for (const SSequenceCameraCut& Cut : Track->Cuts)
            {
                if (Cut.EndTime <= Start || Cut.StartTime >= End)
                {
                    Kept.Add(Cut);
                    continue;
                }
                if (Cut.StartTime < Start)
                {
                    SSequenceCameraCut Before = Cut;
                    Before.EndTime = Start;
                    Kept.Add(Before);
                }
                if (Cut.EndTime > End)
                {
                    SSequenceCameraCut After = Cut;
                    After.StartTime = End;
                    After.BlendTime = 0.0f;
                    Kept.Add(After);
                }
            }

            SSequenceCameraCut Cut;
            Cut.BindingIndex = Camera;
            Cut.StartTime = Start;
            Cut.EndTime = End;
            Cut.BlendTime = Math::Max(BlendTime, 0.0f);
            Kept.Add(Cut);

            Algo::Sort(Kept, [](const SSequenceCameraCut& A, const SSequenceCameraCut& B) { return A.StartTime < B.StartTime; });
            Track->Cuts = Move(Kept);

            Sequence->Duration = Math::Max(Sequence->Duration, End);
            return TrackIndex;
        }

        void KeySequenceCameraProperty(CSequence* Sequence, int32 Camera, const char* Path, float Time, float Value, ECurveInterpMode Mode, TVector<int32>& OutTracks)
        {
            SSequenceTrack_Property* Found = nullptr;
            int32 FoundIndex = Constants::kIndexNone;
            for (int32 Index = 0; Index < Sequence->Tracks.Num(); ++Index)
            {
                SSequenceTrack_Property* Track = TrackCast<SSequenceTrack_Property>(&Sequence->Tracks[Index]);
                if (Track != nullptr && Track->BindingIndex == Camera && Track->ComponentType == FName("SCameraComponent") && Track->PropertyPath == Path)
                {
                    Found = Track;
                    FoundIndex = Index;
                    break;
                }
            }

            if (Found == nullptr)
            {
                FoundIndex = Sequence->Tracks.Num();
                Found = TrackCast<SSequenceTrack_Property>(NewSequenceTrack(Sequence, SSequenceTrack_Property::StaticStruct(), Camera));
                Found->ComponentType = FName("SCameraComponent");
                Found->PropertyPath = Path;
            }

            KeySequenceCurve(Found->Curve.Curve, Time, Value, Mode);
            Found->Curve.Curve.ComputeAutoTangents();
            OutTracks.AddUnique(FoundIndex);
        }

        void CollectSequenceState(CWorld* World, SSequenceStateResult& Out)
        {
            ForEachSequencePlayer(World, nullptr, [World, &Out](ECS::FEntity Entity)
            {
                const SSequencePlayerComponent& Player = World->GetComponent<SSequencePlayerComponent>(Entity);
                SSequencePlayerInfo Info;
                Info.Player = Agent::FEntityTokens::Mint(World->GetEntityRegistry(), Entity);
                Info.Time = Player.Time;
                Info.bPlaying = Player.bPlaying;
                Info.bPaused = Player.bPaused;
                if (const CSequence* Sequence = Player.Sequence.Get())
                {
                    Info.Sequence = FString(*Sequence->GetName().ToString());
                    Info.Duration = Sequence->Duration;
                    for (const FSequenceTrack& Track : Sequence->Tracks)
                    {
                        const SSequenceTrack_CameraCut* Cuts = TrackCast<SSequenceTrack_CameraCut>(Track);
                        const int32 Cut = Cuts != nullptr ? Cuts->FindCutAt(Player.Time) : Constants::kIndexNone;
                        if (Cut != Constants::kIndexNone)
                        {
                            Info.LiveCamera = SequenceBindingName(Sequence, Cuts->Cuts[Cut].BindingIndex);
                            break;
                        }
                    }
                }
                Out.Players.Add(Move(Info));
            });
        }

        FString SequencePlay(const SSequencePlaybackParams& In, SSequenceStateResult& Out)
        {
            CSequence* Sequence = nullptr;
            FString Error;
            if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error))
            {
                return Error;
            }
            CWorld* World = RequireSequenceGameWorld(Error);
            if (World == nullptr)
            {
                return Error;
            }

            ForEachSequencePlayer(World, Sequence, [World](ECS::FEntity Player) { World->GetSequences()->StopSequence(Player); });

            const ECS::FEntity Player = World->GetSequences()->PlaySequence(Sequence, In.bLoop, In.PlayRate);
            SSequencePlayerComponent& Component = World->GetComponent<SSequencePlayerComponent>(Player);
            if (In.StartTime > 0.0f)
            {
                Component.Seek(In.StartTime);
            }
            if (In.bPaused)
            {
                Component.Pause();
            }

            SSequencePlayerInfo& Info = Out.Players.EmplaceGetRef();
            Info.Player = Agent::FEntityTokens::Mint(World->GetEntityRegistry(), Player);
            Info.Sequence = FString(*Sequence->GetName().ToString());
            Info.Time = Component.Time;
            Info.Duration = Sequence->Duration;
            Info.bPlaying = true;
            Info.bPaused = In.bPaused;
            return {};
        }

        const char* SequencePlaybackActionName(ESequencePlaybackAction Action)
        {
            switch (Action)
            {
                case ESequencePlaybackAction::Pause:  return "Pause";
                case ESequencePlaybackAction::Resume: return "Resume";
                case ESequencePlaybackAction::Stop:   return "Stop";
                case ESequencePlaybackAction::Seek:   return "Seek";
                default:                              return "Restart";
            }
        }

        FString SequenceControlPlayback(const SSequencePlaybackParams& In, SSequenceStateResult& Out)
        {
            FString Error;
            CWorld* World = RequireSequenceGameWorld(Error);
            if (World == nullptr)
            {
                return Error;
            }

            CSequence* Only = nullptr;
            if (!In.Sequence.IsEmpty() && !ResolveEditableAsset(FStringView(In.Sequence), Only, Error))
            {
                return Error;
            }

            int32 Touched = 0;
            ForEachSequencePlayer(World, Only, [&](ECS::FEntity Entity)
            {
                ++Touched;
                if (In.Action == ESequencePlaybackAction::Stop)
                {
                    World->GetSequences()->StopSequence(Entity);
                    return;
                }

                SSequencePlayerComponent& Player = World->GetComponent<SSequencePlayerComponent>(Entity);
                switch (In.Action)
                {
                    case ESequencePlaybackAction::Pause:  Player.Pause(); break;
                    case ESequencePlaybackAction::Resume: Player.Resume(); break;
                    case ESequencePlaybackAction::Seek:   Player.Seek(In.Time); break;
                    default:
                        Player.Seek(0.0f);
                        Player.Play(true);
                        break;
                }
            });

            CollectSequenceState(World, Out);
            return Touched > 0
                ? FString()
                : FString("No sequence is playing. Start one with sequence.playback Play.");
        }

        FString SequencePlaybackState(SSequenceStateResult& Out)
        {
            FString Error;
            CWorld* World = RequireSequenceGameWorld(Error);
            if (World == nullptr)
            {
                return Error;
            }
            CollectSequenceState(World, Out);
            return {};
        }

        FString MovieRenderStart(const SMovieRenderParams& In, SMovieStatusResult& Out)
        {
            FString Error;
            CWorld* World = RequireSequenceGameWorld(Error);
            if (World == nullptr)
            {
                return Error;
            }

            CSequence* Sequence = nullptr;
            if (!In.Sequence.IsEmpty() && !ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error))
            {
                return Error;
            }

            MovieCapture::FSettings Settings;
            Settings.OutputPath = In.OutputPath;
            Settings.PngDirectory = In.PngDirectory;
            Settings.PngEvery = (uint32)Math::Max(In.PngEvery, 1);
            if (Settings.OutputPath.IsEmpty() && Settings.PngDirectory.IsEmpty())
            {
                const FString Stem = Sequence != nullptr ? FString(*Sequence->GetName().ToString()) : FString("Gameplay");
                Settings.OutputPath = Lumina::Format("{}/Saved/Movies/{}.mp4", Paths::GetEngineDirectory(), Stem);
            }
            Settings.Width = (uint32)Math::Max(In.Width, 16);
            Settings.Height = (uint32)Math::Max(In.Height, 16);
            Settings.FrameRate = (uint32)Math::Clamp(In.FrameRate, 1, 240);
            Settings.BitRate = (uint32)Math::Max(In.BitRate, 1000000);
            Settings.WarmupFrames = (uint32)Math::Max(In.WarmupFrames, 1);
            Settings.bRecordAudio = In.bAudio;
            Settings.WavPath = In.WavPath;

            const float Seconds = Sequence != nullptr ? Sequence->Duration : In.Seconds;
            Settings.FrameCount = Seconds > 0.0f ? (uint32)std::ceil(Seconds * (float)Settings.FrameRate) : 0u;

            if (Sequence != nullptr)
            {
                // Held on its first frame through the warmup, so streaming and exposure settle on the opening shot.
                ForEachSequencePlayer(World, nullptr, [World](ECS::FEntity Player) { World->GetSequences()->StopSequence(Player); });
                const ECS::FEntity Player = World->GetSequences()->PlaySequence(Sequence, false, 1.0f);
                World->GetComponent<SSequencePlayerComponent>(Player).Pause();

                Settings.OnRecordingStarted = [Sequence]()
                {
                    if (CWorld* Game = FindGameWorld())
                    {
                        ForEachSequencePlayer(Game, Sequence, [Game](ECS::FEntity Entity) { Game->GetComponent<SSequencePlayerComponent>(Entity).Resume(); });
                    }
                };
            }

            if (!MovieCapture::Start(Move(Settings), Error))
            {
                return Error;
            }

            FillMovieStatus(MovieCapture::GetStatus(), Out);
            return {};
        }

        FString MovieRenderStatus(SMovieStatusResult& Out)
        {
            FillMovieStatus(MovieCapture::GetStatus(), Out);
            if (!Out.Error.IsEmpty())
            {
                return Out.Error;
            }
            return {};
        }

        FString MovieRenderStop(SMovieStatusResult& Out)
        {
            MovieCapture::Stop();
            FillMovieStatus(MovieCapture::GetStatus(), Out);
            return {};
        }
    }
}

namespace Lumina
{
    FString CSequenceToolset::Create(const SCreateSequenceParams& In, SCreateSequenceResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        FFixedString Path;
        FString Error;
        if (!MakeNewAssetPath(In.Folder, In.Name, Path, Error))
        {
            return Error;
        }

        const TStrongObjectPtr<CSequence> Sequence(CFactory::CreateNewOf<CSequence>(FStringView(*Path, Path.Len())));
        if (!Sequence)
        {
            return Lumina::Format("Could not create a sequence at {}.", Path);
        }

        Sequence->Duration = Math::Max(In.Duration, 0.1f);
        Sequence->FrameRate = Math::Clamp(In.FrameRate, 1, 240);
        Sequence->LetterboxAspect = Math::Clamp(In.LetterboxAspect, 0.0f, 4.0f);

        if (!CPackage::SavePackage(Sequence->GetPackage(), Path))
        {
            CFactory::DiscardNew(Sequence.Get());
            return Lumina::Format("Could not save {}.", Path);
        }

        FAssetRegistry::Get().AssetCreated(Sequence.Get());
        Out.Path = FString(*Path);
        Out.Guid = FString(*Sequence->GetGUID().ToString());
        return {};
    }

    FString CSequenceToolset::Save(const SSequenceRefParams& In, SCreateSequenceResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error))
        {
            return Error;
        }

        CPackage* Package = Sequence->GetPackage();
        const FFixedString Path = Package != nullptr ? Package->GetPackagePath() : FFixedString();
        if (Package == nullptr || !CPackage::SavePackage(Package, FStringView(*Path, Path.Len())))
        {
            return "Could not save the sequence.";
        }

        Out.Path = FString(*Path);
        Out.Guid = FString(*Sequence->GetGUID().ToString());
        return {};
    }

    FString CSequenceToolset::SetSettings(const SSequenceSettingsParams& In, SDescribeSequenceResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error))
        {
            return Error;
        }

        if (In.Duration >= 0.0f)
        {
            Sequence->Duration = Math::Max(In.Duration, 0.1f);
        }
        if (In.FrameRate > 0)
        {
            Sequence->FrameRate = Math::Clamp(In.FrameRate, 1, 240);
        }
        if (In.LetterboxAspect >= 0.0f)
        {
            Sequence->LetterboxAspect = Math::Min(In.LetterboxAspect, 4.0f);
        }
        MarkAssetDirty(Sequence);

        Out.Name = FString(*Sequence->GetName().ToString());
        Out.Duration = Sequence->Duration;
        Out.FrameRate = Sequence->FrameRate;
        Out.LetterboxAspect = Sequence->LetterboxAspect;
        return {};
    }

    FString CSequenceToolset::Describe(const SDescribeSequenceParams& In, SDescribeSequenceResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error))
        {
            return Error;
        }

        Out.Name = FString(*Sequence->GetName().ToString());
        Out.Duration = Sequence->Duration;
        Out.FrameRate = Sequence->FrameRate;
        Out.LetterboxAspect = Sequence->LetterboxAspect;

        for (int32 Index = 0; Index < Sequence->Bindings.Num(); ++Index)
        {
            const SSequenceBinding& Binding = Sequence->Bindings[Index];
            SSequenceBindingInfo Info;
            Info.Index = Index;
            Info.Name = FString(*Binding.Name.ToString());
            Info.Kind = SequenceBindingKindName(Binding.Kind);
            if (Binding.SpawnPrefab.IsValid())
            {
                Info.Prefab = FString(*Binding.SpawnPrefab->GetGUID().ToString());
            }
            Out.Bindings.Add(Move(Info));
        }

        for (int32 Index = 0; Index < Sequence->Tracks.Num(); ++Index)
        {
            FSequenceTrack* Track = &Sequence->Tracks[Index];
            if (!Track->IsValid())
            {
                continue;
            }
            SSequenceTrackInfo Info;
            Info.Index = Index;
            Info.Type = SequenceTrackTypeName(Track);
            Info.Binding = SequenceBindingName(Sequence, (*Track)->BindingIndex);
            Info.bEnabled = (*Track)->bEnabled;
            Info.Values = DescribeSequenceTrackValues(Track, In.bSummary);
            Out.Tracks.Add(Move(Info));
        }

        return {};
    }

    FString CSequenceToolset::TrackTypes(const SSequenceTrackTypesParams& In, SSequenceTrackTypesResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        for (const FSequenceTrackType& Type : GSequenceTrackTypes)
        {
            SSequenceTrackTypeInfo Info;
            Info.Name = Type.Name;
            Info.Description = Type.Description;
            Info.bNeedsBinding = Type.bNeedsBinding;
            if (In.bIncludeSchema)
            {
                const Agent::FSchemaResult Schema = Agent::GenerateSchema(Type.Type());
                if (Schema.IsValid())
                {
                    Info.Schema = Schema.Schema.ToString();
                }
            }
            Out.Types.Add(Move(Info));
        }
        return {};
    }

    FString CSequenceToolset::Binding(const SSequenceBindingParams& In, SSequenceIndexResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        return In.Action == ESequenceBindingAction::Remove ? SequenceRemoveBinding(In, Out) : SequenceAddBinding(In, Out);
    }

    FString CSequenceToolset::Track(const SSequenceTrackParams& In, SSequenceIndexResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        return In.Action == ESequenceTrackAction::Remove ? SequenceRemoveTrack(In, Out) : SequenceAddTrack(In, Out);
    }

    FString CSequenceToolset::SetTrackProperty(const SSetSequenceTrackPropertyParams& In, SSequencePropertyResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error) || !CheckSequenceTrack(Sequence, In.Track, Error))
        {
            return Error;
        }

        FJsonValue Value;
        if (!ParseSequenceJson(In.Value, Value, Error))
        {
            return Error;
        }

        FSequenceTrack* Track = &Sequence->Tracks[In.Track];
        const Agent::FObjectEditResult Edit = Agent::SetObjectProperty(
            Track->GetScriptStruct(), Track->GetMutableMemory(), Sequence, FStringView(In.Path), Value, "Set Track Property (agent)");
        if (!Edit.IsValid())
        {
            return Edit.Error;
        }

        Out.Previous = Edit.Previous;
        Out.Current = Edit.Current;
        MarkAssetDirty(Sequence);
        return {};
    }

    FString CSequenceToolset::SetKeys(const SSetSequenceKeysParams& In, SSetSequenceKeysResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error) || !CheckSequenceTrack(Sequence, In.Track, Error))
        {
            return Error;
        }

        ECurveInterpMode DefaultMode;
        if (!ParseSequenceInterp(FStringView(In.Interp), DefaultMode))
        {
            return "Interp has to be Cubic, Linear or Constant.";
        }

        FSequenceTrack* Track = &Sequence->Tracks[In.Track];
        Agent::FResolvedProperty Resolved;
        if (!Agent::ResolvePropertyPath(Track->GetScriptStruct(), Track->GetMutableMemory(), FStringView(In.Channel), Resolved, Error))
        {
            return Error;
        }

        CStruct* ChannelType = Resolved.Property->IsA(EPropertyTypeFlags::Struct)
            ? static_cast<FStructProperty*>(Resolved.Property)->GetStruct() : nullptr;
        const bool bVector = ChannelType == SSequenceVectorCurve::StaticStruct();
        if (!bVector && ChannelType != SCurve::StaticStruct())
        {
            return Lumina::Format("{} is not a curve. Key a channel such as Location, Rotation, Curve, Amount, Weight or Intensity.", In.Channel);
        }

        FJsonValue Keys;
        if (!ParseSequenceJson(In.Keys, Keys, Error))
        {
            return Error;
        }
        if (!Keys.IsArray())
        {
            return "Keys has to be an array.";
        }

        SSequenceVectorCurve* Vector = bVector ? static_cast<SSequenceVectorCurve*>(Resolved.ValuePtr) : nullptr;
        SCurve* Scalar = bVector ? nullptr : static_cast<SCurve*>(Resolved.ValuePtr);

        if (In.bReplace)
        {
            if (Vector != nullptr)
            {
                Vector->X.Curve.Keys.Reset();
                Vector->Y.Curve.Keys.Reset();
                Vector->Z.Curve.Keys.Reset();
            }
            else
            {
                Scalar->Curve.Keys.Reset();
            }
        }

        for (const FJsonValue& Entry : Keys.AsArray())
        {
            if (!Entry.IsObject() || !Entry["Time"].IsNumber() || !Entry.Contains("Value"))
            {
                return "Every key needs a numeric Time and a Value.";
            }

            ECurveInterpMode Mode = DefaultMode;
            if (Entry["Interp"].IsString() && !ParseSequenceInterp(Entry["Interp"].AsString(), Mode))
            {
                return "A key's Interp has to be Cubic, Linear or Constant.";
            }

            const float Time = Entry["Time"].AsFloat();
            if (Vector != nullptr)
            {
                FVector3 Value;
                if (!ReadSequenceVector(Entry["Value"], Value))
                {
                    return "A vector channel's Value is [x,y,z].";
                }
                KeySequenceVector(*Vector, Time, Value, Mode);
            }
            else
            {
                if (!Entry["Value"].IsNumber())
                {
                    return "A single curve's Value is a number.";
                }
                KeySequenceCurve(Scalar->Curve, Time, Entry["Value"].AsFloat(), Mode);
            }
        }

        if (Vector != nullptr)
        {
            const bool bAngles = In.Channel.Find("Rotation") != Constants::kIndexNone;
            FinishSequenceVector(*Vector, bAngles);
            Out.KeyCount = Vector->X.Curve.NumKeys();
        }
        else
        {
            Scalar->bUseAsset = false;
            Scalar->Curve.ComputeAutoTangents();
            Out.KeyCount = Scalar->Curve.NumKeys();
        }

        MarkAssetDirty(Sequence);
        return {};
    }

    FString CSequenceToolset::AddCameraCut(const SAddSequenceCameraCutParams& In, SSequenceIndexResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        int32 Camera = Constants::kIndexNone;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error) || !ParseSequenceBinding(Sequence, In.Camera, Camera, Error))
        {
            return Error;
        }
        if (Camera == Constants::kIndexNone || In.End <= In.Start)
        {
            return "A cut needs a camera binding and an End after its Start.";
        }

        Out.Index = AddSequenceCut(Sequence, Camera, In.Start, In.End, In.BlendTime);
        MarkAssetDirty(Sequence);
        return {};
    }

    FString CSequenceToolset::AddEvent(const SAddSequenceEventParams& In, SSequenceIndexResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        int32 Binding = Constants::kIndexNone;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error) || !ParseSequenceBinding(Sequence, In.Binding, Binding, Error))
        {
            return Error;
        }
        if (In.Name.IsEmpty())
        {
            return "An event needs a name.";
        }

        int32 TrackIndex = Constants::kIndexNone;
        SSequenceTrack_Event* Track = FindOrAddSequenceTrack<SSequenceTrack_Event>(Sequence, Binding, TrackIndex);

        SSequenceEventKey Key;
        Key.Time = Math::Max(In.Time, 0.0f);
        Key.Name = FName(*In.Name);
        Key.Payload = In.Payload;
        auto Where = Algo::UpperBound(Track->Keys, Key.Time,
            [](float Time, const SSequenceEventKey& Other) { return Time < Other.Time; });
        Track->Keys.Insert(Key, static_cast<int32>(Where - Track->Keys.begin()));

        Out.Index = TrackIndex;
        MarkAssetDirty(Sequence);
        return {};
    }

    FString CSequenceToolset::AddAudio(const SAddSequenceAudioParams& In, SSequenceIndexResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        int32 Binding = Constants::kIndexNone;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error) || !ParseSequenceBinding(Sequence, In.Binding, Binding, Error))
        {
            return Error;
        }

        CObject* Asset = nullptr;
        if (!Agent::ResolveAssetObject(FStringView(In.Sound), Asset, Error))
        {
            return Error;
        }
        CSoundBase* Sound = Cast<CSoundBase>(Asset);
        if (Sound == nullptr)
        {
            return Lumina::Format("'{}' is not a sound.", In.Sound);
        }

        int32 TrackIndex = Constants::kIndexNone;
        SSequenceTrack_Audio* Track = FindOrAddSequenceTrack<SSequenceTrack_Audio>(Sequence, Binding, TrackIndex);
        SSequenceAudioClip Clip;
        Clip.StartTime = Math::Max(In.Start, 0.0f);
        Clip.Sound = Sound;
        Clip.Volume = Math::Max(In.Volume, 0.0f);
        Clip.Pitch = Math::Max(In.Pitch, 0.01f);
        // A clip bound to nothing is score, so it follows the music volume rather than the effects.
        Clip.Bus = Binding == Constants::kIndexNone ? EAudioBus::Music : EAudioBus::SFX;
        Track->Clips.Add(Clip);

        Out.Index = TrackIndex;
        MarkAssetDirty(Sequence);
        return {};
    }

    FString CSequenceToolset::Shot(const SSequenceShotParams& In, SSequenceShotResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        CSequence* Sequence = nullptr;
        FString Error;
        if (!ResolveEditableAsset(FStringView(In.Sequence), Sequence, Error))
        {
            return Error;
        }
        if (In.End <= In.Start)
        {
            return "A shot needs an End after its Start.";
        }

        ECurveInterpMode Mode;
        if (!ParseSequenceInterp(FStringView(In.Interp), Mode))
        {
            return "Interp has to be Cubic, Linear or Constant.";
        }

        FJsonValue Keys;
        if (!ParseSequenceJson(In.Keys.IsEmpty() ? FString("[]") : In.Keys, Keys, Error))
        {
            return Error;
        }
        if (!Keys.IsArray() || Keys.IsEmpty())
        {
            return "A shot needs at least one key with a Location.";
        }

        int32 LookAtBinding = Constants::kIndexNone;
        if (!ParseSequenceBinding(Sequence, In.LookAt, LookAtBinding, Error))
        {
            return Error;
        }

        FVector3 LookAtPoint(0.0f);
        bool bHasLookAtPoint = false;
        if (!In.LookAtPoint.IsEmpty())
        {
            FJsonValue Point;
            if (!ParseSequenceJson(In.LookAtPoint, Point, Error) || !ReadSequenceVector(Point, LookAtPoint))
            {
                return "LookAtPoint is [x,y,z].";
            }
            GroundSequencePoint(LookAtPoint, In.bGround);
            bHasLookAtPoint = true;
        }

        FVector3 LookAtOffset(0.0f);
        if (!In.LookAtOffset.IsEmpty())
        {
            FJsonValue Offset;
            if (!ParseSequenceJson(In.LookAtOffset, Offset, Error) || !ReadSequenceVector(Offset, LookAtOffset))
            {
                return "LookAtOffset is [x,y,z].";
            }
        }

        FString CameraName = In.Camera;
        if (CameraName.IsEmpty())
        {
            int32 Cameras = 0;
            for (const SSequenceBinding& Binding : Sequence->Bindings)
            {
                Cameras += Binding.Kind == ESequenceBindingKind::Camera ? 1 : 0;
            }
            do
            {
                CameraName = Lumina::Format("ShotCam{}", ++Cameras);
            }
            while (FindSequenceBinding(Sequence, FStringView(CameraName)) != Constants::kIndexNone);
        }

        int32 Camera = FindSequenceBinding(Sequence, FStringView(CameraName));
        if (Camera == Constants::kIndexNone)
        {
            SSequenceBinding Binding;
            Binding.Name = FName(*CameraName);
            Binding.Kind = ESequenceBindingKind::Camera;
            Camera = Sequence->Bindings.Num();
            Sequence->Bindings.Add(Binding);
        }

        int32 TransformIndex = Constants::kIndexNone;
        SSequenceTrack_Transform* Transform = FindOrAddSequenceTrack<SSequenceTrack_Transform>(Sequence, Camera, TransformIndex);
        Out.Tracks.Add(TransformIndex);

        const bool bFollows = LookAtBinding != Constants::kIndexNone || bHasLookAtPoint;
        for (const FJsonValue& Entry : Keys.AsArray())
        {
            FVector3 Location;
            if (!Entry.IsObject() || !ReadSequenceVector(Entry["Location"], Location))
            {
                return "Every shot key needs a Location as [x,y,z].";
            }

            const FJsonValue* GroundValue = Entry.Find("Ground");
            const FJsonValue* TimeValue = Entry.Find("Time");
            if (GroundValue != nullptr && !GroundValue->IsBool())
            {
                return "A shot key's Ground has to be true or false.";
            }
            if (TimeValue != nullptr && !TimeValue->IsNumber())
            {
                return "A shot key's Time has to be a number.";
            }

            const bool bGround = GroundValue != nullptr ? GroundValue->AsBool() : In.bGround;
            GroundSequencePoint(Location, bGround);
            const float Time = In.Start + Math::Clamp(TimeValue != nullptr ? TimeValue->AsFloat() : 0.0f, 0.0f, In.End - In.Start);
            KeySequenceVector(Transform->Location, Time, Location, Mode);

            FVector3 Rotation;
            FVector3 Target;
            if (Entry.Contains("Rotation") && ReadSequenceVector(Entry["Rotation"], Rotation))
            {
                KeySequenceVector(Transform->Rotation, Time, Rotation, Mode);
            }
            else if (Entry.Contains("Target") && ReadSequenceVector(Entry["Target"], Target))
            {
                GroundSequencePoint(Target, bGround);
                KeySequenceVector(Transform->Rotation, Time, SequenceLookAtEuler(Location, Target), Mode);
            }
            else if (bHasLookAtPoint)
            {
                // Keyed too, so the rotation is right even before the look-at track takes over.
                KeySequenceVector(Transform->Rotation, Time, SequenceLookAtEuler(Location, LookAtPoint), Mode);
            }

            if (Entry["FOV"].IsNumber())
            {
                KeySequenceCameraProperty(Sequence, Camera, "FOV", Time, Entry["FOV"].AsFloat(), Mode, Out.Tracks);
            }
            if (Entry["Focus"].IsNumber())
            {
                KeySequenceCameraProperty(Sequence, Camera, "PostProcess.DepthOfFieldFocusDistance", Time, Entry["Focus"].AsFloat(), Mode, Out.Tracks);
            }
            if (Entry["FStop"].IsNumber())
            {
                KeySequenceCameraProperty(Sequence, Camera, "PostProcess.DepthOfFieldFStop", Time, Entry["FStop"].AsFloat(), Mode, Out.Tracks);
            }
        }

        FinishSequenceVector(Transform->Location, false);
        if (Transform->Rotation.bEnabled)
        {
            FinishSequenceVector(Transform->Rotation, true);
        }

        if (In.FOV > 0.0f)
        {
            KeySequenceCameraProperty(Sequence, Camera, "FOV", In.Start, In.FOV, ECurveInterpMode::Constant, Out.Tracks);
        }
        if (In.FStop > 0.0f)
        {
            KeySequenceCameraProperty(Sequence, Camera, "PostProcess.DepthOfFieldFStop", In.Start, In.FStop, ECurveInterpMode::Constant, Out.Tracks);
        }

        if (bFollows)
        {
            int32 LookAtIndex = Constants::kIndexNone;
            SSequenceTrack_LookAt* LookAt = FindOrAddSequenceTrack<SSequenceTrack_LookAt>(Sequence, Camera, LookAtIndex);
            LookAt->TargetBindingIndex = LookAtBinding;
            LookAt->TargetOffset = LookAtBinding != Constants::kIndexNone ? LookAtOffset : LookAtPoint + LookAtOffset;
            LookAt->bAutoFocus = In.bAutoFocus && In.FStop > 0.0f;
            Out.Tracks.Add(LookAtIndex);
        }

        if (In.Handheld > 0.0f)
        {
            // The shake runs over whatever view is live, so its strength is keyed to this shot's range alone.
            int32 ShakeIndex = Constants::kIndexNone;
            SSequenceTrack_CameraShake* Shake = FindOrAddSequenceTrack<SSequenceTrack_CameraShake>(Sequence, Constants::kIndexNone, ShakeIndex);
            KeySequenceCurve(Shake->Intensity.Curve, In.Start - 0.001f, 0.0f, ECurveInterpMode::Constant);
            KeySequenceCurve(Shake->Intensity.Curve, In.Start, In.Handheld, ECurveInterpMode::Constant);
            KeySequenceCurve(Shake->Intensity.Curve, In.End, 0.0f, ECurveInterpMode::Constant);
            Out.Tracks.AddUnique(ShakeIndex);
        }

        if (In.bCut)
        {
            const int32 CutIndex = AddSequenceCut(Sequence, Camera, In.Start, In.End, In.BlendTime);
            Out.Tracks.Add(CutIndex);
        }
        Sequence->Duration = Math::Max(Sequence->Duration, In.End);

        Out.Camera = CameraName;
        Out.CameraBinding = Camera;
        MarkAssetDirty(Sequence);
        return {};
    }

    FString CSequenceToolset::Playback(const SSequencePlaybackParams& In, SSequenceStateResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        switch (In.Action)
        {
            case ESequencePlaybackAction::Play:  return SequencePlay(In, Out);
            case ESequencePlaybackAction::State: return SequencePlaybackState(Out);
            default:                             return SequenceControlPlayback(In, Out);
        }
    }


    FString CMovieToolset::Render(const SMovieRenderParams& In, SMovieStatusResult& Out)
    {
        using namespace MCP;
        using namespace MCP::MCPSequenceToolsInternal;
        switch (In.Action)
        {
            case EMovieRenderAction::Status: return MovieRenderStatus(Out);
            case EMovieRenderAction::Stop:   return MovieRenderStop(Out);
            default:                         return MovieRenderStart(In, Out);
        }
    }
}
