#include <gtest/gtest.h>

#include "Core/Json/Json.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Platform/Process/PlatformProcess.h"
#include "Service/EditorService.h"

using namespace Lumina;

namespace
{
    // Removed on both ends, so a failed earlier run cannot leave a record that changes this one.
    struct FProjectFolder
    {
        FString Root = FString(*Paths::Combine(Filesystem::GetTempDirectory(), "LuminaEditorServiceTests"));

        FProjectFolder()
        {
            Filesystem::RemoveTree(Root.View());
            Filesystem::MakeDirectoryTree(FString(*Paths::Combine(Root.View(), "Intermediates")).View());
        }

        ~FProjectFolder() { Filesystem::RemoveTree(Root.View()); }
    };

    bool ReadRecord(const FProjectFolder& Folder, FJsonValue& OutRecord)
    {
        FString Text;
        return Filesystem::ReadFile(Text, FEditorService::GetRecordPath(Folder.Root.View()).View()) && FJsonValue::Parse(Text.View(), OutRecord);
    }

    void WriteRecord(const FProjectFolder& Folder, uint32 ProcessId)
    {
        const FString Text = FJsonValue::MakeObject({ { "ProcessId", ProcessId }, { "Port", 1u } }).ToString(0);
        ASSERT_TRUE(Filesystem::WriteFile(FEditorService::GetRecordPath(Folder.Root.View()).View(),
            TSpan64<const uint8>(reinterpret_cast<const uint8*>(*Text), Text.Len())));
    }
}

TEST(EditorService, NothingIsPublishedUntilAnEndpointOpens)
{
    FProjectFolder Folder;
    FEditorService Service;
    Service.SetProjectDirectory(Folder.Root.View());

    EXPECT_FALSE(Filesystem::Exists(FEditorService::GetRecordPath(Folder.Root.View()).View()));
}

TEST(EditorService, PublishesWhereToReachThisProcess)
{
    FProjectFolder Folder;
    FEditorService Service;
    Service.SetProjectDirectory(Folder.Root.View());
    Service.Publish(4321, "/mcp");

    FJsonValue Record;
    ASSERT_TRUE(ReadRecord(Folder, Record));
    EXPECT_EQ(Record["ProcessId"].AsUInt32(), Platform::GetThisProcessId());
    EXPECT_EQ(Record["Port"].AsUInt32(), 4321u);
    EXPECT_EQ(Record["Endpoint"].AsString(), FStringView("/mcp"));

    Service.Retract();
    EXPECT_FALSE(Filesystem::Exists(FEditorService::GetRecordPath(Folder.Root.View()).View()));
}

TEST(EditorService, LeavesAnotherProcessesRecordAlone)
{
    FProjectFolder Folder;
    FEditorService Service;
    Service.SetProjectDirectory(Folder.Root.View());
    WriteRecord(Folder, Platform::GetThisProcessId() + 1);

    Service.Retract();

    FJsonValue Record;
    ASSERT_TRUE(ReadRecord(Folder, Record));
    EXPECT_EQ(Record["ProcessId"].AsUInt32(), Platform::GetThisProcessId() + 1);
}

TEST(EditorService, OnlyAHeadlessHolderIsAskedToQuit)
{
    FProjectFolder Folder;
    WriteRecord(Folder, 4242);

    // The record names no headless editor, so nothing is contacted and the windowed holder keeps the project.
    EXPECT_FALSE(FEditorService::AskHeadlessHolderToQuit(Folder.Root.View(), 4242));
}
