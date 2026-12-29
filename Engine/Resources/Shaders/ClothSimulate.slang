#include "Includes/GlobalWind.slang"

// Simulates one piece of one instance's cloth per workgroup, as particles that constraints hold at their distances.

// Everything is solved in meters along the world's axes around the instance, where gravity points down and floats stay precise.

static const uint  kOwnedParticles = CLOTH_MAX_PARTICLES / CLOTH_LANES;
static const uint  kFollowsNothing = 0xFFFFFFFFu;

// Stiffness is given per step of this length, so fabric feels the same at any frame rate.
static const float kStepRate       = 240.0;
static const uint  kMaxSteps       = 12u;
static const uint  kSolves         = 2u;
// Cloth that just appeared settles for this long unseen, so it never drops from its modeled pose on screen.
static const uint  kSettleSteps    = 80u;
static const float kSettleStep     = 1.0 / 120.0;
// Air gripping the weave, per second.
static const float kAirDrag        = 3.0;
static const float kMaxSpeed       = 60.0;

struct FClothJob
{
    uint  Instance;
    uint  Piece;
    float StretchStiffness;
    float BendStiffness;
    float Damping;
    float GravityScale;
    float WindScale;
    float Inertia;
    float MaxDrift;
    float Thickness;
    float Friction;
    uint  Flags;
};

struct FClothInstance
{
    FTransform3x4 LocalToSim;
    FTransform3x4 SimToLocal;
    // Last frame's LocalToSim, whose translation is how far the instance moved since.
    FTransform3x4 PrevToSim;
    float3        RenderPosition;
    uint          BoneOffset;
    // Acceleration the game adds.
    float3        Force;
    uint          MeshletHeaderSlot;
    uint          PrevVertex;
    uint          NextVertex;
    FClothHeader* Cloth;
    uint          FirstCollider;
    // The mesh's own come first, then those of the world around it.
    uint          NumBodyColliders;
    uint          NumColliders;
    // Particles that carry another one start over from the pose.
    uint          Stamp;
};

// A box grown by a radius, which spheres and capsules are thinner forms of.
struct FClothCollider
{
    float3 Center;
    float  Radius;
    float4 Rotation;
    float3 HalfExtent;
    // The bone it follows from bind pose, or kFollowsNothing when it is already placed around the instance.
    uint   Bone;
};

struct FClothArgs
{
    GPUSpan<FClothJob>      Jobs;
    GPUSpan<FClothInstance> Instances;
    GPUSpan<FClothCollider> Colliders;
    GPUSpan<FClothVertex>   Vertices;
    float3                  Gravity;
    float                   DeltaTime;
};
FClothArgs* Pass() { return GetPassArgs<FClothArgs>(); }

struct FPosedCollider
{
    float3 Center;
    float  Radius;
    float3 AxisX;
    float  ExtentX;
    float3 AxisY;
    float  ExtentY;
    float3 AxisZ;
    float  ExtentZ;
};

// Loose floats, since a float3 takes the room of four in shared memory.
groupshared float          gsPosition[CLOTH_MAX_PARTICLES * 3];
groupshared float          gsBefore[CLOTH_MAX_PARTICLES * 3];
groupshared FPosedCollider gsColliders[CLOTH_MAX_COLLIDERS];

float3 GetPosition(uint i) { return float3(gsPosition[i * 3u], gsPosition[i * 3u + 1u], gsPosition[i * 3u + 2u]); }
float3 GetBefore(uint i)   { return float3(gsBefore[i * 3u], gsBefore[i * 3u + 1u], gsBefore[i * 3u + 2u]); }

void SetPosition(uint i, float3 P)
{
    gsPosition[i * 3u]      = P.x;
    gsPosition[i * 3u + 1u] = P.y;
    gsPosition[i * 3u + 2u] = P.z;
}

void SetBefore(uint i, float3 P)
{
    gsBefore[i * 3u]      = P.x;
    gsBefore[i * 3u + 1u] = P.y;
    gsBefore[i * 3u + 2u] = P.z;
}

float3 TransformPoint(FTransform3x4 M, float3 P)
{
    return float3(dot(M.Row0, float4(P, 1.0)), dot(M.Row1, float4(P, 1.0)), dot(M.Row2, float4(P, 1.0)));
}

