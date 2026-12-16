#pragma once
#include "Core/Object/Object.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/Archiver.h"
#include "PackageNameTable.h"
#include "Containers/Function.h"

namespace Lumina
{

    class CPackage;

    class FSaveContext
    {
    public:

        FSaveContext() = delete;
        FSaveContext(CPackage* InPackage)
            :CurrentPackage(InPackage)
        {}

        friend class FSaveReferenceBuilderArchive;

        /** Returns true if Export was newly inserted (caller should recurse into Serialize). */
        bool AddExport(CObject* Export);


        THashSet<CObject*> SeenExports;

        TVector<CObject*> Exports;

        CPackage* CurrentPackage;

        // Set by a cook, which leaves out what the shipped game has no use for, such as an editor graph.
        TFunction<bool(const CObject*)> ExcludeExport;
    };

    /** This archiver will traverse an object hierarchy and find any references and build a save context. */
    class FSaveReferenceBuilderArchive : public FArchive
    {
    public:
        
        using FArchive::operator<<;

        FSaveReferenceBuilderArchive() = delete;
        FSaveReferenceBuilderArchive(FSaveContext* InSaveContext)
            : SaveContext(InSaveContext)
        {
            this->SetFlag(EArchiverFlags::Writing);
        }

        virtual FArchive& operator<<(CObject*& Value) override;
        virtual FArchive& operator<<(FObjectHandle& Value) override;

    private:

        FSaveContext* SaveContext;
    };
    
    struct FObjectImport;
    struct FObjectPackageIndex;

    class RUNTIME_API FPackageSaver : public FMemoryWriter
    {
    public:

        using FArchive::operator<<;

        explicit FPackageSaver(TVector<uint8>& InBytes, CPackage* InPackage)
            : FMemoryWriter(InBytes, false)
            , Package(InPackage)
        {}

        virtual FArchive& operator<<(CObject*& Value) override;
        virtual FArchive& operator<<(FObjectHandle& Value) override;

        // every name in the stream is a slot in the package's table rather than inline text
        virtual FArchive& operator<<(FName& Value) override;

        // the table itself, written after everything that refers to it and located from the header
        const FPackageNameMap& GetNameMap() const { return NameMap; }
        void SerializeNameTable() { NameMap.Serialize(*this); }

        /** Folds the soft target's GUID into the ImportTable as a Soft edge;
         *  a GUID already present as a hard import keeps the hard slot. */
        virtual void RegisterSoftAssetReference(const FGuid& AssetGUID) override;

        virtual FStringView SetSoftReferenceBundles(FStringView Bundles) override;

        virtual bool SetEditorOnlyReferences(bool bInEditorOnly) override;

        /** Build the ImportTable: hard imports first (discovery order),
         *  then soft imports not already present as hard. */
        // An import only editor state reaches is typed EditorOnly, so a game build and a cook leave it out.
        void PopulateImportTable(TVector<FObjectImport>& Out) const;

        uint32 GetImportCount() const { return CurrentImportIndex; }

        // A same-package object outside this set was excluded from the save, so a reference to it writes null.
        void SetSavedExports(const THashSet<CObject*>* InSavedExports) { SavedExports = InSavedExports; }

        bool SupportsBulkData() const override { return true; }

        /** Appends to BulkBytes and hands back the offset within it. The region is written to disk after the
         *  compressed container, so nothing here participates in the export stream's offsets. */
        bool WriteBulkData(FBulkDataRef& OutRef, const void* Data, int64 Size) override;

        void FlagUnresolvedBulkData() override;

        /** Raw bulk region accumulated during export serialization; appended verbatim to the file.
         *  Deliberately NOT compressed: it holds already-compressed payloads (BC-block texture mips), so
         *  deflate would buy nothing and would force an inflate on every streamed read. */
        const TVector<uint8>& GetBulkBytes() const { return BulkBytes; }

    private:

        CPackage*                   Package;
        FPackageNameMap             NameMap;
        THashMap<CObject*, uint32>  ObjectToIndexMap;
        THashSet<FGuid>             SoftReferencedGUIDs;
        THashMap<FGuid, TVector<FName>> SoftReferenceBundles;
        FStringView                 CurrentBundles;
        TVector<uint8>              BulkBytes;
        uint32                      CurrentImportIndex = 0;
        const THashSet<CObject*>*   SavedExports = nullptr;

        // Imports and soft targets some runtime state references, as opposed to only editor state.
        THashSet<uint32>            RuntimeImports;
        THashSet<FGuid>             RuntimeSoftGUIDs;
        bool                        bEditorOnly = false;

        FObjectPackageIndex IndexOf(CObject* Object);
    };
}
