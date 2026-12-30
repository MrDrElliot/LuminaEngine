#pragma once

// Where an index lands in a repeating range. Vulkan leaves the remainder of a negative number undefined, so those count back from the far end.
int WrapIndex(int Index, int Count)
{
    return Index < 0 ? Count - 1 - int(uint(~Index) % uint(Count)) : int(uint(Index) % uint(Count));
}

int2 WrapIndex(int2 Index, int2 Count) { return int2(WrapIndex(Index.x, Count.x), WrapIndex(Index.y, Count.y)); }
int3 WrapIndex(int3 Index, int3 Count) { return int3(WrapIndex(Index.x, Count.x), WrapIndex(Index.y, Count.y), WrapIndex(Index.z, Count.z)); }
