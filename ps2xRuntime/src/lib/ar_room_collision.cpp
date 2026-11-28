// [arroom] AR room collision: the arena's collision world is replaced by the player's real room.
//
// The room is Mario Tabletop's detailed scan (aether-room-play.bin, 'ARP1': anchor-local OpenXR triangles,
// counter-clockwise seen from the open side). It is written once into the guest's extra RAM (above the 32 MB the
// game sees) in BT3's own collision-mesh format, and every frame each arena cell is pointed at it with its object
// list emptied. The game's collision code then runs unchanged against the room: landing on the desk, crashing into
// the monitor, bouncing off the PC -- with the game's own reactions.
//
// BT3 collision, read out of SLUS_216.78 (2026-10-20):
//   stage header  *(gp-0x5690): +0x38 cell count (10 x 10), +0x3C cells (64 bytes each)
//   cell          +0x04 ground mesh, +0x14 object count, +0x18 object list; +0x20/+0x28 centre x/z, +0x30/+0x38 half size
//   pool          *(gp-0x56E0) = the stage file; mesh offsets are in WORDS from it
//   mesh header   +0x00 node count, +0x04 triangle count, +0x08 0, +0x0C node / +0x10 triangle / +0x14 vertex offset,
//                 +0x18 AABB min xyz, +0x24 AABB max xyz  (0x30 bytes)
//   vertex        x, y, z, 1 (16 bytes)
//   triangle      flags (0x10000002 = terrain), i0, i1, i2, n.xyz, d  (32 bytes); n = normalize(cross(v1-v0, v2-v0))
//                 points to the open side, d = n . v0
//   BVH node      AABB min xyz, max xyz, +0x18 left child | triangle, +0x1C right child | -1 = leaf  (32 bytes), root 0
//   walkers       0x231768 / 0x231670 (tree), leaf test FUN_001b1900 -> 0x236228 (sphere vs triangle)
// Game space: up = -y, a fighter is ~12 units tall; the arena centre is the origin.
//
// Environment:
//   PS2X_AR_SCAN=<path>          the ARP1 file (off when unset)
//   PS2X_AR_UNITS_PER_M=<f>      game units per metre (default 59: a 20 cm fighter)
//   PS2X_AR_ORIGIN=x,y,z         room point (metres, y-up room space) that becomes the arena centre (default: the desk)
//   PS2X_AR_YAW=<deg>            arena rotation about up
//   PS2X_AR_ANCHOR_UP=z|y        which anchor-local axis is up (default z; the headset build passes the anchor pose)
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

void arRoomAddMesh(const float *roomTris, size_t count);   // [armesh] (defined below; ar_xr.cpp feeds it)
void arRoomAddFurniture(const float *boxes, size_t count);   // [arfurn]
extern "C" const char *ps2xExeDirC();   // main.cpp
bool arRoomFightLive();                   // [arover] below: false once the fight is decided (result, menus)
extern std::atomic<uint32_t> g_bt3StateLive;   // ps2_runtime.cpp: the game's screen state (menus, fights)

namespace
{
    constexpr uint32_t kGp = 0x304270u;
    constexpr uint32_t kMeshAddr = 0x02000000u;   // extra RAM: the game never addresses above 32 MB (128 MB backing store)
    constexpr uint32_t kMeshLimit = 0x07F00000u;
    constexpr uint32_t kTerrainFlags = 0x10000002u;

    struct V3 { float x, y, z; };
    V3 sub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    V3 cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
    float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    // room (metres, y up) -> game: centred on the origin, turned about up, scaled, (x, y, z) -> (x, -y, -z)
    V3 toGameP(V3 p, V3 origin, float cy, float sy, float s) { const V3 r{ p.x - origin.x, p.y - origin.y, p.z - origin.z }; return { (cy * r.x + sy * r.z) * s, -r.y * s, -(-sy * r.x + cy * r.z) * s }; }

    // flags: the game's own triangle flags (the stage's ground behind the portal), 0 = the room's (ground / rock);
    // stage: a triangle of the arena itself (never a room wall, never in the occluder or the placement ray)
    struct Tri { uint32_t i[3]; V3 n; float d; uint32_t flags = 0; bool stage = false, layout = false; };   // layout: a Space Setup wall / floor / ceiling
    struct Node { float mn[3], mx[3]; int32_t a, b; };

    struct Room
    {
        bool tried = false, ready = false;
        bool noFloor = false;      // ready (placed: the room <-> game mapping holds) but nothing to stand on yet
        std::vector<V3> verts;     // game space, welded, shared by every cell mesh
        std::vector<Tri> tris;     // all room triangles
        std::vector<std::array<float, 6>> box;   // per triangle AABB
        std::vector<V3> cen;       // per triangle centroid
        std::vector<Node> nodes;   // scratch: the cell mesh being built
        float mn[3], mx[3];        // room AABB
        uint32_t written = 0;      // stage file the meshes were linked for (0 = not yet)
        std::vector<uint32_t> cellMesh;   // guest address of each cell's ground mesh
        std::vector<uint32_t> cellObjects;   // guest address of each cell's object list (0 = none)
        std::vector<uint32_t> cellObjCount;  // its entry count
        std::vector<uint32_t> roomEntries;   // [arportal] the room object's entries (their state index is patched)
        size_t roomVerts = 0, roomTris = 0;  // [arportal] the room's own part; the stage's ground is appended after it
        uint32_t stateRec[20] = {};       // the room object's state record (restored every frame)
        uint32_t stateAddr = 0, stateIdx = 0;
        std::string anchor;               // the scan's anchor UUID text
        V3 origin{ 0, 0, 0 }; float scale = 59.0f, yaw = 0.0f;   // the game <-> room mapping
        bool aligned = false;             // the scan was fitted onto the Space Setup room
    } g_room;