float3 TransformDirection(FTransform3x4 M, float3 D)
{
    return float3(dot(M.Row0.xyz, D), dot(M.Row1.xyz, D), dot(M.Row2.xyz, D));
}

// Where the instance seems to have been for cloth that is left behind by a part of its movement.
FTransform3x4 LagBehind(FTransform3x4 Now, FTransform3x4 Before, float Part)
{
    float3x4 Between = lerp(float3x4(Now.Row0, Now.Row1, Now.Row2), float3x4(Before.Row0, Before.Row1, Before.Row2), Part);
    // The axes get back the length that blending two turns takes from them, or the cloth would shrink a little every frame.
    for (uint Axis = 0u; Axis < 3u; ++Axis)
    {
        const float Full  = length(float3(Now.Row0[Axis], Now.Row1[Axis], Now.Row2[Axis]));
        const float Short = length(float3(Between[0][Axis], Between[1][Axis], Between[2][Axis]));
        const float Grow  = Full / max(Short, 1e-9);
        Between[0][Axis] *= Grow;
        Between[1][Axis] *= Grow;
        Between[2][Axis] *= Grow;
    }

    FTransform3x4 Out;
    Out.Row0 = Between[0];
    Out.Row1 = Between[1];
    Out.Row2 = Between[2];
    return Out;
}

FBoneTransform BoneOf(FClothInstance Instance, uint Bone)
{
    return Bones().GetAligned(min(Instance.BoneOffset + Bone, Bones().Count - 1u));
}

FSkinRows PoseParticle(FClothInstance Instance, FClothParticle Particle)
{
    const uint4 Joints = Particle.Bones;
    return BlendSkinRows(BoneOf(Instance, Joints.x), BoneOf(Instance, Joints.y), BoneOf(Instance, Joints.z), BoneOf(Instance, Joints.w),
                         unpack_u8u32(Particle.Weights) / float4(255.0));
}

// Placement is where the instance is taken to be, for colliders that follow its bones.
FPosedCollider PoseCollider(FClothInstance Instance, FTransform3x4 Placement, FClothCollider Collider)
{
    float3 Center = Collider.Center;
    float3 X = RotateByQuat(Collider.Rotation, float3(1.0, 0.0, 0.0));
    float3 Y = RotateByQuat(Collider.Rotation, float3(0.0, 1.0, 0.0));
    float3 Z = RotateByQuat(Collider.Rotation, float3(0.0, 0.0, 1.0));
    if (Collider.Bone != kFollowsNothing)
    {
        const FSkinRows Rows = UnpackBoneRows(BoneOf(Instance, Collider.Bone));
        Center = TransformPoint(Placement, TransformPoint(Rows, Center));
        X = TransformDirection(Placement, TransformDirection(Rows, X));
        Y = TransformDirection(Placement, TransformDirection(Rows, Y));
        Z = TransformDirection(Placement, TransformDirection(Rows, Z));
    }

    const float3 Scale = max(float3(length(X), length(Y), length(Z)), 1e-6);
    FPosedCollider Out;
    Out.Center  = Center;
    Out.Radius  = Collider.Radius * pow(Scale.x * Scale.y * Scale.z, 1.0 / 3.0);
    Out.AxisX   = X / Scale.x;
    Out.AxisY   = Y / Scale.y;
    Out.AxisZ   = Z / Scale.z;
    Out.ExtentX = Collider.HalfExtent.x * Scale.x;
    Out.ExtentY = Collider.HalfExtent.y * Scale.y;
    Out.ExtentZ = Collider.HalfExtent.z * Scale.z;
    return Out;
}

