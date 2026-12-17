#include <gtest/gtest.h>

#include "Assets/AssetTypes/Sequence/Sequence.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "UI/Tools/SequencerEditMode.h"
#include "UI/Tools/Transactions/ObjectSnapshotCommand.h"

using namespace Lumina;

// Tracks live inside the sequence, so an undo step of it must bring back both the track list and the keys on each track.
TEST(SequencerUndo, UndoRestoresTheTrackListAndTheKeysOnEachTrack)
{
    CSequence::StaticClass()->GetDefaultObject();

    CPackage* Package = CPackage::CreatePackage("/SequencerUndo/Sequence");
    CSequence* Sequence = NewObjectUnowned<CSequence>(Package, "Sequence");
    Sequence->Tracks.AddDefaultedGetRef().InitializeAs<SSequenceTrack_Event>().Keys.EmplaceGetRef().Time = 1.0f;

    FObjectSnapshotCommand Command(Sequence, FName("Edit"), &FSequencerEditMode::SerializeForUndo);
    TrackCast<SSequenceTrack_Event>(Sequence->Tracks[0])->Keys[0].Time = 2.0f;
    Sequence->Tracks.AddDefaultedGetRef().InitializeAs<SSequenceTrack_Event>();
    Command.Finalize();
    ASSERT_FALSE(Command.IsNoOp());

    Command.Undo();
    ASSERT_EQ(Sequence->Tracks.Num(), 1);
    const SSequenceTrack_Event* Events = TrackCast<SSequenceTrack_Event>(Sequence->Tracks[0]);
    ASSERT_NE(Events, nullptr);
    ASSERT_EQ(Events->Keys.Num(), 1);
    EXPECT_FLOAT_EQ(Events->Keys[0].Time, 1.0f);

    Command.Redo();
    ASSERT_EQ(Sequence->Tracks.Num(), 2);
    EXPECT_FLOAT_EQ(TrackCast<SSequenceTrack_Event>(Sequence->Tracks[0])->Keys[0].Time, 2.0f);
    EXPECT_NE(TrackCast<SSequenceTrack_Event>(Sequence->Tracks[1]), nullptr);
}