    // [arlayout] the headset's Space Setup planes (room space), handed over by the XR thread; and the arena centre a
    // rebuild must keep (the spot picked with the controller)
    std::mutex g_layoutMx; std::vector<V3> g_layout; bool g_layoutNew = false;
    bool g_layoutFresh = false;   // [aroutdoor] under g_layoutMx: the new layout is another place (arRoomReplaceLayout)
    std::vector<V3> g_mesh; bool g_meshNew = false;   // [armesh] under g_layoutMx
    std::vector<float> g_furn;                         // [arfurn] Space Setup furniture boxes (11 floats each), under g_layoutMx
    bool g_haveOriginOverride = false; V3 g_originOverride{ 0, 0, 0 }; bool g_overrideAligned = false; bool g_overridePicked = false;
    bool g_haveScanFloor = false; float g_scanFloorH = 0.0f;   // the scan's floor level (room y), found once
    // [arlog] room geometry in the log only with PS2X_AR_ROOMLOG=1 (testers send bt3.log; nothing of the room to disk unasked)
    bool roomLog() { static const bool s = [](){ const char *v = std::getenv("PS2X_AR_ROOMLOG"); return v && v[0] == '1'; }(); return s; }
    bool g_deskFound = false;   // [ardesk] findDesk found a table-high surface (else its point is not a desk)
    // [ardesk] the middle of the room's upward triangles from 'first' on (the Space Setup floor): where the fight starts
    // in a room with no table -- on the floor, not in the air (release audit 31.10.: a bedroom without a table started
    // the fight 0.55 m up, at the frame's origin, possibly behind a wall)
    bool floorCentre(const std::vector<V3> &pts, size_t first, V3 &out)
    {
        V3 sum{ 0, 0, 0 }; float w = 0.0f;
        for (size_t t = first; t + 2 < pts.size(); t += 3)
        {
            const V3 nn = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(nn, nn));
            if (!(l > 0.0f) || nn.y / l < 0.9f) continue;
            const float lowest = std::min({ pts[t].y, pts[t + 1].y, pts[t + 2].y });
            if (g_haveScanFloor && lowest > g_scanFloorH + 0.1f) continue;   // floors only, not the tops of furniture
            for (int k = 0; k < 3; ++k) { sum.x += pts[t + k].x * l; sum.y += pts[t + k].y * l; sum.z += pts[t + k].z * l; }
            w += 3.0f * l;
        }
        if (!(w > 0.0f)) return false;
        out = { sum.x / w, sum.y / w, sum.z / w };
        return true;
    }
    // [ardesk] the most open spot of the floor near 'centre': inside the walls (the Space Setup planes from 'first' on;
    // four-ray parity, an L-shaped room's middle can be outside) and as far as possible from every wall and every piece of
    // furniture (boxes of 11 floats, see arRoomAddFurniture) -- the start points stand ~1.3 m either side of it. The
    // middle of the floor's rectangle could be outside the room or inside a solid object.
    bool openFloorSpot(const std::vector<V3> &pts, size_t first, const std::vector<float> &furn, const V3 &centre, V3 &out, float &clear)
    {
        struct Seg { float ax, az, bx, bz; };
        std::vector<Seg> segs;
        {   // the walls' foot lines: the vertical triangles, merged per plane, as their extent along the wall
            struct Acc { float nx, nz, d, t0, t1; };
            std::vector<Acc> acc;
            for (size_t t = first; t + 2 < pts.size(); t += 3)
            {
                const V3 nn = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(nn.x * nn.x + nn.z * nn.z);
                if (!(l > 1e-6f) || std::fabs(nn.y) > 0.5f * std::sqrt(dot(nn, nn))) continue;
                const float nx = nn.x / l, nz = nn.z / l, d = nx * pts[t].x + nz * pts[t].z;
                float t0 = 1e9f, t1 = -1e9f;
                for (int k = 0; k < 3; ++k) { const float u = -nz * pts[t + k].x + nx * pts[t + k].z; t0 = std::min(t0, u); t1 = std::max(t1, u); }
                bool merged = false;
                for (Acc &a : acc)
                    if (std::fabs(a.nx - nx) < 0.02f && std::fabs(a.nz - nz) < 0.02f && std::fabs(a.d - d) < 0.03f) { a.t0 = std::min(a.t0, t0); a.t1 = std::max(a.t1, t1); merged = true; break; }
                if (!merged) acc.push_back({ nx, nz, d, t0, t1 });
            }
            for (const Acc &a : acc)
                segs.push_back({ a.nx * a.d - a.nz * a.t0, a.nz * a.d + a.nx * a.t0, a.nx * a.d - a.nz * a.t1, a.nz * a.d + a.nx * a.t1 });
        }
        if (segs.size() < 3) return false;
        float mnx = 1e9f, mxx = -1e9f, mnz = 1e9f, mxz = -1e9f;
        for (const Seg &s : segs) { mnx = std::min({ mnx, s.ax, s.bx }); mxx = std::max({ mxx, s.ax, s.bx }); mnz = std::min({ mnz, s.az, s.bz }); mxz = std::max({ mxz, s.az, s.bz }); }
        auto segDist = [](float px, float pz, float ax, float az, float bx, float bz) {
            const float vx = bx - ax, vz = bz - az, l2 = vx * vx + vz * vz;
            float u = l2 > 1e-9f ? ((px - ax) * vx + (pz - az) * vz) / l2 : 0.0f; u = std::max(0.0f, std::min(1.0f, u));
            const float dx = px - (ax + u * vx), dz = pz - (az + u * vz); return std::sqrt(dx * dx + dz * dz); };
        auto inside = [&](float px, float pz) {   // four rays, the majority's parity (open niches break one ray)
            static const float kDir[4][2] = { { 1.0f, 0.013f }, { -0.011f, 1.0f }, { -1.0f, -0.017f }, { 0.019f, -1.0f } };
            int votes = 0;
            for (const auto &dv : kDir)
            {
                int hits = 0;
                for (const Seg &s : segs)
                {
                    const float ex = s.bx - s.ax, ez = s.bz - s.az, den = dv[0] * ez - dv[1] * ex;
                    if (std::fabs(den) < 1e-9f) continue;
                    const float wx = s.ax - px, wz = s.az - pz;
                    const float tr = (wx * ez - wz * ex) / den, ts = (wx * dv[1] - wz * dv[0]) / den;
                    if (tr > 0.0f && ts >= 0.0f && ts <= 1.0f) ++hits;
                }
                votes += hits & 1;
            }
            return votes >= 3; };
        auto inBox = [](const float *q, float px, float pz) {   // the footprint quad (its corners go round): all edges one side
            int pos = 0, neg = 0;
            for (int i = 0; i < 4; ++i)
            {
                const int j = (i + 1) & 3; const float c = (q[2 * j] - q[2 * i]) * (pz - q[2 * i + 1]) - (q[2 * j + 1] - q[2 * i + 1]) * (px - q[2 * i]);
                pos += c > 0.0f; neg += c < 0.0f;
            }
            return pos == 0 || neg == 0; };
        const float floorY = centre.y, step = std::max(0.1f, std::sqrt(std::max(0.0f, (mxx - mnx) * (mxz - mnz)) / 40000.0f));   // (<= ~40k cells)
        float best = -1.0f, bestD = 1e9f; V3 at = centre;
        for (float x = mnx + step * 0.5f; x < mxx; x += step)
            for (float z = mnz + step * 0.5f; z < mxz; z += step)
            {
                if (!inside(x, z)) continue;
                float c = 1e9f;
                for (const Seg &s : segs) c = std::min(c, segDist(x, z, s.ax, s.az, s.bx, s.bz));
                for (size_t b = 0; b + 11 <= furn.size() && c > 0.0f; b += 11)
                {
                    const float *q = &furn[b];
                    if (q[9] < floorY + 0.05f) continue;   // a rug: nothing to stand clear of
                    if (inBox(q, x, z)) { c = 0.0f; break; }
                    for (int i = 0; i < 4; ++i) { const int j = (i + 1) & 3; c = std::min(c, segDist(x, z, q[2 * i], q[2 * i + 1], q[2 * j], q[2 * j + 1])); }
                }
                const float dc = (x - centre.x) * (x - centre.x) + (z - centre.z) * (z - centre.z);
                if (c > best + 0.02f || (std::fabs(c - best) <= 0.02f && dc < bestD)) { best = c; bestD = dc; at = { x, floorY, z }; }
            }
        if (!(best > 0.0f)) return false;
        out = at; clear = best;
        return true;
    }
    std::vector<std::pair<V3, float>> g_shell;   // Space Setup planes in game space (normal into the room, d); empty = none / not convex
    // [arbounds] the room as volumes (room metres), for rooms the shell cannot hold (not convex) and for
    // furniture: fighters hung in the ceiling and inside tall objects -- one ceiling triangle, and side surfaces the
    // flat-tops room had dropped
    struct FootSeg { float ax, az, bx, bz, nx, nz; };   // a wall's foot line, n into the room
    struct Bounds
    {
        bool have = false; std::vector<FootSeg> walls; float floorY = 0.0f, ceilY = 1e9f;
        // furniture: a 5 cm height grid of the flat tops; under a top is solid
        float gx0 = 0.0f, gz0 = 0.0f, cell = 0.05f; int nx = 0, nz = 0; std::vector<float> top;   // -1e9 = free
        // the tops grouped into pieces (same height, touching); each piece is solid from its bottom to its top -- the
        // bottom is how far its sides reach down in the mesh: tall furniture reaches the floor; a beam, lamp or
        // shelf only its own thickness, a table its top (26.10.: "under a top is solid" made pillars of the beams)
        std::vector<int> region; std::vector<float> rTop, rBottom;
    } g_bounds;
    std::vector<V3> sides;   // the scan's / mesh's side triangles (room space), for the pieces' bottoms
    // [arscan] the whole mesh / scan as it sits in the room after the fit, in game space: shown by the scan wave at the
    // start of a fight (seamvk), so the player sees the room the fighters collide with
    std::vector<V3> visTris; std::vector<float> g_vis; std::atomic<uint32_t> g_visGen{ 0 };

    // [arportal] RETIRED -- the mod is the room mode. The portal mode
    // cut the room in two at a picked floor line, the game's arena life-size behind it. It can no longer be switched on
    // (PS2X_AR_PORTAL is not read); its branches below and in ps2_seamvk / the shaders are dead code, left in place
    // only because the shared shaders also draw the room mode -- to be taken out in a cleanup of its own.
    constexpr bool portalMode() { return false; }
    // [arsize] the fighters' size. One uniform scale for everything the game does -- the fighters, their moves, beams,
    // knockback, flight -- so combat stays in proportion at every size: PS2X_AR_UNITS_PER_M game units per real metre
    // (ar\start-ar.ps1 sets it from the AETHER AR window's "Fighter size"; default 59 = the 20 cm figure). A BT3 fighter
    // is ~11.8 units tall, so height (m) = 11.8 / units-per-metre. [arresize] It can change while the game runs: the
    // headset (Menu + right stick up / down) or the AETHER AR window (ar-size.request) asks, arRoomCollisionFrame applies it
    // through the same room rebuild as re-placing the arena -- no headset-session restart.
    constexpr float kFighterUnits = 11.8f;
    // the AETHER AR window's slider, in its order (27.11.: finer steps between; 20-30 cm on a desk, 40 cm and up on the floor)
    constexpr int kSizesCm[] = { 20, 25, 30, 40, 50, 60, 75, 90, 105, 120, 150, 180 };
    std::atomic<float> g_unitsPerM{ 0.0f };               // 0 = not read from the start settings yet
    std::atomic<int> g_sizeRequestCm{ 0 };                // a size asked for and not applied yet (0 = none)
    // [arresize] after a resize onto a desk (or to a new place): each fighter once to this size's start point around the
    // centre -- kept at their old spacing they walked off the desk and fought under the table (the 22.10. bug)
    std::atomic<bool> g_regroup[2] = { false, false };
    float unitsPerM()
    {
        float v = g_unitsPerM.load(std::memory_order_relaxed);
        if (v <= 0.0f)
        {
            const char *u = std::getenv("PS2X_AR_UNITS_PER_M");
            const float e = u && u[0] ? float(std::atof(u)) : 0.0f;
            v = e >= 3.0f && e <= 200.0f ? e : (portalMode() ? 7.0f : 59.0f);   // (out of range: the default)
            g_unitsPerM.store(v, std::memory_order_relaxed);
        }
        return v;
    }
    float fighterHeightM() { return kFighterUnits / unitsPerM(); }
    // the list entry nearest to the current size (the start setting can be any number: the nearest one counts)
    int sizeIndexNow()
    {
        const float cm = fighterHeightM() * 100.0f; int best = 0;
        for (int i = 1; i < int(sizeof(kSizesCm) / sizeof(kSizesCm[0])); ++i) if (std::fabs(kSizesCm[i] - cm) < std::fabs(kSizesCm[best] - cm)) best = i;
        return best;
    }
    // bigger than desk figures (the 20 / 30 cm sizes): the fight goes on the floor, never on a desk or a table-high top
    bool floorSized() { return fighterHeightM() > 0.35f; }
    struct Portal
    {
        bool have = false;
        V3 p{ 0, 0, 0 }, n{ 0, 0, 1 };   // room space: a floor point of the cut, the horizontal normal INTO the world
        float u0 = -2.0f, u1 = 2.0f, h = 2.6f;   // the room's cross-section along the cut (metres from p; floor to ceiling)
        V3 gn{ 0, 0, 1 }; float gd = 0.0f;       // game space: world side = dot(gn, x) - gd > 0
        V3 gp{ 0, 0, 0 };                        // game space: the picked floor point
        uint32_t gen = 0;
    };
    Portal g_portal;
    std::mutex g_portalMx;   // g_portal's game-space copy for the renderer (and the far canvas)
    std::vector<float> g_farCanvas; uint32_t g_farCanvasGen = 0;   // the world half of the real room, game-space xyz soup
    bool g_portalPending = false; V3 g_portalPickGame{ 0, 0, 0 }, g_portalPickDir{ 0, 0, 1 };
    float portalSide(V3 x) { return dot(g_portal.gn, x) - g_portal.gd; }   // game space, > 0 = the world
    // the part of every triangle (xyz x3) on one side of the plane dot(n, x - p) <= 0 (keepWorld: >= 0), fanned again
    void clipTris(std::vector<V3> &tris, V3 p, V3 n, bool keepWorld)
    {
        std::vector<V3> out; out.reserve(tris.size());
        for (size_t t = 0; t + 2 < tris.size(); t += 3)
        {
            const V3 in[3] = { tris[t], tris[t + 1], tris[t + 2] }; float d[3]; int nin = 0;
            for (int k = 0; k < 3; ++k) { d[k] = dot(n, sub(in[k], p)); if (keepWorld) d[k] = -d[k]; if (d[k] <= 0.0f) ++nin; }
            if (nin == 3) { out.insert(out.end(), in, in + 3); continue; }
            if (nin == 0) continue;
            V3 poly[4]; int m = 0;
            for (int k = 0; k < 3; ++k)
            {
                const int j = (k + 1) % 3;
                if (d[k] <= 0.0f) poly[m++] = in[k];
                if ((d[k] <= 0.0f) != (d[j] <= 0.0f))
                {
                    const float s = d[k] / (d[k] - d[j]);
                    poly[m++] = { in[k].x + (in[j].x - in[k].x) * s, in[k].y + (in[j].y - in[k].y) * s, in[k].z + (in[j].z - in[k].z) * s };
                }
            }
            for (int k = 1; k + 1 < m; ++k) { out.push_back(poly[0]); out.push_back(poly[k]); out.push_back(poly[k + 1]); }
        }
        tris.swap(out);
    }
    // the arena's original cell contents (ground mesh, object count, object list), before the room replaced them
    struct OrigCell { uint32_t mesh = 0, objN = 0, objList = 0; };
    std::vector<OrigCell> g_origCells; uint32_t g_origPool = 0;

    uint32_t rd32(const uint8_t *rdram, uint32_t a) { uint32_t v; std::memcpy(&v, rdram + (a & PS2_RAM_MASK), 4); return v; }
    void wr32(uint8_t *rdram, uint32_t a, uint32_t v) { std::memcpy(rdram + (a & PS2_RAM_MASK), &v, 4); }
    // [arfighters] the game's fighter list, as the game finds it (func_1DC178): *(gp-0x575C) -> +0 count, +4 the
    // controllers (0x1600 bytes each). Where the list lies depends on the mode's heap: 0x18743E0 in duels and the
    // World Tournament, 0x1881D20 in a Dragon History fight -- read at the duel's address, the story's fights had no
    // fighters at all and never came into the room (26.10.)
    void fighterList(const uint8_t *rdram, uint32_t &cnt, uint32_t &base)
    {
        const uint32_t l = rd32(rdram, 0x304270u - 0x575Cu) & 0x1FFFFFFFu;
        const bool ok = l >= 0x100000u && l + 8u <= PS2_RAM_NATIVE_SIZE;
        cnt = ok ? rd32(rdram, l) : 0u;
        base = ok ? rd32(rdram, l + 4u) & 0x1FFFFFFFu : 0u;
    }

    // ARP1 -> room space (metres, y up). Anchor-local up is +z in Mario's file unless PS2X_AR_ANCHOR_UP=y.
    bool loadScan(const char *path, std::vector<V3> &pts)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in.good()) { std::fprintf(stderr, "[arroom] cannot open %s\n", path); return false; }
        int32_t magic = 0, version = 0, len = 0, count = 0;
        in.read(reinterpret_cast<char *>(&magic), 4); in.read(reinterpret_cast<char *>(&version), 4); in.read(reinterpret_cast<char *>(&len), 4);
        if (magic != 0x31505241 || version != 1 || len <= 0 || len > 64) { std::fprintf(stderr, "[arroom] %s is not an ARP1 scan\n", path); return false; }
        std::string anchor(size_t(len), '\0'); in.read(anchor.data(), len);
        in.read(reinterpret_cast<char *>(&count), 4);
        if (count <= 0 || count > 4000000) return false;
        pts.resize(size_t(count) * 3);
        in.read(reinterpret_cast<char *>(pts.data()), std::streamsize(pts.size() * sizeof(V3)));
        if (!in) { std::fprintf(stderr, "[arroom] %s is truncated\n", path); return false; }
        const char *up = std::getenv("PS2X_AR_ANCHOR_UP");
        if (!(up && up[0] == 'y'))
            for (V3 &p : pts) p = { p.x, p.z, -p.y };   // anchor +z up -> room +y up (a rotation: winding kept)
        std::fprintf(stderr, "[arroom] scan %s: anchor %s, %d triangles\n", path, anchor.c_str(), count);
        g_room.anchor = anchor;
        return true;
    }

    // Mario's raw fused depth scan (mario-room-detail.bin, version 3: int version, .NET string anchor, float alignShift,
    // int count, count * 3 Unity anchor-local points) -- the play export above holds only the cleaned PLAY surfaces
    // (floor, desk, monitor top); the room's walls, ceiling and furniture sides exist only here. Converted like Mario's
    // own export (Unity -> OpenXR anchor-local: negate x, swap winding), the same anchor-up alignment shift applied, and
    // only steep (|n.y| < 0.3) or downward-facing (ceiling, undersides) triangles kept: the floors' fusion noise would
    // otherwise become phantom walls. Appended to pts (room space, y up).
    bool loadRawWalls(const char *path, std::vector<V3> &pts)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in.good()) { std::fprintf(stderr, "[arroom] cannot open %s\n", path); return false; }
        int32_t version = 0; in.read(reinterpret_cast<char *>(&version), 4);
        if (version != 3) { std::fprintf(stderr, "[arroom] %s: version %d, need the raw fused scan (3)\n", path, version); return false; }
        uint32_t len = 0; for (int sh = 0; sh < 35; sh += 7) { uint8_t b = 0; in.read(reinterpret_cast<char *>(&b), 1); len |= uint32_t(b & 0x7F) << sh; if (!(b & 0x80)) break; }
        std::string anchor(len, '\0'); in.read(anchor.data(), len);
        float shift = 0; int32_t count = 0; in.read(reinterpret_cast<char *>(&shift), 4); in.read(reinterpret_cast<char *>(&count), 4);
        if (count <= 0 || count > 4000000) return false;
        std::vector<float> raw(size_t(count) * 9); in.read(reinterpret_cast<char *>(raw.data()), std::streamsize(raw.size() * 4));
        if (!in) { std::fprintf(stderr, "[arroom] %s is truncated\n", path); return false; }
        const char *up = std::getenv("PS2X_AR_ANCHOR_UP"); const bool zUp = !(up && up[0] == 'y');
        size_t kept = 0;
        for (int32_t t = 0; t < count; ++t)
        {
            V3 v[3];
            static const int order[3] = { 0, 2, 1 };
            for (int k = 0; k < 3; ++k)
            {
                const float *s = &raw[size_t(t) * 9 + size_t(order[k]) * 3];
                const V3 a{ -s[0], s[1], s[2] };                         // Unity -> OpenXR anchor-local
                v[k] = zUp ? V3{ a.x, a.z + shift, -a.y } : V3{ a.x, a.y + shift, a.z };   // -> room space (y up), aligned
            }
            V3 n = cross(sub(v[1], v[0]), sub(v[2], v[0])); const float l = std::sqrt(dot(n, n));
            if (!(l > 1e-9f)) continue;
            const float ny = n.y / l;
            if (std::fabs(ny) < 0.3f || ny < -0.7f) { pts.push_back(v[0]); pts.push_back(v[1]); pts.push_back(v[2]); ++kept; }
        }
        std::fprintf(stderr, "[arroom] walls from %s: %zu of %d fused triangles (anchor %s, shift %.3f m)\n", path, kept, count, anchor.c_str(), shift);
        return true;
    }

    // The desk: the heaviest horizontal, upward-facing surface 0.55..1.0 m above the floor (the lowest heavy level).
    V3 findDesk(const std::vector<V3> &pts)
    {
        std::vector<std::pair<float, float>> lv;   // height, area
        for (size_t t = 0; t + 2 < pts.size(); t += 3)
        {
            V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t]));
            const float a2 = std::sqrt(dot(n, n)); if (a2 <= 0.0f) continue;
            if (n.y / a2 < 0.9f) continue;
            lv.push_back({ (pts[t].y + pts[t + 1].y + pts[t + 2].y) / 3.0f, a2 * 0.5f });
        }
        auto heaviest = [&](float lo, float hi) {
            float best = 0, bestH = lo;
            for (float h = lo; h < hi; h += 0.02f)
            {
                float s = 0; for (auto &e : lv) if (e.first >= h && e.first < h + 0.04f) s += e.second;
                if (s > best) { best = s; bestH = h + 0.02f; }
            }
            return std::make_pair(bestH, best);
        };
        float lo = 1e9f; for (auto &e : lv) lo = std::min(lo, e.first);
        const float floorH = heaviest(lo - 0.01f, lo + 0.5f).first;
        const auto desk = heaviest(floorH + 0.55f, floorH + 1.0f);
        V3 c{ 0, desk.first, 0 }; float w = 0;
        for (size_t t = 0; t + 2 < pts.size(); t += 3)
        {
            V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t]));
            const float a2 = std::sqrt(dot(n, n)); if (a2 <= 0.0f || n.y / a2 < 0.9f) continue;
            const float h = (pts[t].y + pts[t + 1].y + pts[t + 2].y) / 3.0f;
            if (std::fabs(h - desk.first) > 0.03f) continue;
            c.x += (pts[t].x + pts[t + 1].x + pts[t + 2].x) / 3.0f * a2; c.z += (pts[t].z + pts[t + 1].z + pts[t + 2].z) / 3.0f * a2; w += a2;
        }
        if (w > 0) { c.x /= w; c.z /= w; }
        g_deskFound = desk.second > 0.0f && w > 0.0f;
        if (roomLog()) std::fprintf(stderr, "[arroom] floor %.3f m, desk %.3f m (%.2f m2), arena centre (%.3f %.3f %.3f)%s\n", floorH, desk.first, desk.second, c.x, c.y, c.z,
                     g_deskFound ? "" : " -- NO table-high surface: the fight starts on the floor"); else std::fprintf(stderr, "[arroom] table-high surface: %s\n", g_deskFound ? "found" : "none -- the fight starts on the floor");
        g_scanFloorH = floorH; g_haveScanFloor = true;
        return c;
    }

    // [arlayout] Fit the scan (pts[0, layoutFirst)) onto the Space Setup planes (pts[layoutFirst, end), two triangles
    // per plane, normal into the room): p' = Ry(yaw) (p - c) + c + t.
    //   start: t.y from the floors (scan floor level vs the Space Setup floor), t.xz from each wall's strongest band
    //          of scan wall surface facing the same way (5 cm histogram), least squares over the walls;
    //   then:  8 Gauss-Newton steps on the point-to-plane distances of the scan triangles within 15 cm of a plane
    //          they face along (|cos| > 0.8), area-weighted, solving t and yaw.
    struct Align { V3 c{ 0, 0, 0 }, t{ 0, 0, 0 }; float yaw = 0.0f; };
    // [armesh] the headset's room mesh onto its own Space Setup: it comes close (its walls half on the real ones) but a
    // few degrees / centimetres off, and tilted (levelled in arRoomAddMesh). alignScanToLayout searched far (a scan's
    // anchor drifted metres) and only had the flat tops to go by -- it put the mesh metres off. Here: the floor's height
    // from the flat tops onto the Space Setup floor, then a LOCAL search (yaw
    // +-10 deg, shift +-0.6 m, coarse then fine) of the mesh's SIDES against the Space Setup walls.
    bool fitMeshToLayout(const std::vector<V3> &pts, size_t layoutFirst, const std::vector<V3> &sideTris, Align &al)
    {
        struct W { float nx, nz, d; }; std::vector<W> walls; float layFloor = 1e9f;
        V3 wc{ 0, 0, 0 }; int wn = 0;
        for (size_t t = layoutFirst; t + 2 < pts.size(); t += 3)
        {
            const V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(n, n)); if (!(l > 0.0f)) continue;
            if (n.y / l > 0.9f) { layFloor = std::min(layFloor, pts[t].y); continue; }
            if (std::fabs(n.y / l) > 0.3f || l * 0.5f < 0.5f) continue;   // walls (no door / window frames)
            const float hx = n.x / l, hz = n.z / l, hl = std::sqrt(hx * hx + hz * hz);
            walls.push_back({ hx / hl, hz / hl, (hx * pts[t].x + hz * pts[t].z) / hl });
            for (int k = 0; k < 3; ++k) { wc.x += pts[t + k].x; wc.z += pts[t + k].z; ++wn; }
        }
        if (walls.size() < 2 || layFloor > 1e8f) return false;
        wc = { wc.x / wn, 0.0f, wc.z / wn };
        // the mesh's floor: the lowest height with at least 1 m2 of flat tops within 5 cm above it
        std::vector<std::pair<float, float>> tops;
        for (size_t t = 0; t + 2 < layoutFirst; t += 3)
        {
            const V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(n, n));
            if (l > 0.0f && n.y / l > 0.9f) tops.push_back({ (pts[t].y + pts[t + 1].y + pts[t + 2].y) / 3.0f, l * 0.5f });
        }
        std::sort(tops.begin(), tops.end());
        float meshFloor = tops.empty() ? layFloor : tops.front().first;
        for (size_t i = 0, j = 0; i < tops.size(); ++i)
        {
            float a = 0.0f; for (j = i; j < tops.size() && tops[j].first < tops[i].first + 0.05f; ++j) a += tops[j].second;
            if (a >= 1.0f) { meshFloor = tops[i].first + 0.025f; break; }
        }
        // the sides: the 4000 largest, as (x, z, area)
        struct S { float x, z, w; }; std::vector<S> sd;
        for (size_t t = 0; t + 2 < sideTris.size(); t += 3)
        {
            const V3 n = cross(sub(sideTris[t + 1], sideTris[t]), sub(sideTris[t + 2], sideTris[t])); const float l = std::sqrt(dot(n, n));
            if (l > 0.0f && std::fabs(n.y / l) < 0.3f) sd.push_back({ (sideTris[t].x + sideTris[t + 1].x + sideTris[t + 2].x) / 3.0f, (sideTris[t].z + sideTris[t + 1].z + sideTris[t + 2].z) / 3.0f, l * 0.5f });
        }
        if (sd.size() < 100) return false;
        if (sd.size() > 4000) { std::nth_element(sd.begin(), sd.begin() + 4000, sd.end(), [](const S &p, const S &q) { return p.w > q.w; }); sd.resize(4000); }
        auto score = [&](float yaw, float sx, float sz) {
            const float ca = std::cos(yaw), sa = std::sin(yaw); double hit = 0.0;
            for (const S &q : sd)
            {
                const float rx = q.x - wc.x, rz = q.z - wc.z, px = ca * rx + sa * rz + wc.x + sx, pz = -sa * rx + ca * rz + wc.z + sz;
                for (const W &w : walls) if (std::fabs(w.nx * px + w.nz * pz - w.d) < 0.08f) { hit += q.w; break; }
            }
            return hit; };
        double total = 0.0; for (const S &q : sd) total += q.w;
        float by = 0.0f, bx = 0.0f, bz = 0.0f; double best = score(0.0f, 0.0f, 0.0f); const double before = best;
        for (int yd = -10; yd <= 10; yd += 2) for (int ix = -6; ix <= 6; ++ix) for (int iz = -6; iz <= 6; ++iz)
        { const double sc = score(yd * 0.0174533f, ix * 0.1f, iz * 0.1f); if (sc > best) { best = sc; by = yd * 0.0174533f; bx = ix * 0.1f; bz = iz * 0.1f; } }
        const float cy0 = by, cx0 = bx, cz0 = bz;
        for (int yd = -4; yd <= 4; ++yd) for (int ix = -5; ix <= 5; ++ix) for (int iz = -5; iz <= 5; ++iz)
        {
            const float y = cy0 + yd * 0.0043633f, x = cx0 + ix * 0.02f, z = cz0 + iz * 0.02f;   // 0.25 deg, 2 cm
            const double sc = score(y, x, z); if (sc > best) { best = sc; by = y; bx = x; bz = z; }
        }
        al.c = wc; al.yaw = by; al.t = { bx, layFloor - meshFloor, bz };
        std::fprintf(stderr, "[armesh] mesh fitted onto the Space Setup: floor %+.2f m, yaw %+.1f deg, shift %+.2f %+.2f m; sides on the walls %.0f%% -> %.0f%%\n",
                     al.t.y, by * 57.29578f, bx, bz, 100.0 * before / total, 100.0 * best / total);
        return true;
    }
    bool alignScanToLayout(const std::vector<V3> &pts, size_t layoutFirst, Align &al)
    {
        struct Plane { V3 n; float d; };
        std::vector<Plane> planes;
        for (size_t t = layoutFirst; t + 2 < pts.size(); t += 6)
        {
            V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(n, n)); if (!(l > 0.0f)) continue;
            n = { n.x / l, n.y / l, n.z / l }; planes.push_back({ n, dot(n, pts[t]) });
        }
        const Plane *floorP = nullptr; for (const Plane &p : planes) if (p.n.y > 0.9f) floorP = &p;
        if (!floorP || planes.size() < 3 || !g_haveScanFloor) { std::fprintf(stderr, "[arlayout] no fit: the Space Setup room has no floor or too few planes\n"); return false; }
        // scan triangles: centroid, unit normal, area
        struct S { V3 p, n; float a; };
        std::vector<S> sc; sc.reserve(layoutFirst / 3);
        V3 c{ 0, 0, 0 }; float ca = 0;
        for (size_t t = 0; t + 2 < layoutFirst; t += 3)
        {
            V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(n, n)); if (!(l > 1e-9f)) continue;
            const V3 p{ (pts[t].x + pts[t + 1].x + pts[t + 2].x) / 3, (pts[t].y + pts[t + 1].y + pts[t + 2].y) / 3, (pts[t].z + pts[t + 1].z + pts[t + 2].z) / 3 };
            sc.push_back({ p, { n.x / l, n.y / l, n.z / l }, l * 0.5f });
            c = { c.x + p.x * l, c.y + p.y * l, c.z + p.z * l }; ca += l;
        }
        if (sc.empty() || !(ca > 0)) return false;
        al.c = { c.x / ca, c.y / ca, c.z / ca };
        al.t = { 0, floorP->d - g_scanFloorH, 0 }; al.yaw = 0;
        {   // walls: strongest band of same-facing scan surface
            float A[2][2] = {}, b[2] = {};
            for (const Plane &pl : planes)
            {
                if (std::fabs(pl.n.y) > 0.3f) continue;
                std::unordered_map<int, float> hist;
                // only scan surface facing the same way (into the room): with |cos| the opposite wall's surface,
                // when larger, won the peak for both walls of a pair and the start was 2.3 m off (21.10., new scan)
                for (const S &s : sc) if (dot(s.n, pl.n) > 0.8f) hist[int(std::floor(dot(pl.n, s.p) / 0.05f))] += s.a;
                int best = 0; float bw = -1; for (auto &kv : hist) if (kv.second > bw) { bw = kv.second; best = kv.first; }
                if (bw <= 0) continue;
                const float delta = pl.d - (best + 0.5f) * 0.05f;
                A[0][0] += pl.n.x * pl.n.x; A[0][1] += pl.n.x * pl.n.z; A[1][1] += pl.n.z * pl.n.z;
                b[0] += pl.n.x * delta; b[1] += pl.n.z * delta;
            }
            A[1][0] = A[0][1];
            const float det = A[0][0] * A[1][1] - A[0][1] * A[1][0];
            if (std::fabs(det) > 1e-6f) { al.t.x = (b[0] * A[1][1] - A[0][1] * b[1]) / det; al.t.z = (A[0][0] * b[1] - A[1][0] * b[0]) / det; }
            std::fprintf(stderr, "[arlayout] fit start: shift (%.3f %.3f %.3f) m\n", al.t.x, al.t.y, al.t.z);
        }
        // two starts -- the wall estimate and "the anchor was right" (no horizontal shift) -- each refined; the one
        // whose result lies on more surface (inlier area within 15 cm) wins
        const Align startEst = al;
        Align startId = al; startId.t.x = 0; startId.t.z = 0;
        double bestW = -1; Align bestAl = al; float bestRms = 0; size_t bestUsed = 0;
        for (int start = 0; start < 2; ++start)
        {
        al = start == 0 ? startEst : startId;
        double lastW = 0;
        float rms = 0; size_t used = 0;
        for (int it = 0; it < 9; ++it)
        {
            double H[4][4] = {}, g4[4] = {}; double e2 = 0, w = 0; used = 0;
            const float cyw = std::cos(al.yaw), syw = std::sin(al.yaw);
            for (const S &s : sc)
            {
                const V3 r = sub(s.p, al.c);
                const V3 q{ cyw * r.x + syw * r.z, r.y, -syw * r.x + cyw * r.z };   // rotated offset from c
                const V3 p{ q.x + al.c.x + al.t.x, q.y + al.c.y + al.t.y, q.z + al.c.z + al.t.z };
                const V3 n{ cyw * s.n.x + syw * s.n.z, s.n.y, -syw * s.n.x + cyw * s.n.z };
                for (const Plane &pl : planes)
                {
                    if (std::fabs(dot(n, pl.n)) < 0.8f) continue;
                    const float res = dot(pl.n, p) - pl.d;
                    if (std::fabs(res) > 0.15f) continue;
                    // d(res)/d(yaw) = n . (dR/dyaw r) = n . (q.z, 0, -q.x)
                    const double J[4] = { pl.n.x, pl.n.y, pl.n.z, pl.n.x * q.z - pl.n.z * q.x };
                    for (int i = 0; i < 4; ++i) { g4[i] += s.a * J[i] * res; for (int j = 0; j < 4; ++j) H[i][j] += s.a * J[i] * J[j]; }
                    e2 += s.a * res * res; w += s.a; ++used;
                }
            }
            if (used < 50 || w <= 0) break;
            rms = float(std::sqrt(e2 / w)); lastW = w;
            if (it == 8) break;   // the last pass only measures
            for (int i = 0; i < 4; ++i) H[i][i] += 1e-6 + H[i][i] * 1e-3;
            // solve H x = -g (Gauss-Jordan, 4x4)
            double M[4][5]; for (int i = 0; i < 4; ++i) { for (int j = 0; j < 4; ++j) M[i][j] = H[i][j]; M[i][4] = -g4[i]; }
            bool ok = true;
            for (int col = 0; col < 4 && ok; ++col)
            {
                int piv = col; for (int r = col + 1; r < 4; ++r) if (std::fabs(M[r][col]) > std::fabs(M[piv][col])) piv = r;
                if (std::fabs(M[piv][col]) < 1e-12) { ok = false; break; }
                for (int j = 0; j < 5; ++j) std::swap(M[col][j], M[piv][j]);
                for (int r = 0; r < 4; ++r) if (r != col) { const double f = M[r][col] / M[col][col]; for (int j = col; j < 5; ++j) M[r][j] -= f * M[col][j]; }
            }
            if (!ok) break;
            al.t.x += float(M[0][4] / M[0][0]); al.t.y += float(M[1][4] / M[1][1]); al.t.z += float(M[2][4] / M[2][2]); al.yaw += float(M[3][4] / M[3][3]);
        }
        std::fprintf(stderr, "[arlayout]   start %s: shift (%.3f %.3f %.3f) m, yaw %.2f deg, %.2f m2 of scan on the planes, rest %.1f cm\n",
                     start == 0 ? "wall estimate" : "no shift", al.t.x, al.t.y, al.t.z, al.yaw * 57.29578f, lastW, rms * 100.0f);
        if (lastW > bestW) { bestW = lastW; bestAl = al; bestRms = rms; bestUsed = used; }
        }
        al = bestAl; const float rms = bestRms; const size_t used = bestUsed;
        std::fprintf(stderr, "[arlayout] scan fitted onto the Space Setup room: shift (%.3f %.3f %.3f) m, yaw %.2f deg, rest %.1f cm over %zu surface matches\n",
                     al.t.x, al.t.y, al.t.z, al.yaw * 57.29578f, rms * 100.0f, used);
        if (used < 50) { std::fprintf(stderr, "[arlayout] too few matches -- scan NOT moved\n"); return false; }
        return true;
    }

    // Median-split BVH over idx[lo, hi); a leaf holds one triangle, stored as its position in the mesh's own triangle
    // table (local[] maps a room triangle to that position).
    int build(std::vector<int> &idx, int lo, int hi, const std::vector<std::array<float, 6>> &box, const std::vector<V3> &cen, const std::vector<int> &local)
    {
        const int me = int(g_room.nodes.size()); g_room.nodes.push_back({});
        Node n{}; for (int k = 0; k < 3; ++k) { n.mn[k] = 1e30f; n.mx[k] = -1e30f; }
        for (int i = lo; i < hi; ++i) for (int k = 0; k < 3; ++k) { n.mn[k] = std::min(n.mn[k], box[idx[i]][k]); n.mx[k] = std::max(n.mx[k], box[idx[i]][3 + k]); }
        if (hi - lo == 1) { n.a = local[idx[lo]]; n.b = -1; g_room.nodes[me] = n; return me; }
        float cmn[3] = { 1e30f, 1e30f, 1e30f }, cmx[3] = { -1e30f, -1e30f, -1e30f };
        for (int i = lo; i < hi; ++i) { const float c[3] = { cen[idx[i]].x, cen[idx[i]].y, cen[idx[i]].z }; for (int k = 0; k < 3; ++k) { cmn[k] = std::min(cmn[k], c[k]); cmx[k] = std::max(cmx[k], c[k]); } }
        int ax = 0; for (int k = 1; k < 3; ++k) if (cmx[k] - cmn[k] > cmx[ax] - cmn[ax]) ax = k;
        const int mid = (lo + hi) / 2;
        auto key = [&](int t) { return ax == 0 ? cen[t].x : ax == 1 ? cen[t].y : cen[t].z; };
        std::nth_element(idx.begin() + lo, idx.begin() + mid, idx.begin() + hi, [&](int p, int q) { return key(p) < key(q); });
        n.a = build(idx, lo, mid, box, cen, local);
        n.b = build(idx, mid, hi, box, cen, local);
        g_room.nodes[me] = n;
        return me;
    }

    bool prepare()
    {
        g_room.tried = true;
        const char *path = std::getenv("PS2X_AR_SCAN");
        if (path && std::strcmp(path, "none") == 0) path = nullptr;   // explicitly none (wins over savedata\ar.env)
        std::vector<V3> pts;
        // [arnoscan] without a room scan (PS2X_AR_SCAN unset: any headset, not only ours) the room is the headset's own
        // Space Setup alone -- walls, floor, ceiling. A scan that is NAMED but cannot be read stays a loud failure.
        const bool haveScan = path && path[0] && loadScan(path, pts);
        if (path && path[0] && !haveScan) return false;
        // [armesh] without a detailed scan: the headset's own room mesh, once it has come over Link (already in room
        // space with the Space Setup planes -- nothing to fit)
        bool haveMesh = false;
        if (!haveScan)
        {
            g_room.anchor.clear();
            static bool s_meshFile = false;
            if (!s_meshFile)
            {   // PS2X_AR_MESH=<file>: a headset run's room mesh saved with PS2X_AR_SAVEMESH=1 (ar-roommesh.bin), for desktop tests
                s_meshFile = true;
                if (const char *mf = std::getenv("PS2X_AR_MESH"); mf && mf[0])
                    if (FILE *f = std::fopen(mf, "rb"))
                    {
                        std::vector<float> b; float v[9];
                        while (std::fread(v, sizeof(float), 9, f) == 9) b.insert(b.end(), v, v + 9);
                        std::fclose(f);
                        if (!b.empty()) arRoomAddMesh(b.data(), b.size() / 9);
                        { std::lock_guard<std::mutex> l(g_layoutMx); g_meshNew = false; }
                    }
            }
            { std::lock_guard<std::mutex> l(g_layoutMx); if (!g_mesh.empty()) { pts = g_mesh; haveMesh = true; } }
            if (haveMesh) std::fprintf(stderr, "[arroom] room: the headset's room mesh (%zu triangles) + Space Setup\n", pts.size() / 3);
            static bool s_said = false;
            if (!haveMesh && !s_said) { s_said = true; std::fprintf(stderr, "[arroom] no room scan: the room is the headset's Space Setup (walls, floor, ceiling) until its room mesh arrives\n"); }
        }
        V3 origin{ 0, 0, 0 };
        bool originGiven = true;
        if (g_haveOriginOverride) origin = g_originOverride;
        else if (const char *o = std::getenv("PS2X_AR_ORIGIN"); o && o[0]) std::sscanf(o, "%f,%f,%f", &origin.x, &origin.y, &origin.z);
        else if ((haveScan || haveMesh) && floorSized())
        {   // [arsize] fighters too big for a desk: the floor's most open spot below
            g_deskFound = false; originGiven = false;
            static bool s_said = false;
            if (!s_said) { s_said = true; std::fprintf(stderr, "[arsize] fighters %.2f m tall: the fight goes on the floor\n", fighterHeightM()); }
        }
        else if (haveScan || haveMesh) { origin = findDesk(pts); if (!g_deskFound) originGiven = false; }   // [ardesk] no table: the floor's middle below
        else originGiven = false;
        if (haveScan) if (const char *w = std::getenv("PS2X_AR_WALLSCAN"); w && w[0]) loadRawWalls(w, pts);   // after the desk search: play surfaces only there
        {   // [arsimple] PS2X_AR_SIMPLE (default 1): the room is the Quest's own Space Setup (walls, floor, ceiling) plus
            // only horizontal tops and the floor (n.y > 0.9). Furniture sides and the scan's wall
            // detail is dropped to keep the collision mesh simple. =0: the full scan.
            static const bool s_simple = [](){ const char *v = std::getenv("PS2X_AR_SIMPLE"); return !(v && v[0] == '0'); }();
            sides.clear();
            {   // [arscan] the whole mesh for the scan wave (thinned to <= 150k triangles)
                visTris.clear();
                const size_t nt = pts.size() / 3, step = nt > 150000 ? (nt + 149999) / 150000 : 1;
                for (size_t t = 0; t < nt; t += step) { visTris.push_back(pts[t * 3]); visTris.push_back(pts[t * 3 + 1]); visTris.push_back(pts[t * 3 + 2]); }
            }
            if (s_simple)
            {
                std::vector<V3> keep; keep.reserve(pts.size() / 2);
                for (size_t t = 0; t + 2 < pts.size(); t += 3)
                {
                    const V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(n, n));
                    if (l > 0.0f && n.y / l > 0.9f) { keep.push_back(pts[t]); keep.push_back(pts[t + 1]); keep.push_back(pts[t + 2]); }
                    else if (l > 0.0f && std::fabs(n.y / l) < 0.5f) { sides.push_back(pts[t]); sides.push_back(pts[t + 1]); sides.push_back(pts[t + 2]); }   // [arbounds] how far furniture reaches down
                }
                std::fprintf(stderr, "[arroom] simple room: %zu of %zu scan triangles kept (flat tops only)\n", keep.size() / 3, pts.size() / 3);
                pts.swap(keep);
            }
        }
        size_t layoutFirst = pts.size();
        {   // the Space Setup walls / floor / ceiling: whatever the scan missed, the room is closed
            std::lock_guard<std::mutex> l(g_layoutMx);
            // PS2X_AR_LAYOUT=<file>: the planes from a headset run's log ("cx cy cz nx ny nz w h" per line, room space),
            // for collision tests on the desktop without the headset
            if (const char *lf = std::getenv("PS2X_AR_LAYOUT"); lf && lf[0] && g_layout.empty())
                if (FILE *f = std::fopen(lf, "r"))
                {
                    float v[8];
                    while (std::fscanf(f, "%f %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) == 8)
                    {
                        const V3 c{ v[0], v[1], v[2] }; V3 n{ v[3], v[4], v[5] }; { const float l = std::sqrt(dot(n, n)); n = { n.x / l, n.y / l, n.z / l }; }
                        V3 t = std::fabs(n.y) > 0.9f ? V3{ 1, 0, 0 } : cross(V3{ 0, 1, 0 }, n); { const float l = std::sqrt(dot(t, t)); t = { t.x / l, t.y / l, t.z / l }; }
                        const V3 b = cross(n, t);
                        const float hw = v[6] * 0.5f, hh = v[7] * 0.5f;
                        auto P = [&](float a, float bb) { return V3{ c.x + t.x * a + b.x * bb, c.y + t.y * a + b.y * bb, c.z + t.z * a + b.z * bb }; };
                        const V3 q[4] = { P(-hw, -hh), P(hw, -hh), P(hw, hh), P(-hw, hh) };
                        for (int i : { 0, 1, 2, 0, 2, 3 }) g_layout.push_back(q[i]);
                    }
                    std::fclose(f);
                    std::fprintf(stderr, "[arroom] Space Setup planes from %s: %zu triangles\n", lf, g_layout.size() / 3);
                }
            const size_t first = pts.size(); layoutFirst = first;
            pts.insert(pts.end(), g_layout.begin(), g_layout.end());
            if (!g_layout.empty()) std::fprintf(stderr, "[arroom] + %zu Space Setup triangles (walls, floor, ceiling)\n", g_layout.size() / 3);
        }
        // The scan's anchor is located inconsistently over Link (21.10.: the same Space Setup floor came out 0.42 m apart
        // between two sessions, the walls 1.3 m), the Space Setup room is where the real walls are. So the scan is
        // fitted onto it: yaw + shift, from the walls and the floor.
        g_room.aligned = false;
        if (!haveScan && layoutFirst < pts.size())
        {   // [arnoscan] the Space Setup IS the room: nothing to fit; the floor's height from its floor plane, the arena
            // centre (unless given) in the middle of that floor
            g_room.aligned = true;
            V3 sum{ 0, 0, 0 }; int n = 0;
            for (size_t t = layoutFirst; t + 2 < pts.size(); t += 3)
            {
                const V3 nn = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(nn, nn));
                if (!(l > 0.0f) || nn.y / l < 0.9f) continue;
                for (int k = 0; k < 3; ++k) { sum.x += pts[t + k].x; sum.y += pts[t + k].y; sum.z += pts[t + k].z; ++n; }
            }
            if (n)
            {
                g_scanFloorH = sum.y / n; g_haveScanFloor = true;
                if (!originGiven)
                {   // the floor's most open spot (no furniture known here: the walls only; with furniture it is chosen below)
                    origin = { sum.x / n, sum.y / n, sum.z / n };
                    V3 o; float clear = 0.0f;
                    if (openFloorSpot(pts, layoutFirst, {}, origin, o, clear)) origin = o;
                    if (roomLog()) std::fprintf(stderr, "[ardesk] the arena centre: the floor's most open spot, room (%.2f %.2f %.2f), %.2f m from the walls\n", origin.x, origin.y, origin.z, clear); else std::fprintf(stderr, "[ardesk] the arena centre: the floor's most open spot, %.2f m from the walls\n", clear);
                }
            }
        }
        if ((haveScan || haveMesh) && layoutFirst < pts.size())   // [armesh] the headset's mesh is fitted too (locally, see fitMeshToLayout)
        {
            Align al;
            if (haveMesh ? fitMeshToLayout(pts, layoutFirst, sides, al) : alignScanToLayout(pts, layoutFirst, al))
            {
                auto apply = [&](V3 p) { const V3 r = sub(p, al.c); const float ca = std::cos(al.yaw), sa = std::sin(al.yaw);
                                         return V3{ ca * r.x + sa * r.z + al.c.x + al.t.x, r.y + al.c.y + al.t.y, -sa * r.x + ca * r.z + al.c.z + al.t.z }; };
                for (size_t i = 0; i < layoutFirst; ++i) pts[i] = apply(pts[i]);
                for (V3 &q : sides) q = apply(q);
                for (V3 &q : visTris) q = apply(q);
                if (!(g_haveOriginOverride && g_overrideAligned)) origin = apply(origin);   // the desk point moves with its scan
                g_room.aligned = true;
            }
        }
        // [arfurn] the Space Setup's furniture boxes: without a detailed scan they are the furniture -- their tops are the
        // surfaces to stand on (the desk for the fight's centre), their volumes block (see the bounds); the mesh then only
        // shows in the scan wave. PS2X_AR_FURN=<file>: a headset run's boxes (ar-furniture.txt, saved only with PS2X_AR_SAVEMESH=1), for desktop tests.
        std::vector<float> furn;
        {
            static bool s_fileRead = false;
            if (!s_fileRead)
            {
                s_fileRead = true;
                if (const char *ff = std::getenv("PS2X_AR_FURN"); ff && ff[0])
                    if (FILE *f = std::fopen(ff, "r"))
                    {
                        std::vector<float> b; float v[11];
                        while (std::fscanf(f, "%f %f %f %f %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9], &v[10]) == 11) b.insert(b.end(), v, v + 11);
                        std::fclose(f);
                        std::lock_guard<std::mutex> l(g_layoutMx); g_furn = b;
                    }
            }
            std::lock_guard<std::mutex> l(g_layoutMx); furn = g_furn;
        }
        const bool useFurn = !haveScan && !furn.empty();
        if (useFurn)
        {
            std::vector<V3> np;
            for (size_t b = 0; b + 11 <= furn.size(); b += 11)
            {
                const float *q = &furn[b]; const float y = q[9];
                const V3 c4[4] = { { q[0], y, q[1] }, { q[2], y, q[3] }, { q[4], y, q[5] }, { q[6], y, q[7] } };
                const bool up = cross(sub(c4[1], c4[0]), sub(c4[2], c4[0])).y > 0.0f;   // the top faces up (counter-clockwise from above)
                for (int i : { 0, 1, 2, 0, 2, 3 }) np.push_back(c4[up ? i : (i == 1 ? 3 : i == 3 ? 1 : i)]);
            }
            std::vector<V3> tops(np);
            np.insert(np.end(), pts.begin() + layoutFirst, pts.end());
            pts.swap(np); layoutFirst = tops.size();
            if (!g_haveOriginOverride && !(std::getenv("PS2X_AR_ORIGIN") && std::getenv("PS2X_AR_ORIGIN")[0]))
            {   // the fight's place: the largest Quest box labeled as a table; if none, a large surface at table height.
                // If neither is available, search the tops and the floor.
                float best = 0.0f; int bi = -1;
                for (size_t b = 0; b + 11 <= furn.size(); b += 11)
                {
                    const float *q = &furn[b]; if (std::fabs(q[10] - 1.0f) > 0.1f) continue;   // (1 = table, see ar_xr.cpp)
                    const float area = 0.5f * std::fabs((q[4] - q[0]) * (q[7] - q[3]) - (q[6] - q[2]) * (q[5] - q[1]));
                    if (area > best) { best = area; bi = int(b); }
                }
                V3 f; const bool haveFloor = floorCentre(pts, layoutFirst, f);
                int bs = -1; float bestS = 0.0f;
                if (floorSized() && haveFloor)
                {   // [arsize] fighters too big for a desk: no desk, no table-high top -- the floor's most open spot below
                    bi = -1;
                    std::fprintf(stderr, "[arsize] fighters %.2f m tall: the fight goes on the floor, not on a desk\n", fighterHeightM());
                }
                if (bi < 0 && haveFloor && !floorSized())
                    for (size_t b = 0; b + 11 <= furn.size(); b += 11)
                    {   // [ardesk] no table: use the largest table-high top from the other furniture labels.
                        // Use one box at a time so its centre is a real surface, not a gap between several boxes.
                        const float *q = &furn[b]; if (std::fabs(q[10] - 2.0f) > 0.1f) continue;
                        const float h = q[9] - f.y; if (h < 0.4f || h > 1.0f) continue;
                        const float area = 0.5f * std::fabs((q[4] - q[0]) * (q[7] - q[3]) - (q[6] - q[2]) * (q[5] - q[1]));
                        // big enough for both start points: Link's broad furniture labels can classify varied surfaces
                        // as OTHER.
                        const float s0 = std::hypot(q[2] - q[0], q[3] - q[1]), s1 = std::hypot(q[4] - q[2], q[5] - q[3]);
                        if (area >= 0.5f && std::min(s0, s1) >= 0.6f && area > bestS) { bestS = area; bs = int(b); }
                    }
                if (bi >= 0 || bs >= 0)
                {
                    const float *q = &furn[bi >= 0 ? bi : bs];
                    origin = { (q[0] + q[2] + q[4] + q[6]) * 0.25f, q[9], (q[1] + q[3] + q[5] + q[7]) * 0.25f };
                    g_deskFound = true;
                    if (bi >= 0)
                    {
                        if (roomLog()) std::fprintf(stderr, "[arfurn] the fight's place: the largest desk (%.2f m2) at room (%.2f %.2f %.2f)\n", best, origin.x, origin.y, origin.z);
                        else std::fprintf(stderr, "[arfurn] the fight's place: the largest desk (%.2f m2)\n", best);
                    }
                    else
                    {
                        if (roomLog()) std::fprintf(stderr, "[ardesk] no desk / table in the Space Setup: the fight's place is the largest table-high top (bed / storage, %.2f m2) at room (%.2f %.2f %.2f)\n", bestS, origin.x, origin.y, origin.z);
                        else std::fprintf(stderr, "[ardesk] no desk / table in the Space Setup: the fight's place is the largest table-high top (%.2f m2)\n", bestS);
                    }
                }
                else if (haveFloor)
                {   // [ardesk] no table and no table-high top: the fight starts on the floor, at its most open spot
                    V3 o; float clear = 0.0f;
                    if (openFloorSpot(pts, layoutFirst, furn, f, o, clear)) f = o;
                    origin = f; g_deskFound = false;
                    if (roomLog()) std::fprintf(stderr, "[ardesk] no desk / table in the Space Setup: the fight starts on the floor at room (%.2f %.2f %.2f), %.2f m from walls and furniture\n", f.x, f.y, f.z, clear); else std::fprintf(stderr, "[ardesk] no desk / table in the Space Setup: the fight starts on the floor, %.2f m from walls and furniture\n", clear);
                }
                else origin = findDesk(pts);   // (no floor plane in the Space Setup: the height search over the tops)
            }
            g_room.aligned = true;
            std::fprintf(stderr, "[arfurn] the room's furniture: %zu Space Setup boxes (the mesh only shows in the scan wave)\n", furn.size() / 11);
        }
        // [arportal] the arena's turn and centre come from the cut: the centre PS2X_AR_PORTAL_BACK metres (default 1.0)
        // in front of the cut on the player's side, on the floor, and the two start points along the cut -- the fight
        // begins in the room with the world behind it. Before a cut is picked: the floor under the desk point.
        bool portalYaw = false; float portalYawV = 0.0f;
        if (portalMode())
        {
            float floorY = g_haveScanFloor ? g_scanFloorH : origin.y;
            for (size_t t = layoutFirst; t + 2 < pts.size(); t += 3)
            {
                const V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(n, n));
                if (l > 0.0f && n.y / l > 0.9f) { floorY = pts[t].y; break; }
            }
            if (!g_portal.have)
                if (const char *pa = std::getenv("PS2X_AR_PORTAL_AT"); pa && pa[0])
                {   // "px,py,pz,nx,nz" (room metres, as the log's [arportal] line prints it): a cut without picking
                    float v[5] = {};
                    if (std::sscanf(pa, "%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4]) == 5)
                    {
                        const float l = std::sqrt(v[3] * v[3] + v[4] * v[4]);
                        if (l > 1e-4f) { g_portal.p = { v[0], v[1], v[2] }; g_portal.n = { v[3] / l, 0.0f, v[4] / l }; g_portal.have = true; ++g_portal.gen; }
                    }
                }
            if (g_portal.have)
            {
                g_portal.p.y = floorY;
                static const float s_back = [](){ const char *v = std::getenv("PS2X_AR_PORTAL_BACK"); return v && v[0] ? float(std::atof(v)) : 1.0f; }();
                origin = { g_portal.p.x - g_portal.n.x * s_back, floorY, g_portal.p.z - g_portal.n.z * s_back };
                // the start points (game xz +-(51.4, -61.3)) along the cut T = (-n.z, n.x): room dir of a game xz vector
                // (ax, az) is (cy ax + sy az, sy ax - cy az) -> cy = tx ax - tz az, sy = tx az + tz ax
                const float al = std::sqrt(51.4f * 51.4f + 61.3f * 61.3f), ax = 51.4f / al, az = -61.3f / al;
                const float tx = -g_portal.n.z, tz = g_portal.n.x;
                portalYawV = std::atan2(tx * az + tz * ax, tx * ax - tz * az); portalYaw = true;
                // the real floor as one closed surface (40 x 40 m at the Space Setup floor's height): the Space Setup floor
                // rectangle is turned against the walls and leaves strips uncovered, the scan has holes -- through both the
                // world's grass showed in front of the cut (23.10., in the headset). Clipped at the cut like the rest; past
                // the real walls it is hidden by them anyway.
                {
                    const float cx = g_portal.p.x, cz = g_portal.p.z, h = 20.0f;
                    V3 q[4] = { { cx - h, floorY, cz - h }, { cx - h, floorY, cz + h }, { cx + h, floorY, cz + h }, { cx + h, floorY, cz - h } };
                    if (cross(sub(q[1], q[0]), sub(q[2], q[0])).y < 0.0f) std::swap(q[1], q[3]);   // facing up
                    for (int i : { 0, 1, 2, 0, 2, 3 }) pts.push_back(q[i]);
                }
            }
            else origin.y = floorY;
        }
        // [arsize] game units per metre: the fighters' size (59 = 20 cm, the default; 7 was the portal mode's life-size)
        const float s = unitsPerM();
        const char *y = std::getenv("PS2X_AR_YAW"); float yaw = (y && y[0] ? float(std::atof(y)) : 0.0f) * 3.14159265f / 180.0f;
        if (portalYaw) yaw = portalYawV;
        else if (!(y && y[0]) && layoutFirst < pts.size())
        {   // [arlayout] turn the arena so both start points (game xz (-51.4, 61.3) and (51.4, -61.3): ~1 m either side
            // of the centre) are inside the real room, as far from the walls as possible: next to a wall they then stand
            // along it, not one of them behind it (21.10.: the desk is near the back wall; the intro held a fighter
            // there and the push-back every frame flung it out of the room)
            std::vector<std::pair<V3, float>> walls;
            for (size_t t = layoutFirst; t + 2 < pts.size(); t += 3)
            {
                V3 n = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(n, n));
                if (!(l > 0.0f) || std::fabs(n.y / l) > 0.5f) continue;
                n = { n.x / l, n.y / l, n.z / l }; walls.push_back({ n, dot(n, pts[t]) });
            }
            static const float kSpawn[2][2] = { { -51.4f, 61.3f }, { 51.4f, -61.3f } };
            float bestScore = -1e9f, bestYaw = 0.0f;
            for (int k = 0; k < 72; ++k)
            {
                const float a = k * 5.0f * 3.14159265f / 180.0f, ca = std::cos(a), sa = std::sin(a);
                float score = 1e9f;
                for (const auto &sp : kSpawn)
                {
                    const V3 r{ (ca * sp[0] + sa * sp[1]) / s + origin.x, origin.y, (sa * sp[0] - ca * sp[1]) / s + origin.z };   // game -> room at this yaw
                    for (const auto &w : walls) score = std::min(score, dot(w.first, r) - w.second);
                }
                const float wrapped = std::fabs(std::remainder(a, 6.2831853f));
                if (score > bestScore + 0.01f || (std::fabs(score - bestScore) <= 0.01f && wrapped < std::fabs(std::remainder(bestYaw, 6.2831853f)))) { bestScore = score; bestYaw = a; }
            }
            if (!walls.empty())
            {
                yaw = bestYaw;
                std::fprintf(stderr, "[arlayout] arena turned %.0f deg: both start points %.2f m inside the walls%s\n", yaw * 57.29578f, bestScore,
                             bestScore < 0.1f ? " (TIGHT -- choose a spot further from the walls)" : "");
            }
        }
        const float cy = std::cos(yaw), sy = std::sin(yaw);
        g_room.origin = origin; g_room.scale = s; g_room.yaw = yaw;
        {   // [arscan] the mesh into game space for the scan wave (the same map as the shell below)
            const float cyv = std::cos(yaw), syv = std::sin(yaw);
            g_vis.clear(); g_vis.reserve(visTris.size() * 3);
            for (const V3 &pr : visTris)
            {
                const V3 r = sub(pr, origin); const V3 q{ cyv * r.x + syv * r.z, r.y, -syv * r.x + cyv * r.z };
                g_vis.push_back(q.x * s); g_vis.push_back(-q.y * s); g_vis.push_back(-q.z * s);
            }
            g_visGen.fetch_add(1);
        }
        {   // [arbounds] walls as foot lines, floor / ceiling heights, and the furniture grid -- all from the final pts
            g_bounds = Bounds{};
            struct Acc { float nx, nz, d, t0, t1; };
            std::vector<Acc> acc;
            float floorY = 1e9f, ceilY = -1e9f; bool haveFloor = false, haveCeil = false;
            for (size_t t = layoutFirst; t + 2 < pts.size(); t += 3)
            {
                const V3 nn = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(nn, nn));
                if (!(l > 0.0f)) continue;
                const float ny = nn.y / l;
                if (ny > 0.9f) { floorY = std::min(floorY, pts[t].y); haveFloor = true; continue; }
                if (ny < -0.9f) { ceilY = std::max(ceilY, pts[t].y); haveCeil = true; continue; }
                if (std::fabs(ny) > 0.3f) continue;
                float hx = nn.x, hz = nn.z; const float hl = std::sqrt(hx * hx + hz * hz); hx /= hl; hz /= hl;
                const float d = hx * pts[t].x + hz * pts[t].z, tx = -hz, tz = hx;
                Acc *a = nullptr;   // the same wall plane (its two triangles) -> one foot line
                for (Acc &q : acc) if (q.nx * hx + q.nz * hz > 0.999f && std::fabs(q.d - d) < 0.02f) { a = &q; break; }
                if (!a) { acc.push_back({ hx, hz, d, 1e9f, -1e9f }); a = &acc.back(); }
                for (int k = 0; k < 3; ++k) { const float u = tx * pts[t + k].x + tz * pts[t + k].z; a->t0 = std::min(a->t0, u); a->t1 = std::max(a->t1, u); }
            }
            for (const Acc &a : acc)
            {
                if (a.t1 - a.t0 < 0.05f) continue;   // (doors / windows lie in their wall's plane and merge into it; short
                                                      // wall pieces of a niche -- 15 cm here, 26.10. -- must stay: a gap opens the outline)
                const float tx = -a.nz, tz = a.nx;
                g_bounds.walls.push_back({ a.nx * a.d + tx * a.t0, a.nz * a.d + tz * a.t0, a.nx * a.d + tx * a.t1, a.nz * a.d + tz * a.t1, a.nx, a.nz });
            }
            if (haveFloor) g_bounds.floorY = floorY; else if (g_haveScanFloor) g_bounds.floorY = g_scanFloorH;
            if (haveCeil) g_bounds.ceilY = ceilY;
            g_bounds.have = g_bounds.walls.size() >= 3 && !portalMode();   // (the portal mode keeps its own limits)
            if (g_bounds.have)
            {   // the normals must point into the room: tested at the floor's middle (the layout's floor centre)
                float cx = 0, cz = 0; for (const auto &w : g_bounds.walls) { cx += w.ax + w.bx; cz += w.az + w.bz; } cx /= 2.0f * g_bounds.walls.size(); cz /= 2.0f * g_bounds.walls.size();
                int in = 0; for (const auto &w : g_bounds.walls) in += (cx - w.ax) * w.nx + (cz - w.az) * w.nz > 0.0f ? 1 : -1;
                if (in < 0) for (auto &w : g_bounds.walls) { w.nx = -w.nx; w.nz = -w.nz; }
                // furniture: the flat tops between 15 cm above the floor and 30 cm under the ceiling, rasterised
                float mnx = 1e9f, mnz = 1e9f, mxx = -1e9f, mxz = -1e9f;
                for (const auto &w : g_bounds.walls) { mnx = std::min({ mnx, w.ax, w.bx }); mxx = std::max({ mxx, w.ax, w.bx }); mnz = std::min({ mnz, w.az, w.bz }); mxz = std::max({ mxz, w.az, w.bz }); }
                const float c = g_bounds.cell;
                g_bounds.gx0 = mnx - 0.1f; g_bounds.gz0 = mnz - 0.1f;
                g_bounds.nx = std::min(400, int((mxx - mnx + 0.2f) / c) + 1); g_bounds.nz = std::min(400, int((mxz - mnz + 0.2f) / c) + 1);
                g_bounds.top.assign(size_t(g_bounds.nx) * g_bounds.nz, -1e9f);
                size_t tops = 0;
                if (useFurn)
                {   // [arfurn] the Space Setup's boxes ARE the furniture: one piece each, from its bottom (on the floor: down
                    // to it) to its top; its footprint marks the grid's cells
                    const int NX = g_bounds.nx, NZ = g_bounds.nz;
                    g_bounds.region.assign(size_t(NX) * NZ, -1); g_bounds.rTop.clear(); g_bounds.rBottom.clear();
                    size_t onFloor = 0;
                    for (size_t b = 0; b + 11 <= furn.size(); b += 11)
                    {
                        const float *q = &furn[b]; const float bot = q[8], top = q[9];
                        if (top < g_bounds.floorY + 0.05f) continue;   // a rug: nothing to collide with
                        const int id = int(g_bounds.rTop.size());
                        g_bounds.rTop.push_back(top);
                        const bool fl = bot < g_bounds.floorY + 0.2f; onFloor += fl;
                        g_bounds.rBottom.push_back(fl ? g_bounds.floorY - 0.1f : bot);
                        float mnx = 1e9f, mxx = -1e9f, mnz = 1e9f, mxz = -1e9f;
                        for (int k = 0; k < 4; ++k) { mnx = std::min(mnx, q[k * 2]); mxx = std::max(mxx, q[k * 2]); mnz = std::min(mnz, q[k * 2 + 1]); mxz = std::max(mxz, q[k * 2 + 1]); }
                        const int i0 = std::max(0, int((mnx - g_bounds.gx0) / c)), i1 = std::min(NX - 1, int((mxx - g_bounds.gx0) / c));
                        const int k0 = std::max(0, int((mnz - g_bounds.gz0) / c)), k1 = std::min(NZ - 1, int((mxz - g_bounds.gz0) / c));
                        for (int i = i0; i <= i1; ++i) for (int k = k0; k <= k1; ++k)
                        {
                            const float px = g_bounds.gx0 + (i + 0.5f) * c, pz = g_bounds.gz0 + (k + 0.5f) * c;
                            int pos = 0, neg = 0;   // inside the convex footprint: the same side of all four edges
                            for (int e = 0; e < 4; ++e)
                            {
                                const float ax = q[e * 2], az = q[e * 2 + 1], bx = q[((e + 1) % 4) * 2], bz = q[((e + 1) % 4) * 2 + 1];
                                const float cr = (bx - ax) * (pz - az) - (bz - az) * (px - ax);
                                pos += cr >= 0.0f; neg += cr <= 0.0f;
                            }
                            if (pos != 4 && neg != 4) continue;
                            const size_t cell = size_t(k) * NX + i;
                            if (g_bounds.region[cell] < 0 || g_bounds.rTop[g_bounds.region[cell]] < top) { g_bounds.region[cell] = id; g_bounds.top[cell] = top; }
                        }
                        ++tops;
                    }
                    std::fprintf(stderr, "[arbounds] furniture: %zu boxes from the Space Setup, %zu of them standing on the floor\n", g_bounds.rTop.size(), onFloor);
                }
                else
                {
                const float lo = g_bounds.floorY + 0.15f, hi = (haveCeil ? ceilY : g_bounds.floorY + 2.6f) - 0.3f;
                for (size_t t = 0; t + 2 < layoutFirst; t += 3)
                {
                    const V3 &A = pts[t], &B = pts[t + 1], &C = pts[t + 2];
                    const V3 nn = cross(sub(B, A), sub(C, A)); const float l = std::sqrt(dot(nn, nn));
                    if (!(l > 0.0f) || nn.y / l < 0.9f) continue;
                    const float y = (A.y + B.y + C.y) / 3.0f; if (y < lo || y > hi) continue;
                    ++tops;
                    const int i0 = std::max(0, int((std::min({ A.x, B.x, C.x }) - g_bounds.gx0) / c)), i1 = std::min(g_bounds.nx - 1, int((std::max({ A.x, B.x, C.x }) - g_bounds.gx0) / c));
                    const int k0 = std::max(0, int((std::min({ A.z, B.z, C.z }) - g_bounds.gz0) / c)), k1 = std::min(g_bounds.nz - 1, int((std::max({ A.z, B.z, C.z }) - g_bounds.gz0) / c));
                    const float d0 = (B.z - C.z) * (A.x - C.x) + (C.x - B.x) * (A.z - C.z);
                    for (int i = i0; i <= i1; ++i) for (int k = k0; k <= k1; ++k)
                    {
                        const float px = g_bounds.gx0 + (i + 0.5f) * c, pz = g_bounds.gz0 + (k + 0.5f) * c;
                        if (std::fabs(d0) < 1e-9f) continue;
                        const float w0 = ((B.z - C.z) * (px - C.x) + (C.x - B.x) * (pz - C.z)) / d0, w1 = ((C.z - A.z) * (px - C.x) + (A.x - C.x) * (pz - C.z)) / d0;
                        if (w0 < -0.02f || w1 < -0.02f || w0 + w1 > 1.02f) continue;
                        float &h = g_bounds.top[size_t(k) * g_bounds.nx + i]; h = std::max(h, y);
                    }
                }
                {   // single stray cells (a cable, a spike of the mesh) are not furniture: a cell stays solid only with 3+
                    // solid neighbours
                    std::vector<float> keep = g_bounds.top;
                    for (int k = 0; k < g_bounds.nz; ++k) for (int i = 0; i < g_bounds.nx; ++i)
                    {
                        if (g_bounds.top[size_t(k) * g_bounds.nx + i] < -1e8f) continue;
                        int nb = 0;
                        for (int dk = -1; dk <= 1; ++dk) for (int di = -1; di <= 1; ++di)
                        { const int ii = i + di, kk = k + dk; if ((di || dk) && ii >= 0 && kk >= 0 && ii < g_bounds.nx && kk < g_bounds.nz && g_bounds.top[size_t(kk) * g_bounds.nx + ii] > -1e8f) ++nb; }
                        if (nb < 3) keep[size_t(k) * g_bounds.nx + i] = -1e9f;
                    }
                    g_bounds.top.swap(keep);
                }
                size_t solid = 0; for (float h : g_bounds.top) solid += h > -1e8f;
                {   // pieces: 4-connected cells of about the same height
                    const int NX = g_bounds.nx, NZ = g_bounds.nz;
                    g_bounds.region.assign(size_t(NX) * NZ, -1); g_bounds.rTop.clear(); g_bounds.rBottom.clear();
                    std::vector<int> stack;
                    for (int start = 0; start < NX * NZ; ++start)
                    {
                        if (g_bounds.top[start] < -1e8f || g_bounds.region[start] >= 0) continue;
                        const int id = int(g_bounds.rTop.size()); float mx = -1e9f;
                        stack.assign(1, start); g_bounds.region[start] = id;
                        while (!stack.empty())
                        {
                            const int q = stack.back(); stack.pop_back(); mx = std::max(mx, g_bounds.top[q]);
                            const int qi = q % NX, qk = q / NX;
                            const int nb[4][2] = { { qi + 1, qk }, { qi - 1, qk }, { qi, qk + 1 }, { qi, qk - 1 } };
                            for (const auto &b : nb)
                            {
                                if (b[0] < 0 || b[1] < 0 || b[0] >= NX || b[1] >= NZ) continue;
                                const int w = b[1] * NX + b[0];
                                if (g_bounds.region[w] >= 0 || g_bounds.top[w] < -1e8f || std::fabs(g_bounds.top[w] - g_bounds.top[q]) > 0.08f) continue;
                                g_bounds.region[w] = id; stack.push_back(w);
                            }
                        }
                        g_bounds.rTop.push_back(mx);
                    }
                    // each piece's sides: 5 cm height bins covered by side triangles at or near its cells
                    const float fl = g_bounds.floorY; const int NB = std::max(1, int(((g_bounds.ceilY < 1e8f ? g_bounds.ceilY : fl + 3.0f) - fl) / 0.05f) + 1);
                    std::vector<std::vector<uint8_t>> bins(g_bounds.rTop.size(), std::vector<uint8_t>(size_t(NB), 0));
                    std::vector<int> seen;
                    for (size_t t = 0; t + 2 < sides.size(); t += 3)
                    {
                        const V3 &A = sides[t], &B = sides[t + 1], &C = sides[t + 2];
                        const float cxm = (A.x + B.x + C.x) / 3.0f, czm = (A.z + B.z + C.z) / 3.0f;
                        const float y0 = std::min({ A.y, B.y, C.y }), y1 = std::max({ A.y, B.y, C.y });
                        const int ci = int((cxm - g_bounds.gx0) / c), ck = int((czm - g_bounds.gz0) / c);
                        seen.clear();
                        for (int dk = -2; dk <= 2; ++dk) for (int di = -2; di <= 2; ++di)
                        {
                            const int ii = ci + di, kk = ck + dk; if (ii < 0 || kk < 0 || ii >= NX || kk >= NZ) continue;
                            const int id = g_bounds.region[size_t(kk) * NX + ii];
                            if (id < 0 || std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
                            seen.push_back(id);
                            if (y0 > g_bounds.rTop[id] + 0.05f) continue;   // above the piece: not its side
                            const int b0 = std::clamp(int((y0 - fl) / 0.05f), 0, NB - 1), b1 = std::clamp(int((std::min(y1, g_bounds.rTop[id]) - fl) / 0.05f), 0, NB - 1);
                            for (int b = b0; b <= b1; ++b) bins[id][b] = 1;
                        }
                    }
                    // the bottom: down from the top while the sides go on (gaps up to 15 cm); near the floor = the floor
                    size_t toFloor = 0;
                    for (size_t id = 0; id < g_bounds.rTop.size(); ++id)
                    {
                        const int bt = std::clamp(int((g_bounds.rTop[id] - fl) / 0.05f), 0, NB - 1);
                        int b = bt, last = bt, gap = 0;
                        for (; b >= 0; --b) { if (bins[id][b]) { last = b; gap = 0; } else if (++gap > 3) break; }
                        float bottom = fl + last * 0.05f;
                        if (last == bt) bottom = g_bounds.rTop[id] - 0.06f;       // no sides found: just its top (a slab)
                        if (bottom < fl + 0.2f) { bottom = fl - 0.1f; ++toFloor; }
                        g_bounds.rBottom.push_back(bottom);
                    }
                    std::fprintf(stderr, "[arbounds] furniture: %zu pieces, %zu of them standing on the floor\n", g_bounds.rTop.size(), toFloor);
                }
                }
                size_t solidCells = 0; for (float h : g_bounds.top) solidCells += h > -1e8f;
                if (roomLog()) std::fprintf(stderr, "[arbounds] room outline: %zu walls, floor %.2f m, ceiling %.2f m; furniture: %zu tops -> %zu solid cells of 5 cm (%.2f m2)\n",
                             g_bounds.walls.size(), g_bounds.floorY, g_bounds.ceilY, tops, solidCells, solidCells * c * c); else std::fprintf(stderr, "[arbounds] room outline: %zu walls; furniture: %zu tops\n", g_bounds.walls.size(), tops);
            }
        }
        {   // [arlayout] the shell: one plane per Space Setup triangle, in game space -- only if the room is convex
            // (every layout corner on the inner side of every plane, 5 cm slack); an L-shaped room keeps just the triangles
            auto toGame = [&](V3 p) { const V3 r = sub(p, origin); const V3 q{ cy * r.x + sy * r.z, r.y, -sy * r.x + cy * r.z }; return V3{ q.x * s, -q.y * s, -q.z * s }; };
            g_shell.clear();
            for (size_t t = layoutFirst; t + 2 < pts.size(); t += 3)
            {
                if (portalMode() && g_portal.have && dot(g_portal.n, sub(pts[t], g_portal.p)) > 0.05f && dot(g_portal.n, sub(pts[t + 1], g_portal.p)) > 0.05f &&
                    dot(g_portal.n, sub(pts[t + 2], g_portal.p)) > 0.05f) continue;   // [arportal] a wall wholly in the world half is gone
                const V3 a = toGame(pts[t]), b = toGame(pts[t + 1]), c = toGame(pts[t + 2]);
                V3 nn = cross(sub(b, a), sub(c, a)); const float l = std::sqrt(dot(nn, nn)); if (!(l > 0.0f)) continue;
                if (l * 0.5f < 0.75f * s * s) continue;   // a door / window plane (< 1.5 m2 per plane): not part of the shell
                nn = { nn.x / l, nn.y / l, nn.z / l };
                g_shell.push_back({ nn, dot(nn, a) });
                if (roomLog()) std::fprintf(stderr, "[arroom]   shell plane #%zu: n (%.2f %.2f %.2f) d %.1f\n", g_shell.size() - 1, nn.x, nn.y, nn.z, dot(nn, a));
            }
            // convex: every wall corner on the inner side of every wall (the floor / ceiling rectangles are the plane's
            // own bounding box, often turned against the walls: their corners stick out and say nothing)
            bool convex = !g_shell.empty();
            for (size_t t = layoutFirst; convex && t + 2 < pts.size(); t += 3)
            {
                const V3 nr = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(nr, nr));
                if (!(l > 0.0f) || std::fabs(nr.y / l) > 0.5f) continue;   // only wall triangles' corners
                for (int k = 0; k < 3 && convex; ++k)
                {
                    const V3 v = toGame(pts[t + k]);
                    for (const auto &pl : g_shell) if (std::fabs(pl.first.y) < 0.5f && dot(pl.first, v) - pl.second < -0.15f * s) { convex = false; break; }
                }
            }
            if (!g_shell.empty()) std::fprintf(stderr, "[arroom] Space Setup shell: %zu planes, %s\n", g_shell.size(), convex ? "convex -> fighters are kept inside" : "NOT convex -> triangles only");
            if (!convex) g_shell.clear();
        }
        if (portalMode() && g_portal.have)
        {   // [arportal] the room's cross-section along the cut (for the portal's opening and its seam): where the floor
            // line p + u T meets the Space Setup walls, and the ceiling; then everything beyond the cut goes
            const V3 T{ -g_portal.n.z, 0.0f, g_portal.n.x };
            float u0 = -1e9f, u1 = 1e9f, ceil = 1e9f;
            for (size_t t = layoutFirst; t + 2 < pts.size(); t += 3)
            {
                V3 nn = cross(sub(pts[t + 1], pts[t]), sub(pts[t + 2], pts[t])); const float l = std::sqrt(dot(nn, nn)); if (!(l > 0.0f)) continue;
                nn = { nn.x / l, nn.y / l, nn.z / l }; const float d = dot(nn, pts[t]);
                if (nn.y < -0.9f) { ceil = std::min(ceil, -d); continue; }   // the ceiling: -y >= d
                if (std::fabs(nn.y) > 0.3f || l * 0.5f < 0.5f) continue;   // walls only, no door / window frames
                const float a = dot(nn, T), b = dot(nn, g_portal.p) - d;    // inside: b + u a >= 0
                if (std::fabs(a) < 1e-3f || b < -0.05f) continue;            // parallel to the cut, or the point is not inside this wall
                const float uu = -b / a;
                if (a > 0.0f) u0 = std::max(u0, uu); else u1 = std::min(u1, uu);
            }
            g_portal.u0 = (u0 > -1e8f && u0 < 0.0f) ? u0 : -2.0f; g_portal.u1 = (u1 < 1e8f && u1 > 0.0f) ? u1 : 2.0f;
            g_portal.h = ceil < 1e8f && ceil - g_portal.p.y > 1.0f ? ceil - g_portal.p.y : 2.6f;
            std::vector<V3> scanPart(pts.begin(), pts.begin() + std::ptrdiff_t(layoutFirst)), layoutPart(pts.begin() + std::ptrdiff_t(layoutFirst), pts.end());
            const size_t before = pts.size() / 3;
            {   // [arportal] the world half of the real room (its walls, floor, ceiling, furniture tops) in game space: the
                // surface the glitch crawls over when the world takes that half (the renderer's far canvas)
                std::vector<V3> far(pts.begin() + std::ptrdiff_t(layoutFirst), pts.end());   // the shell only: furniture is swallowed
                clipTris(far, g_portal.p, g_portal.n, true);
                std::lock_guard<std::mutex> l(g_portalMx);
                g_farCanvas.clear(); g_farCanvas.reserve(far.size() * 3);
                for (const V3 &v : far) { const V3 q = toGameP(v, origin, cy, sy, s); g_farCanvas.push_back(q.x); g_farCanvas.push_back(q.y); g_farCanvas.push_back(q.z); }
                ++g_farCanvasGen;
            }
            clipTris(scanPart, g_portal.p, g_portal.n, false); clipTris(layoutPart, g_portal.p, g_portal.n, false);
            pts = scanPart; layoutFirst = pts.size(); pts.insert(pts.end(), layoutPart.begin(), layoutPart.end());
            // the plane in game space: the room -> game map is a rotation (+ scale, + origin), so it maps the normal too
            const V3 gp = toGameP(g_portal.p, origin, cy, sy, s), gq = toGameP(V3{ g_portal.p.x + g_portal.n.x, g_portal.p.y, g_portal.p.z + g_portal.n.z }, origin, cy, sy, s);
            V3 gn = sub(gq, gp); { const float l = std::sqrt(dot(gn, gn)); gn = { gn.x / l, gn.y / l, gn.z / l }; }
            g_portal.gn = gn; g_portal.gd = dot(gn, gp); g_portal.gp = gp;
            std::fprintf(stderr, "[arportal] cut at room (%.3f %.3f %.3f) facing (%.3f %.3f): room %.2f..%.2f m along it, %.2f m high; %zu -> %zu room triangles on the player's side\n",
                         g_portal.p.x, g_portal.p.y, g_portal.p.z, g_portal.n.x, g_portal.n.z, g_portal.u0, g_portal.u1, g_portal.h, before, pts.size() / 3);
            std::fprintf(stderr, "[arportal]   (PS2X_AR_PORTAL_AT=%.3f,%.3f,%.3f,%.3f,%.3f repeats this cut)\n", g_portal.p.x, g_portal.p.y, g_portal.p.z, g_portal.n.x, g_portal.n.z);
        }
        // room (metres, y up) -> game: centred on the origin, rotated about up, scaled, and turned 180 degrees about x
        // (game up is -y): (x, y, z) -> (x, -y, -z). A proper rotation, so the open side stays the open side.
        g_room.verts.clear(); g_room.tris.clear(); g_room.nodes.clear(); g_room.box.clear(); g_room.cen.clear();
        // weld identical corners (0.25 mm, like Smash's reader): the game indexes shared vertices, and unwelded the
        // mesh would not fit the 16 MB window
        std::unordered_map<uint64_t, uint32_t> weld; weld.reserve(pts.size());
        std::vector<uint32_t> corner(pts.size());
        for (size_t i = 0; i < pts.size(); ++i)
        {
            const V3 &p = pts[i];
            const auto q4 = [](float f) { return uint64_t(int64_t(std::lround(f * 4000.f)) + (1 << 20)) & 0x1FFFFF; };
            const uint64_t key = q4(p.x) | (q4(p.y) << 21) | (q4(p.z) << 42);
            auto it = weld.emplace(key, uint32_t(g_room.verts.size()));
            if (it.second)
            {
                V3 r = sub(p, origin);
                const V3 q{ cy * r.x + sy * r.z, r.y, -sy * r.x + cy * r.z };
                g_room.verts.push_back({ q.x * s, -q.y * s, -q.z * s });
            }
            corner[i] = it.first->second;
        }
        std::vector<std::array<float, 6>> &box = g_room.box; std::vector<V3> &cen = g_room.cen;
        for (size_t t = 0; t * 3 + 2 < corner.size(); ++t)
        {
            const uint32_t i0 = corner[t * 3], i1 = corner[t * 3 + 1], i2 = corner[t * 3 + 2];
            if (i0 == i1 || i1 == i2 || i0 == i2) continue;   // collapsed by welding
            const V3 &a = g_room.verts[i0], &b = g_room.verts[i1], &c = g_room.verts[i2];
            V3 n = cross(sub(b, a), sub(c, a)); const float l = std::sqrt(dot(n, n));
            if (!(l > 1e-6f)) continue;   // degenerate
            {   // PS2X_AR_RADIUS=<m>: DIAGNOSTIC only -- keep triangles within that horizontal distance of the arena centre
                static const float s_r = [](){ const char *v = std::getenv("PS2X_AR_RADIUS"); return v && v[0] ? float(std::atof(v)) : 0.0f; }();
                if (s_r > 0.0f)
                {
                    const float cx = (a.x + b.x + c.x) / 3.0f, cz = (a.z + b.z + c.z) / 3.0f;
                    if (cx * cx + cz * cz > (s_r * s) * (s_r * s)) continue;
                }
            }
            n = { n.x / l, n.y / l, n.z / l };
            g_room.tris.push_back({ { i0, i1, i2 }, n, dot(n, a) });
            g_room.tris.back().layout = t * 3 >= layoutFirst;
            box.push_back({ std::min({ a.x, b.x, c.x }), std::min({ a.y, b.y, c.y }), std::min({ a.z, b.z, c.z }),
                            std::max({ a.x, b.x, c.x }), std::max({ a.y, b.y, c.y }), std::max({ a.z, b.z, c.z }) });
            cen.push_back({ (a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3 });
        }
        for (int k = 0; k < 3; ++k) { g_room.mn[k] = 1e30f; g_room.mx[k] = -1e30f; }
        for (const auto &bx : box) for (int k = 0; k < 3; ++k) { g_room.mn[k] = std::min(g_room.mn[k], bx[k]); g_room.mx[k] = std::max(g_room.mx[k], bx[3 + k]); }
        if (roomLog()) std::fprintf(stderr, "[arroom] room: %zu vertices, %zu triangles; %.1f units/m, AABB (%g %g %g)..(%g %g %g)\n",
                     g_room.verts.size(), g_room.tris.size(), s, g_room.mn[0], g_room.mn[1], g_room.mn[2], g_room.mx[0], g_room.mx[1], g_room.mx[2]); else std::fprintf(stderr, "[arroom] room: %zu vertices, %zu triangles; %.1f units/m\n", g_room.verts.size(), g_room.tris.size(), s);
        g_room.roomVerts = g_room.verts.size(); g_room.roomTris = g_room.tris.size();
        {   // a room without one surface to stand on (no Space Setup yet, no scan: the desktop) must not replace the arena's
            // ground -- the fighters fell through it, the camera ended under the ground and a story fight hung (26.10.).
            // It becomes the room once the Space Setup arrives (that builds it anew). It is still READY -- placed, its
            // mapping to the game holds --: the headset reads its Space Setup only through that mapping, and a room that
            // was not ready until it had a floor never got one (the Quest's room never came, the fight stayed on the
            // floating screen -- headset test 26.10. evening)
            size_t level = 0; for (const Tri &t : g_room.tris) level += std::fabs(t.n.y) > 0.9f;
            g_room.noFloor = !level && !portalMode();
            if (g_room.noFloor)
            {
                static bool s_said = false;
                if (!s_said) { s_said = true; std::fprintf(stderr, "[arroom] the room has no floor (yet): the arena keeps its own ground\n"); }
            }
        }
        g_room.ready = true;
        return true;
    }

    // One mesh per arena cell: the triangles overlapping the cell's rectangle (+ kMargin), so no mesh passes the
    // game's 16-bit triangle lists (0x2315b8 stores leaf triangle indices with sh/lhu). All meshes share the welded
    // vertex array; offsets are words from the stage file (uint32 wrap is what the game computes).
    constexpr float kMargin = 40.0f;   // game units (~70 cm): walls just across a cell border still count
    void writeHeader(uint8_t *rdram, uint32_t at, uint32_t pool, uint32_t nodes, uint32_t tris, uint32_t nodAddr, uint32_t triAddr, uint32_t vtxAddr, const float *mn, const float *mx)
    {
        wr32(rdram, at + 0x00u, nodes); wr32(rdram, at + 0x04u, tris); wr32(rdram, at + 0x08u, 0u);
        wr32(rdram, at + 0x0Cu, (nodAddr - pool) / 4u); wr32(rdram, at + 0x10u, (triAddr - pool) / 4u); wr32(rdram, at + 0x14u, (vtxAddr - pool) / 4u);
        std::memcpy(rdram + at + 0x18u, mn, 12); std::memcpy(rdram + at + 0x24u, mx, 12);
    }
    // A mesh of the given room triangles at 'at' (header, triangles, BVH); returns its header address, 0 if it does not fit.
    uint32_t emitMesh(uint8_t *rdram, uint32_t &at, uint32_t pool, uint32_t vtx, const std::vector<int> &idx, uint32_t flags, std::vector<int> &local)
    {
        for (size_t k = 0; k < idx.size(); ++k) local[idx[k]] = int(k);
        const uint32_t hdr = at; at += 0x30u;
        const uint32_t tri = at; at += uint32_t(idx.size()) * 32u;
        if (at > kMeshLimit) return 0;
        for (int t : idx)
        {
            const Tri &tr = g_room.tris[t];
            uint8_t *p = rdram + tri + uint32_t(local[t]) * 32u;
            const uint32_t fl = tr.flags ? tr.flags : flags;   // [arportal] the arena's ground keeps the game's flags
            std::memcpy(p, &fl, 4); std::memcpy(p + 4, tr.i, 12);
            const float pl[4] = { tr.n.x, tr.n.y, tr.n.z, tr.d }; std::memcpy(p + 16, pl, 16);
        }
        g_room.nodes.clear(); g_room.nodes.reserve(idx.size() * 2);
        std::vector<int> order = idx;
        build(order, 0, int(order.size()), g_room.box, g_room.cen, local);
        const uint32_t nod = at; at += uint32_t(g_room.nodes.size()) * 32u;
        if (at > kMeshLimit) return 0;
        for (size_t k = 0; k < g_room.nodes.size(); ++k)
        {
            const Node &n = g_room.nodes[k]; uint8_t *p = rdram + nod + uint32_t(k) * 32u;
            std::memcpy(p, n.mn, 12); std::memcpy(p + 12, n.mx, 12); std::memcpy(p + 24, &n.a, 4); std::memcpy(p + 28, &n.b, 4);
        }
        writeHeader(rdram, hdr, pool, uint32_t(g_room.nodes.size()), uint32_t(idx.size()), nod, tri, vtx, g_room.nodes[0].mn, g_room.nodes[0].mx);
        for (int t : idx) local[t] = -1;
        return hdr;
    }

    // BT3 splits collision in two: the cell's GROUND mesh (landing, ground crashes; queried for floors) and the cell's
    // OBJECT list (rock pillars, buildings: what a fighter flying or knocked sideways hits). So the room's upward-facing
    // surfaces (floor, desk top, monitor top) become each cell's ground, and every other surface (walls, monitor front,
    // PC sides, desk edge) one object per cell with rock flags. Objects are entries {0 = intact mesh, state index, mesh,
    // 0} checked against the stage's object state table (hdr+0x48, 0x50 bytes per object, bit 0 = destroyed); the room
    // object gets its OWN state record in the extra RAM (a copy of a rock's, index chosen so table + index * 0x50 lands
    // on it), and its destroyed bit is cleared every frame: the game's crash reaction plays, the monitor never vanishes.
    // [arportal] the arena's own ground behind the cut: the triangles of every original ground mesh, clipped to the world
    // side, appended to the room (they are game space already) as stage triangles with the game's flags. The room's own
    // part stays first (roomVerts / roomTris), so a second link starts from it again.
    std::mutex &placeMx();
    std::atomic<uint32_t> &roomGen();
    void mergeStage(uint8_t *rdram, uint32_t pool)
    {
        std::lock_guard<std::mutex> l(placeMx());
        g_room.verts.resize(g_room.roomVerts); g_room.tris.resize(g_room.roomTris); g_room.box.resize(g_room.roomTris); g_room.cen.resize(g_room.roomTris);
        std::vector<uint32_t> meshes;
        for (const OrigCell &c : g_origCells) if (c.mesh && std::find(meshes.begin(), meshes.end(), c.mesh) == meshes.end()) meshes.push_back(c.mesh);
        size_t seen = 0;
        const V3 gp{ g_portal.gn.x * g_portal.gd, g_portal.gn.y * g_portal.gd, g_portal.gn.z * g_portal.gd };
        std::vector<V3> tri;
        for (uint32_t m : meshes)
        {
            const uint32_t ma = m & 0x1FFFFFFFu;
            if (ma + 0x30u > PS2_RAM_NATIVE_SIZE) continue;
            const uint32_t nt = rd32(rdram, ma + 4u);
            const uint32_t ta = (pool + (rd32(rdram, ma + 0x10u) << 2)) & 0x1FFFFFFFu, va = (pool + (rd32(rdram, ma + 0x14u) << 2)) & 0x1FFFFFFFu;
            if (nt == 0u || nt > 400000u || ta + nt * 32u > PS2_RAM_NATIVE_SIZE || va >= PS2_RAM_NATIVE_SIZE) continue;
            for (uint32_t t = 0; t < nt; ++t)
            {
                uint32_t fl, ix[3]; std::memcpy(&fl, rdram + ta + t * 32u, 4); std::memcpy(ix, rdram + ta + t * 32u + 4u, 12);
                tri.resize(3); bool ok = true;
                for (int k = 0; k < 3 && ok; ++k)
                {
                    const uint32_t a = va + ix[k] * 16u;
                    if (ix[k] > 0x400000u || a + 12u > PS2_RAM_NATIVE_SIZE) { ok = false; break; }
                    float f[3]; std::memcpy(f, rdram + a, 12); tri[k] = { f[0], f[1], f[2] };
                }
                if (!ok) continue;
                ++seen;
                clipTris(tri, gp, g_portal.gn, true);
                for (size_t q = 0; q + 2 < tri.size(); q += 3)
                {
                    const V3 a = tri[q], b = tri[q + 1], c = tri[q + 2];
                    V3 n = cross(sub(b, a), sub(c, a)); const float ln = std::sqrt(dot(n, n)); if (!(ln > 1e-6f)) continue;
                    n = { n.x / ln, n.y / ln, n.z / ln };
                    const uint32_t i0 = uint32_t(g_room.verts.size()); g_room.verts.push_back(a); g_room.verts.push_back(b); g_room.verts.push_back(c);
                    Tri tr; tr.i[0] = i0; tr.i[1] = i0 + 1; tr.i[2] = i0 + 2; tr.n = n; tr.d = dot(n, a); tr.flags = fl ? fl : kTerrainFlags; tr.stage = true;
                    g_room.tris.push_back(tr);
                    g_room.box.push_back({ std::min({ a.x, b.x, c.x }), std::min({ a.y, b.y, c.y }), std::min({ a.z, b.z, c.z }),
                                           std::max({ a.x, b.x, c.x }), std::max({ a.y, b.y, c.y }), std::max({ a.z, b.z, c.z }) });
                    g_room.cen.push_back({ (a.x + b.x + c.x) / 3, (a.y + b.y + c.y) / 3, (a.z + b.z + c.z) / 3 });
                }
            }
        }
        std::fprintf(stderr, "[arportal] the arena's ground behind the cut: %zu meshes, %zu of their triangles -> %zu on the world side\n",
                     meshes.size(), seen, g_room.tris.size() - g_room.roomTris);
        roomGen().fetch_add(1);
    }
    constexpr uint32_t kGroundFlags = 0x10000002u;   // terrain (as the arena's ground)
    bool isFloor(const Tri &t) { return t.n.y < -0.5f; }   // game up = -y: the open side faces up
    bool write(uint8_t *rdram, uint32_t pool, uint32_t hdrStage, uint32_t cells, uint32_t ncell)
    {
        if ((kMeshAddr - pool) & 3u) { std::fprintf(stderr, "[arroom] stage file 0x%x is not word aligned to the mesh window\n", pool); return false; }
        if (portalMode() && g_portal.have) mergeStage(rdram, pool);   // [arportal]
        uint32_t at = kMeshAddr;
        const uint32_t vtx = at;
        for (const V3 &v : g_room.verts) { const float f[4] = { v.x, v.y, v.z, 1.0f }; std::memcpy(rdram + at, f, 16); at += 16u; }
        const uint32_t empty = at; at += 0x30u;
        const float zero[3] = { 0, 0, 0 };
        writeHeader(rdram, empty, pool, 0u, 0u, empty, empty, vtx, zero, zero);
        g_room.cellMesh.assign(ncell, empty);
        g_room.cellObjects.assign(ncell, 0u); g_room.cellObjCount.assign(ncell, 0u); g_room.roomEntries.clear();
        size_t maxG = 0, maxW = 0, used = 0, keptObj = 0;
        std::vector<int> local(g_room.tris.size(), -1);
        // the room object's state record: a copy of a rock's (type 3, else the first intact one)
        const uint32_t table = rd32(rdram, hdrStage + 0x48u) & 0x1FFFFFFFu;
        uint32_t tmpl = table;
        for (uint32_t k = 0; k < 16u; ++k) if (rd32(rdram, table + k * 0x50u + 8u) == 3u) { tmpl = table + k * 0x50u; break; }
        std::memcpy(g_room.stateRec, rdram + tmpl, sizeof(g_room.stateRec));
        g_room.stateRec[0] &= ~1u;
        for (uint32_t i = 0; i < ncell; ++i)
        {
            float f[16]; std::memcpy(f, rdram + cells + i * 64u, 64);
            const float cx = f[8], cz = f[10], hx = f[12], hz = f[14];
            const float x0 = cx - hx - kMargin, x1 = cx + hx + kMargin, z0 = cz - hz - kMargin, z1 = cz + hz + kMargin;
            std::vector<int> ground, walls;
            for (size_t t = 0; t < g_room.tris.size(); ++t)
            {
                const auto &bx = g_room.box[t];
                if (bx[3] >= x0 && bx[0] <= x1 && bx[5] >= z0 && bx[2] <= z1) (isFloor(g_room.tris[t]) || g_room.tris[t].stage ? ground : walls).push_back(int(t));
            }
            // (no 16-bit limit: the fighters' walks 0x231768 -> leaf callbacks read the leaf's triangle with lw; only the
            //  gather path 0x231670 / 0x2315b8, which nothing calls, stores halfwords)
            if (!ground.empty()) { const uint32_t m = emitMesh(rdram, at, pool, vtx, ground, kGroundFlags, local); if (!m) break; g_room.cellMesh[i] = m; }
            uint32_t roomObj = 0;
            // The room's walls and furniture are NOT given to the game as rocks (cell objects): its computer opponent
            // treated them as obstacles between the fighters and hardly attacked -- a story fight in the room went 4
            // minutes with 1-2 blows, with them gone it ended by KO in 112 s, as without the room (94 s; 26.10.). The
            // walls block all the same: constrainFighters() holds the fighters against the room's own triangles. (What
            // goes: the game's crash reaction when a fighter is knocked into a wall.)
            std::vector<std::array<uint32_t, 4>> entries;
            if (portalMode() && g_portal.have && i < g_origCells.size())
            {   // [arportal] the arena's rocks / buildings of this cell that stand in the world half stay
                const OrigCell &oc = g_origCells[i];
                const uint32_t la = oc.objList & 0x1FFFFFFFu;
                if (oc.objN && oc.objN < 512u && la && la + oc.objN * 16u <= PS2_RAM_NATIVE_SIZE)
                    for (uint32_t k = 0; k < oc.objN; ++k)
                    {
                        std::array<uint32_t, 4> e; std::memcpy(e.data(), rdram + la + k * 16u, 16);
                        const uint32_t ma = e[2] & 0x1FFFFFFFu; if (ma + 0x30u > PS2_RAM_NATIVE_SIZE) continue;
                        float bb[6]; std::memcpy(bb, rdram + ma + 0x18u, 24);
                        if (portalSide(V3{ (bb[0] + bb[3]) * 0.5f, (bb[1] + bb[4]) * 0.5f, (bb[2] + bb[5]) * 0.5f }) > 0.0f) { entries.push_back(e); ++keptObj; }
                    }
            }
            if (roomObj) entries.push_back({ 0u, 0u, roomObj, 0u });   // state index patched below, once the record's address is known
            if (!entries.empty())
            {
                const uint32_t arr = at; at += 16u * uint32_t(entries.size());
                for (size_t k = 0; k < entries.size(); ++k) std::memcpy(rdram + arr + k * 16u, entries[k].data(), 16);
                if (roomObj) g_room.roomEntries.push_back(arr + uint32_t(entries.size() - 1) * 16u);
                g_room.cellObjects[i] = arr; g_room.cellObjCount[i] = uint32_t(entries.size());
            }
            if (!ground.empty() || !walls.empty()) ++used;
            maxG = std::max(maxG, ground.size()); maxW = std::max(maxW, walls.size());
        }
        if (at > kMeshLimit) { std::fprintf(stderr, "[arroom] the room meshes do not fit the extra RAM window\n"); return false; }
        // the state record, at table + k * 0x50 (the game's own address arithmetic)
        const uint32_t k = (at - table + 0x4Fu) / 0x50u;
        g_room.stateAddr = table + k * 0x50u; g_room.stateIdx = k;
        if (g_room.stateAddr + 0x50u > kMeshLimit) { std::fprintf(stderr, "[arroom] no room for the object state record\n"); return false; }
        std::memcpy(rdram + g_room.stateAddr, g_room.stateRec, sizeof(g_room.stateRec));
        for (uint32_t a : g_room.roomEntries) wr32(rdram, a + 4u, k);
        if (portalMode() && g_portal.have) std::fprintf(stderr, "[arportal] %zu of the arena's rocks / buildings stand in the world half\n", keptObj);
        std::fprintf(stderr, "[arroom] linked to stage file 0x%x: %zu of %u cells hold room surfaces (max %zu ground / %zu wall triangles per cell), object state #%u at 0x%x (from 0x%x), %.1f MB at 0x%x\n",
                     pool, used, ncell, maxG, maxW, k, g_room.stateAddr, tmpl, (g_room.stateAddr + 0x50u - kMeshAddr) / 1048576.0, kMeshAddr);
        g_room.written = pool;
        return true;
    }
}

std::atomic<uint32_t> g_arRoomCells{0};   // cells pointed at the room this frame (diagnostics)
std::atomic<uint32_t> g_fightGen{0};          // [arspawn] counts the fights that started ([arover]: a fight runs)
std::atomic<uint32_t> g_arFighterCount{0};   // [armode] live fighter controllers (2 in a fight, 1 on character select, 0 in menus)
uint32_t arRoomFighterCount() { return g_arFighterCount.load(std::memory_order_relaxed); }
static std::mutex g_posMx; static V3 g_arFighterPos[2] = { { 0, 0, 0 }, { 0, 0, 0 } };
bool arRoomFighterPos(int i, float out[3])
{
    if (i < 0 || i > 1 || g_arFighterCount.load(std::memory_order_relaxed) < 2u) return false;
    std::lock_guard<std::mutex> l(g_posMx); out[0] = g_arFighterPos[i].x; out[1] = g_arFighterPos[i].y; out[2] = g_arFighterPos[i].z; return true;
}
// [arcrash] a fighter knocked into the room (wall, furniture, ceiling): what a rock does in the arena. In the game a
// knocked fighter flying into a rock breaks it and takes extra damage (200 / 600 / 1000 by the rock's size, measured
// 27.10. in Rocky Area): the rock check (func_1B15B8) marks the fighter (bit 0x40 + the rock's size bit), and the
// fighter's own update (sub_1CD558) turns the mark into the damage. The room's walls are no rocks (the computer
// opponent stopped attacking around them, 26.10.), so constrainFighters() notes the crash here and bt3WallCrash
// (game_overrides.cpp) sets the same mark after the next rock check -- the game's own code does the rest. One crash
// per knock (a fighter pinned in a corner is not hit again and again), the smallest rock's damage: the room is so
// small that nearly every knock ends at a wall.
static std::atomic<uint32_t> g_arWallCrash{0};
static std::atomic<bool> g_fightDecided{ false };   // [arover] the fight is decided (see arRoomFightLive below)
bool arTakeWallCrash(uint32_t i) { return i < 8u && (g_arWallCrash.fetch_and(~(1u << i)) & (1u << i)) != 0u; }

// ---- walls: BT3 has no horizontal blocking (fighters walk over mountains; an invisible limit keeps them in the arena),
// so the room's non-floor surfaces are enforced here, after the game's physics, like Mario's libsm64 against the scan.
// Each fighter is two spheres (feet, chest); a sphere overlapping a wall is pushed out along the surface, and a sphere
// centre that crossed a wall since the last frame (a fast knockback) is put back on the side it came from.
namespace
{
    struct WallBvh { std::vector<Node> nodes; std::vector<int> tris; bool built = false; } g_walls;
    int buildWalls(std::vector<int> &idx, int lo, int hi)
    {
        const int me = int(g_walls.nodes.size()); g_walls.nodes.push_back({});
        Node n{}; for (int k = 0; k < 3; ++k) { n.mn[k] = 1e30f; n.mx[k] = -1e30f; }
        for (int i = lo; i < hi; ++i) for (int k = 0; k < 3; ++k) { n.mn[k] = std::min(n.mn[k], g_room.box[idx[i]][k]); n.mx[k] = std::max(n.mx[k], g_room.box[idx[i]][3 + k]); }
        if (hi - lo <= 4) { n.a = lo; n.b = -(hi - lo) - 1; g_walls.nodes[me] = n; return me; }   // leaf: tris[lo .. lo+count)
        float cmn[3] = { 1e30f, 1e30f, 1e30f }, cmx[3] = { -1e30f, -1e30f, -1e30f };
        for (int i = lo; i < hi; ++i) { const V3 &c = g_room.cen[idx[i]]; const float cc[3] = { c.x, c.y, c.z }; for (int k = 0; k < 3; ++k) { cmn[k] = std::min(cmn[k], cc[k]); cmx[k] = std::max(cmx[k], cc[k]); } }
        int ax = 0; for (int k = 1; k < 3; ++k) if (cmx[k] - cmn[k] > cmx[ax] - cmn[ax]) ax = k;
        const int mid = (lo + hi) / 2;
        auto key = [&](int t) { const V3 &c = g_room.cen[t]; return ax == 0 ? c.x : ax == 1 ? c.y : c.z; };
        std::nth_element(idx.begin() + lo, idx.begin() + mid, idx.begin() + hi, [&](int p, int q) { return key(p) < key(q); });
        const int a = buildWalls(idx, lo, mid), b = buildWalls(idx, mid, hi);
        n.a = a; n.b = b; g_walls.nodes[me] = n;
        return me;
    }
    void ensureWalls()
    {
        if (g_walls.built) return;
        g_walls.built = true;
        for (size_t t = 0; t < g_room.tris.size(); ++t) if (!isFloor(g_room.tris[t]) && !g_room.tris[t].stage) g_walls.tris.push_back(int(t));
        if (!g_walls.tris.empty()) buildWalls(g_walls.tris, 0, int(g_walls.tris.size()));
        std::fprintf(stderr, "[arroom] wall constraint: %zu wall triangles, %zu nodes\n", g_walls.tris.size(), g_walls.nodes.size());
    }
    V3 closestOnTri(V3 p, V3 a, V3 b, V3 c)
    {   // Ericson, Real-Time Collision Detection 5.1.5
        const V3 ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
        const float d1 = dot(ab, ap), d2 = dot(ac, ap); if (d1 <= 0 && d2 <= 0) return a;
        const V3 bp = sub(p, b); const float d3 = dot(ab, bp), d4 = dot(ac, bp); if (d3 >= 0 && d4 <= d3) return b;
        const float vc = d1 * d4 - d3 * d2; if (vc <= 0 && d1 >= 0 && d3 <= 0) { const float v = d1 / (d1 - d3); return { a.x + ab.x * v, a.y + ab.y * v, a.z + ab.z * v }; }
        const V3 cp = sub(p, c); const float d5 = dot(ab, cp), d6 = dot(ac, cp); if (d6 >= 0 && d5 <= d6) return c;
        const float vb = d5 * d2 - d1 * d6; if (vb <= 0 && d2 >= 0 && d6 <= 0) { const float w = d2 / (d2 - d6); return { a.x + ac.x * w, a.y + ac.y * w, a.z + ac.z * w }; }
        const float va = d3 * d6 - d5 * d4;
        if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) { const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6)); return { b.x + (c.x - b.x) * w, b.y + (c.y - b.y) * w, b.z + (c.z - b.z) * w }; }
        const float den = 1.0f / (va + vb + vc), v = vb * den, w = vc * den;
        return { a.x + ab.x * v + ac.x * w, a.y + ab.y * v + ac.y * w, a.z + ab.z * v + ac.z * w };
    }
    template <class F> void wallsNear(float mn0, float mn1, float mn2, float mx0, float mx1, float mx2, F &&f)
    {
        if (g_walls.nodes.empty()) return;
        int st[128]; int sp = 0; st[sp++] = 0;
        while (sp)
        {
            const Node &n = g_walls.nodes[st[--sp]];
            if (mn0 > n.mx[0] || mx0 < n.mn[0] || mn1 > n.mx[1] || mx1 < n.mn[1] || mn2 > n.mx[2] || mx2 < n.mn[2]) continue;
            if (n.b < 0) { const int cnt = -n.b - 1; for (int i = 0; i < cnt; ++i) f(g_walls.tris[n.a + i]); continue; }
            if (sp < 126) { st[sp++] = n.a; st[sp++] = n.b; }
        }
    }
    // one sphere against the walls; returns the corrected centre. rShell: the radius against the Space Setup's walls and
    // ceiling (layout triangles), r against everything else (a detailed scan's monitor, PC ...).
    V3 resolveSphere(V3 c, V3 prev, float r, float rShell, int &hits)
    {
        const float rm = std::max(r, rShell);
        // a centre that crossed a wall plane (inside the triangle) since the last frame: back to the side it came from.
        // Also for long jumps: BT3's vanish teleports move a fighter 150-600 units in one frame, and they must not end
        // behind the real wall either (a cap let them through, 21.10.).
        const float smn[3] = { std::min(c.x, prev.x) - rm, std::min(c.y, prev.y) - rm, std::min(c.z, prev.z) - rm };
        const float smx[3] = { std::max(c.x, prev.x) + rm, std::max(c.y, prev.y) + rm, std::max(c.z, prev.z) + rm };
        wallsNear(smn[0], smn[1], smn[2], smx[0], smx[1], smx[2], [&](int t) {
            const Tri &tr = g_room.tris[t];
            const float rr = tr.layout ? rShell : r;
            const float d0 = dot(tr.n, prev) - tr.d, d1 = dot(tr.n, c) - tr.d;
            if (d0 > 0.0f && d1 < 0.0f)
            {
                const float s = d0 / (d0 - d1);
                const V3 x{ prev.x + (c.x - prev.x) * s, prev.y + (c.y - prev.y) * s, prev.z + (c.z - prev.z) * s };
                const V3 q = closestOnTri(x, g_room.verts[tr.i[0]], g_room.verts[tr.i[1]], g_room.verts[tr.i[2]]);
                const V3 dq = sub(q, x);
                if (dot(dq, dq) < 1e-4f) { c = { x.x + tr.n.x * rr, x.y + tr.n.y * rr, x.z + tr.n.z * rr }; ++hits; }
            }
        });
        // overlap: push out (a few passes for corners)
        for (int pass = 0; pass < 3; ++pass)
        {
            bool moved = false;
            wallsNear(c.x - rm, c.y - rm, c.z - rm, c.x + rm, c.y + rm, c.z + rm, [&](int t) {
                const Tri &tr = g_room.tris[t];
                const float rr = tr.layout ? rShell : r;
                const V3 q = closestOnTri(c, g_room.verts[tr.i[0]], g_room.verts[tr.i[1]], g_room.verts[tr.i[2]]);
                V3 dq = sub(c, q); const float d2 = dot(dq, dq);
                if (d2 >= rr * rr) return;
                const float d = std::sqrt(d2);
                V3 nrm = d > 1e-4f ? V3{ dq.x / d, dq.y / d, dq.z / d } : tr.n;
                if (dot(nrm, tr.n) < 0.0f && dot(tr.n, c) - tr.d < 0.0f) nrm = tr.n;   // behind a one-sided wall: out the front
                const float push = rr - (d > 1e-4f && dot(nrm, tr.n) >= 0.0f ? d : -d);
                c = { c.x + nrm.x * push, c.y + nrm.y * push, c.z + nrm.z * push };
                moved = true; ++hits;
            });
            if (!moved) break;
        }
        return c;
    }
    struct FighterTrack { bool have = false; V3 prev[2]; };
    FighterTrack g_track[8];
    // [arbounds] is (x, z) inside the room's outline? A ray's wall crossings, odd = inside -- but a Space Setup niche or
    // pillar is often an OPEN run of short walls (60 / 15 / 60 cm, 29.10.), and a ray through its open side counts one
    // crossing too many: a strip of the room beside it read as "outside", and the fighters there were put onto the
    // nearest wall frame after frame. So four rays (+x, -x, +z, -z) vote; an open piece sways at most the one through it.
    bool insideOutline(float x, float z)
    {
        int c[4] = { 0, 0, 0, 0 };
        for (const FootSeg &w : g_bounds.walls)
        {
            if ((w.az > z) != (w.bz > z)) { const float xx = w.ax + (z - w.az) * (w.bx - w.ax) / (w.bz - w.az); ++c[xx > x ? 0 : 1]; }
            if ((w.ax > x) != (w.bx > x)) { const float zz = w.az + (x - w.ax) * (w.bz - w.az) / (w.bx - w.ax); ++c[zz > z ? 2 : 3]; }
        }
        return (c[0] & 1) + (c[1] & 1) + (c[2] & 1) + (c[3] & 1) >= 2;
    }
    // ... and at least m from every wall's foot line
    bool wallClear(float x, float z, float m)
    {
        if (g_bounds.walls.empty()) return true;
        for (const FootSeg &w : g_bounds.walls)
        {
            const float ex = w.bx - w.ax, ez = w.bz - w.az, el = ex * ex + ez * ez; if (!(el > 0.0f)) continue;
            const float u = std::clamp(((x - w.ax) * ex + (z - w.az) * ez) / el, 0.0f, 1.0f);
            const float qx = w.ax + ex * u - x, qz = w.az + ez * u - z;
            if (qx * qx + qz * qz < m * m) return false;
        }
        return insideOutline(x, z);
    }
    // [arbounds] does the furniture block a body at grid cell (i, k) -- feet .. feet + bodyH, R cells of margin around?
    // The piece's highest top goes to *topOut.
    bool furnitureBlocks(int i, int k, float feet, float bodyH, int R, float *topOut)
    {
        bool blocked = false;
        for (int dk = -R; dk <= R; ++dk) for (int di = -R; di <= R; ++di)
        {
            const int ii = i + di, kk = k + dk; if (ii < 0 || kk < 0 || ii >= g_bounds.nx || kk >= g_bounds.nz) continue;
            const int id = g_bounds.region[size_t(kk) * g_bounds.nx + ii]; if (id < 0) continue;
            // a piece rising less than a step (25 cm) above the feet is stepped over, not a wall: small surface
            // irregularities should not push a fighter away every frame
            const float rise = g_bounds.rTop[id] - feet;
            if (rise > 0.06f && rise < 0.25f && g_bounds.rBottom[id] <= feet + 0.06f) continue;
            if (g_bounds.rTop[id] - 0.06f > feet && g_bounds.rBottom[id] < feet + bodyH) { blocked = true; if (topOut) *topOut = std::max(*topOut, g_bounds.rTop[id]); }
        }
        return blocked;
    }
    // [arrescue] room for a body with its feet at r (room metres, y up): inside the room's outline by the margin m, under
    // the ceiling, and no furniture in the way
    bool spotFree(const V3 &r, float m, float bodyH, const char **why = nullptr)
    {
        if (!g_bounds.have) return true;
        if (r.y + bodyH > g_bounds.ceilY || r.y < g_bounds.floorY - 0.02f) { if (why) *why = "height"; return false; }
        for (const FootSeg &w : g_bounds.walls)
        {
            const float ex = w.bx - w.ax, ez = w.bz - w.az, el = ex * ex + ez * ez; if (!(el > 0.0f)) continue;
            const float u = std::clamp(((r.x - w.ax) * ex + (r.z - w.az) * ez) / el, 0.0f, 1.0f);
            const float qx = w.ax + ex * u - r.x, qz = w.az + ez * u - r.z;
            if (qx * qx + qz * qz < m * m) { if (why) *why = "wall"; return false; }
        }
        if (!g_bounds.walls.empty() && !insideOutline(r.x, r.z)) { if (why) *why = "outside"; return false; }
        if (!g_bounds.top.empty())
        {
            const float c = g_bounds.cell;
            if (furnitureBlocks(int((r.x - g_bounds.gx0) / c), int((r.z - g_bounds.gz0) / c), r.y, bodyH, std::max(1, int(m / c + 0.5f)), nullptr)) { if (why) *why = "furniture"; return false; }
        }
        return true;
    }
    // [arsync] The game draws a fighter from its object (+0x950), which sub_1D7198 fills from the controller's body
    // during the frame; the frame's end -- where this used to run alone -- comes AFTER that, so a fighter moving into a
    // wall was drawn inside it and only then put back: it flew through the wall and reappeared in front of it. Now
    // sub_1D7198 runs it for its own fighter first (only = that fighter), and the frame's end does only the
    // fighters that did not come by there this frame.
    uint32_t g_syncFrame = 1;      // counted up at each frame's end
    uint32_t g_syncDone[8] = {};   // the frame a fighter was last held before its draw
    bool g_roomActive = false;     // the room replaced the arena at the last frame's end (the hook acts only then)
    uint32_t g_syncCalls = 0, g_endCalls = 0;   // fighters held at their sync / at the frame's end ([argap] line)
    void constrainFighters(uint8_t *rdram, int only = -1)
    {
        static const bool s_off = [](){ const char *v = std::getenv("PS2X_AR_WALLS"); return v && v[0] == '0'; }();
        if (s_off) return;
        ensureWalls();
        uint32_t n, base; fighterList(rdram, n, base);
        g_arFighterCount.store((n <= 8u && base >= 0x100000u && base < PS2_RAM_NATIVE_SIZE) ? n : 0u, std::memory_order_relaxed);
        for (uint32_t i = 0; i < 2u && i < n && base >= 0x100000u && base < PS2_RAM_NATIVE_SIZE; ++i)
        {   // [arstick] the two fighters' positions for the stick remap
            float q[3]; std::memcpy(q, rdram + base + i * 0x1600u + 0x10u, 12);
            if (std::isfinite(q[0]) && std::isfinite(q[2])) { std::lock_guard<std::mutex> l(g_posMx); g_arFighterPos[i] = { q[0], q[1], q[2] }; }
        }
        if (n == 0u || n > 8u || base < 0x100000u || base >= PS2_RAM_NATIVE_SIZE) return;
        static const float kOff[2] = { -3.5f, -8.5f };   // sphere centres above the feet (game up = -y)
        constexpr float kR = 6.0f;   // 10 cm: the whole body stays in front of a wall (3.5 let the shoulders sink in and the real wall hid the fighter, 22.10.)
        // [argap] the Space Setup's walls and ceiling keep more: 15 cm from the body's axis -- a body flying head first
        // reaches past the axis. The furniture keeps kR.
        constexpr float kWallR = 9.0f;
        if (only < 0)
        {   // every 300 frames: where the fighters are, in game units and in room metres (y up, the scan's frame)
            static uint32_t s_f = 0;
            if (++s_f % 300u == 0u)
                for (uint32_t i = 0; i < n; ++i)
                {
                    float p[3]; std::memcpy(p, rdram + base + i * 0x1600u + 0x10u, 12);
                    const float s = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw);
                    const float rx = (cy * p[0] + sy * p[2]) / s + g_room.origin.x, ry = -p[1] / s + g_room.origin.y, rz = (sy * p[0] - cy * p[2]) / s + g_room.origin.z;
                    float md = 1e9f; int mi = -1;
                    for (size_t k = 0; k < g_shell.size(); ++k) { const float dd = dot(g_shell[k].first, V3{ p[0], p[1], p[2] }) - g_shell[k].second; if (dd < md) { md = dd; mi = int(k); } }
                    if (roomLog()) std::fprintf(stderr, "[arroom] fighter %u: game (%.1f %.1f %.1f) = room (%.2f %.2f %.2f) m; nearest shell plane #%d at %.1f units\n", i, p[0], p[1], p[2], rx, ry, rz, mi, md);
                    static int s_scan = 0;
                    if (md < -20.0f && s_scan < 4)
                    {   // outside the room: every float triple in the 32 MB equal to this position (who else holds it?)
                        ++s_scan;
                        std::fprintf(stderr, "[arroom]   copies of fighter %u's position (controller 0x%x):", i, base + i * 0x1600u);
                        int found = 0;
                        for (uint32_t a = 0; a + 12u <= PS2_RAM_NATIVE_SIZE && found < 40; a += 4u)
                        {
                            float q[3]; std::memcpy(q, rdram + a, 12);
                            if (std::fabs(q[0] - p[0]) < 1e-2f && std::fabs(q[1] - p[1]) < 1e-2f && std::fabs(q[2] - p[2]) < 1e-2f) { std::fprintf(stderr, " 0x%x", a); ++found; }
                        }
                        std::fprintf(stderr, "\n");
                    }
                }
        }
        static bool s_knocked[8] = {}, s_armed[8] = {};   // [arcrash] status 0xA (knocked away); armed once per knock
        for (uint32_t i = 0; i < n; ++i)
        {
            if (only >= 0 && i != uint32_t(only)) continue;
            // The game syncs each fighter 4-6 times a frame (sub_1C2C80's phases): the frame-counting heuristics below
            // ([arspawn] still/age, [arrescue] stuck, the copy rescan) advance only on its first call of a frame.
            const bool firstThisFrame = i >= 8u || only < 0 || g_syncDone[i] != g_syncFrame;
            if (i < 8u)
            {
                if (only < 0 && g_syncDone[i] == g_syncFrame) continue;   // held before its draw this frame already
                if (only >= 0) g_syncDone[i] = g_syncFrame;   // (every sync: the game may move it between two)
            }
            ++(only >= 0 ? g_syncCalls : g_endCalls);
            const uint32_t body = base + i * 0x1600u + 0x10u;
            {
                const uint32_t c = base + i * 0x1600u;
                const bool kn = ((rdram[c + 0x1086u] | rdram[c + 0x10AEu]) & 0x04u) != 0u;   // func_1DAC78(ctrl, 0xA)
                if (kn && !s_knocked[i]) s_armed[i] = true;
                if (!kn) s_armed[i] = false;
                s_knocked[i] = kn;
            }
            float p[3]; std::memcpy(p, rdram + body, 12);
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]) || std::fabs(p[0]) > 1e5f) continue;
            // [arsync] the fighter is DRAWN with its root at body + body[+0x20] (sub_1D7198 + func_24E3F8), so the walls and
            // the ceiling test that point: the drawn fighter keeps the gap (the body alone came 2 cm from a wall)
            float off[3]; std::memcpy(off, rdram + body + 0x20u, 12);
            if (!std::isfinite(off[0]) || !std::isfinite(off[1]) || !std::isfinite(off[2]) || off[0] * off[0] + off[1] * off[1] + off[2] * off[2] > 150.0f * 150.0f)
                off[0] = off[1] = off[2] = 0.0f;
            FighterTrack &tk = g_track[i];
            V3 total{ 0, 0, 0 }; int hits = 0;
            bool regrouped = false;   // [arresize] moved to a start point by a resize: a teleport, not a hit (no crash damage, no bounce)
            {   // [arspawn] the game's start points are 1.36 m from the arena centre (+-51.4, +-61.3 units) -- 2.7 m
                // apart, far beyond any desk, so both fighters fell off it and fought under the table (22.10.). A fighter
                // standing on a start point is moved to 0.3 m from the centre on the same side (every copy follows
                // through the push path below). PS2X_AR_SPAWN_M=<m> sets the distance (0 = leave the game's points).
                // [arsize] the default grows with the fighters: 1.5 x their height (0.3 m at 20 cm, as before; 2.7 m at 1.8 m)
                // ([arresize] worked out every frame: the size can change while the game runs; a set PS2X_AR_SPAWN_M stays)
                static const float s_spawnEnv = [](){ const char *v = std::getenv("PS2X_AR_SPAWN_M"); return v && v[0] ? float(std::atof(v)) : -1.0f; }();
                // (on a desk at most 0.3 m, as at 20 cm: the 30 cm figures' 0.45 m put them at the edge of a 1 m desk)
                const float s_spawnM = s_spawnEnv >= 0.0f ? s_spawnEnv : portalMode() ? 1.2f
                                     : floorSized() ? 1.5f * fighterHeightM() : std::min(1.5f * fighterHeightM(), 0.3f);   // [arportal] life-size: 2.4 m apart along the cut
                // Every mode has its own start points: Dragon History's first fight puts them 1.3 and 1.5 m out (-76 14 /
                // 88 0), at the room's walls, where the computer stood pressed into a wall and was "rescued" over and over
                // (26.10.). So besides the duel's points, each fight's own are taken from the fighters: where a fighter
                // first stands still (5 frames, within the first 4 s of the fight), more than 0.45 m out.
                static const float kStart[2][2] = { { -51.4f, 61.3f }, { 51.4f, -61.3f } };
                static uint32_t s_gen = ~0u; static uint32_t s_age = 0; static V3 s_own[2], s_last[2]; static int s_still[2] = {}; static bool s_have[2] = {};
                if (i == 0u)
                {
                    const uint32_t gen = g_fightGen.load(std::memory_order_relaxed);
                    if (gen != s_gen) { s_gen = gen; s_age = 0; s_have[0] = s_have[1] = false; s_still[0] = s_still[1] = 0; g_arWallCrash.store(0u);   // ([arcrash] none carried into a new fight)
                                        g_regroup[0].store(false); g_regroup[1].store(false); }   // ([arresize] a new fight starts at its own start points)
                    if (firstThisFrame) ++s_age;
                }
                if (i < 2u && !s_have[i] && s_age < 120u && firstThisFrame)
                {
                    const V3 cur{ p[0], p[1], p[2] };
                    s_still[i] = (std::fabs(cur.x - s_last[i].x) < 1e-4f && std::fabs(cur.z - s_last[i].z) < 1e-4f) ? s_still[i] + 1 : 0;
                    s_last[i] = cur;
                    if (s_still[i] >= 5 && std::sqrt(cur.x * cur.x + cur.z * cur.z) > 2.25f * fighterHeightM() * g_room.scale)   // [arsize] (0.45 m at 20 cm)
                    {
                        s_have[i] = true; s_own[i] = cur;
                        std::fprintf(stderr, "[arspawn] fighter %u: this fight's start point (%.1f %.1f), %.2f m from the centre\n", i, cur.x, cur.z, std::sqrt(cur.x * cur.x + cur.z * cur.z) / g_room.scale);
                    }
                }
                // (only in a running fight with its two fighters: on the character select the one preview fighter was moved
                // -- and every RAM copy of its position with it; outside a fight the request waits, and a new fight clears it)
                if (i < 2u && g_arFighterCount.load(std::memory_order_relaxed) >= 2u && arRoomFightLive() && g_regroup[i].exchange(false))
                {   // [arresize] the size changed onto a desk / to a new place: this fighter to this size's start point on its
                    // own side (the duel's sides, so the two never land on one spot), around the new centre; its height
                    // stays (a fighter in the air stays in the air -- the game brings it down itself)
                    const float d = (s_spawnM > 0.0f ? s_spawnM : std::min(1.5f * fighterHeightM(), 0.3f)) * g_room.scale;
                    const float l = std::sqrt(kStart[i][0] * kStart[i][0] + kStart[i][1] * kStart[i][1]);
                    total = { kStart[i][0] / l * d - p[0], 0.0f, kStart[i][1] / l * d - p[2] }; ++hits; regrouped = true;
                    std::fprintf(stderr, "[arresize] fighter %u to its start point at the new size: (%.1f %.1f) -> (%.1f %.1f), %.2f m from the centre\n",
                                 i, p[0], p[2], p[0] + total.x, p[2] + total.z, d / g_room.scale);
                }
                float pts[3][2] = { { kStart[0][0], kStart[0][1] }, { kStart[1][0], kStart[1][1] }, { 0.0f, 0.0f } }; int npts = 2;
                if (i < 2u && s_have[i]) { pts[2][0] = s_own[i].x; pts[2][1] = s_own[i].z; npts = 3; }
                if (s_spawnM > 0.0f && hits == 0)
                    for (int k = 0; k < npts; ++k)
                        if (std::fabs(p[0] - pts[k][0]) < 1.5f && std::fabs(p[2] - pts[k][1]) < 1.5f)
                        {
                            const float l = std::sqrt(pts[k][0] * pts[k][0] + pts[k][1] * pts[k][1]), f = s_spawnM * g_room.scale / l;
                            total = { pts[k][0] * f - p[0], 0.0f, pts[k][1] * f - p[2] }; ++hits;
                            static int s_said = 0;
                            if (s_said++ < 8) std::fprintf(stderr, "[arspawn] fighter %u from the start point (%.1f %.1f) to (%.1f %.1f): %.2f m from the centre\n", i, p[0], p[2], p[0] + total.x, p[2] + total.z, s_spawnM);
                            break;
                        }
            }
            for (int s = 0; s < 2; ++s)
            {
                const V3 c{ p[0] + off[0] + total.x, p[1] + off[1] + kOff[s] + total.y, p[2] + off[2] + total.z };
                const V3 prev = tk.have ? tk.prev[s] : c;
                const V3 r = resolveSphere(c, prev, kR, kWallR, hits);
                total = { total.x + (r.x - c.x), total.y + (r.y - c.y), total.z + (r.z - c.z) };
            }
            const V3 tSph = total;   // [arstuck] the room triangles' share of the correction
            V3 dCeil{ 0, 0, 0 }, dOut{ 0, 0, 0 }, dFurn{ 0, 0, 0 };   // [arstuck] the bounds' shares (room metres)
            if (g_bounds.have)
            {   // [arbounds] ceiling, the room's outline and the furniture, in room metres (y up); the correction goes back
                // into game units (game up = -y; room = R(yaw) * game / scale + origin, R its own inverse up to 1/scale^2)
                const float s = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw); const V3 o = g_room.origin;
                const float gx = p[0] + off[0] + total.x, gy = p[1] + off[1] + total.y, gz = p[2] + off[2] + total.z;   // (as drawn)
                V3 r{ (cy * gx + sy * gz) / s + o.x, -gy / s + o.y, (sy * gx - cy * gz) / s + o.z };   // the feet
                const V3 r0 = r;
                const float m = kR / s;                                   // the body's margin against furniture (10 cm at the 20 cm scale)
                const float mWall = kWallR / s;                           // [argap] ... against the walls and the ceiling (15 cm)
                // the ceiling and the room's outline for feet at q (moves q; returns the ceiling's share)
                auto shellFix = [&](V3 &q) -> float {
                    float dc = 0.0f;
                    const float head = q.y + (-kOff[1]) / s + mWall;      // top of the upper sphere
                    if (head > g_bounds.ceilY) { dc = -(head - g_bounds.ceilY); q.y += dc; }   // the ceiling: a hard limit, not one triangle
                    // the outline: outside (insideOutline) -> onto the nearest wall, inside but closer than the margin ->
                    // away from it
                    float best = 1e9f; const FootSeg *bw = nullptr; float bpx = 0, bpz = 0;
                    for (const FootSeg &w : g_bounds.walls)
                    {
                        const float ex = w.bx - w.ax, ez = w.bz - w.az, el = ex * ex + ez * ez;
                        const float u = el > 0.0f ? std::clamp(((q.x - w.ax) * ex + (q.z - w.az) * ez) / el, 0.0f, 1.0f) : 0.0f;
                        const float qx = w.ax + ex * u, qz = w.az + ez * u, dd = (q.x - qx) * (q.x - qx) + (q.z - qz) * (q.z - qz);
                        if (dd < best) { best = dd; bw = &w; bpx = qx; bpz = qz; }
                    }
                    if (bw && !insideOutline(q.x, q.z)) { q.x = bpx + bw->nx * mWall; q.z = bpz + bw->nz * mWall; }
                    else
                        for (const FootSeg &w : g_bounds.walls)
                        {
                            const float ex = w.bx - w.ax, ez = w.bz - w.az, el = ex * ex + ez * ez; if (!(el > 0.0f)) continue;
                            const float u = ((q.x - w.ax) * ex + (q.z - w.az) * ez) / el; if (u < 0.0f || u > 1.0f) continue;
                            const float dist = (q.x - w.ax) * w.nx + (q.z - w.az) * w.nz;
                            if (dist > -mWall && dist < mWall) { q.x += w.nx * (mWall - dist); q.z += w.nz * (mWall - dist); }
                        }
                    return dc;
                };
                const V3 rOut0 = r;
                dCeil.y = shellFix(r);
                dOut = sub(r, rOut0); dOut.y = 0.0f;   // (the ceiling's share is dCeil)
                const V3 rFurn0 = r;
                if (!g_bounds.top.empty())
                {   // the furniture: a piece blocks the body (feet .. head, with its margin around) where it is solid, from
                    // its bottom to its top -- 6 cm of the top are left for standing on it (the mesh's tops are uneven)
                    // -> to the nearest free spot at this height, or onto the top when none is near
                    const float c = g_bounds.cell; const int R = std::max(1, int(m / c + 0.5f));
                    const float bodyH = (-kOff[1]) / s + m;
                    auto blockAt = [&](int i, int k, float feet, float *topOut) { return furnitureBlocks(i, k, feet, bodyH, R, topOut); };
                    const int ci = int((r.x - g_bounds.gx0) / c), ck = int((r.z - g_bounds.gz0) / c);
                    float h = -1e9f;
                    if (blockAt(ci, ck, r.y, &h))
                    {
                        bool moved = false;
                        for (int ring = 1; ring <= 40 && !moved; ++ring)
                        {
                            float bd = 1e9f; int bi = 0, bk = 0;
                            for (int dk = -ring; dk <= ring; ++dk) for (int di = -ring; di <= ring; ++di)
                            {
                                if (std::max(std::abs(di), std::abs(dk)) != ring) continue;
                                const int ii = ci + di, kk = ck + dk;
                                if (ii < 0 || kk < 0 || ii >= g_bounds.nx || kk >= g_bounds.nz || blockAt(ii, kk, r.y, nullptr)) continue;
                        // only a spot in the room, the walls' gap away: behind a wall is "free" of furniture, but a
                        // fighter beside a low obstacle at the wall must not be placed behind that wall.
                                if (!wallClear(g_bounds.gx0 + (ii + 0.5f) * c, g_bounds.gz0 + (kk + 0.5f) * c, mWall)) continue;
                                const float dd = float(di * di + dk * dk); if (dd < bd) { bd = dd; bi = ii; bk = kk; }
                            }
                            if (bd < 1e8f) { r.x = g_bounds.gx0 + (bi + 0.5f) * c; r.z = g_bounds.gz0 + (bk + 0.5f) * c; moved = true; }
                        }
                        if (!moved) r.y = h + 0.01f;
                        static int s_f = 0; if (s_f++ < 20) std::fprintf(stderr, "[arbounds] fighter %u inside furniture (top %.2f m, feet %.2f m) -> %s\n", i, h, r0.y, moved ? "to the nearest free spot" : "onto it");
                    }
                }
                dFurn = sub(r, rFurn0);
                {   // [argap] the ceiling has the last word: if an object leaves less than a body-height under the ceiling,
                    // moving a fighter back onto it would put the fighter through the ceiling. It is moved out next frame.
                    const float head = r.y + (-kOff[1]) / s + mWall;
                    if (head > g_bounds.ceilY) { const float k = head - g_bounds.ceilY; r.y -= k; dCeil.y -= k; }
                }
                const float dx = r.x - r0.x, dy = r.y - r0.y, dz = r.z - r0.z;
                if (dx * dx + dy * dy + dz * dz > 1e-8f)
                {
                    total.x += s * (cy * dx + sy * dz); total.y += -s * dy; total.z += s * (sy * dx - cy * dz); ++hits;
                }
            }
            {   // [arrescue] the last resort: a fighter the game keeps putting back where it is corrected (big corrections,
                // no progress) for 3/4 s is set down -- nothing may stay stuck -- NEXT TO ITS OPPONENT, on
                // the first free spot around it (its own side first, then the other directions, 25 then 40 cm out). It
                // went to the arena's centre: the computer, on its way to a fighter knocked into a corner of the room, got
                // stuck on furniture again and again and was carried back every time -- 8 rescues, no more blows, the two
                // no more hits landed. The centre stays for a fighter with no free spot near the other.
                static uint32_t s_stuck[8] = {}; static V3 s_at[8];
                const V3 now{ p[0], p[1], p[2] };
                const float tl2 = total.x * total.x + total.y * total.y + total.z * total.z, mv2 = dot(sub(now, s_at[i]), sub(now, s_at[i]));
                // big corrections only: running / flying against a wall or the ceiling is pushed back by its speed each
                // frame (up to ~6 units) and is no reason -- 8 rescues in one desktop fight with 4 units (26.10.)
                // ... and only where the body cannot be: in furniture, outside the room's outline, in the ceiling. Pressed
                // against a wall it is not stuck: the computer backs off to charge its ki, the wall pushes it out, the game
                // puts it back to where it stands -- that read as "stuck" and it was carried to the other fighter every 2
                // s, 90 to 160 times a story fight (26.10.)
                bool inside = !g_bounds.have;
                if (g_bounds.have)
                {
                    const float s = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw); const V3 og = g_room.origin;
                    // where the room's triangles put it (a fighter the game lets touch a wall stands a few cm past its foot
                    // line; the triangles' push brings it in front of it), no margin: touching a wall or a piece is fine
                    const V3 w{ now.x + tSph.x, now.y + tSph.y, now.z + tSph.z };
                    const V3 rf{ (cy * w.x + sy * w.z) / s + og.x, -w.y / s + og.y, (sy * w.x - cy * w.z) / s + og.z };
                    inside = !spotFree(rf, 0.0f, (-kOff[1]) / s);
                }
                if (firstThisFrame) s_stuck[i] = (hits && inside && tl2 > 100.0f && mv2 < 4.0f) ? s_stuck[i] + 1u : 0u;   // (once a frame: see firstThisFrame)
                {   // [arstuck] PS2X_AR_TRACESTUCK=1: frames 10..13 of a stuck spell -- who pushes, and where the other is
                    static const bool s_tr = [](){ const char *v = std::getenv("PS2X_AR_TRACESTUCK"); return v && v[0] == '1'; }();
                    static int s_lines = 0;
                    if (s_tr && s_stuck[i] >= 10u && s_stuck[i] <= 13u && s_lines < 400 && n >= 2u)
                    {
                        ++s_lines;
                        float o[3]; std::memcpy(o, rdram + base + (i ^ 1u) * 0x1600u + 0x10u, 12);
                        std::fprintf(stderr, "[arstuck] f%u #%u at (%.1f %.1f %.1f) moved %.2f | triangles (%.1f %.1f %.1f) ceiling %.3f outline (%.3f %.3f) furniture (%.3f %.3f %.3f) m | opponent (%.1f %.1f %.1f)\n",
                                     i, s_stuck[i], now.x, now.y, now.z, std::sqrt(mv2), tSph.x, tSph.y, tSph.z, dCeil.y, dOut.x, dOut.z, dFurn.x, dFurn.y, dFurn.z, o[0], o[1], o[2]);
                    }
                }
                if (firstThisFrame) s_at[i] = now;
                if (firstThisFrame && s_stuck[i] > 45u && !portalMode())
                {
                    s_stuck[i] = 0;
                    V3 to{ i ? 12.37f : -12.37f, -25.13f, 0.41f };   // ~0.4 m above the centre, the two apart (game up = -y; no round values: the copy matching must never hit a 0)
                    bool besideIt = false;
                    if (i < 2u && n >= 2u)
                    {
                        float o[3]; std::memcpy(o, rdram + base + (i ^ 1u) * 0x1600u + 0x10u, 12);   // the opponent's feet
                        if (std::isfinite(o[0]) && std::isfinite(o[1]) && std::isfinite(o[2]))
                        {
                            const float s = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw); const V3 og = g_room.origin;
                            const float m = kR / s, bodyH = (-kOff[1]) / s + m;
                            float a0 = std::atan2(now.z - o[2], now.x - o[0]);   // its own side of the opponent first
                            if (!std::isfinite(a0)) a0 = 0.0f;
                            for (int rr = 0; rr < 2 && !besideIt; ++rr)
                                for (int k = 0; k < 8 && !besideIt; ++k)
                                {
                                    const float d = (rr ? 0.40f : 0.25f) * s, a = a0 + float((k + 1) / 2) * (k & 1 ? 0.7854f : -0.7854f);
                                    const V3 c{ o[0] + std::cos(a) * d + 0.013f, o[1] - 0.6f, o[2] + std::sin(a) * d + 0.017f };   // (off round values, as above)
                                    const V3 r{ (cy * c.x + sy * c.z) / s + og.x, -c.y / s + og.y, (sy * c.x - cy * c.z) / s + og.z };
                                    if (spotFree(r, m, bodyH)) { to = c; besideIt = true; }
                                }
                        }
                    }
                    total = sub(to, now); ++hits;
                    std::fprintf(stderr, "[arrescue] fighter %u was stuck at (%.1f %.1f %.1f) -- set down %s (%.1f %.1f %.1f)\n", i, now.x, now.y, now.z, besideIt ? "next to its opponent" : "above the arena centre", to.x, to.y, to.z);
                }
            }
            // the Space Setup shell (a convex room): a sphere behind a wall, the floor or the ceiling -- however it got
            // there (a teleport into a gap, a frame without a previous position) -- comes back inside
            for (int s = 0; s < 2; ++s)
                for (const auto &pl : g_shell)
                {
                    const V3 c{ p[0] + off[0] + total.x, p[1] + off[1] + kOff[s] + total.y, p[2] + off[2] + total.z };
                    if (portalMode() && g_portal.have && portalSide(c) > 0.0f) continue;   // [arportal] in the world half the room's walls end
                    // the floor is the game's own (the room's ground meshes): as a shell plane it pushed a standing fighter's
                    // foot sphere (3.5 above the soles, radius 6) 2.5 units up every frame, and the game put it back (23.10.)
                    if (pl.first.y < -0.9f) continue;
                    const float dist = dot(pl.first, c) - pl.second;
                    if (dist < kWallR)
                    {
                        const float k = kWallR - dist; total = { total.x + pl.first.x * k, total.y + pl.first.y * k, total.z + pl.first.z * k }; ++hits;
                        static int s_big = 0, s_scan = 0;
                        if (k > 20.0f && s_scan < 3)
                        {   // where else does the game keep this position? every float triple equal to it in the 32 MB
                            ++s_scan;
                            std::fprintf(stderr, "[arroom] copies of fighter %u's position (%.3f %.3f %.3f), controller at 0x%x:", i, p[0], p[1], p[2], base + i * 0x1600u);
                            int found = 0;
                            for (uint32_t a = 0; a + 12u <= PS2_RAM_NATIVE_SIZE && found < 40; a += 4u)
                            {
                                float q[3]; std::memcpy(q, rdram + a, 12);
                                if (std::fabs(q[0] - p[0]) < 1e-3f && std::fabs(q[1] - p[1]) < 1e-3f && std::fabs(q[2] - p[2]) < 1e-3f) { std::fprintf(stderr, " 0x%x", a); ++found; }
                            }
                            std::fprintf(stderr, "\n");
                        }
                        if (k > 8.0f && s_big++ < 60)
                            std::fprintf(stderr, "[arroom] shell: fighter %u was %.0f units behind the plane n(%.2f %.2f %.2f) at (%.1f %.1f %.1f), prev (%.1f %.1f %.1f)\n",
                                         i, k - kWallR, pl.first.x, pl.first.y, pl.first.z, p[0], p[1], p[2], tk.prev[0].x, tk.prev[0].y - kOff[0], tk.prev[0].z);
                    }
                }
            if (portalMode() && g_portal.have)
            {   // [arportal] the fight stays near the cut: within PS2X_AR_PORTAL_RANGE metres (default 15) of the picked point
                // and PS2X_AR_PORTAL_CEIL metres (default 10) above the floor -- life-size, the arena is 430 m wide and the
                // fighters vanished from sight in it
                static const float s_range = [](){ const char *v = std::getenv("PS2X_AR_PORTAL_RANGE"); return v && v[0] ? float(std::atof(v)) : 15.0f; }();
                static const float s_ceil = [](){ const char *v = std::getenv("PS2X_AR_PORTAL_CEIL"); return v && v[0] ? float(std::atof(v)) : 10.0f; }();
                const float sc = g_room.scale;
                const float qx = p[0] + total.x, qy = p[1] + total.y, qz = p[2] + total.z;
                const float dx = qx - g_portal.gp.x, dz = qz - g_portal.gp.z, dh = std::sqrt(dx * dx + dz * dz), R = s_range * sc;
                if (dh > R) { const float k = (R - dh) / dh; total.x += dx * k; total.z += dz * k; ++hits; }
                const float top = g_portal.gp.y - s_ceil * sc;   // game up = -y
                if (qy < top) { total.y += top - qy; ++hits; }
            }
            if (hits)
            {
                // the body keeps the position in several places (+0xB0, +0xF0, +0x1A0 ...) and the next step may
                // integrate from any of them: move every copy of the old position in the controller with it
                const float old[3] = { p[0], p[1], p[2] };
                p[0] += total.x; p[1] += total.y; p[2] += total.z;
                const uint32_t ctrl = base + i * 0x1600u;
                for (uint32_t o = 0; o + 12u <= 0x1600u; o += 4u)
                {
                    float q[3]; std::memcpy(q, rdram + ctrl + o, 12);
                    if (std::fabs(q[0] - old[0]) < 1e-3f && std::fabs(q[1] - old[1]) < 1e-3f && std::fabs(q[2] - old[2]) < 1e-3f)
                        std::memcpy(rdram + ctrl + o, p, 12);
                }
                // [arhold] ... and the x / z pairs with another height between them (+0x310/+0x318, +0x450/+0x458,
                // +0x460/+0x468: found 23.10.): from those the game put a fighter pushed off a wall back every frame
                if (std::fabs(total.x) + std::fabs(total.z) > 1e-4f)
                    for (uint32_t o = 0; o + 12u <= 0x1600u; o += 4u)
                    {
                        float a, c; std::memcpy(&a, rdram + ctrl + o, 4); std::memcpy(&c, rdram + ctrl + o + 8u, 4);
                        if (std::fabs(a - old[0]) < 1e-3f && std::fabs(c - old[2]) < 1e-3f) { std::memcpy(rdram + ctrl + o, &p[0], 4); std::memcpy(rdram + ctrl + o + 8u, &p[2], 4); }
                    }
                // [arbounds] ... and the heights kept on their own (+0x2e4..+0x344 and more, found 26.10.): the game put a
                // fighter pushed down from the ceiling back up from them every frame -- it hung in the ceiling
                // ONLY those offsets: matching every float equal to the old height overwrote every 0 in the controller
                // (counters, flags, list links) when the fight stood at height 0 on the desk -- the game hung at
                // "Ready!" in a broken list
                if (std::fabs(total.y) > 1e-4f)
                    for (uint32_t o : { 0xC4u, 0x104u, 0x1B4u, 0x2E4u, 0x2F4u, 0x304u, 0x314u, 0x324u, 0x334u, 0x344u })
                    {
                        float hgt; std::memcpy(&hgt, rdram + ctrl + o, 4);
                        if (std::fabs(hgt - old[1]) < 1e-3f) std::memcpy(rdram + ctrl + o, &p[1], 4);
                    }
                std::memcpy(rdram + body, p, 12);
                // ... and outside it: the render actor (0x8c4c40..), two scene structures (0x913000 / 0x91a000,
                // 0x916800 / 0x91db80) and more hold ~20 copies; a fighter corrected only in its controller was put
                // back outside from them the next frame (21.10.: fighters 6-12 m behind the real walls). Their
                // addresses are found by one search of the 32 MB (cached; searched again every 10 s of corrections).
                {
                    static std::vector<uint32_t> s_copies[8]; static uint32_t s_scanAt[8] = {};
                    const uint32_t s_frame = g_syncFrame;   // (frames, not calls: the game syncs 4-6 times a frame)
                    const float mag2 = total.x * total.x + total.y * total.y + total.z * total.z;
                    // [arzerocopy] not for a position at the very origin: (0 0 0) is every 12 zero bytes of the 32 MB, and the
                    // search took (up to 64 of) them for copies and wrote the fighter's position into them -- game memory
                    // overwritten at random (a menu / character select acting up)
                    const bool oldAtOrigin = std::fabs(old[0]) < 1e-3f && std::fabs(old[1]) < 1e-3f && std::fabs(old[2]) < 1e-3f;
                    if (oldAtOrigin) s_copies[i].clear();
                    if (!oldAtOrigin && mag2 > 4.0f && (s_copies[i].empty() || s_frame - s_scanAt[i] > 600u))
                    {
                        s_copies[i].clear(); s_scanAt[i] = s_frame;
                        for (uint32_t a = 0x100000u; a + 12u <= PS2_RAM_NATIVE_SIZE && s_copies[i].size() < 64; a += 4u)
                        {
                            if (a >= ctrl && a < ctrl + 0x1600u) continue;
                            float q[3]; std::memcpy(q, rdram + a, 12);
                            if (q[0] == old[0] && q[1] == old[1] && q[2] == old[2]) s_copies[i].push_back(a);
                        }
                        static int s_said = 0;
                        if (s_said++ < 6) std::fprintf(stderr, "[arroom] fighter %u: %zu copies of its position outside the controller\n", i, s_copies[i].size());
                    }
                    for (uint32_t a : s_copies[i])
                    {
                        float q[3]; std::memcpy(q, rdram + a, 12);
                        if (std::fabs(q[0] - old[0]) < 1e-3f && std::fabs(q[1] - old[1]) < 1e-3f && std::fabs(q[2] - old[2]) < 1e-3f) std::memcpy(rdram + a, p, 12);
                    }
                }
                {   // the velocity (controller +0x50, exactly the per-frame motion; +0x140 a related copy): its part into
                    // the surface goes -- reflected at 40 % above 2 units/frame (the fighter bounces off the monitor,
                    // the wall), dropped below (it rests against it / slides along). Without this the game kept
                    // carrying the fighter outward every frame and the push-back grew to 136 units (21.10.).
                    const float tl = std::sqrt(total.x * total.x + total.y * total.y + total.z * total.z);
                    // ([arresize] not for a resize's move to a start point: its direction is no surface -- a fighter flying from
                    // a knock at that moment took the room crash's damage for it, and its motion was "bounced")
                    if (!regrouped && tl > 1e-4f && total.y / tl > -0.7f)   // not floors (game up = -y): landing is the game's own
                    {
                        const V3 nrm{ total.x / tl, total.y / tl, total.z / tl };
                        for (uint32_t off : { 0x50u, 0x140u })
                        {
                            float v[3]; std::memcpy(v, rdram + ctrl + off, 12);
                            if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) continue;
                            const float into = v[0] * nrm.x + v[1] * nrm.y + v[2] * nrm.z;   // < 0: moving into the surface
                            {
                                static const bool s_probe = [](){ const char *e = std::getenv("PS2X_AR_CRASHPROBE"); return e && e[0] == '1'; }();
                                static int s_pl = 0;
                                if (s_probe && off == 0x50u && i < 8u && s_knocked[i] && s_pl < 300)
                                {
                                    ++s_pl;
                                    std::fprintf(stderr, "[arcrash] probe: fighter %u knocked, into %.2f, armed %d, push (%.1f %.1f %.1f), v (%.1f %.1f %.1f)\n",
                                                 i, into, int(s_armed[i]), total.x, total.y, total.z, v[0], v[1], v[2]);
                                }
                            }
                            if (off == 0x50u && into < -3.0f && i < 8u && s_armed[i])
                            {   // [arcrash] knocked into the room at speed (a knock flies ~9 units/frame): the rock's crash
                                s_armed[i] = false;
                                g_arWallCrash.fetch_or(1u << i);
                                static int s_said = 0;
                                if (s_said++ < 40) std::fprintf(stderr, "[arcrash] fighter %u knocked into the room at %.1f units/frame (%s) -> the game's rock crash\n",
                                                                i, -into, dOut.x != 0.0f || dOut.z != 0.0f ? "wall" : dFurn.x != 0.0f || dFurn.z != 0.0f ? "furniture" : dCeil.y != 0.0f ? "ceiling" : "room mesh");
                            }
                            if (into >= 0.0f) continue;
                            const float k = into < -2.0f ? -1.4f * into : -into;
                            v[0] += nrm.x * k; v[1] += nrm.y * k; v[2] += nrm.z * k;
                            std::memcpy(rdram + ctrl + off, v, 12);
                        }
                    }
                }
                {   // diagnostic: the game's own motion this frame (before the push) vs vectors in the controller --
                    // which offset is the velocity that keeps carrying it into the wall?
                    static int s_vlog = 0;
                    const V3 mv = sub(V3{ old[0], old[1], old[2] }, V3{ tk.prev[0].x, tk.prev[0].y - kOff[0], tk.prev[0].z });
                    const float ml = std::sqrt(dot(mv, mv));
                    if (tk.have && ml > 3.0f && ml < 60.0f && dot(mv, total) < 0.0f && s_vlog < 12)
                    {
                        ++s_vlog;
                        std::fprintf(stderr, "[arroom] vel? fighter %u moved (%.2f %.2f %.2f) into the wall; parallel vectors in the controller:", i, mv.x, mv.y, mv.z);
                        for (uint32_t o = 0; o + 12u <= 0x1600u; o += 4u)
                        {
                            float q[3]; std::memcpy(q, rdram + ctrl + o, 12);
                            const V3 v{ q[0], q[1], q[2] }; const float vl = std::sqrt(dot(v, v));
                            if (!(vl > 0.05f) || !(vl < 1e4f)) continue;
                            if (dot(v, mv) / (vl * ml) > 0.995f) std::fprintf(stderr, " +0x%x(x%.3f)", o, vl / ml);
                        }
                        std::fprintf(stderr, "\n");
                    }
                }
                static int s_log = 0, s_bigLog = 0;
                if (s_log++ < 40) std::fprintf(stderr, "[arroom] wall: fighter %u pushed (%.2f %.2f %.2f) -> (%.2f %.2f %.2f)\n", i, total.x, total.y, total.z, p[0], p[1], p[2]);
                else if (total.x * total.x + total.y * total.y + total.z * total.z > 400.0f && s_bigLog++ < 40)
                    std::fprintf(stderr, "[arroom] big correction: fighter %u pushed (%.1f %.1f %.1f) -> (%.1f %.1f %.1f)\n", i, total.x, total.y, total.z, p[0], p[1], p[2]);
                {   // [arhold] DIAGNOSTIC: a correction the game undoes every frame (the same old position 20 frames running):
                    // where does it keep the value it restores? Every float of the controller equal to one coordinate, and
                    // every float in the 32 MB equal (bitwise) to the restored height.
                    static uint32_t s_rep[8] = {}; static float s_last[8][3] = {}; static int s_scans = 0;
                    const bool same = std::fabs(old[0] - s_last[i][0]) < 0.05f && std::fabs(old[1] - s_last[i][1]) < 0.05f && std::fabs(old[2] - s_last[i][2]) < 0.05f;
                    s_rep[i] = same ? s_rep[i] + 1u : 0u; std::memcpy(s_last[i], old, 12);
                    const bool vertical = total.y > 0.0f && total.y > std::fabs(total.x) + std::fabs(total.z);   // pushed DOWN (game down = +y): the ceiling
                    static int s_vScans = 0;
                    if (s_rep[i] == 20u && vertical && s_vScans < 3)
                    {   // a push up / down the game undoes: every controller float near the old height, with its neighbours
                        ++s_vScans;
                        std::fprintf(stderr, "[arhold] VERTICAL fighter %u old height %.4f pushed %.2f; controller floats within 0.5:", i, old[1], total.y);
                        for (uint32_t o = 0; o + 4u <= 0x1600u; o += 4u) { float q; std::memcpy(&q, rdram + ctrl + o, 4); if (std::fabs(q - old[1]) < 0.5f) std::fprintf(stderr, " +0x%x=%.3f", o, q); }
                        std::fprintf(stderr, "\n");
                    }
                    if (s_rep[i] == 20u && s_scans < 4)
                    {
                        ++s_scans;
                        for (int k = 0; k < 3; ++k)
                        {
                            std::fprintf(stderr, "[arhold] fighter %u coord %d = %.4f in the controller at:", i, k, old[k]);
                            for (uint32_t o = 0; o + 4u <= 0x1600u; o += 4u) { float q; std::memcpy(&q, rdram + ctrl + o, 4); if (std::fabs(q - old[k]) < 1e-3f) std::fprintf(stderr, " +0x%x", o); }
                            std::fprintf(stderr, "\n");
                        }
                        std::fprintf(stderr, "[arhold] fighter %u height %.4f elsewhere:", i, old[1]);
                        int found = 0;
                        for (uint32_t a = 0x100000u; a + 4u <= PS2_RAM_NATIVE_SIZE && found < 60; a += 4u)
                        {
                            if (a >= ctrl && a < ctrl + 0x1600u) continue;
                            float q; std::memcpy(&q, rdram + a, 4);
                            if (q == old[1]) { float t3[3]; std::memcpy(t3, rdram + a - 4u, 12); std::fprintf(stderr, " 0x%x%s", a, (t3[0] == old[0] && t3[2] == old[2]) ? "(xyz)" : ""); ++found; }
                        }
                        std::fprintf(stderr, "\n");
                    }
                }
            }
            for (int s = 0; s < 2; ++s) tk.prev[s] = { p[0] + off[0], p[1] + off[1] + kOff[s], p[2] + off[2] };   // (as drawn)
            tk.have = true;
        }
    }
}