// Moves P out of the collider if it is closer than Margin, and holds it back along the surface by Friction.
void Collide(FPosedCollider C, float Margin, float Friction, float3 Before, inout float3 P)
{
    const float3 Offset = P - C.Center;
    const float3 Local  = float3(dot(Offset, C.AxisX), dot(Offset, C.AxisY), dot(Offset, C.AxisZ));
    const float3 Extent = float3(C.ExtentX, C.ExtentY, C.ExtentZ);
    const float3 Out    = Local - clamp(Local, -Extent, Extent);
    const float  OutSq  = dot(Out, Out);
    const float  Keep   = C.Radius + Margin;
    if (OutSq >= Keep * Keep)
    {
        return;
    }

    float3 LocalNormal;
    float  Depth;
    if (OutSq > 1e-12)
    {
        const float Distance = sqrt(OutSq);
        LocalNormal = Out / Distance;
        Depth       = Keep - Distance;
    }
    else
    {
        // Inside the box itself, so it leaves by the nearest face.
        const float3 ToFace = Extent - abs(Local);
        const float  Least  = min(ToFace.x, min(ToFace.y, ToFace.z));
        const float3 Face   = ToFace.x == Least ? float3(1.0, 0.0, 0.0) : (ToFace.y == Least ? float3(0.0, 1.0, 0.0) : float3(0.0, 0.0, 1.0));
        LocalNormal = Face * select(Local < 0.0, float3(-1.0), float3(1.0));
        Depth       = Keep + Least;
    }

    const float3 Normal = C.AxisX * LocalNormal.x + C.AxisY * LocalNormal.y + C.AxisZ * LocalNormal.z;
    P += Normal * Depth;

    const float3 Moved = P - Before;
    const float3 Slide = Moved - Normal * dot(Moved, Normal);
    P -= Slide * min(1.0, Friction * Depth / max(length(Slide), 1e-6));
}

void SolveDistance(FClothConstraint C, uint NumPinned, float RestScale, float Strength)
{
    const float WeightA = C.A < NumPinned ? 0.0 : 1.0;
    const float WeightB = C.B < NumPinned ? 0.0 : 1.0;
    const float3 A = GetPosition(C.A);
    const float3 B = GetPosition(C.B);
    const float3 Along  = B - A;
    const float  Length = length(Along);
    if (WeightA + WeightB == 0.0 || Length < 1e-6)
    {
        return;
    }

    const float3 Fix = Along * ((Length - C.Rest * RestScale) / Length * Strength / (WeightA + WeightB));
    if (WeightA != 0.0)
    {
        SetPosition(C.A, A + Fix);
    }
    if (WeightB != 0.0)
    {
        SetPosition(C.B, B - Fix);
    }
}

// The direction the cloth faces around a particle, as long as twice the area there.
float3 SumFans(FClothHeader* Cloth, FClothParticle Particle, uint i)
{
    const float3 P = GetPosition(i);
    float3 Sum = float3(0.0);
    for (uint f = 0u; f < Particle.NumFans; ++f)
    {
        const FClothFan Fan = Cloth.Fans[Particle.FirstFan + f];
        Sum += cross(GetPosition(Fan.B) - P, GetPosition(Fan.C) - P);
    }
    return Sum;
}

// Three perpendicular directions the cloth carries with it, false where it folded to nothing.
bool GetFrame(FClothHeader* Cloth, FClothParticle Particle, uint i, out float3 X, out float3 Y, out float3 Z)
{
    X = float3(1.0, 0.0, 0.0);
    Y = float3(0.0, 1.0, 0.0);
    Z = SumFans(Cloth, Particle, i);
    const float LengthZ = length(Z);
    if (!(LengthZ > 1e-12))
    {
        return false;
    }
    Z /= LengthZ;

    const float3 Heading = GetPosition(Particle.Heading) - GetPosition(i);
    X = Heading - Z * dot(Heading, Z);
    const float LengthX = length(X);
    if (!(LengthX > 1e-6))
    {
        return false;
    }
    X /= LengthX;
    Y  = cross(Z, X);
    return true;
}

// From the rows of a rotation matrix, always dividing by its largest component.
float4 QuatFromRows(float3 R0, float3 R1, float3 R2)
{
    const float4 Squares = 1.0 + float4(R0.x - R1.y - R2.z, R1.y - R0.x - R2.z, R2.z - R0.x - R1.y, R0.x + R1.y + R2.z);
    const float  Most    = max(max(Squares.x, Squares.y), max(Squares.z, Squares.w));
    float4 Q;
    if (Most == Squares.w)
    {
        Q = float4(R2.y - R1.z, R0.z - R2.x, R1.x - R0.y, Most);
    }
    else if (Most == Squares.x)
    {
        Q = float4(Most, R0.y + R1.x, R0.z + R2.x, R2.y - R1.z);
    }
    else if (Most == Squares.y)
    {
        Q = float4(R0.y + R1.x, Most, R1.z + R2.y, R0.z - R2.x);
    }
    else
    {
        Q = float4(R0.z + R2.x, R1.z + R2.y, Most, R1.x - R0.y);
    }
    return normalize(Q);
}

