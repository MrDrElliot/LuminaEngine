#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Memory/SmartPtr.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
    class CWorld;
    class FUIManager;
    class FUIStructModel;
    struct FUIDocument;
    struct FUIScreen;

    // A page loaded for an entity, together with the components of it that the page reads and runs commands on.
    struct FUILoadedPage
    {
        // Zero without a page, or when it could not be read.
        uint64                              Document = 0;
        FString                             Path;
        TVector<TSharedPtr<FUIStructModel>> Models;
        // Has it loaded again although it is still made of the same things.
        bool                                bStale = true;

        void FilesChanged(const TVector<FString>& Paths);
        // Lets go of the components, for a page that is closed or goes with its screen.
        void Forget();
    };

    // The pages that a world's entities show in front of it.
    class FUIPages
    {
    public:

        // Shows what the SUIPageComponents of the world ask for right now.
        void Follow(FUIManager& Manager, CWorld& World);
        RUNTIME_API void FilesChanged(const TVector<FString>& Paths);
        // For a world that ends together with its screen.
        void Forget();
        NODISCARD uint64 FindDocument(ECS::FEntity Entity) const;

    private:

        struct FOpenPage
        {
            ECS::FEntity  Entity = ECS::NullEntity;
            FUILoadedPage Page;
            bool          bShown = false;
            // Keeps the cursor free, or zero.
            uint64        CursorLease = 0;
        };

        struct FWanted
        {
            ECS::FEntity Entity = ECS::NullEntity;
            FString      Path;
            bool         bShown = false;
            bool         bInteractive = false;
        };

        void Show(CWorld& World, FUIScreen& Screen, FOpenPage& Open, const FWanted& Entry, bool bLoaded);

        TVector<FOpenPage> Pages;
        TVector<FWanted>   Wanted;
    };
}
