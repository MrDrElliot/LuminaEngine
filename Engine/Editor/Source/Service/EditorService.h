#pragma once

#include "Containers/String.h"
#include "Containers/StringView.h"
#include "Core/Threading/Atomic.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    // The running editor as a service other processes find and drive, through the endpoint a plugin such as MCP opens.
    class EDITOR_API FEditorService
    {
    public:
        // Beside the project's editor lock, so a command line finds the editor that holds the project.
        NODISCARD static FString GetRecordPath(FStringView ProjectDirectory);

        // Reads -idleexit, the seconds a headless editor waits with no request before it quits.
        void Initialize();

        // Moves the record to the project the editor now holds.
        void SetProjectDirectory(FStringView ProjectDirectory);

        void Publish(uint16 Port, FStringView Endpoint);

        // Removes the record only while it still names this process.
        void Retract();

        // Safe from any thread, since requests arrive on the endpoint's own.
        void MarkActivity();

        void Tick(double Now);

        // Asks a headless editor that holds the project to quit. False when the holder is something else or it refused.
        NODISCARD static bool AskHeadlessHolderToQuit(FStringView ProjectDirectory, uint32 OwnerId);

    private:
        void WriteRecord() const;

        FString         ProjectDirectory;
        FString         Endpoint;
        uint16          Port = 0;
        double          IdleExitSeconds = 0.0;
        bool            bIdleExitRequested = false;
        TAtomic<double> LastActivitySeconds { 0.0 };
    };
}
