#pragma once

#include "AudioVolumeComponent.h"
#include "Core/Object/ObjectMacros.h"
#include "AcousticsComponents.generated.h"

namespace Lumina
{
	struct SGlobalTransformComponent;

	REFLECT()
	enum class EAcousticMaterial : uint8
	{
		Custom,
		Concrete,
		Tile,
		Plaster,
		Wood,
		Glass,
		Metal,
		Carpet,
		Fabric,
		Foam,
		Foliage,
		Earth,
		Snow,
	};

	// How a surface soaks up and passes sound, at low, mid and high frequencies.
	struct FAcousticSurface
	{
		float Absorption[3] = { 0.1f, 0.1f, 0.1f };
		float TransmissionLoss = 10.0f;
	};

	// What a surface is made of as far as sound is concerned, read by the acoustics trace when a ray hits this entity.
	REFLECT(Component, Replicated, Category = "Audio")
	struct RUNTIME_API SAcousticMaterialComponent
	{
		GENERATED_BODY()

		PROPERTY(Editable, ToolTip = "A measured surface, or Custom to set the absorption by hand.")
		EAcousticMaterial Material = EAcousticMaterial::Concrete;

		PROPERTY(Editable, Category = "Custom", EditCondition = "Material == Custom", EditConditionHides, ClampMin = 0.0f, ClampMax = 1.0f, ToolTip = "Share of sound absorbed around 125 Hz.")
		float LowAbsorption = 0.1f;

		PROPERTY(Editable, Category = "Custom", EditCondition = "Material == Custom", EditConditionHides, ClampMin = 0.0f, ClampMax = 1.0f, ToolTip = "Share of sound absorbed around 1 kHz.")
		float MidAbsorption = 0.1f;

		PROPERTY(Editable, Category = "Custom", EditCondition = "Material == Custom", EditConditionHides, ClampMin = 0.0f, ClampMax = 1.0f, ToolTip = "Share of sound absorbed around 4 kHz.")
		float HighAbsorption = 0.1f;

		PROPERTY(Editable, Category = "Custom", EditCondition = "Material == Custom", EditConditionHides, ClampMin = 0.0f, ClampMax = 60.0f, Units = "dB", ToolTip = "Loudness lost by a sound passing through, scaled for games rather than building code.")
		float TransmissionLoss = 10.0f;

		FAcousticSurface Resolve() const;
	};

	// A space whose reverb is authored by hand, blended over the traced room as the listener walks in.
	REFLECT(Component, Replicated, Category = "Audio")
	struct RUNTIME_API SAudioReverbVolumeComponent
	{
		GENERATED_BODY()

		PROPERTY(Editable, Category = "Shape")
		EAudioVolumeShape Shape = EAudioVolumeShape::Box;

		PROPERTY(Editable, Category = "Shape", Units = "m", EditCondition = "Shape == Box", EditConditionHides, ToolTip = "Half size of the box in local space, scaled by the entity's transform.")
		FVector3 Extent = FVector3(5.0f);

		PROPERTY(Editable, Category = "Shape", Units = "m", EditCondition = "Shape == Sphere", EditConditionHides, ClampMin = 0.0f)
		float Radius = 5.0f;

		PROPERTY(Editable, Category = "Shape", Units = "m", ClampMin = 0.0f, ToolTip = "Depth inside the boundary over which this reverb takes over, or zero for a hard edge.")
		float BlendDistance = 2.0f;

		PROPERTY(Editable, ToolTip = "Wins against overlapping reverb volumes with a lower priority.")
		int32 Priority = 0;

		PROPERTY(Editable, ToolTip = "Keeps the traced early reflections, so walls still place sound while the tail is authored.")
		bool bKeepTracedReflections = true;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.1f, ClampMax = 20.0f, Units = "s")
		float DecayTime = 1.5f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.1f, ClampMax = 1.5f)
		float HFDecayRatio = 0.6f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.5f, ClampMax = 2.0f)
		float LFDecayRatio = 1.1f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 0.3f, Units = "s")
		float PreDelay = 0.02f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 1.0f)
		float Diffusion = 0.8f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.25f, ClampMax = 2.0f, ToolTip = "Scales the tail's delay lines, larger sounding like a bigger space.")
		float Size = 1.0f;

		PROPERTY(Editable, Category = "Reverb", ClampMin = 0.0f, ClampMax = 2.0f)
		float WetLevel = 0.35f;

		PROPERTY(Editable)
		bool bEnabled = true;

		float ListenerWeight(const SGlobalTransformComponent& Transform, const FVector3& Listener) const;
	};
}
