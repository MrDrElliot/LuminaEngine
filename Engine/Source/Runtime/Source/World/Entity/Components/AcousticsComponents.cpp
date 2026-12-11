#include "RuntimePCH.h"
#include "AcousticsComponents.h"

#include "TransformComponent.h"

namespace Lumina
{
	namespace
	{
		// Absorption at 125 Hz, 1 kHz and 4 kHz from published room acoustics tables, with transmission scaled down for play.
		constexpr FAcousticSurface kSurfaces[] =
		{
			{ { 0.10f, 0.10f, 0.10f }, 10.0f },
			{ { 0.01f, 0.02f, 0.02f }, 16.0f },
			{ { 0.01f, 0.01f, 0.02f }, 14.0f },
			{ { 0.12f, 0.05f, 0.04f }, 11.0f },
			{ { 0.15f, 0.10f, 0.07f },  8.0f },
			{ { 0.35f, 0.12f, 0.04f },  6.0f },
			{ { 0.10f, 0.05f, 0.04f }, 12.0f },
			{ { 0.05f, 0.35f, 0.65f },  6.0f },
			{ { 0.07f, 0.50f, 0.60f },  3.0f },
			{ { 0.15f, 0.80f, 0.90f },  4.0f },
			{ { 0.10f, 0.25f, 0.40f },  2.0f },
			{ { 0.15f, 0.40f, 0.55f }, 20.0f },
			{ { 0.45f, 0.85f, 0.90f },  6.0f },
		};
		static_assert(sizeof(kSurfaces) / sizeof(kSurfaces[0]) == (size_t)EAcousticMaterial::Snow + 1);
	}

	FAcousticSurface SAcousticMaterialComponent::Resolve() const
	{
		if (Material != EAcousticMaterial::Custom)
		{
			return kSurfaces[(uint32)Material];
		}

		FAcousticSurface Surface;
		Surface.Absorption[0] = Math::Clamp(LowAbsorption, 0.0f, 1.0f);
		Surface.Absorption[1] = Math::Clamp(MidAbsorption, 0.0f, 1.0f);
		Surface.Absorption[2] = Math::Clamp(HighAbsorption, 0.0f, 1.0f);
		Surface.TransmissionLoss = Math::Max(TransmissionLoss, 0.0f);
		return Surface;
	}

	float SAudioReverbVolumeComponent::ListenerWeight(const SGlobalTransformComponent& Transform, const FVector3& Listener) const
	{
		return bEnabled ? AudioVolumeWeight(Shape, Extent, Radius, BlendDistance, Transform.Transform, Listener) : 0.0f;
	}
}