// PS2X_AR_TRACE=1: log the game's tree walks into the room meshes (0x231768 mesh walk, 0x2316d0 node visit).
namespace
{
    PS2Runtime::RecompiledFunction g_orig231768 = nullptr, g_orig2316d0 = nullptr;
    uint32_t reg(const R5900Context *ctx, int r) { return (uint32_t)_mm_cvtsi128_si32(ctx->r[r]); }
    // [arsync] sub_1D7198(controller, flag): copies the controller's body (controller + 0x10, func_1DC298) into the
    // fighter's object and builds the object's matrix from it (func_24E2B0); the skeleton follows (func_24E3F8). The
    // room holds the fighter right before that, so the frame is drawn where the walls and the ceiling let it be.
    PS2Runtime::RecompiledFunction g_orig1d7198 = nullptr;
    uint32_t drawnObject(uint8_t *rdram, uint32_t ctrl)   // the fighter's object (func_1DC280: table 0x31C640 by ctrl +0xC)
    {
        const uint32_t idx = rd32(rdram, ctrl + 0xCu);
        if (idx > 4096u) return 0u;
        const uint32_t obj = rd32(rdram, 0x31C640u + idx * 4u) & 0x1FFFFFFFu;
        return (obj >= 0x100000u && obj + 0x960u < PS2_RAM_NATIVE_SIZE) ? obj : 0u;
    }
    void hookFighterSync(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        int fi = -1;   // the fighter whose controller a0 is (none outside a fight in the room)
        const uint32_t ctrl = reg(ctx, 4) & 0x1FFFFFFFu;
        if (g_roomActive)
        {
            uint32_t n, base; fighterList(rdram, n, base);
            if (n >= 1u && n <= 8u && base >= 0x100000u && base < PS2_RAM_NATIVE_SIZE && ctrl >= base && (ctrl - base) % 0x1600u == 0u && (ctrl - base) / 0x1600u < n)
                fi = int((ctrl - base) / 0x1600u);
        }
        // The visible fighter (its root bone) ends up at body + body[+0x20]: sub_1D7198 sets the object's origin (+0x950)
        // to that point MINUS the root bone's turned local offset (vsub), and func_24E3F8 puts the root back on top of it
        // (+0x970). So holding body + body[+0x20] here holds what is drawn (code review 31.10.: a second pass at +0x950
        // tested the origin, not the fighter, and would have shoved fighters off walls behind them on root-motion moves).
        if (fi >= 0) constrainFighters(rdram, fi);
        g_orig1d7198(rdram, ctx, runtime);
    }
    // [argap] where the game DREW each fighter this frame: its root bone's world position (object +0x970, written by
    // func_24E3F8 after the sync; +0x950 is only the model's origin, root motion behind it). Counted against the walls
    // and the ceiling while a fight runs; a line every 1200 fighter frames.
    void measureDrawn(uint8_t *rdram)
    {
        if (!g_bounds.have || g_fightDecided.load(std::memory_order_relaxed)) return;
        uint32_t n, base; fighterList(rdram, n, base);
        if (n == 0u || n > 8u || base < 0x100000u || base >= PS2_RAM_NATIVE_SIZE) return;
        static float s_wMin = 1e9f, s_cMin = 1e9f; static uint32_t s_n = 0, s_pastW = 0, s_nearW = 0, s_pastC = 0, s_tele = 0;
        static V3 s_last[8]; static bool s_have[8] = {};
        const float s = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw); const V3 o = g_room.origin;
        for (uint32_t i = 0; i < n && i < 8u; ++i)
        {
            const uint32_t obj = drawnObject(rdram, base + i * 0x1600u);
            if (!obj || obj + 0x980u >= PS2_RAM_NATIVE_SIZE) continue;
            float q[3]; std::memcpy(q, rdram + obj + 0x970u, 12);
            if (!std::isfinite(q[0]) || !std::isfinite(q[1]) || !std::isfinite(q[2])) continue;
            const V3 g{ q[0], q[1], q[2] };
            const bool tele = s_have[i] && dot(sub(g, s_last[i]), sub(g, s_last[i])) > 100.0f * 100.0f;   // a vanish teleport
            s_last[i] = g; s_have[i] = true;
            if (tele) { ++s_tele; continue; }
            ++s_n;
            const V3 dr{ (cy * q[0] + sy * q[2]) / s + o.x, -q[1] / s + o.y, (sy * q[0] - cy * q[2]) / s + o.z };
            if (!g_bounds.walls.empty())
            {
                float wd = 1e9f;
                for (const FootSeg &w : g_bounds.walls)
                {
                    const float ex = w.bx - w.ax, ez = w.bz - w.az, el = ex * ex + ez * ez;
                    const float u = el > 0.0f ? std::clamp(((dr.x - w.ax) * ex + (dr.z - w.az) * ez) / el, 0.0f, 1.0f) : 0.0f;
                    const float qx = w.ax + ex * u - dr.x, qz = w.az + ez * u - dr.z;
                    wd = std::min(wd, std::sqrt(qx * qx + qz * qz));
                }
                if (!insideOutline(dr.x, dr.z)) wd = -wd;
                if (wd < 0.0f)
                {   // DIAGNOSTIC: drawn past a wall -- did the collision see this point? (object vs body + its +0x20 offset)
                    static int s_dl = 0;
                    if (s_dl++ < 40)
                    {
                        const uint32_t ctrl = base + i * 0x1600u;
                        float b[3], of[3]; std::memcpy(b, rdram + ctrl + 0x10u, 12); std::memcpy(of, rdram + ctrl + 0x30u, 12);
                        const V3 bo{ b[0] + of[0], b[1] + of[1], b[2] + of[2] };
                        const V3 br{ (cy * bo.x + sy * bo.z) / s + o.x, -bo.y / s + o.y, (sy * bo.x - cy * bo.z) / s + o.z };
                        if (roomLog()) std::fprintf(stderr, "[argap] past: fighter %u drawn (%.1f %.1f %.1f) = room (%.2f %.2f) %.2f m out | body+off (%.1f %.1f %.1f) = room (%.2f %.2f) inside %d | synced this frame %d, state 0x%x\n",
                                     i, q[0], q[1], q[2], dr.x, dr.z, -wd, bo.x, bo.y, bo.z, br.x, br.z, int(insideOutline(br.x, br.z)),
                                     int(g_syncDone[i] == g_syncFrame), g_bt3StateLive.load(std::memory_order_relaxed));
                    }
                }
                s_wMin = std::min(s_wMin, wd);
                if (wd < 0.0f) ++s_pastW; else if (wd < 0.10f) ++s_nearW;
            }
            if (g_bounds.ceilY < 1e8f) { const float cg = g_bounds.ceilY - (dr.y + 12.0f / s); s_cMin = std::min(s_cMin, cg); if (cg < 0.0f) ++s_pastC; }
        }
        if (s_n + s_tele >= 1200u)
        {
            std::fprintf(stderr, "[argap] %u fighter frames as drawn: past a wall %u, within 10 cm of one %u (closest %.3f m); head past the ceiling %u (closest %.3f m); %u teleports left out | held before the draw %u, at the frame's end %u\n",
                         s_n, s_pastW, s_nearW, s_wMin, s_pastC, s_cMin, s_tele, g_syncCalls, g_endCalls);
            s_wMin = s_cMin = 1e9f; s_n = s_pastW = s_nearW = s_pastC = s_tele = 0; g_syncCalls = g_endCalls = 0;
        }
    }
    void hook231768(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static int s_n = 0;
        const uint32_t a0 = reg(ctx, 4) & 0x1FFFFFFFu;
        if (a0 >= kMeshAddr && a0 < kMeshLimit && s_n < 40)
        {
            ++s_n;
            const uint32_t pool = rd32(rdram, kGp - 0x56E0u) & 0x1FFFFFFFu;
            const uint32_t nod = (pool + (rd32(rdram, a0 + 0xCu) << 2)) & 0x1FFFFFFFu;
            float q[6]; std::memcpy(q, rdram + (reg(ctx, 5) & PS2_RAM_MASK), 24);
            float nb[6]; std::memcpy(nb, rdram + (nod & PS2_RAM_MASK), 24);
            std::fprintf(stderr, "[arroom] walk mesh 0x%x count %u a1=0x%x a2=0x%x a3(cb)=0x%x  nodes 0x%x root (%g %g %g)..(%g %g %g)  query (%g %g %g)..(%g %g %g)\n",
                         a0, rd32(rdram, a0), reg(ctx, 5), reg(ctx, 6), reg(ctx, 7), nod, nb[0], nb[1], nb[2], nb[3], nb[4], nb[5], q[0], q[1], q[2], q[3], q[4], q[5]);
        }
        const uint32_t cb = reg(ctx, 7), qa = reg(ctx, 5) & 0x1FFFFFFFu, a2arg = reg(ctx, 6);
        float q[6]; std::memcpy(q, rdram + (qa & PS2_RAM_MASK), 24);
        static const bool s_replay = [](){ const char *v = std::getenv("PS2X_AR_WALK"); return v && v[0] == '1'; }();
        if (s_replay && a0 >= kMeshAddr && a0 < kMeshLimit)
        {   // PS2X_AR_WALK=1 (diagnostic): 0x231768 re-done here instruction for instruction, then the game's 0x2316D0
            const uint32_t count = rd32(rdram, a0);
            ctx->r[2] = _mm_setzero_si128();
            if ((int32_t)count > 0 && reg(ctx, 7) != 0u)
            {
                const uint32_t t1 = reg(ctx, 6), t0 = reg(ctx, 5), a3 = reg(ctx, 7);
                const uint32_t nodes = (rd32(rdram, kGp - 0x56E0u) + (rd32(rdram, a0 + 0xCu) << 2));
                wr32(rdram, kGp - 0x56D0u, t0); wr32(rdram, kGp - 0x56CCu, a3); wr32(rdram, kGp - 0x50A0u, t1); wr32(rdram, kGp - 0x56DCu, 0u);
                ctx->r[4] = _mm_set_epi64x(0, (int64_t)(int32_t)nodes); ctx->r[5] = _mm_set_epi64x(0, (int64_t)(int32_t)t0); ctx->r[6] = _mm_setzero_si128();
                const uint32_t ra = reg(ctx, 31);
                ctx->r[31] = _mm_set_epi64x(0, (int64_t)(int32_t)0x2317B0u);
                PS2Runtime::RecompiledFunction walk = runtime->lookupFunction(0x002316D0u);
                if (walk) walk(rdram, ctx, runtime);
                ctx->r[31] = _mm_set_epi64x(0, (int64_t)(int32_t)ra);
                ctx->r[2] = _mm_set_epi64x(0, (int64_t)(int32_t)rd32(rdram, kGp - 0x56DCu));
            }
            ctx->pc = reg(ctx, 31);
        }
        else
            g_orig231768(rdram, ctx, runtime);
        if (a0 >= kMeshAddr && a0 < kMeshLimit && s_n <= 40)
        {
            std::fprintf(stderr, "[arroom]   -> v0=0x%x\n", reg(ctx, 2));
            // host replay of the walk over the same guest memory: every leaf whose AABB overlaps the query, and for a
            // vertical probe (x/z extent < 1) whether the leaf's triangle covers the probe's x/z
            const uint32_t pool = rd32(rdram, kGp - 0x56E0u) & 0x1FFFFFFFu;
            const uint32_t nod = (pool + (rd32(rdram, a0 + 0xCu) << 2)) & 0x1FFFFFFFu;
            const uint32_t tri = (pool + (rd32(rdram, a0 + 0x10u) << 2)) & 0x1FFFFFFFu;
            const uint32_t vtx = (pool + (rd32(rdram, a0 + 0x14u) << 2)) & 0x1FFFFFFFu;
            std::vector<int32_t> st{ 0 }; int leaves = 0, covering = 0; float bestY = 1e30f; uint32_t bestFlags = 0, bestTri = 0; float bestN = 0;
            while (!st.empty())
            {
                const int32_t ni = st.back(); st.pop_back();
                float b[6]; std::memcpy(b, rdram + ((nod + uint32_t(ni) * 32u) & PS2_RAM_MASK), 24);
                if (q[0] > b[3] || q[3] < b[0] || q[1] > b[4] || q[4] < b[1] || q[2] > b[5] || q[5] < b[2]) continue;
                int32_t l, r; std::memcpy(&l, rdram + ((nod + uint32_t(ni) * 32u + 24u) & PS2_RAM_MASK), 4); std::memcpy(&r, rdram + ((nod + uint32_t(ni) * 32u + 28u) & PS2_RAM_MASK), 4);
                if (r != -1) { st.push_back(l); st.push_back(r); continue; }
                ++leaves;
                const uint32_t t = tri + uint32_t(l) * 32u; uint32_t fl, ix[3]; float pl[4];
                std::memcpy(&fl, rdram + (t & PS2_RAM_MASK), 4); std::memcpy(ix, rdram + ((t + 4u) & PS2_RAM_MASK), 12); std::memcpy(pl, rdram + ((t + 16u) & PS2_RAM_MASK), 16);
                float v[3][4]; for (int k = 0; k < 3; ++k) std::memcpy(v[k], rdram + ((vtx + ix[k] * 16u) & PS2_RAM_MASK), 16);
                const float px = (q[0] + q[3]) * 0.5f, pz = (q[2] + q[5]) * 0.5f;
                auto side = [&](int a, int bb) { return (v[bb][0] - v[a][0]) * (pz - v[a][2]) - (v[bb][2] - v[a][2]) * (px - v[a][0]); };
                const float s0 = side(0, 1), s1 = side(1, 2), s2 = side(2, 0);
                if ((s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0))
                {
                    ++covering;
                    const float y = std::fabs(pl[1]) > 1e-6f ? (pl[3] - pl[0] * px - pl[2] * pz) / pl[1] : v[0][1];
                    if (y < bestY) { bestY = y; bestFlags = fl; bestTri = uint32_t(l); bestN = pl[1]; }
                }
            }
            std::fprintf(stderr, "[arroom]   host walk (cb 0x%x): %d leaves overlap, %d triangles cover the probe x/z; highest y %g (tri %u flags 0x%x n.y %g)\n", cb, leaves, covering, bestY, bestTri, bestFlags, bestN);
            if (cb == 0x1b1400u && covering)
            {   // the ground test 0x1b12e0 on that triangle, step by step
                const uint32_t prm = a2arg & 0x1FFFFFFFu;
                const uint32_t res = rd32(rdram, prm) & 0x1FFFFFFFu; float lim, best, eps;
                std::memcpy(&lim, rdram + ((prm + 4u) & PS2_RAM_MASK), 4); std::memcpy(&best, rdram + ((res + 4u) & PS2_RAM_MASK), 4);
                std::memcpy(&eps, rdram + ((kGp - 0x72B0u) & PS2_RAM_MASK), 4);
                float pr[4]; std::memcpy(pr, rdram + (res & PS2_RAM_MASK), 16);
                const uint32_t t = tri + bestTri * 32u; uint32_t ix[3]; float pl[4]; std::memcpy(ix, rdram + ((t + 4u) & PS2_RAM_MASK), 12); std::memcpy(pl, rdram + ((t + 16u) & PS2_RAM_MASK), 16);
                float v[3][4]; for (int k = 0; k < 3; ++k) std::memcpy(v[k], rdram + ((vtx + ix[k] * 16u) & PS2_RAM_MASK), 16);
                const float px = pr[0], pz = pr[2];
                const float e0 = (v[2][0] - v[0][0]) * (pz - v[0][2]) - (v[2][2] - v[0][2]) * (px - v[0][0]);
                const float e1 = (v[1][0] - v[2][0]) * (pz - v[2][2]) - (v[1][2] - v[2][2]) * (px - v[2][0]);
                const float e2 = (v[0][0] - v[1][0]) * (pz - v[1][2]) - (v[0][2] - v[1][2]) * (px - v[1][0]);
                const float y = (pl[3] - pl[0] * px - pl[2] * pz) / pl[1];
                std::fprintf(stderr, "[arroom]   game test: probe (%g %g %g) limit %g best %g eps %g | edges %g %g %g (need <= eps) | y %g\n", pr[0], pr[1], pr[2], lim, best, eps, e0, e1, e2, y);
            }
        }
    }
}
namespace
{
    PS2Runtime::RecompiledFunction g_orig1b1400 = nullptr, g_orig2316d0b = nullptr;
    void hook2316d0(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static int s_n = 0;
        const uint32_t base = reg(ctx, 4) & 0x1FFFFFFFu, idx = reg(ctx, 6), q = reg(ctx, 5) & 0x1FFFFFFFu;
        const bool mine = base >= kMeshAddr && base < kMeshLimit;
        static int s_any = 0;
        if (s_any < 5) { ++s_any; std::fprintf(stderr, "[arroom]   visit (any) base 0x%x idx %u\n", base, idx); }
        if (mine && s_n < 60)
        {
            ++s_n;
            float b[6]; std::memcpy(b, rdram + ((base + idx * 32u) & PS2_RAM_MASK), 24);
            float qq[6]; std::memcpy(qq, rdram + (q & PS2_RAM_MASK), 24);
            int32_t l, r; std::memcpy(&l, rdram + ((base + idx * 32u + 24u) & PS2_RAM_MASK), 4); std::memcpy(&r, rdram + ((base + idx * 32u + 28u) & PS2_RAM_MASK), 4);
            std::fprintf(stderr, "[arroom]   visit node %u (%g %g %g)..(%g %g %g) children %d %d  query@0x%x (%g %g %g)..(%g %g %g)\n", idx, b[0], b[1], b[2], b[3], b[4], b[5], l, r, q, qq[0], qq[1], qq[2], qq[3], qq[4], qq[5]);
        }
        g_orig2316d0b(rdram, ctx, runtime);
    }
    void hook1b1400(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static int s_n = 0;
        const uint32_t node = reg(ctx, 4) & 0x1FFFFFFFu;
        const uint32_t mesh = rd32(rdram, kGp - 0x4FE8u) & 0x1FFFFFFFu;
        const bool mine = node >= kMeshAddr && node < kMeshLimit;
        g_orig1b1400(rdram, ctx, runtime);
        if (mine && s_n < 30)
        {
            ++s_n;
            std::fprintf(stderr, "[arroom]   cb1b1400 leaf 0x%x tri %d  current mesh 0x%x  -> v0=%u\n", node, (int32_t)rd32(rdram, node + 0x18u), mesh, reg(ctx, 2));
        }
    }
}
void arRoomInstallPortalHooks(PS2Runtime &runtime);
void arRoomInstallHooks(PS2Runtime &runtime)
{
    arRoomInstallPortalHooks(runtime);   // [arportal]
    g_orig1d7198 = runtime.lookupFunction(0x001d7198u);   // [arsync] the room holds each fighter before its draw
    if (g_orig1d7198) runtime.replaceFunction(0x001d7198u, &hookFighterSync);
    std::fprintf(stderr, "[arsync] fighters held before their draw: hook on 0x1d7198 %s\n", g_orig1d7198 ? "installed" : "MISSING");
    g_orig1b1400 = runtime.lookupFunction(0x001b1400u);
    if (g_orig1b1400 && std::getenv("PS2X_AR_TRACE")) runtime.replaceFunction(0x001b1400u, &hook1b1400);
    g_orig2316d0b = runtime.lookupFunction(0x002316d0u);
    if (g_orig2316d0b && std::getenv("PS2X_AR_TRACE")) runtime.replaceFunction(0x002316d0u, &hook2316d0);
    const char *v = std::getenv("PS2X_AR_TRACE");
    if (!(v && v[0] == '1')) return;
    g_orig231768 = runtime.lookupFunction(0x00231768u);
    if (g_orig231768) runtime.replaceFunction(0x00231768u, &hook231768);
    std::fprintf(stderr, "[arroom] trace hooks %s\n", g_orig231768 ? "installed" : "MISSING");
}

