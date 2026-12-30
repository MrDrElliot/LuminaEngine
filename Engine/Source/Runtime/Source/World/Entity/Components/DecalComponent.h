#pragma once

#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Material/MaterialParameterOverride.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Renderer/RenderLayers.h"
#include "DecalComponent.generated.h"

namespace Lumina
{
    class CMaterialInterface;

    // Projects a Decal-domain material onto opaque surfaces inside its Size-scaled box, along local -Z.
    REFLECT(Component, Replicated, Category = "Rendering")
    struct RUNTIME_API SDecalComponent
    {
        GENERATED_BODY()

        /** Material to project. Must have its domain set to Decal. */
        PROPERTY(Editable, Required, Category = "Decal")
        TStrongObjectPtr<CMaterialInterface> DecalMaterial;

        // Parameter values this decal projects its material with, shared with every draw asking for the same values.
        PROPERTY(Editable, Category = "Decal")
        SMaterialParameters MaterialParameters;

        /** Box dimensions in local units (before the entity transform scale). The decal projects along -Z. */
        PROPERTY(Editable, Category = "Decal", Units = "m")
        FVector3 Size = FVector3(1.0f, 1.0f, 1.0f);

        /** Master opacity of the projection. */
        PROPERTY(Editable, Category = "Decal", ClampMin = 0.0f, ClampMax = 1.0f)
        float Opacity = 1.0f;

        /** Surfaces angled more than this from the projection axis fade out (prevents wall smearing). */
        PROPERTY(Editable, Category = "Decal", ClampMin = 0.0f, ClampMax = 90.0f, Units = "deg")
        float FadeAngle = 75.0f;

        /** Higher values draw later (on top of) lower ones when decals overlap. */
        PROPERTY(Editable, Category = "Decal")
        int32 SortOrder = 0;

        // Drawn by any camera whose CullMask shares one of these layers.
        PROPERTY(Editable, Category = "Decal")
        SRenderLayerMask RenderLayers;

        // Multiplies the material's color and emission, and its alpha scales the whole decal.
        PROPERTY(Editable, Color, Category = "Decal|Appearance")
        FVector4 Modulate = FVector4(1.0f, 1.0f, 1.0f, 1.0f);

        // How much of the material's color is laid down, leaving normal and surface channels at full strength.
        PROPERTY(Editable, Category = "Decal|Appearance", ClampMin = 0.0f, ClampMax = 1.0f)
        float AlbedoMix = 1.0f;

        PROPERTY(Editable, Category = "Decal|Appearance", ClampMin = 0.0f)
        float EmissionEnergy = 1.0f;

        // Share of the box depth over which the decal fades toward its +Z face.
        PROPERTY(Editable, Category = "Decal|Fade", ClampMin = 0.0f, ClampMax = 1.0f)
        float UpperFade = 0.3f;

        // Share of the box depth over which the decal fades toward its -Z face.
        PROPERTY(Editable, Category = "Decal|Fade", ClampMin = 0.0f, ClampMax = 1.0f)
        float LowerFade = 0.3f;

        PROPERTY(Editable, Category = "Decal|Fade")
        bool bDistanceFade = false;

        PROPERTY(Editable, Category = "Decal|Fade", EditCondition = "bDistanceFade", ClampMin = 0.0f, Units = "m")
        float DistanceFadeBegin = 40.0f;

        PROPERTY(Editable, Category = "Decal|Fade", EditCondition = "bDistanceFade", ClampMin = 0.0f, Units = "m")
        float DistanceFadeLength = 10.0f;

        // Cells across and down a sprite sheet, so one material carries several variants.
        PROPERTY(Editable, Category = "Decal|Atlas", ClampMin = 1)
        int32 AtlasColumns = 1;

        PROPERTY(Editable, Category = "Decal|Atlas", ClampMin = 1)
        int32 AtlasRows = 1;

        // Counted across, then down.
        PROPERTY(Editable, Category = "Decal|Atlas", ClampMin = 0)
        int32 AtlasCell = 0;

        // Seconds at full opacity before fading, where zero keeps the decal until it is destroyed.
        PROPERTY(Editable, Category = "Decal|Lifetime", ClampMin = 0.0f, Units = "s")
        float Lifetime = 0.0f;

        PROPERTY(Editable, Category = "Decal|Lifetime", ClampMin = 0.0f, Units = "s")
        float FadeOutDuration = 1.0f;

        // World time the decal appeared, stamped by the world when the component is added and nothing set it.
        float SpawnTime = -1.0f;

        FUNCTION()
        void SetMaterialScalar(FName Name, float Value) { MaterialParameters.SetScalar(Name, Value, -1); }

        FUNCTION()
        void SetMaterialVector(FName Name, FVector4 Value) { MaterialParameters.SetVector(Name, Value, -1); }

        FUNCTION()
        void SetMaterialTexture(FName Name, CTexture* Texture) { MaterialParameters.SetTexture(Name, Texture, -1); }

        // Back to the material's own value. False when nothing was overridden.
        FUNCTION()
        bool ClearMaterialParameter(FName Name) { return MaterialParameters.Remove(Name, -1); }

        FUNCTION()
        uint32 GetNumMaterialSlots() const { return 1u; }

        FUNCTION()
        CMaterialInterface* GetMaterialForSlot(uint32 Slot) const { return Slot == 0u ? DecalMaterial.Get() : nullptr; }
    };
}
