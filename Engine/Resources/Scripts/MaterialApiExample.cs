using System;
using LuminaSharp;
using Lumina;

namespace LuminaExamples;

// Drives one mesh's material parameters and a parameter collection from gameplay.
[Reflect]
public class MaterialApiExample : CEntityScript
{
    [Property(Category = "Flash", ToolTip = "Vector parameter on the mesh material to drive.")]
    public string ColorParameter = "BaseColor";

    [Property(Category = "Flash", ToolTip = "Color the surface flashes to when Hit is called.")]
    public FVector4 FlashColor = new FVector4(1.0f, 0.1f, 0.1f, 1.0f);

    [Property(Category = "Flash", ToolTip = "Seconds the flash takes to fade back to the original color.")]
    public float FlashDuration = 0.25f;

    [Property(Category = "Collection", ToolTip = "Collection this script drives; every material bound to it sees the write.")]
    public CMaterialParameterCollection? Collection;

    [Property(Category = "Collection", ToolTip = "Scalar the collection declares, driven from GlobalValue.")]
    public string CollectionParameter = "Wetness";

    [Property(Category = "Collection")]
    public float GlobalValue = 1.0f;

    private bool bHasColor;
    private FVector4 RestColor;
    private float FlashRemaining;

    public override void OnReady()
    {
        if (World.TryGetComponent<SStaticMeshComponent>(Entity) is not { } Mesh)
        {
            Debug.Log("MaterialApiExample: no static mesh component on this entity.");
            return;
        }

        CMaterialInterface? Material = Mesh.Get().GetMaterialForSlot(0);
        if (Material == null || !Material.HasVectorParameter(ColorParameter))
        {
            Debug.Log($"MaterialApiExample: the material exposes no vector parameter '{ColorParameter}'.");
            return;
        }

        bHasColor = true;
        RestColor = Material.GetVectorValue(ColorParameter, new FVector4(1.0f, 1.0f, 1.0f, 1.0f));
    }

    // Flashes the surface, then fades it back over FlashDuration.
    public void Hit()
    {
        if (!bHasColor)
        {
            return;
        }

        FlashRemaining = FlashDuration;
        SetColor(FlashColor);
    }

    public override void OnUpdate(float DeltaTime)
    {
        if (bHasColor && FlashRemaining > 0.0f)
        {
            FlashRemaining -= DeltaTime;

            float Alpha = FlashDuration > 0.0f ? Math.Max(FlashRemaining, 0.0f) / FlashDuration : 0.0f;
            SetColor(Lerp(RestColor, FlashColor, Alpha));
        }

        // One write, and every material binding this collection reads the new value on the next frame.
        Collection?.SetScalarValue(CollectionParameter, GlobalValue);
    }

    // On this mesh alone, so the material asset and every other mesh wearing it keep their color.
    private void SetColor(FVector4 Color)
    {
        World.GetComponent<SStaticMeshComponent>(Entity).SetMaterialVector(ColorParameter, Color, 0);
    }

    private static FVector4 Lerp(FVector4 A, FVector4 B, float T)
    {
        return new FVector4(A.X + (B.X - A.X) * T,
                            A.Y + (B.Y - A.Y) * T,
                            A.Z + (B.Z - A.Z) * T,
                            A.W + (B.W - A.W) * T);
    }
}