// ---- [arplace] the spawn point picked with the controller: the room moves so that point becomes the arena centre
// (game origin), where the fighters start. The renderer asks for it (any thread); the game thread applies it at the
// top of its next collision frame. g_placeMx guards the room triangles against the renderer's raycast / occluder.
namespace
{
    std::mutex g_placeMx;
    bool g_placePending = false; V3 g_placeAt{ 0, 0, 0 };
    std::atomic<uint32_t> g_roomGen{ 1 };   // bumped whenever the room's game-space triangles move
    std::mutex &placeMx() { return g_placeMx; }
    std::atomic<uint32_t> &roomGen() { return g_roomGen; }
    // [arportal] the cut for the renderer (game space): p, n (into the world), t (along the cut), u0, u1, h (game
    // units along t / up from p), the cut's generation; valid once a cut exists and the room is built around it
    float g_portalOut[13] = {}; std::atomic<bool> g_portalValid{ false };

    V3 gameToRoomPoint(V3 p)
    {
        const float s = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw);
        return { (cy * p.x + sy * p.z) / s + g_room.origin.x, -p.y / s + g_room.origin.y, (sy * p.x - cy * p.z) / s + g_room.origin.z };
    }
    // (a pure shift keeps the arena's turn; a pick now rebuilds instead, to turn the start points away from the walls)
    [[maybe_unused]] void shiftRoom(V3 h)   // h (game space, old origin) becomes the new game origin; holds g_placeMx
    {
        const V3 room = gameToRoomPoint(h);
        for (V3 &v : g_room.verts) v = sub(v, h);
        for (V3 &c : g_room.cen) c = sub(c, h);
        for (auto &b : g_room.box) { b[0] -= h.x; b[1] -= h.y; b[2] -= h.z; b[3] -= h.x; b[4] -= h.y; b[5] -= h.z; }
        for (Tri &t : g_room.tris) t.d -= dot(t.n, h);
        for (auto &pl : g_shell) pl.second -= dot(pl.first, h);
        g_room.mn[0] -= h.x; g_room.mn[1] -= h.y; g_room.mn[2] -= h.z; g_room.mx[0] -= h.x; g_room.mx[1] -= h.y; g_room.mx[2] -= h.z;
        for (Node &n : g_walls.nodes) { n.mn[0] -= h.x; n.mn[1] -= h.y; n.mn[2] -= h.z; n.mx[0] -= h.x; n.mx[1] -= h.y; n.mx[2] -= h.z; }
        for (FighterTrack &tk : g_track) tk.have = false;   // their last positions were in the old frame
        g_room.origin = room;
        g_room.written = 0;   // re-link the cell meshes on the next frame
        g_roomGen.fetch_add(1);
        std::fprintf(stderr, "[arplace] arena centre moved to room (%.3f %.3f %.3f) m\n", room.x, room.y, room.z);
    }
}

