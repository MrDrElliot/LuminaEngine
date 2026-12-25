#pragma once

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "MCPToolTypes.h"
#include "Assets/AssetTypes/Textures/Texture.h"

#include "MCPAssetTools.generated.h"

namespace Lumina
{
    REFLECT()
    struct MCPEDITOR_API SAssetRefParams
    {
        GENERATED_BODY()

        // GUID or content path of the asset, from assets.search.
        PROPERTY()
        FString Asset;
    };

    REFLECT()
    struct MCPEDITOR_API SAssetPathParams
    {
        GENERATED_BODY()

        // Content path, such as /Game/Content/Environment/Trees.
        PROPERTY()
        FString Path;
    };

    REFLECT()
    struct MCPEDITOR_API SPathOpResult
    {
        GENERATED_BODY()

        // Where it ended up; use this path in later calls.
        PROPERTY()
        FString Path;

        // Asset identities relocated, above one only when a folder moved with assets inside it.
        PROPERTY()
        int32 Relocated = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SSearchAssetsParams
    {
        GENERATED_BODY()

        // Substring of the name or path. Empty matches every asset.
        PROPERTY()
        FString Contains;

        // Substring of the class, such as StaticMesh. Empty matches every class.
        PROPERTY()
        FString AssetClass;

        PROPERTY()
        int32 Limit = 50;

        PROPERTY()
        int32 Offset = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SSearchAssetsResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SAssetInfo> Results;

        // How many matched before Limit was applied.
        PROPERTY()
        int32 Matched = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SFolderInfo
    {
        GENERATED_BODY()

        PROPERTY()
        FString Path;

        // Assets directly in this folder, not counting subfolders.
        PROPERTY()
        int32 AssetCount = 0;
    };

    REFLECT()
    struct MCPEDITOR_API SListFoldersParams
    {
        GENERATED_BODY()

        // Folder to list beneath. Empty means /Game/Content.
        PROPERTY()
        FString Under;

        // Levels below Under; 1 lists only its immediate children.
        PROPERTY()
        int32 Depth = 2;
    };

    REFLECT()
    struct MCPEDITOR_API SListFoldersResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SFolderInfo> Folders;
    };

    REFLECT()
    struct MCPEDITOR_API SMoveAssetParams
    {
        GENERATED_BODY()

        // Asset or folder to move or rename.
        PROPERTY()
        FString Path;

        // Existing folder to move it into. Empty keeps its folder.
        PROPERTY()
        FString DestinationFolder;

        // New name with no path or extension. Empty keeps its name.
        PROPERTY()
        FString NewName;
    };

    REFLECT()
    struct MCPEDITOR_API SSaveAssetResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Path;
    };

    REFLECT()
    struct MCPEDITOR_API SImportAssetsParams
    {
        GENERATED_BODY()

        // OS path of a source file, or a directory whose importable files are all imported.
        PROPERTY()
        FString Source;

        // Content folder to import into, such as /Game/Content/UI. Created if missing.
        PROPERTY()
        FString DestinationFolder;

        // A directory Source also imports subdirectories, mirrored under DestinationFolder.
        PROPERTY()
        bool Recursive = true;

        // JSON object of importer settings, such as bImportAsPrefab or a texture Group, laid over the rules and the preset. A directory import gives each importer only the keys it has.
        PROPERTY()
        FString Settings;

        // GUID or content path of an import preset, laid over the project's import rules before Settings. A directory import uses it only for files its importer reads.
        PROPERTY()
        FString Preset;

        // Reimport existing assets in place instead of skipping the file.
        PROPERTY()
        bool ReplaceExisting = false;
    };

    REFLECT()
    struct MCPEDITOR_API SReimportAssetParams
    {
        GENERATED_BODY()

        // GUID or content path of the asset, from assets.search.
        PROPERTY()
        FString Asset;

        // OS path of a different source file, or empty for the one the asset was imported from.
        PROPERTY()
        FString Source;

        // JSON object of importer properties merged over the settings the asset was last imported with.
        PROPERTY()
        FString Settings;
    };

    REFLECT()
    struct MCPEDITOR_API SImportSettingsParams
    {
        GENERATED_BODY()

        // OS path of a source file, whose extension picks the importer.
        PROPERTY()
        FString Source;

        // Importer class such as CTextureImporter, or a file extension such as gltf, used when Source is empty.
        PROPERTY()
        FString Importer;

        // Content folder the file would import into, which decides the matching rules.
        PROPERTY()
        FString DestinationFolder;

