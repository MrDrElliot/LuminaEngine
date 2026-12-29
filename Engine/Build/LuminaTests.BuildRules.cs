using LuminaBuildTool.Configuration;

// Supplies a synthesized test suite the engine-wide defaults it cannot inherit by deriving.
[TestSuiteTargetTemplate]
public class LuminaTestSuiteTarget : LuminaTargetRules
{
    public LuminaTestSuiteTarget(TargetInfo Target)
        : base(Target)
    {
        // Every configuration writes this one assembly, so a suite brings back the one it was built with.
        AddManagedEngine();
    }
}

[TestSuiteModuleTemplate]
public class LuminaTestSuiteModule : LuminaModuleRules
{
    public LuminaTestSuiteModule(TargetInfo Target)
        : base(Target)
    {
    }
}
