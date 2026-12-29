#pragma once
#include "MeshComponent.h"
#include "Animation/TaskSystem/AnimTask.h"
#include "Animation/TaskSystem/AnimTaskRecord.h"
#include "Assets/AssetTypes/Mesh/MorphPose.h"
#include "Core/Math/AABB.h"
#include "Core/Object/ObjectMacros.h"
#include "SkeletalMeshComponent.generated.h"


namespace Lumina
{
    class CMaterialInterface;
    class CSkeletalMesh;
    struct FMorphTargetSet;

    /** Controls whether the animation pose is evaluated when the mesh isn't being rendered. */
    REFLECT()
    enum class EAnimUpdateMode : uint8
    {
        // Evaluates the pose every frame regardless of visibility.
        AlwaysTickPose,

        // Default, freezes the pose while the mesh has not been rendered recently.
        TickWhenRendered,
    };

    // A transform a script or designer lays over one bone after the animation, the open door for procedural motion.
    REFLECT()
    struct RUNTIME_API SBoneOverride
    {
        GENERATED_BODY()

        PROPERTY(Editable, Picker = "Bone")
        FName Bone;

        PROPERTY(Editable)
        FTransform Transform;

        PROPERTY(Editable, ToolTip = "Measured in the mesh's own space instead of the bone's.")
        bool bComponentSpace = false;

        PROPERTY(Editable, ToolTip = "Layered on top of the animated bone instead of replacing it.")
        bool bAdditive = true;

        PROPERTY(Editable, ClampMin = 0.0f, ClampMax = 1.0f)
        float Alpha = 1.0f;
    };

    // CACHE_ALIGN because the gather writes the render-bone cache from workers and would false-share at range boundaries.
    REFLECT(Component, Category = "Rendering")
    struct RUNTIME_API CACHE_ALIGN SSkeletalMeshComponent : SMeshComponent
    {
        GENERATED_BODY()

        FUNCTION()
        CMaterialInterface* GetMaterialForSlot(uint32 Slot) const;

        FUNCTION()
        uint32 GetNumMaterialSlots() const;


        FUNCTION()
        SAABB GetAABB() const;

        // Adds or updates the override on Bone, laid over the animation or the rest pose every frame until cleared.
        FUNCTION()
        void SetBoneOverride(const FName& Bone, const FTransform& Transform, bool bComponentSpace = false, bool bAdditive = true, float Alpha = 1.0f);

        FUNCTION()
        void ClearBoneOverride(const FName& Bone);

        // The bone in the mesh's own space as last posed, or identity when the bone is unknown.
        FUNCTION()
        FTransform GetBoneTransform(const FName& Bone) const;

        // The mesh's blend shapes, in the order it lists them.
        FUNCTION()
        TVector<FName> GetMorphTargetNames() const;

        // Holds one blend shape at Weight, over whatever the animation does with it, until cleared. 0 rests it and 1 is the shape as sculpted.
        FUNCTION()
        void SetMorphWeight(const FName& Target, float Weight);

        // The weight a blend shape has now, whether set here or driven by the animation.
        FUNCTION()
        float GetMorphWeight(const FName& Target) const;

        // Hands a blend shape back to the animation, or to rest without one.
        FUNCTION()
        void ClearMorphWeight(const FName& Target);

        FUNCTION()
        void ClearMorphWeights();

        // Sets every blend shape one of the mesh's saved poses names, scaled by Amount. False when the mesh has no such pose.
        FUNCTION()
        bool ApplyMorphPose(const FName& Pose, float Amount = 1.0f);

        // Starts the cloth over from the pose the mesh is in now, for a cut or a costume change.
        FUNCTION()
        void ResetCloth() { ++ClothResets; }

        // One weight per target of Morphs, with those set by hand winning over the animation's.
        void ResolveMorphWeights(const FMorphTargetSet& Morphs, TSpan<float> OutWeights) const;

        PROPERTY(Editable, Category = "Animation", ToolTip = "Transforms laid over bones after the animation, or over the rest pose when nothing animates the mesh.")
        TVector<SBoneOverride> BoneOverrides;

        /** How the animation pose updates relative to visibility (see EAnimUpdateMode). */
        PROPERTY(Editable, Category = "Animation")
        EAnimUpdateMode VisibilityBasedAnimTick = EAnimUpdateMode::TickWhenRendered;