// What the wind adds to a particle's speed each second, pushing on the side of the cloth it meets.
float3 WindAcceleration(float3 RenderPosition, float3 P, float3 Velocity, float3 Facing, float Scale)
{
    const float Size = length(Facing);
    if (Scale <= 0.0 || !(Size > 1e-12))
    {
        return float3(0.0);
    }

    const float3 Wind = SampleGlobalWind(RenderPosition + P).Velocity;
    const float3 At   = RenderToWorld(RenderPosition + P);
    const float  Time = Scene().Time;
    const float  Eddy = sin(dot(At, float3(2.1, 1.3, 1.7)) - Time * 6.3) * 0.5 + sin(dot(At, float3(-3.7, 4.9, 2.3)) - Time * 10.1) * 0.3;
    const float3 Air  = Wind * (1.0 + 0.6 * Eddy) - Velocity;

    const float3 Normal = Facing / Size;
    return Normal * (dot(Air, Normal) * kAirDrag * Scale);
}

[shader("compute")]
[numthreads(CLOTH_LANES, 1, 1)]
void ComputeMain(uint3 Group : SV_GroupID, uint Lane : SV_GroupIndex)
{
    // Everything read up to the first barrier is the same for the whole group, so leaving early strands nobody.
    if (!Pass().Jobs.Contains(Group.x))
    {
        return;
    }
    const FClothJob      Job      = Pass().Jobs.Get(Group.x);
    const FClothInstance Instance = Pass().Instances.Get(Job.Instance);

    FMeshletHeader* Header = MeshletHeaderAt(Instance.MeshletHeaderSlot);
    if (!Header.bCloth || Bones().Count == 0u || uint64_t(Header.Cloth) != uint64_t(Instance.Cloth) || Job.Piece >= Header.Cloth.NumPieces)
    {
        return;
    }
    FClothHeader*     Cloth     = Header.Cloth;
    const FClothPiece Piece     = Cloth.Pieces[Job.Piece];
    FClothParticle*   Particles = Cloth.Particles + Piece.FirstParticle;
    const uint NumParticles = min(Piece.NumParticles, (uint)CLOTH_MAX_PARTICLES);

    const uint PrevVertex = Instance.PrevVertex + Piece.FirstParticle;
    const uint NextVertex = Instance.NextVertex + Piece.FirstParticle;
    const bool bRestart   = Pass().Vertices.Get(PrevVertex).Stamp != Instance.Stamp;

    const float DeltaTime = min(Pass().DeltaTime, float(kMaxSteps) / kStepRate);
    const uint  NumSteps  = bRestart ? kSettleSteps : min((uint)ceil(DeltaTime * kStepRate), kMaxSteps);
    const float Step      = bRestart ? kSettleStep : DeltaTime / max(float(NumSteps), 1.0);

    // A frame too long to simulate whole leaves the cloth behind by only as much of the movement.
    const float         Lag    = bRestart ? 0.0 : Job.Inertia * min(1.0, DeltaTime / max(Pass().DeltaTime, 1e-6));
    const FTransform3x4 Follow = LagBehind(Instance.LocalToSim, Instance.PrevToSim, Lag);

    // Skeletons can be scaled against the mesh they carry, and the fabric is as long as they make it.
    const FSkinRows First = PoseParticle(Instance, Particles[0]);
    const float RestScale = pow(abs(determinant(float3x3(First.R0.xyz, First.R1.xyz, First.R2.xyz))
                                  * determinant(float3x3(Instance.LocalToSim.Row0.xyz, Instance.LocalToSim.Row1.xyz, Instance.LocalToSim.Row2.xyz))), 1.0 / 3.0);

    float3 From[kOwnedParticles];
    float3 To[kOwnedParticles];
    float3 Velocity[kOwnedParticles];
    float3 Push[kOwnedParticles];

    for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
    {
        const uint   Own  = i / CLOTH_LANES;
        const float3 Rest = Particles[i].Position;
        const float3 Now  = TransformPoint(Instance.LocalToSim, TransformPoint(PoseParticle(Instance, Particles[i]), Rest));
        const FClothVertex Prev = Pass().Vertices.Get(PrevVertex + i);

        To[Own]       = Now;
        From[Own]     = bRestart ? Now : TransformPoint(Follow, Prev.Skinned);
        Velocity[Own] = bRestart ? float3(0.0) : Prev.Velocity;
        Push[Own]     = float3(0.0);

        const float3 P = bRestart ? Now : TransformPoint(Follow, Prev.Position);
        SetPosition(i, P);
        SetBefore(i, P - Velocity[Own] * Step);
    }

    const uint WorldColliders = (Job.Flags & CLOTH_JOB_WORLD_COLLISION) != 0u ? Instance.NumColliders : Instance.NumBodyColliders;
    const uint NumColliders   = min(WorldColliders, (uint)CLOTH_MAX_COLLIDERS);
    GroupMemoryBarrierWithGroupSync();

    // Forces change little within a frame, so they are found once and spread over its steps.
    for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
    {
        const uint   Own    = i / CLOTH_LANES;
        const float3 Facing = SumFans(Cloth, Particles[i], i);
        Push[Own] = Pass().Gravity * Job.GravityScale + Instance.Force
                  + WindAcceleration(Instance.RenderPosition, GetPosition(i), Velocity[Own], Facing, Job.WindScale);
    }
    GroupMemoryBarrierWithGroupSync();

    const float Steps240 = Step * kStepRate;
    const float Stretch  = 1.0 - pow(1.0 - saturate(Job.StretchStiffness), Steps240);
    const float Bend     = 1.0 - pow(1.0 - saturate(Job.BendStiffness), Steps240);
    // Full damping stops it within a few hundredths of a second.
    const float Keep     = pow(1.0 - 0.99 * saturate(Job.Damping), Step * 20.0);

    for (uint s = 0u; s < NumSteps; ++s)
    {
        const float Along = float(s + 1u) / float(NumSteps);
        // The body moves through the frame with its cloth, or a leg could land on the far side of a skirt in one jump.
        if (Lane < NumColliders)
        {
            const FTransform3x4 Placement = LagBehind(Instance.LocalToSim, Instance.PrevToSim, Lag * (1.0 - Along));
            gsColliders[Lane] = PoseCollider(Instance, Placement, Pass().Colliders.Get(Instance.FirstCollider + Lane));
        }
        for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
        {
            const uint   Own = i / CLOTH_LANES;
            const float3 P   = GetPosition(i);
            float3 Next = lerp(From[Own], To[Own], Along);
            if (i >= Piece.NumPinned)
            {
                float3      Moved = (P - GetBefore(i)) * Keep + Push[Own] * (Step * Step);
                const float Speed = length(Moved);
                Moved *= min(1.0, kMaxSpeed * Step / max(Speed, 1e-9));
                Next = P + Moved;
            }
            SetBefore(i, P);
            SetPosition(i, Next);
        }
        GroupMemoryBarrierWithGroupSync();

        for (uint Solve = 0u; Solve < kSolves; ++Solve)
        {
            for (uint b = 0u; b < Piece.NumBatches; ++b)
            {
                const FClothBatch Batch    = Cloth.Batches[Piece.FirstBatch + b];
                const float       Strength = b < Piece.NumStretchBatches ? Stretch : Bend;
                for (uint c = Lane; c < Batch.Count; c += CLOTH_LANES)
                {
                    SolveDistance(Cloth.Constraints[Batch.First + c], Piece.NumPinned, RestScale, Strength);
                }
                GroupMemoryBarrierWithGroupSync();
            }
        }

        // Pins hold still from here to the end of the step, so reading one that another lane owns is safe.
        for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
        {
            if (i < Piece.NumPinned)
            {
                continue;
            }
            const uint Own = i / CLOTH_LANES;
            float3     P   = GetPosition(i);

            const float3 Pin      = GetPosition(Particles[i].Tether);
            const float3 FromPin  = P - Pin;
            const float  Farthest = Particles[i].TetherLength * RestScale;
            P = Pin + FromPin * min(1.0, Farthest / max(length(FromPin), 1e-9));

            const float Looseness = Particles[i].Looseness;
            if (Looseness < 1.0)
            {
                const float3 Home  = lerp(From[Own], To[Own], Along);
                const float3 Drift = P - Home;
                P = Home + Drift * min(1.0, Looseness * Job.MaxDrift / max(length(Drift), 1e-9));
            }

            const float3 Before = GetBefore(i);
            for (uint c = 0u; c < NumColliders; ++c)
            {
                Collide(gsColliders[c], Job.Thickness, Job.Friction, Before, P);
            }
            SetPosition(i, P);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if ((Job.Flags & CLOTH_JOB_SELF_COLLISION) != 0u)
    {
        // Layers meet between particles as well as at them, so they keep apart by most of the spacing.
        const float Apart = max(2.0 * Job.Thickness, 0.75 * Piece.Spacing * RestScale);
        for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
        {
            float3 Sum = float3(0.0);
            const float3 P = GetPosition(i);
            for (uint j = 0u; j < NumParticles && i >= Piece.NumPinned; ++j)
            {
                const float3 Between = P - GetPosition(j);
                const float  Sq      = dot(Between, Between);
                if (j == i || Sq >= Apart * Apart || Sq < 1e-12)
                {
                    continue;
                }
                const float3 AtRest = (Particles[i].Position - Particles[j].Position) * RestScale;
                if (dot(AtRest, AtRest) > Apart * Apart * 1.5)
                {
                    const float Distance = sqrt(Sq);
                    Sum += Between * ((Apart - Distance) / Distance * (j < Piece.NumPinned ? 1.0 : 0.5));
                }
            }
            Push[i / CLOTH_LANES] = Sum;
        }
        GroupMemoryBarrierWithGroupSync();
        for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
        {
            // Both move, so being pushed apart adds no speed.
            const float3 Sum = Push[i / CLOTH_LANES];
            SetPosition(i, GetPosition(i) + Sum);
            SetBefore(i, GetBefore(i) + Sum);
        }
        GroupMemoryBarrierWithGroupSync();
    }

    for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
    {
        const uint Own = i / CLOTH_LANES;
        float3 P = GetPosition(i);
        float3 V = NumSteps != 0u ? (P - GetBefore(i)) / Step : Velocity[Own];

        // Written so that a position that is no number fails it too.
        const bool bSane = dot(P - To[Own], P - To[Own]) < 1e8 && dot(V, V) < 1e8;
        if (i < Piece.NumPinned || !bSane)
        {
            P = To[Own];
            V = float3(0.0);
        }
        Velocity[Own] = V;
        SetPosition(i, TransformDirection(Instance.SimToLocal, P));
    }
    GroupMemoryBarrierWithGroupSync();

    float3 SimX[kOwnedParticles];
    float3 SimY[kOwnedParticles];
    float3 SimZ[kOwnedParticles];
    bool   bFramed[kOwnedParticles];
    for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
    {
        const uint Own = i / CLOTH_LANES;
        bFramed[Own] = GetFrame(Cloth, Particles[i], i, SimX[Own], SimY[Own], SimZ[Own]);
        From[Own]    = GetPosition(i);
    }
    GroupMemoryBarrierWithGroupSync();

    // The same frames again where the bones alone would have put the cloth, which its turning is measured from.
    for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
    {
        const uint Own = i / CLOTH_LANES;
        To[Own] = TransformDirection(Instance.SimToLocal, To[Own]);
        SetPosition(i, To[Own]);
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint i = Lane; i < NumParticles; i += CLOTH_LANES)
    {
        const uint Own = i / CLOTH_LANES;
        float4 Turn = float4(0.0, 0.0, 0.0, 1.0);
        float3 X, Y, Z;
        // A pin never turns, so cloth meets the rest of the mesh without a seam.
        if (i >= Piece.NumPinned && GetFrame(Cloth, Particles[i], i, X, Y, Z) && bFramed[Own])
        {
            Turn = QuatFromRows(SimX[Own].x * X + SimY[Own].x * Y + SimZ[Own].x * Z,
                                SimX[Own].y * X + SimY[Own].y * Y + SimZ[Own].y * Z,
                                SimX[Own].z * X + SimY[Own].z * Y + SimZ[Own].z * Z);
        }

        const uint2 Packed = PackSnorm4(Turn);
        FClothVertex Out;
        Out.Position   = From[Own];
        Out.RotationXY = Packed.x;
        Out.Skinned    = To[Own];
        Out.RotationZW = Packed.y;
        Out.Velocity   = Velocity[Own];
        Out.Stamp      = Instance.Stamp;
        Pass().Vertices.Set(NextVertex + i, Out);
    }
}
