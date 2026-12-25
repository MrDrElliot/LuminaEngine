using System;
using System.Collections.Generic;

namespace Lumina;

// The draws FRandomStream has in C++, on any System.Random.
public static class RandomExtensions
{
    // Uniform between the bounds, in either order.
    public static float RandRange(this Random Stream, float Min, float Max) => Min + (Max - Min) * Stream.NextSingle();

    // Uniform over whole numbers with both bounds included, in either order.
    public static int RandRange(this Random Stream, int Min, int Max)
        => (int)Stream.NextInt64(Math.Min(Min, Max), (long)Math.Max(Min, Max) + 1);

    public static bool RandBool(this Random Stream) => Stream.Next(2) != 0;

    // One element of a non-empty list, each as likely as the next.
    public static T Pick<T>(this Random Stream, IReadOnlyList<T> Items) => Items[Stream.Next(Items.Count)];
}
