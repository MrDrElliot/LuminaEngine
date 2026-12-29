#include <gtest/gtest.h>

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <Recast.h>

#include "Containers/StaticArray.h"
#include "Containers/Vector.h"

using namespace Lumina;

namespace
{
    constexpr float kCell = 0.2f;
    constexpr int kCells = 44;
    constexpr unsigned short kGroundHeight = 30;

    // Flat ground a little off the test triangle's corners, so its middle needs a height sample.
    struct FFlatGround
    {
        rcContext Context{ false };
        rcHeightfield* Solid = rcAllocHeightfield();
        rcCompactHeightfield* Compact = rcAllocCompactHeightfield();

        FFlatGround()
        {
            const float Min[3] = { 0.0f, 0.0f, 0.0f };
            const float Max[3] = { kCells * kCell, 20.0f, kCells * kCell };
            EXPECT_TRUE(rcCreateHeightfield(&Context, *Solid, kCells, kCells, Min, Max, kCell, kCell));
            for (int Z = 0; Z < kCells; ++Z)
            {
                for (int X = 0; X < kCells; ++X)
                {
                    EXPECT_TRUE(rcAddSpan(&Context, *Solid, X, Z, 0, kGroundHeight, RC_WALKABLE_AREA, 1));
                }
            }
            EXPECT_TRUE(rcBuildCompactHeightfield(&Context, 10, 4, *Solid, *Compact));
            for (int Index = 0; Index < Compact->spanCount; ++Index)
            {
                Compact->spans[Index].reg = 1;
            }
        }

        ~FFlatGround()
        {
            rcFreeCompactHeightfield(Compact);
            rcFreeHeightField(Solid);
        }

        // How many triangles the detail mesh gives one triangle whose corners are whole cells.
        int CountDetailTriangles(const TArray<unsigned short, 9>& Corners)
        {
            constexpr int kMaxCorners = 6;
            TVector<unsigned short> Corner(Corners.begin(), Corners.end());
            TVector<unsigned short> Polygon;
            Polygon.SetNum(kMaxCorners * 2, RC_MESH_NULL_IDX);
            Polygon[0] = 0;
            Polygon[1] = 1;
            Polygon[2] = 2;
            unsigned short Region = 1;
            unsigned short Flags = 1;
            unsigned char Area = RC_WALKABLE_AREA;

            rcPolyMesh Mesh{};
            Mesh.verts = Corner.GetData();
            Mesh.polys = Polygon.GetData();
            Mesh.regs = &Region;
            Mesh.flags = &Flags;
            Mesh.areas = &Area;
            Mesh.nverts = 3;
            Mesh.npolys = 1;
            Mesh.maxpolys = 1;
            Mesh.nvp = kMaxCorners;
            rcVcopy(Mesh.bmin, Compact->bmin);
            rcVcopy(Mesh.bmax, Compact->bmax);
            Mesh.cs = kCell;
            Mesh.ch = kCell;
            Mesh.maxEdgeError = 1.3f;

            rcPolyMeshDetail* Detail = rcAllocPolyMeshDetail();
            const bool bBuilt = rcBuildPolyMeshDetail(&Context, Mesh, *Compact, 1.2f, 0.2f, *Detail);
            const int Triangles = bBuilt ? static_cast<int>(Detail->meshes[3]) : -1;
            rcFreePolyMeshDetail(Detail);

            // The mesh borrows its arrays from here, and its destructor would free them.
            Mesh.verts = nullptr;
            Mesh.polys = nullptr;
            Mesh.regs = nullptr;
            Mesh.flags = nullptr;
            Mesh.areas = nullptr;
            return Triangles;
        }
    };
}

TEST(NavMeshDetail, APolygonWoundBackwardsStillGetsTriangles)
{
    FFlatGround Ground;
    EXPECT_GT(Ground.CountDetailTriangles({ 28, 20, 2, 0, 27, 0, 40, 18, 26 }), 0);
    EXPECT_GT(Ground.CountDetailTriangles({ 40, 18, 26, 0, 27, 0, 28, 20, 2 }), 0);
}

TEST(NavMeshDetail, APolygonBakedWithNoDetailTrianglesCanBeQueried)
{
    constexpr int kMaxCorners = 6;
    const unsigned short Corners[] = { 0, 5, 0, 0, 5, 40, 40, 5, 40, 40, 5, 0 };
    const unsigned short Polygon[kMaxCorners * 2] = { 0, 1, 2, 3, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff };
    const unsigned short Flags = 1;
    const unsigned char Area = 0;
    // The polygon's four corners count as detail vertices, and there are no triangles between them.
    const unsigned int EmptyDetail[4] = { 0, 4, 0, 0 };
    const float DetailCorners[12] = { 0, 1, 0, 0, 1, 8, 8, 1, 8, 8, 1, 0 };
    const unsigned char NoTriangles[4] = {};

    dtNavMeshCreateParams Params{};
    Params.verts = Corners;
    Params.vertCount = 4;
    Params.polys = Polygon;
    Params.polyFlags = &Flags;
    Params.polyAreas = &Area;
    Params.polyCount = 1;
    Params.nvp = kMaxCorners;
    Params.detailMeshes = EmptyDetail;
    Params.detailVerts = DetailCorners;
    Params.detailVertsCount = 4;
    Params.detailTris = NoTriangles;
    Params.bmax[0] = Params.bmax[2] = 40 * kCell;
    Params.bmax[1] = 4.0f;
    Params.walkableHeight = 2.0f;
    Params.walkableRadius = 0.4f;
    Params.walkableClimb = 0.4f;
    Params.cs = kCell;
    Params.ch = kCell;
    Params.buildBvTree = true;

    unsigned char* Data = nullptr;
    int Size = 0;
    ASSERT_TRUE(dtCreateNavMeshData(&Params, &Data, &Size));
    dtNavMesh Mesh;
    ASSERT_TRUE(dtStatusSucceed(Mesh.init(Data, Size, DT_TILE_FREE_DATA)));
    dtNavMeshQuery Query;
    ASSERT_TRUE(dtStatusSucceed(Query.init(&Mesh, 64)));

    const dtQueryFilter Filter;
    const float Extents[3] = { 3.0f, 3.0f, 3.0f };
    const float Outside[3] = { 9.0f, 1.0f, 4.0f };
    const float Inside[3] = { 4.0f, 1.0f, 4.0f };
    dtPolyRef Found = 0;
    float Nearest[3] = {};
    ASSERT_TRUE(dtStatusSucceed(Query.findNearestPoly(Outside, Extents, &Filter, &Found, Nearest)));
    EXPECT_NE(Found, 0u);
    EXPECT_NEAR(Nearest[0], 8.0f, 0.001f);
    EXPECT_NEAR(Nearest[1], 1.0f, 0.001f);
    EXPECT_NEAR(Nearest[2], 4.0f, 0.001f);

    ASSERT_TRUE(dtStatusSucceed(Query.findNearestPoly(Inside, Extents, &Filter, &Found, Nearest)));
    EXPECT_NE(Found, 0u);
    EXPECT_NEAR(Nearest[1], 1.0f, 0.001f);
}
