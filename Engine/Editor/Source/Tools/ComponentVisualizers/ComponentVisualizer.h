#pragma once

#include "World/ECS/Registry.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectMacros.h"
#include "ComponentVisualizer.generated.h"

namespace Lumina
{
    class IPrimitiveDrawInterface;
    class CComponentVisualizer;
    class FComponentVisualizerContext;
    struct SSplineComponent;

    REFLECT()
    class EDITOR_API CComponentVisualizerRegistry : public CObject
    {
        GENERATED_BODY()
    public:
        
        static CComponentVisualizerRegistry& Get();
        
        void RegisterComponentVisualizer(CComponentVisualizer* Visualizer);
        
        CComponentVisualizer* GetComponentVisualizer(CStruct* Component);
        
        const THashMap<CStruct*, CComponentVisualizer*>& GetVisualizers() const { return Visualizers; }
        
    private:
        
        THashMap<CStruct*, CComponentVisualizer*> Visualizers;
    };
    
    REFLECT()
    class EDITOR_API CComponentVisualizer : public CObject
    {
        GENERATED_BODY()
    public:
        
        void PostCreateCDO() override;
        
        virtual CStruct* GetSupportedComponentType() const { return nullptr; }
        
        // Worker-thread pass. World-space primitives only, no ImGui and no input.
        virtual void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) { }

        // Main-thread pass inside the viewport window, where ImGui drawing and handles are legal.
        virtual void DrawVisualization(FComponentVisualizerContext& Context) { }

        // Skips the main-thread pass for visualizers that only draw wireframe.
        NODISCARD virtual bool HasVisualization() const { return false; }

        // Takes Delete away from the host while this visualizer owns a sub-element selection.
        NODISCARD virtual bool ClaimsDeleteKey() const { return false; }
    };
    
    REFLECT()
    class EDITOR_API CComponentVisualizer_PointLight : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        
        CStruct* GetSupportedComponentType() const override;
        
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;

        void DrawVisualization(FComponentVisualizerContext& Context) override;

        bool HasVisualization() const override { return true; }
        
    };
    
    REFLECT()
    class EDITOR_API CComponentVisualizer_AreaLight : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:

        CStruct* GetSupportedComponentType() const override;

        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_SpotLight : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        
        CStruct* GetSupportedComponentType() const override;
        
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;

        void DrawVisualization(FComponentVisualizerContext& Context) override;

        bool HasVisualization() const override { return true; }
    };
    
    REFLECT()
    class EDITOR_API CComponentVisualizer_DirectionalLight : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        
        CStruct* GetSupportedComponentType() const override;
        
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };
    
    REFLECT()
    class EDITOR_API CComponentVisualizer_SphereCollider : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        
        CStruct* GetSupportedComponentType() const override;
        
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;

        void DrawVisualization(FComponentVisualizerContext& Context) override;

        bool HasVisualization() const override { return true; }
        
    };
    
    REFLECT()
    class EDITOR_API CComponentVisualizer_BoxCollider : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        
        CStruct* GetSupportedComponentType() const override;
        
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;

        void DrawVisualization(FComponentVisualizerContext& Context) override;

        bool HasVisualization() const override { return true; }
        
    };
    
    REFLECT()
    class EDITOR_API CComponentVisualizer_CapsuleCollider : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:

        CStruct* GetSupportedComponentType() const override;

        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;

        void DrawVisualization(FComponentVisualizerContext& Context) override;

        bool HasVisualization() const override { return true; }
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_CylinderCollider : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:

        CStruct* GetSupportedComponentType() const override;

        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_CharacterPhysics : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        
        CStruct* GetSupportedComponentType() const override;
        
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        
    };
    
    REFLECT()
    class EDITOR_API CComponentVisualizer_RigidBody : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:

        CStruct* GetSupportedComponentType() const override;

        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;

    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_Camera : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:

        CStruct* GetSupportedComponentType() const override;

        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;

    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_Decal : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:

        CStruct* GetSupportedComponentType() const override;

        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;

        void DrawVisualization(FComponentVisualizerContext& Context) override;

        bool HasVisualization() const override { return true; }
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_ReflectionProbe : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:

        CStruct* GetSupportedComponentType() const override;

        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_TaperedCapsuleCollider : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_TaperedCylinderCollider : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_PlaneCollider : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_CompoundCollider : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_Conveyor : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_PhysicsConstraint : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_AIPerception : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_AudioSource : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_ProceduralAudio : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_WindBlocker : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_AudioVolume : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_AudioListener : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
    };

    REFLECT()
    class EDITOR_API CComponentVisualizer_Spline : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
        bool ClaimsDeleteKey() const override { return true; }

    private:

        void DrawPointPanel(FComponentVisualizerContext& Context, SSplineComponent& Spline, const FVector3& Anchor, int32 PointIndex);

        bool bShowPointIndices = true;
    };

    // Outlines the bed and the falloff a terrain spline carves, so its footprint reads before the ground settles.
    REFLECT()
    class EDITOR_API CComponentVisualizer_TerrainSpline : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
    };

    // Rings the foot, the flat top and the crater of a terrain landform, and stands a line to its summit height.
    REFLECT()
    class EDITOR_API CComponentVisualizer_TerrainLandform : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
    };

    // Outlines a terrain area and where its falloff ends, with handles on its sides.
    REFLECT()
    class EDITOR_API CComponentVisualizer_TerrainArea : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
    };

    // Outlines an erosion box and where its wear reaches full strength, with handles on its sides.
    REFLECT()
    class EDITOR_API CComponentVisualizer_TerrainErosion : public CComponentVisualizer
    {
        GENERATED_BODY()
    public:
        CStruct* GetSupportedComponentType() const override;
        void Draw(IPrimitiveDrawInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity) override;
        void DrawVisualization(FComponentVisualizerContext& Context) override;
        bool HasVisualization() const override { return true; }
    };
}
