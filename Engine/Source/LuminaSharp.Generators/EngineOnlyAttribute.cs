using System;

namespace LuminaSharp.Generators;

// Keeps a generator out of script compiles, for one whose output only LuminaSharp itself may hold.
[AttributeUsage(AttributeTargets.Class)]
public sealed class EngineOnlyAttribute : Attribute
{
}
