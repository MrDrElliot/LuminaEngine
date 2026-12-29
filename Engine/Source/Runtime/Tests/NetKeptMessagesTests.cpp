#include <gtest/gtest.h>

#include "Networking/NetKeptMessages.h"
#include "World/Entity/Systems/NetLookSystem.h"

using namespace Lumina;

namespace
{
    SNetLookMessage Looking(uint32 Buttons)
    {
        SNetLookMessage Message;
        Message.Buttons = Buttons;
        return Message;
    }

    TVector<SNetLookMessage> Told(const FNetKeptMessages& Kept)
    {
        TVector<SNetLookMessage> Out;
        Kept.ForEach([&Out](ECS::FComponentTypeID TypeID, const void* Message)
        {
            EXPECT_EQ(TypeID, ECS::GetComponentTypeID<SNetLookMessage>());
            Out.Add(*static_cast<const SNetLookMessage*>(Message));
        });
        return Out;
    }
}

TEST(NetKeptMessages, TellsTheNewestOfEachKeyAndSaysItWasKept)
{
    const ECS::FComponentTypeID Type = ECS::GetComponentTypeID<SNetLookMessage>();
    FNetKeptMessages Kept;
    for (const auto& [Key, Buttons] : { TPair<uint64, uint32>{ 7, 1 }, TPair<uint64, uint32>{ 8, 2 }, TPair<uint64, uint32>{ 7, 3 } })
    {
        const SNetLookMessage Message = Looking(Buttons);
        Kept.Keep(Type, Key, &Message);
        EXPECT_FALSE(Message.bKept) << "the one sent now is not marked";
    }

    const TVector<SNetLookMessage> Out = Told(Kept);
    ASSERT_EQ(Out.Num(), 2);
    EXPECT_EQ(Out[0].Buttons + Out[1].Buttons, 5u) << "key 7 holds its second message";
    EXPECT_TRUE(Out[0].bKept && Out[1].bKept);
}

TEST(NetKeptMessages, ForgetsOnlyTheKeyItIsTold)
{
    const ECS::FComponentTypeID Type = ECS::GetComponentTypeID<SNetLookMessage>();
    FNetKeptMessages Kept;
    const SNetLookMessage One = Looking(1);
    const SNetLookMessage Two = Looking(2);
    Kept.Keep(Type, 1, &One);
    Kept.Keep(Type, 2, &Two);
    EXPECT_TRUE(Kept.Forget(Type, 1));
    EXPECT_FALSE(Kept.Forget(Type, 1));
    const TVector<SNetLookMessage> Out = Told(Kept);
    ASSERT_EQ(Out.Num(), 1);
    EXPECT_EQ(Out[0].Buttons, 2u);
    Kept.ForgetAll(Type);
    EXPECT_TRUE(Told(Kept).IsEmpty());
}