void arRoomRequestCentre(const float gameHit[3])
{
    std::lock_guard<std::mutex> l(g_placeMx);
    g_placeAt = { gameHit[0], gameHit[1], gameHit[2] }; g_placePending = true;
}

// [arresize] ask for a fighter size (cm, one of the AETHER AR window's list; anything else goes to the nearest entry).
// Applied by arRoomCollisionFrame through the room rebuild -- no headset-session restart.
void arRoomRequestSizeCm(int cm)
{
    int best = 0;
    for (int i = 1; i < int(sizeof(kSizesCm) / sizeof(kSizesCm[0])); ++i) if (std::abs(kSizesCm[i] - cm) < std::abs(kSizesCm[best] - cm)) best = i;
    g_sizeRequestCm.store(kSizesCm[best], std::memory_order_relaxed);
    std::fprintf(stderr, "[arresize] size asked for: %d cm\n", kSizesCm[best]);
}
// [arresize] one step bigger (+1) or smaller (-1) along the list, from the size asked for last (or the current one)
void arRoomStepSize(int dir)
{
    const int n = int(sizeof(kSizesCm) / sizeof(kSizesCm[0]));
    const int pending = g_sizeRequestCm.load(std::memory_order_relaxed);
    int i = sizeIndexNow();
    if (pending > 0) for (int k = 0; k < n; ++k) if (kSizesCm[k] == pending) i = k;
    const int j = std::max(0, std::min(n - 1, i + (dir > 0 ? 1 : -1)));
    if (j != i || pending > 0) arRoomRequestSizeCm(kSizesCm[j]);
    else std::fprintf(stderr, "[arresize] already the %s size (%d cm)\n", dir > 0 ? "largest" : "smallest", kSizesCm[i]);
}