        // GUID or content path of an import preset laid over the rules.
        PROPERTY()
        FString Preset;

        // JSON object of importer settings laid over the preset.
        PROPERTY()
        FString Settings;
    };

    REFLECT()
    struct MCPEDITOR_API SImportSettingsResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Importer;

        // Every setting the import would use, as a JSON object.
        PROPERTY()
        FString Settings;

        // Only the settings that differ from the importer's defaults, the form presets and Settings take.
        PROPERTY()
        FString Changed;

        // Names of the project rules that matched.
        PROPERTY()
        TVector<FString> Rules;

        // Content paths of the presets made for this importer.
        PROPERTY()
        TVector<FString> Presets;

        // Struct types an entry of the Processors setting can name, each with its default data.
        PROPERTY()
        TVector<FString> Processors;
    };

    REFLECT()
    struct MCPEDITOR_API SSaveImportPresetParams
    {
        GENERATED_BODY()

        // Content path of the preset, such as /Game/Content/Import/P_Creatures. A preset already there is updated in place.
        PROPERTY()
        FString Path;

        // Importer class such as CGLTFImporter, or a file extension such as gltf.
        PROPERTY()
        FString Importer;

        // JSON object of importer settings laid over the importer's defaults.
        PROPERTY()
        FString Settings;
    };

    REFLECT()
    struct MCPEDITOR_API SImportRuleEntry
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        PROPERTY()
        bool bEnabled = true;

        // Wildcards over the source file name, such as *_N.png. Empty matches every file.
        PROPERTY()
        FString SourcePattern;

        // Wildcards over the destination asset path, such as /Game/Content/Creatures/*. Empty matches everywhere.
        PROPERTY()
        FString DestinationPattern;

        // GUID or content path of the import preset the rule lays on.
        PROPERTY()
        FString Preset;
    };

    REFLECT()
    struct MCPEDITOR_API SImportRulesResult
    {
        GENERATED_BODY()

        // In the order they apply, each laying its preset over what the earlier ones left.
        PROPERTY()
        TVector<SImportRuleEntry> Rules;
    };

    REFLECT()
    struct MCPEDITOR_API SSetImportRulesParams
    {
        GENERATED_BODY()

        // The whole list, replacing the project's rules.
        PROPERTY()
        TVector<SImportRuleEntry> Rules;
    };

    REFLECT()
    struct MCPEDITOR_API SImportStatusParams
    {
        GENERATED_BODY()

        // GUID or content path of an asset, or a content folder whose assets are all checked.
        PROPERTY()
        FString Path;

        // Report only assets whose source, rules, preset or processors changed since their import.
        PROPERTY()
        bool bOnlyOutOfDate = false;
    };

    REFLECT()
    struct MCPEDITOR_API SImportStatusEntry
    {
        GENERATED_BODY()

        PROPERTY()
        FString Path;

        // NotImported, UpToDate, SourceChanged, SettingsChanged or SourceMissing.
        PROPERTY()
        FString Status;

        PROPERTY()
        FString Detail;

        // The source file, the preset and the settings that differ from the importer's defaults.
        PROPERTY()
        FString Source;

        PROPERTY()
        FString Preset;

        PROPERTY()
        FString Settings;
    };

    REFLECT()
    struct MCPEDITOR_API SImportStatusResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SImportStatusEntry> Assets;
    };

    REFLECT()
    struct MCPEDITOR_API SImportAssetsResult
    {
        GENERATED_BODY()

        // Content paths of the assets this call created.
        PROPERTY()
        TVector<FString> Imported;

        // Files left alone because the asset already existed.
        PROPERTY()
        int32 Skipped = 0;

        // Source files that failed, each with the importer's reason.
        PROPERTY()
        TVector<FString> Failed;
    };

    REFLECT()
    struct MCPEDITOR_API SAssetClassInfo
    {
        GENERATED_BODY()

        // Pass this to assets.create as ClassName.
        PROPERTY()
        FString Name;

        // Content browser grouping, such as Gameplay or Materials.
        PROPERTY()
        FString Category;

        // True when the content browser would show a creation dialog, which assets.create skips.
        PROPERTY()
        bool bHasCreationDialogue = false;
    };

    REFLECT()
    struct MCPEDITOR_API SListAssetClassesParams
    {
        GENERATED_BODY()

        // Substring of the class name or category. Empty lists every class.
        PROPERTY()
        FString Contains;
    };

    REFLECT()
    struct MCPEDITOR_API SListAssetClassesResult
    {
        GENERATED_BODY()

        PROPERTY()
        TVector<SAssetClassInfo> Classes;
    };

    REFLECT()
    struct MCPEDITOR_API SCreateAssetParams
    {
        GENERATED_BODY()

        // Asset class name, from assets.list_classes.
        PROPERTY()
        FString ClassName;

        // Name without an extension.
        PROPERTY()
        FString Name;

        // Existing folder under /Game/Content or a plugin's Content folder.
        PROPERTY()
        FString Folder;
    };

    REFLECT()
    struct MCPEDITOR_API SDescribeAssetResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Name;

        PROPERTY()
        FString Path;

        PROPERTY()
        FString ClassName;

        PROPERTY()
        FString Guid;

        // Every reflected field as JSON, in the shape assets.set_property takes.
        PROPERTY(RawJson)
        FString Properties;

        // Field paths that cannot be written.
        PROPERTY()
        TVector<FString> UnwritableFields;

        // Assets that reference this one, which assets.delete would leave dangling.
        PROPERTY()
        TVector<SAssetInfo> Referencers;
    };

    REFLECT()
    struct MCPEDITOR_API SSetAssetPropertyParams
    {
        GENERATED_BODY()

        // GUID or content path of the asset.
        PROPERTY()
        FString Asset;

        // Field path, such as Settings.Radius or Layers[2].Name.
        PROPERTY()
        FString Path;

        // New value as JSON, such as 12.5, "Torch" or {"X":1,"Y":0,"Z":0}.
        PROPERTY(RawJson)
        FString Value;
    };

    REFLECT()
    struct MCPEDITOR_API SAssetPropertyResult
    {
        GENERATED_BODY()

        // Value before the change, as JSON.
        PROPERTY()
        FString Previous;

        // Value read back after the change, as JSON.
        PROPERTY()
        FString Current;

        // True when an open editor recorded the edit, so editor.history can undo it.
        PROPERTY()
        bool bUndoable = false;
    };

    REFLECT()
    struct MCPEDITOR_API SDeleteAssetParams
    {
        GENERATED_BODY()

        // GUID or content path of the asset, which may also name a .lasset file the registry refused.
        PROPERTY()
        FString Asset;

        // Delete even when other assets reference it, leaving those references dangling.
        PROPERTY()
        bool bForce = false;
    };

    REFLECT()
    struct MCPEDITOR_API SDeleteAssetResult
    {
        GENERATED_BODY()

        PROPERTY()
        FString Path;

        // False with Referencers listed means bForce was needed.
        PROPERTY()
        bool bDeleted = false;

        PROPERTY()
        TVector<SAssetInfo> Referencers;
    };

    REFLECT()
    struct MCPEDITOR_API SResaveAssetsParams
    {
        GENERATED_BODY()

        // A content folder such as /Game/Content/Materials. Empty covers every package this editor can write.
        PROPERTY()
        FString Folder;

        // Rewrite every package, not only those an older engine version saved.
        PROPERTY()
        bool bForce = false;

        // List what would be rewritten without writing anything.
        PROPERTY()
        bool bDryRun = false;
    };

    REFLECT()
    struct MCPEDITOR_API SResaveAssetsResult
    {
        GENERATED_BODY()

        PROPERTY()
        int32 Checked = 0;

        PROPERTY()
        TVector<FString> Resaved;

        PROPERTY()
        TVector<FString> Failed;
    };

    REFLECT()
    struct MCPEDITOR_API SValidateAssetsParams
    {
        GENERATED_BODY()

        // A content folder such as /Game/Content/Materials. Empty checks every package.
        PROPERTY()
        FString Folder;

        // Also load every package, compile its materials and run the project's asset validators, which finds more and takes far longer.
        PROPERTY()
        bool bLoad = false;

        // Fail the call when any error is found, so a build script stops on it.
        PROPERTY()
        bool bFailOnErrors = false;

        // Most issues to return. Errors come before warnings.
        PROPERTY()
        int32 MaxIssues = 200;
    };

    REFLECT()
    struct MCPEDITOR_API SAssetIssueInfo
    {
        GENERATED_BODY()

        PROPERTY()
        FString Path;

        // Error or Warning.
        PROPERTY()
        FString Severity;

        PROPERTY()
        FString Message;
    };

    REFLECT()
    struct MCPEDITOR_API SValidateAssetsResult
    {
        GENERATED_BODY()

        PROPERTY()
        int32 Checked = 0;

        PROPERTY()
        int32 Errors = 0;

        PROPERTY()
        int32 Warnings = 0;

        PROPERTY()
        TVector<SAssetIssueInfo> Issues;

        // More issues were found than MaxIssues allowed.
        PROPERTY()
        bool bTruncated = false;
    };

    // Content browser assets and folders, imports, and reflected property edits.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CAssetsToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Find assets by name, path or class, and report the GUID that component fields take.
        FUNCTION(ReadOnly)
        static FString Search(const SSearchAssetsParams& Params, SSearchAssetsResult& Result);

        // List content folders and how many assets each holds directly.
        FUNCTION(ReadOnly)
        static FString ListFolders(const SListFoldersParams& Params, SListFoldersResult& Result);

        // Create a content folder under /Game/Content or a plugin's Content folder, including any missing folders above it.
        FUNCTION()
        static FString CreateFolder(const SAssetPathParams& Params, SPathOpResult& Result);

        // Move an asset or folder into DestinationFolder, rename it to NewName, or both. References survive, since they resolve by GUID.
        FUNCTION()
        static FString Move(const SMoveAssetParams& Params, SPathOpResult& Result);

        // Copy an asset beside itself as Name_Copy, as the Content Browser's Duplicate does, and save the copy.
        FUNCTION()
        static FString Duplicate(const SAssetRefParams& Params, SPathOpResult& Result);

        // Write an asset's package to disk, so edits survive a restart.
        FUNCTION()
        static FString Save(const SAssetRefParams& Params, SSaveAssetResult& Result);

        // Import a source file, or every importable file in a directory, into a content folder. Existing assets are skipped unless ReplaceExisting, so a rerun resumes an import that timed out.
        FUNCTION()
        static FString Import(const SImportAssetsParams& Params, SImportAssetsResult& Result);

        // Rebuild an asset from its source with the settings it was last imported with, then save it. Keeps its GUID and references.
        FUNCTION()
        static FString Reimport(const SReimportAssetParams& Params, SPathOpResult& Result);

        // Whether imported assets are out of date with their source file, import rules, preset or processors, and what they were imported with.
        FUNCTION(ReadOnly)
        static FString ImportStatus(const SImportStatusParams& Params, SImportStatusResult& Result);

        // The settings an import would use after the project's rules, a preset and Settings, with the presets and processors that could apply. Imports nothing.
        FUNCTION(ReadOnly)
        static FString ImportSettings(const SImportSettingsParams& Params, SImportSettingsResult& Result);

        // Create or update an import preset holding an importer's settings, for assets.import Preset and for import rules.
        FUNCTION()
        static FString SaveImportPreset(const SSaveImportPresetParams& Params, SPathOpResult& Result);

        // The project's import rules, which pick a preset by source file name and destination folder.
        FUNCTION(ReadOnly)
        static FString ImportRules(SImportRulesResult& Result);

        // Replace the project's import rules and save them to Config/ImportSettings.json.
        FUNCTION()
        static FString SetImportRules(const SSetImportRulesParams& Params, SImportRulesResult& Result);

        // List every asset class assets.create can make.
        FUNCTION(ReadOnly)
        static FString ListClasses(const SListAssetClassesParams& Params, SListAssetClassesResult& Result);

        // Create an empty asset of any creatable class and save it to disk.
        FUNCTION()
        static FString Create(const SCreateAssetParams& Params, SAssetInfo& Result);

        // Report an asset's class, every reflected field, and what references it.
        FUNCTION(ReadOnly)
        static FString Describe(const SAssetRefParams& Params, SDescribeAssetResult& Result);

        // Set one field on an asset. Undoable only while the asset is open in an editor.
        FUNCTION()
        static FString SetProperty(const SSetAssetPropertyParams& Params, SAssetPropertyResult& Result);

        // Delete an asset from disk. Not undoable. Refuses while other assets reference it unless bForce.
        FUNCTION()
        static FString Delete(const SDeleteAssetParams& Params, SDeleteAssetResult& Result);

        // Rewrite the packages an older engine version saved, or every package with bForce. Not undoable.
        FUNCTION()
        static FString Resave(const SResaveAssetsParams& Params, SResaveAssetsResult& Result);

        // Find unreadable or out of date packages, references to missing assets and files sharing a GUID. bLoad also loads each package, compiles its materials and runs every CAssetValidator.
        FUNCTION(ReadOnly)
        static FString Validate(const SValidateAssetsParams& Params, SValidateAssetsResult& Result);
    };
}