        /**
         * Re-evaluate distant meshes' poses every 2-4 frames instead of every frame (staggered across
         * entities, skipped time accumulated so playback speed is unaffected). Big crowd CPU win;
         * disable for hero characters that must stay frame-exact at any distance.
         */
        PROPERTY(Editable, Category = "Animation")
        bool bUpdateRateOptimization = true;

        // Camera distance over bounding radius stamped by the render gather, and 0 evaluates at full rate. Transient.
        float LastDistanceOverRadius = 0.0f;

        // Mesh-local error the camera tolerates at this mesh, stamped by the render gather; 0 animates every bone. Transient.
        float LastBoneLODTolerance = 0.0f;

        // Animation time accrued while evaluation was skipped, consumed as one step on the next evaluated frame. Transient.
        float PendingAnimTime = 0.0f;

        // Frames until the next evaluation, and -1 seeds the entity-id phase stagger. Transient.
        int16 AnimSkipCounter = -1;

        // World time the render gather last kept this mesh through culling, and -1 until first rendered. Transient.
        double LastRenderedTime = -1.0;

        // Latest LastRenderedTime among the meshes following this one, so a hidden leader still animates them. Transient.
        double FollowerRenderedTime = -1.0;
        
        /** Mirrors SStaticMeshComponent::SetStaticMesh. Assigning the field directly skips
         *  InvalidateRenderResolve, and the retained render scene only re-reads primitives that report a
         *  change -- so a direct write is simply never picked up. */
        FUNCTION()
        void SetSkeletalMesh(CSkeletalMesh* InMesh) { SkeletalMesh = InMesh; InvalidateRenderResolve(); }

        FUNCTION()
        CSkeletalMesh* GetSkeletalMesh() const { return SkeletalMesh.Get(); }

        /** The skeletal mesh asset to render and animate for this component. */
        PROPERTY(Editable, Required, Sync, Category = "Mesh")
        TStrongObjectPtr<CSkeletalMesh> SkeletalMesh;

        PROPERTY(Editable, Category = "Blend Shapes", ToolTip = "Blend shapes held at a weight. The rest follow animation curves that share their names.")
        SMorphWeights MorphWeights;

        // Lets the cloth painted on the mesh swing. Without it that cloth moves with the bones.
        PROPERTY(Editable, Category = "Cloth")
        bool bSimulateCloth = true;

        // Pushes the cloth on top of gravity and wind, as an acceleration along the world's axes.
        PROPERTY(Editable, Category = "Cloth", Units = "m/s2")
        FVector3 ClothForce = FVector3(0.0f);

        // Counts ResetCloth calls, so the renderer sees each one. Transient.
        uint32 ClothResets = 0;

        // The weight animation curves give each of the mesh's targets, empty when none drive any. Transient.
        TVector<float> AnimatedMorphs;

        // Sized to the skeleton's bone count by the animation system, and the render scene uploads exactly this many matrices.
        TVector<FMatrix4> BoneTransforms;

        // This frame's pose recipe, filled by the update phase and consumed by the execution phase. Transient.
        FAnimTaskList AnimTasks;

        // Raised by anything that writes BoneTransforms without bumping PoseSerial, and the gather folds it in.
        bool bRenderBonesDirty = false;

        // Bumped whenever BoneTransforms is rewritten, so the gather packs and uploads only a moved pose.
        uint32 PoseSerial = 0;

        // BoneTransforms in the GPU bone layout at two vectors a bone, packed while the pose was still in cache; current only while PackedPoseSerial equals PoseSerial.
        TVector<FVector4> PackedBones;
        uint32 PackedPoseSerial = 0;

        // Hash of the last pose the animation system wrote, so an unchanged pose is caught without reading the cold matrices back.
        uint64 PoseHash = 0;

        // The recipe BoneTransforms was last built from, so an identical recipe skips the whole execute.
        FAnimTaskList LastRecipe;
        bool bLastRecipeValid = false;

        // The GPU crowd tier evaluates this pose from GpuSamples, so BoneTransforms and PackedBones are stale while it is set. Transient.
        bool bGpuPose = false;

        // Root bone each GPU sample pins to its bind pose, as the CPU sampler does when root motion is extracted. Transient.
        int32 GpuRootLockBone = Constants::kIndexNone;

        // The skeleton GpuSamples were flattened against, which the renderer resolves the baked clips for. Transient.
        FSkeletonResource* GpuSkeleton = nullptr;

        // The crowd tier's weighted clip samples from the last update. Transient.
        TVector<FAnimWeightedSample> GpuSamples;
    };
}