// Nearest room triangle along a game-space ray (either side). *floor = 1 when it is a standable, upward surface.
bool arRoomRaycast(const float o[3], const float d[3], float maxT, float hit[3], int *floor)
{
    std::lock_guard<std::mutex> l(g_placeMx);
    if (!g_room.ready) return false;
    const V3 O{ o[0], o[1], o[2] }, D{ d[0], d[1], d[2] };
    float best = maxT; int bestTri = -1;
    for (size_t t = 0; t < g_room.tris.size(); ++t)
    {
        const Tri &tr = g_room.tris[t];
        if (tr.stage) continue;   // [arportal] the cut is picked on the room, not on the arena behind it
        const V3 &a = g_room.verts[tr.i[0]], &b = g_room.verts[tr.i[1]], &c = g_room.verts[tr.i[2]];
        const V3 e1 = sub(b, a), e2 = sub(c, a), pv = cross(D, e2);
        const float det = dot(e1, pv);
        if (std::fabs(det) < 1e-9f) continue;
        const float inv = 1.0f / det; const V3 tv = sub(O, a);
        const float u = dot(tv, pv) * inv; if (u < 0.0f || u > 1.0f) continue;
        const V3 qv = cross(tv, e1);
        const float v = dot(D, qv) * inv; if (v < 0.0f || u + v > 1.0f) continue;
        const float tt = dot(e2, qv) * inv;
        if (tt > 0.0f && tt < best) { best = tt; bestTri = int(t); }
    }
    if (bestTri < 0) return false;
    for (int k = 0; k < 3; ++k) hit[k] = o[k] + d[k] * best;
    if (floor) *floor = isFloor(g_room.tris[bestTri]) ? 1 : 0;
    return true;
}
uint32_t arRoomGeneration() { return g_roomGen.load(); }

void arRoomAddLayout(const float *roomTris, size_t count)
{
    std::lock_guard<std::mutex> l(g_layoutMx);
    g_layout.clear();
    for (size_t i = 0; i < count * 3; ++i) g_layout.push_back({ roomTris[i * 3], roomTris[i * 3 + 1], roomTris[i * 3 + 2] });
    g_layoutNew = true;
}
void arRoomReplaceLayout(const float *roomTris, size_t count)
{
    {   // (one lock: the collision frame takes the room and its "another place" together)
        std::lock_guard<std::mutex> l(g_layoutMx);
        g_layout.clear();
        for (size_t i = 0; i < count * 3; ++i) g_layout.push_back({ roomTris[i * 3], roomTris[i * 3 + 1], roomTris[i * 3 + 2] });
        g_layoutNew = true; g_layoutFresh = true;
    }
    if (arRoomFightLive() && g_arFighterCount.load(std::memory_order_relaxed) >= 2u) { g_regroup[0].store(true); g_regroup[1].store(true); }
}
float arRoomFighterHeightM() { return fighterHeightM(); }
void arRoomAddFurniture(const float *boxes, size_t count)
{
    std::lock_guard<std::mutex> l(g_layoutMx);
    g_furn.assign(boxes, boxes + count * 11);
    if (count) g_meshNew = true;   // (the room is built anew and the fight's spot searched on the desk, as for the mesh)
    // The player's furniture stays in memory: only PS2X_AR_SAVEMESH=1 (desktop tests) saves it next to the runner
    // (ar-furniture.txt, read back with PS2X_AR_FURN=<file>): one box per line, 11 numbers.
    static const bool s_saveRoom = [](){ const char *v = std::getenv("PS2X_AR_SAVEMESH"); return v && v[0] == '1'; }();
    if (s_saveRoom)
    if (const char *xd = ps2xExeDirC())
        if (FILE *f = std::fopen((std::string(xd) + "/ar-furniture.txt").c_str(), "w"))
        {
            for (size_t i = 0; i < count; ++i) { for (int k = 0; k < 11; ++k) std::fprintf(f, "%s%.4f", k ? " " : "", boxes[i * 11 + k]); std::fprintf(f, "\n"); }
            std::fclose(f);
        }
}
void arRoomAddMesh(const float *roomTris, size_t count)
{
    std::vector<V3> m; m.reserve(count * 3);
    for (size_t i = 0; i < count * 3; ++i) m.push_back({ roomTris[i * 3], roomTris[i * 3 + 1], roomTris[i * 3 + 2] });
    // the room's code wants every triangle wound counter-clockwise seen from the open side (floor normals up); the
    // mesh's own winding is not documented, so it is read off the floor: the lowest flat triangles must face up
    float minY = 1e9f; for (const V3 &p : m) minY = std::min(minY, p.y);
    double up = 0.0;
    for (size_t t = 0; t + 2 < m.size(); t += 3)
    {
        const V3 n = cross(sub(m[t + 1], m[t]), sub(m[t + 2], m[t])); const float l = std::sqrt(dot(n, n));
        if (!(l > 0.0f) || std::fabs(n.y / l) < 0.9f || (m[t].y + m[t + 1].y + m[t + 2].y) / 3.0f > minY + 0.15f) continue;
        up += n.y / l;
    }
    const bool flip = up < 0.0;
    if (flip) for (size_t t = 0; t + 2 < m.size(); t += 3) std::swap(m[t + 1], m[t + 2]);
    {   // the mesh came tilted against the Space Setup planes (6.6 deg, floor and ceiling alike, 26.10.: fighters stood
        // 25 cm under the real floor in one corner): its own floor -- the lowest large flat layer, fitted as a plane
        // y = a x + c z + d -- is turned level about its middle. The yaw and the shift are fitted to the walls later.
        struct F { float x, y, z, w; }; std::vector<F> f;
        for (size_t t = 0; t + 2 < m.size(); t += 3)
        {
            const V3 n = cross(sub(m[t + 1], m[t]), sub(m[t + 2], m[t])); const float l = std::sqrt(dot(n, n));
            if (!(l > 0.0f) || n.y / l < 0.9f) continue;
            const float y = (m[t].y + m[t + 1].y + m[t + 2].y) / 3.0f; if (y > minY + 1.0f) continue;
            f.push_back({ (m[t].x + m[t + 1].x + m[t + 2].x) / 3.0f, y, (m[t].z + m[t + 1].z + m[t + 2].z) / 3.0f, l * 0.5f });
        }
        double a = 0, c = 0, d = minY; bool ok = false;
        for (int it = 0; it < 5 && f.size() > 50; ++it)
        {
            double S[3][4] = {};
            for (const F &q : f)
            {
                if (it && q.y - (a * q.x + c * q.z + d) > 0.08) continue;   // above the floor layer: furniture, the rug's edge
                const double v[3] = { q.x, q.z, 1.0 };
                for (int i = 0; i < 3; ++i) { S[i][3] += q.w * v[i] * q.y; for (int j = 0; j < 3; ++j) S[i][j] += q.w * v[i] * v[j]; }
            }
            for (int i = 0; i < 3; ++i)
            {
                int p = i; for (int k = i + 1; k < 3; ++k) if (std::fabs(S[k][i]) > std::fabs(S[p][i])) p = k;
                for (int j = 0; j < 4; ++j) std::swap(S[i][j], S[p][j]);
                if (std::fabs(S[i][i]) < 1e-9) { ok = false; break; }
                for (int k = 0; k < 3; ++k) if (k != i) { const double r = S[k][i] / S[i][i]; for (int j = 0; j < 4; ++j) S[k][j] -= r * S[i][j]; }
                ok = true;
            }
            if (!ok) break;
            a = S[0][3] / S[0][0]; c = S[1][3] / S[1][1]; d = S[2][3] / S[2][2];
        }
        const float tilt = float(std::atan(std::sqrt(a * a + c * c)));
        if (ok && tilt > 0.008f && tilt < 0.35f)   // 0.5 .. 20 deg
        {
            float cx = 0, cz = 0, sw = 0; for (const F &q : f) { cx += q.x * q.w; cz += q.z * q.w; sw += q.w; } cx /= sw; cz /= sw;
            const V3 piv{ cx, float(a * cx + c * cz + d), cz };
            V3 n{ float(-a), 1.0f, float(-c) }; { const float l = std::sqrt(dot(n, n)); n = { n.x / l, n.y / l, n.z / l }; }
            V3 ax = cross(n, V3{ 0, 1, 0 }); const float sn = std::sqrt(dot(ax, ax)), cs = n.y; ax = { ax.x / sn, ax.y / sn, ax.z / sn };
            for (V3 &p : m)
            {   // Rodrigues: p' = piv + v cos + (k x v) sin + k (k.v)(1 - cos)
                const V3 v = sub(p, piv), kv = cross(ax, v); const float kd = dot(ax, v);
                p = { piv.x + v.x * cs + kv.x * sn + ax.x * kd * (1 - cs), piv.y + v.y * cs + kv.y * sn + ax.y * kd * (1 - cs), piv.z + v.z * cs + kv.z * sn + ax.z * kd * (1 - cs) };
            }
            std::fprintf(stderr, "[armesh] the mesh's floor was tilted %.1f deg -- levelled\n", tilt * 57.29578f);
        }
    }
    std::fprintf(stderr, "[armesh] room mesh in: %zu triangles, floor at %.2f m, winding %s\n", count, minY, flip ? "flipped (floor faced down)" : "as is");
    std::lock_guard<std::mutex> l(g_layoutMx);
    g_mesh.swap(m); g_meshNew = true;
}

// [arover] Is a fight running (fighters in the room) or decided (the game's own screen: result, menus)? The game's
// result word 0x333700 answers it in every mode that fights: 0 while a fight runs, 2 from its KO, its TIME-UP or its
// RING-OUT on, 8 when it is left through the pause menu, and 0 again when the next one starts (RAM dumps and logs
// 26.10.: duel KO and time-up, a team battle -- one member's KO leaves it 0 --, World Tournament ring-out, a pause-menu
// exit). Next to it, 0x333704 holds the reason (1 KO, 4 ring-out, 16 exit). The fighter list is never cleared: after a
// fight its two controllers stay, so the menus that follow are told apart by the result word (or, for the menus
// below, by their state). A health of 0 was the first rule; it ended team battles at the first KO and missed time-ups
// and ring-outs. Dragon History's fights (state 0x8) set the word the same way, and a story fight after a duel starts
// with it back at 0 (26.10.: KO -> 2/1; duel left by the pause menu -> 8 -> story fight 0).
// (g_fightDecided itself is defined further up, before [argap] reads it.)
bool arRoomFightLive() { return !g_fightDecided.load(std::memory_order_relaxed); }
void arRoomCollisionFrame(uint8_t *rdram)
{
    if (!rdram) return;
    g_roomActive = false;   // [arsync] set again below once the room is in place for this stage
    {
        uint32_t cnt, base; fighterList(rdram, cnt, base);
        uint32_t hp[2] = { 0, 0 };
        const uint32_t st = g_bt3StateLive.load(std::memory_order_relaxed), result = rd32(rdram, 0x333700u);
        // menus that the stale fighter list outlives: boot, main menu, loading, the story's chapter menus (0x7), the
        // World Tour's lobby (0x21, 0x22), the duel menu, the options
        const bool menu = st == 0x1u || st == 0x4u || st == 0x6u || st == 0x7u || st == 0x21u || st == 0x22u || st == 0x26u || st == 0x3eu;
        const bool fighters = cnt >= 2u && cnt <= 8u && base >= 0x100000u && base + 0x1600u + 0x9e8u < PS2_RAM_NATIVE_SIZE;
        if (fighters) { hp[0] = rd32(rdram, base + 0x9e4u); hp[1] = rd32(rdram, base + 0x1600u + 0x9e4u); }
        const bool decided = !fighters || menu || result != 0u;   // (no fighters: no fight to show in the room)
        if (!decided && g_fightDecided.load(std::memory_order_relaxed)) g_fightGen.fetch_add(1u);   // [arspawn] a new fight
        if (decided != g_fightDecided.exchange(decided, std::memory_order_relaxed))
            std::fprintf(stderr, "[arover] state 0x%x, %u fighters (health %u / %u), result %u: %s\n", st, cnt, hp[0], hp[1], result,
                         decided ? "no fight runs -- the game's own screen (result, menu)" : "a fight runs -- the fighters in the room");
    }
    {   // [arphase] PS2X_AR_WATCHPHASE=1 (research): log every change of the words that switched at a KO (RAM diff 26.10.)
        static const bool s_watch = [](){ const char *v = std::getenv("PS2X_AR_WATCHPHASE"); return v && v[0] == '1'; }();
        if (s_watch)
        {
            static const uint32_t kW[] = { 0x2c94d8u, 0x2d2414u, 0x317608u, 0x333700u, 0x333704u, 0x2c5420u, 0x2c5424u, 0x2feb2cu };
            static uint32_t s_last[8] = { 0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu, 0xdeadbeefu };
            static uint64_t s_f = 0; ++s_f;
            bool ch = false; uint32_t v[8];
            for (int k = 0; k < 8; ++k) { v[k] = rd32(rdram, kW[k]); ch |= v[k] != s_last[k]; }
            if (ch)
            {
                uint32_t cnt, base; fighterList(rdram, cnt, base);
                const uint32_t hp0 = (cnt >= 1 && base >= 0x100000u && base < PS2_RAM_NATIVE_SIZE) ? rd32(rdram, base + 0x9e4u) : 0xffffffffu;
                const uint32_t hp1 = (cnt >= 2 && base >= 0x100000u && base < PS2_RAM_NATIVE_SIZE) ? rd32(rdram, base + 0x1600u + 0x9e4u) : 0xffffffffu;
                std::fprintf(stderr, "[arphase] f%llu state %#x fighters %u hp %u %u | 2c94d8=%u 2d2414=%u 317608=%u 333700=%u 333704=%u 2c5420=%u 2c5424=%u 2feb2c=%u\n",
                             (unsigned long long)s_f, rd32(rdram, (rd32(rdram, 0x2ff10cu) & 0x1FFFFFFFu) + 0x18u), cnt, hp0, hp1, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
                std::memcpy(s_last, v, sizeof(v));
            }
        }
    }
    // [arscreen] the screen mode chosen at the start: the fights are the PS2's own (its arena, its walls), no room
    static const bool s_screenAtStart = [](){ const char *v = std::getenv("PS2X_AR_SCREEN"); return v && v[0] == '1'; }();
    if (s_screenAtStart) return;
    {   // [arlayout] new Space Setup planes after the room was built: build it again around the same arena centre.
        // [arplace] a spot picked with the controller: build it again around that spot (the arena's turn is chosen anew)
        bool rebuild = false, meshIn = false;
        bool fresh = false;   // [aroutdoor] the room is another place: the fight is placed anew
        { std::lock_guard<std::mutex> l(g_layoutMx); if (g_layoutNew) { g_layoutNew = false; rebuild = g_room.tried; fresh = g_layoutFresh && rebuild; } g_layoutFresh = false;
                                                     if (g_meshNew) { g_meshNew = false; meshIn = g_room.tried; rebuild = rebuild || meshIn; } }
        bool picked = false; V3 pickedRoom{ 0, 0, 0 };
        {
            std::lock_guard<std::mutex> l(g_placeMx);
            if (g_placePending && g_room.ready) { g_placePending = false; pickedRoom = gameToRoomPoint(g_placeAt); picked = rebuild = true; }
            if (g_portalPending && g_room.ready)
            {   // [arportal] the cut picked with the controller: a floor point and the ray's horizontal direction, into room space
                g_portalPending = false;
                const float sc = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw);
                const V3 d = g_portalPickDir;
                V3 n{ (cy * d.x + sy * d.z) / sc, 0.0f, (sy * d.x - cy * d.z) / sc };
                const float l = std::sqrt(n.x * n.x + n.z * n.z);
                if (l > 1e-6f)
                {
                    g_portal.p = gameToRoomPoint(g_portalPickGame); g_portal.n = { n.x / l, 0.0f, n.z / l }; g_portal.have = true; ++g_portal.gen;
                    rebuild = true;
                    std::fprintf(stderr, "[arportal] cut picked: room (%.3f %.3f %.3f), into the world (%.3f %.3f)\n", g_portal.p.x, g_portal.p.y, g_portal.p.z, g_portal.n.x, g_portal.n.z);
                }
            }
        }
        bool placeAnew = false;
        {   // [arresize] a size asked for while the game runs: from the AETHER AR window (ar-size.request next to the exe: a
            // number of cm, looked for about twice a second) or the headset (arRoomStepSize). Applied at once -- in a fight
            // too: re-placing the arena rebuilds the room mid-fight the same way. One uniform scale, so moves, beams and
            // flight stay in proportion. desk <-> floor sizes: the fight's place is chosen anew.
            static uint32_t s_poll = 0;
            if ((++s_poll % 30u) == 0u)
                if (const char *xd = ps2xExeDirC())
                {
                    const std::string rf = std::string(xd) + "/ar-size.request";
                    if (FILE *fp = std::fopen(rf.c_str(), "rb"))
                    {
                        int cm = 0; const int got = std::fscanf(fp, "%d", &cm); std::fclose(fp); std::remove(rf.c_str());
                        if (got == 1) arRoomRequestSizeCm(cm);
                    }
                }
            const int cm = g_sizeRequestCm.exchange(0, std::memory_order_relaxed);
            if (cm > 0 && !g_room.ready) g_sizeRequestCm.store(cm, std::memory_order_relaxed);   // (no room yet: kept for when it is there)
            else if (cm > 0 && cm != kSizesCm[sizeIndexNow()])
            {
                const bool wasFloor = floorSized();
                g_unitsPerM.store(1180.0f / float(cm), std::memory_order_relaxed);
                placeAnew = floorSized() != wasFloor;
                rebuild = true;
                // on a desk (any desk size) or at a new place: both fighters back to this size's start points. On the
                // floor, from floor size to floor size, they stay where they are -- the walls keep them in (a fighter
                // outside the room is put back inside the nearest wall), and a fight mid-move is not interrupted.
                if (!floorSized() || placeAnew) { g_regroup[0].store(true); g_regroup[1].store(true); }
                std::fprintf(stderr, "[arresize] fighters now %d cm tall (%.2f game units per metre)%s\n", cm, unitsPerM(),
                             placeAnew ? (floorSized() ? " -- the fight moves to the floor" : " -- the fight moves to a desk / table") : "");
                // what the game runs at now, for the AETHER AR window (its list follows, and the next Start keeps it)
                if (const char *xd = ps2xExeDirC())
                    if (FILE *fp = std::fopen((std::string(xd) + "/ar-size.current").c_str(), "w")) { std::fprintf(fp, "%d\n", cm); std::fclose(fp); }
            }
        }
        if (rebuild)
        {
            std::lock_guard<std::mutex> l(g_placeMx);
            if (picked) { g_originOverride = pickedRoom; g_haveOriginOverride = true; g_overrideAligned = g_room.aligned; g_overridePicked = true;
                          std::fprintf(stderr, "[arplace] arena centre -> room (%.3f %.3f %.3f) m\n", pickedRoom.x, pickedRoom.y, pickedRoom.z); }
            else if (placeAnew || fresh) { g_haveOriginOverride = false; g_overridePicked = false; }   // [arresize] desk <-> floor / [aroutdoor] another place: a new place
            else if (meshIn && !g_overridePicked) g_haveOriginOverride = false;   // [armesh] the room's mesh came: the desk is searched in it
            // (not from the empty first room -- no floor yet, its origin is the frame's 0 --: the first real room picks its
            // own centre, a table or the floor's middle; release audit 31.10.)
            else if (g_room.ready && !g_room.noFloor) { g_originOverride = g_room.origin; g_haveOriginOverride = true; g_overrideAligned = g_room.aligned; }
            else if (!g_overridePicked) g_haveOriginOverride = false;
            g_room.tried = false; g_room.ready = false; g_room.written = 0;
            g_walls = WallBvh{};
            for (FighterTrack &tk : g_track) tk.have = false;
        }
    }
    if (!g_room.tried) { std::lock_guard<std::mutex> l(g_placeMx); prepare(); g_roomGen.fetch_add(1); }
    if (!g_room.ready) return;
    if (g_room.noFloor) { g_arFighterCount.store(0u, std::memory_order_relaxed); return; }   // nothing to stand on: the arena stays the game's
    const uint32_t hdr = rd32(rdram, kGp - 0x5690u) & 0x1FFFFFFFu;
    const uint32_t pool = rd32(rdram, kGp - 0x56E0u) & 0x1FFFFFFFu;
    if (!hdr || !pool || hdr >= PS2_RAM_NATIVE_SIZE || pool >= PS2_RAM_NATIVE_SIZE) return;
    const uint32_t n = rd32(rdram, hdr + 0x38u), cells = rd32(rdram, hdr + 0x3Cu) & 0x1FFFFFFFu;
    if (n == 0u || n > 4096u || !cells || cells >= PS2_RAM_NATIVE_SIZE) return;
    if (portalMode())
    {   // [arportal] the arena's own cell contents, before the room replaces them: whatever a cell holds that is not one
        // of the room's (they all live in the extra RAM window) is the game's. A new layout of the arena (another stage
        // loaded at the same place) is merged again.
        if (g_origPool != pool || g_origCells.size() != n) { g_origCells.assign(n, OrigCell{}); g_origPool = pool; }
        bool fresh = false;
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t c = cells + i * 64u, m = rd32(rdram, c + 0x04u), ma = m & 0x1FFFFFFFu;
            if (ma >= kMeshAddr && ma < kMeshLimit) continue;
            OrigCell &oc = g_origCells[i];
            if (oc.mesh == m && oc.objList == rd32(rdram, c + 0x18u) && oc.objN == rd32(rdram, c + 0x14u)) continue;
            oc.mesh = m; oc.objN = rd32(rdram, c + 0x14u); oc.objList = rd32(rdram, c + 0x18u); fresh = true;
        }
        if (fresh && g_room.written == pool) g_room.written = 0;
    }
    if (g_room.written != pool || g_room.cellMesh.size() != n) { if (!write(rdram, pool, hdr, cells, n)) { g_room.ready = false; return; } }
    if (portalMode())
    {
        bool layoutIn = false; { std::lock_guard<std::mutex> l(g_layoutMx); layoutIn = !g_layout.empty(); }
        const bool v = g_portal.have && layoutIn && g_room.aligned;   // only on the located room (the walls bound the world)
        if (v)
        {
            const float sc = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw);
            const V3 T{ -g_portal.n.z, 0.0f, g_portal.n.x };
            const V3 gp = toGameP(g_portal.p, g_room.origin, cy, sy, sc), gt0 = toGameP(V3{ g_portal.p.x + T.x, g_portal.p.y, g_portal.p.z + T.z }, g_room.origin, cy, sy, sc);
            V3 gt = sub(gt0, gp); { const float l = std::sqrt(dot(gt, gt)); gt = { gt.x / l, gt.y / l, gt.z / l }; }
            std::lock_guard<std::mutex> l(g_portalMx);
            const float o[13] = { gp.x, gp.y, gp.z, g_portal.gn.x, g_portal.gn.y, g_portal.gn.z, gt.x, gt.y, gt.z, g_portal.u0 * sc, g_portal.u1 * sc, g_portal.h * sc, float(g_portal.gen) };
            std::memcpy(g_portalOut, o, sizeof(o));
        }
        g_portalValid.store(v);
    }
    for (uint32_t i = 0; i < n; ++i)
    {
        const uint32_t c = cells + i * 64u;
        wr32(rdram, c + 0x04u, g_room.cellMesh[i]);   // ground: the room's floors in this cell
        const uint32_t obj = g_room.cellObjects[i];   // objects: only the room's walls (no arena rocks, buildings)
        wr32(rdram, c + 0x14u, obj ? g_room.cellObjCount[i] : 0u);
        if (obj) wr32(rdram, c + 0x18u, obj);
    }
    {   // the room object never stays destroyed: a crash may set its bit, the next frame clears it (and anything else
        // the game wrote into the record)
        uint32_t cur; std::memcpy(&cur, rdram + g_room.stateAddr, 4);
        if (cur != g_room.stateRec[0])
        {
            static int s_n = 0;
            if (s_n++ < 20) std::fprintf(stderr, "[arroom] room object state was 0x%x (a crash?) -> restored\n", cur);
        }
        std::memcpy(rdram + g_room.stateAddr, g_room.stateRec, sizeof(g_room.stateRec));
    }
    measureDrawn(rdram);        // [argap] where this frame drew them
    constrainFighters(rdram);   // walls, monitor, PC: the room blocks like Mario's (the fighters not held at their sync)
    g_roomActive = true; ++g_syncFrame;   // [arsync] next frame each fighter is held before its draw
    g_arRoomCells.store(n, std::memory_order_relaxed);
    {   // PS2X_AR_WATCHPOS=<hex>,<hex>..: log those xyz triples (fighter positions) every 15 frames
        static std::vector<uint32_t> s_w = [](){ std::vector<uint32_t> v; if (const char *e = std::getenv("PS2X_AR_WATCHPOS")) for (const char *c = e; *c; ) { char *end; v.push_back(uint32_t(std::strtoul(c, &end, 16))); c = end; while (*c == ',') ++c; if (end == c && !*c) break; } return v; }();
        static uint32_t s_n = 0;
        static const uint32_t s_every = [](){ const char *v = std::getenv("PS2X_AR_WATCHEVERY"); return v && v[0] ? std::max(1u, (uint32_t)std::atoi(v)) : 15u; }();
        if (!s_w.empty() && (s_n++ % s_every) == 0u)
        {
            std::fprintf(stderr, "[arroom] pos");
            for (uint32_t a : s_w) { float f[3]; std::memcpy(f, rdram + (a & PS2_RAM_MASK), 12); std::fprintf(stderr, "  0x%x (%.2f %.2f %.2f)", a, f[0], f[1], f[2]); }
            std::fprintf(stderr, "\n");
        }
    }
}

bool arRoomOwns(uint32_t guestAddr)
{
    const uint32_t a = guestAddr & 0x1FFFFFFFu;
    return g_room.ready && a >= kMeshAddr && a < kMeshLimit;
}

// [arxr] game space -> room space (metres, y up): the inverse of prepare()'s mapping
//   game = s * diag(1, -1, -1) * yaw * (room - origin)  =>  room = yaw^T * diag(1, -1, -1) * game / s + origin
bool arRoomGameToRoom(float m[4][4])
{
    if (!g_room.ready) return false;
    const float s = g_room.scale, cy = std::cos(g_room.yaw), sy = std::sin(g_room.yaw);
    const float c[4][4] = { { cy / s, 0.0f, sy / s, 0.0f }, { 0.0f, -1.0f / s, 0.0f, 0.0f }, { sy / s, 0.0f, -cy / s, 0.0f },
                            { g_room.origin.x, g_room.origin.y, g_room.origin.z, 1.0f } };   // column-major: m[col][row]
    std::memcpy(m, c, sizeof(c));
    return true;
}
const char *arRoomAnchor() { return g_room.anchor.c_str(); }
bool arRoomAnchorZUp() { const char *up = std::getenv("PS2X_AR_ANCHOR_UP"); return !(up && up[0] == 'y'); }

// [arocc] every room triangle (floors and walls) as a flat xyz soup in game space, for the renderer's depth occluder.
// Built once when the room is ready; 0 until then.
// The room's shell -- the Space Setup walls and ceiling -- hides a fighter only from kShellBackM behind the real surface
// on: the collision holds two spheres on the body's axis off the walls, but a body flying head first or knocked away
// reaches past them, and the real wall cut the part beyond it off -- fighters sank half into the ceiling and the walls
// to keep fighters visible there. The fighters never leave the room, so a wall only has to hide what is
// far behind it (around the corner of an L-shaped room). The floor and the furniture stay exact: a fighter behind the
// desk is hidden as before.
size_t arRoomOccluder(const float **xyz)
{
    static std::vector<float> s_soup;
    static uint32_t s_gen = 0;
    if (!g_room.ready) return 0;
    if (s_gen != g_roomGen.load())
    {
        std::lock_guard<std::mutex> l(g_placeMx);
        s_gen = g_roomGen.load();
        s_soup.clear(); s_soup.reserve(g_room.tris.size() * 9);
        // Nothing above the ceiling ever has to be hidden, so the ceiling hides nothing; the walls from 0.3 m behind them
        // (more than a whole fighter: a body flying head first reaches past the collision's axis). Around the corner of
        // an L-shaped room a wall still hides what is farther behind it.
        constexpr float kShellBackM = 0.30f;
        // [arsize] "more than a whole fighter" at every size: 1.5 x the fighters' height, never under 0.3 m (0.3 m at 20 /
        // 30 cm, as before; at 1.8 m a head-first flight near a wall had its head cut off by a 0.3 m margin)
        const float back = std::max(kShellBackM, 1.5f * fighterHeightM()) * g_room.scale;
        size_t moved = 0, ceiling = 0;
        for (const Tri &t : g_room.tris)
            if (!t.stage && (!portalMode() || t.layout))   // [arportal] the arena's ground is drawn by the game; in portal mode only room surfaces hide anything
            {
                // a Space Setup wall goes back along its normal (which faces into the room); the ceiling (normal down,
                // game down = +y) is left out
                const bool shell = t.layout && !isFloor(t) && !portalMode();
                if (shell && t.n.y > 0.5f) { ++ceiling; continue; }
                const V3 off = shell ? V3{ -t.n.x * back, -t.n.y * back, -t.n.z * back } : V3{ 0, 0, 0 };
                moved += shell ? 1u : 0u;
                for (int k = 0; k < 3; ++k) { const V3 &v = g_room.verts[t.i[k]]; s_soup.push_back(v.x + off.x); s_soup.push_back(v.y + off.y); s_soup.push_back(v.z + off.z); }
            }
        std::fprintf(stderr, "[arocc] occluder: %zu room triangles; %zu walls hide a fighter only %.2f m behind the real wall, %zu ceiling triangles hide nothing\n",
                     g_room.tris.size(), moved, kShellBackM, ceiling);
    }
    *xyz = s_soup.data();
    return s_soup.size() / 3;
}

// [arscan] the room's whole mesh in game space (copied out when its generation changed) and the units per metre
uint32_t arRoomScanMesh(std::vector<float> &out, uint32_t have, float *unitsPerM)
{
    const uint32_t gen = g_visGen.load();
    if (unitsPerM) *unitsPerM = g_room.scale;
    if (gen == have || !g_room.ready) return have;
    std::lock_guard<std::mutex> l(g_placeMx);
    out = g_vis;
    return gen;
}

// ---- [arportal] the portal mode's entry points
bool arRoomPortalMode() { return portalMode(); }
// [arring] the room has replaced the arena's ground (in the portal mode too: the room half is the arena's floor there):
// there is no ring to leave, so no fight may end by ring-out (game_overrides.cpp, the ring-out query)
bool arRoomReplacesArena() { return g_room.ready && !g_room.noFloor && g_room.written != 0u; }
// the world half of the real room (game-space xyz soup), copied when it changed since `gen`; returns the vertex count
size_t arRoomFarCanvas(std::vector<float> &out, uint32_t &gen)
{
    std::lock_guard<std::mutex> l(g_portalMx);
    if (gen != g_farCanvasGen) { out = g_farCanvas; gen = g_farCanvasGen; }
    return out.size() / 3;
}
void arRoomRequestPortal(const float gameHit[3], const float gameDir[3])
{
    std::lock_guard<std::mutex> l(g_placeMx);
    g_portalPickGame = { gameHit[0], gameHit[1], gameHit[2] }; g_portalPickDir = { gameDir[0], 0.0f, gameDir[2] }; g_portalPending = true;
}
// game space: p[3], n[3] (into the world), t[3] (along the cut), u0, u1, h (game units), generation
bool arRoomPortalGeom(float out[13])
{
    if (!g_portalValid.load()) return false;
    std::lock_guard<std::mutex> l(g_portalMx);
    std::memcpy(out, g_portalOut, sizeof(g_portalOut));
    return true;
}

// The arena is drawn by sub_00115DE0: six group tables in the stage model (count u16 at +0x2/+0xA/+0x12/+0x1A/+0x22/
// +0x2A, record array at +0x4/+0xC/.../+0x2C of *(hdr+0x1C)), each record (16 bytes) a count (+2) and an item array
// (+4, 16 bytes per item, +0 the item's index); an item is drawn only when its byte in the visibility table *(hdr+0x2C)
// is set. The game fills that table from ITS camera's view, so from the player's head most of the world was missing
// (23.10., desktop orbit test: ragged ground, holes, a cut sky). In the portal mode every item is drawn: its byte is
// set for the call and put back afterwards (the table stays the game's for whatever else reads it).
namespace
{
    PS2Runtime::RecompiledFunction g_orig115de0 = nullptr;
    void hookStageDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static std::vector<uint32_t> s_set;
        s_set.clear();
        if (g_portalValid.load())
        {
            const uint32_t hdr = rd32(rdram, kGp - 0x5690u) & 0x1FFFFFFFu;
            const uint32_t vis = hdr && hdr < PS2_RAM_NATIVE_SIZE ? rd32(rdram, hdr + 0x2Cu) & 0x1FFFFFFFu : 0u;
            const uint32_t mdl = hdr && hdr < PS2_RAM_NATIVE_SIZE ? rd32(rdram, hdr + 0x1Cu) & 0x1FFFFFFFu : 0u;
            if (vis && mdl && vis < PS2_RAM_NATIVE_SIZE && mdl + 0x30u < PS2_RAM_NATIVE_SIZE)
                for (uint32_t off : { 0x2u, 0xAu, 0x12u, 0x1Au, 0x22u, 0x2Au, 0x32u })   // (+0x32/+0x34: the objects FUN_00115c98 draws -- trees, rocks; missing pieces 23.10.)
                {
                    uint16_t cnt; std::memcpy(&cnt, rdram + mdl + off, 2);
                    const uint32_t arr = rd32(rdram, mdl + off + 2u) & 0x1FFFFFFFu;
                    if (!cnt || cnt > 4096u || !arr || arr + cnt * 16u > PS2_RAM_NATIVE_SIZE) continue;
                    for (uint32_t g = 0; g < cnt; ++g)
                    {
                        uint16_t n; std::memcpy(&n, rdram + arr + g * 16u + 2u, 2);
                        const uint32_t items = rd32(rdram, arr + g * 16u + 4u) & 0x1FFFFFFFu;
                        if (!n || n > 4096u || !items || items + n * 16u > PS2_RAM_NATIVE_SIZE) continue;
                        for (uint32_t k = 0; k < n; ++k)
                        {
                            uint16_t idx; std::memcpy(&idx, rdram + items + k * 16u, 2);
                            const uint32_t b = vis + idx;
                            if (b < PS2_RAM_NATIVE_SIZE && rdram[b] == 0u) { rdram[b] = 1u; s_set.push_back(b); }
                        }
                    }
                }
            static uint32_t s_n = 0;
            if (s_n++ % 1800u == 0u)
            {
                std::fprintf(stderr, "[arportal] the whole arena drawn: %zu parts the game camera left out; groups:", s_set.size());
                if (mdl && mdl + 0x36u < PS2_RAM_NATIVE_SIZE)
                    for (uint32_t off : { 0x2u, 0xAu, 0x12u, 0x1Au, 0x22u, 0x2Au, 0x32u }) { uint16_t c; std::memcpy(&c, rdram + mdl + off, 2); std::fprintf(stderr, " +0x%x=%u", off, c); }
                std::fprintf(stderr, "\n");
            }
        }
        g_orig115de0(rdram, ctx, runtime);
        for (uint32_t b : s_set) rdram[b] = 0u;
    }
    // The placed objects (mountains, plateaus, rocks, trees) are drawn by FUN_00115478: list *(hdr+4) -> +8 count, +0xC
    // entries of 0x40 bytes; +8 is the model set the entry belongs to (not a flag), and each entry is drawn only when
    // func_241958(index) -- the GAME camera's view test -- passes, unless +4 has bit 0x40000000 ("always"). So the
    // mountains came and went with the game camera while the player looked at the same spot (headset video 23.10.).
    // In the portal mode every entry gets the bit for the call; it is put back afterwards.
    PS2Runtime::RecompiledFunction g_orig115478 = nullptr;
    void hookObjectDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
    {
        static std::vector<uint32_t> s_set;
        s_set.clear();
        if (g_portalValid.load())
        {
            const uint32_t hdr = rd32(rdram, kGp - 0x5690u) & 0x1FFFFFFFu;
            const uint32_t lst = hdr && hdr + 8u < PS2_RAM_NATIVE_SIZE ? rd32(rdram, hdr + 4u) & 0x1FFFFFFFu : 0u;
            if (lst && lst + 0x10u < PS2_RAM_NATIVE_SIZE)
            {
                const uint32_t cnt = rd32(rdram, lst + 8u), arr = rd32(rdram, lst + 0xCu) & 0x1FFFFFFFu;
                if (cnt && cnt < 4096u && arr && arr + cnt * 0x40u < PS2_RAM_NATIVE_SIZE)
                    for (uint32_t k = 0; k < cnt; ++k)
                    {
                        const uint32_t a = arr + k * 0x40u + 4u, f = rd32(rdram, a);
                        if (!(f & 0x40000000u)) { const uint32_t nf = f | 0x40000000u; std::memcpy(rdram + a, &nf, 4); s_set.push_back(a); }
                    }
                static uint32_t s_n = 0;
                if (s_n++ % 1800u == 0u) std::fprintf(stderr, "[arportal] placed objects: %u, %zu the game camera's test would have left out are drawn\n", cnt, s_set.size());
            }
        }
        g_orig115478(rdram, ctx, runtime);
        for (uint32_t a : s_set) { const uint32_t f = rd32(rdram, a) & ~0x40000000u; std::memcpy(rdram + a, &f, 4); }
    }
}
void arRoomInstallPortalHooks(PS2Runtime &runtime)
{
    if (!portalMode()) return;
    g_orig115de0 = runtime.lookupFunction(0x00115de0u);
    if (g_orig115de0) runtime.replaceFunction(0x00115de0u, &hookStageDraw);
    g_orig115478 = runtime.lookupFunction(0x00115478u);
    if (g_orig115478) runtime.replaceFunction(0x00115478u, &hookObjectDraw);
    std::fprintf(stderr, "[arportal] portal mode: stage draw hook %s, object draw hook %s\n", g_orig115de0 ? "installed" : "MISSING", g_orig115478 ? "installed" : "MISSING");
}
