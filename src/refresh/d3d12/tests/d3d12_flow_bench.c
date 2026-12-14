// Headless NVIDIA Flow benchmark for the plasma beam and the railgun trail,
// the two Flow effects that cost the most frame time. It drives Flow the way
// vkpt/flow.c does (same layers, cell sizes, layer settings and emitter
// shapes, worked out from flow_layer_simulate, flow_heatbeam and
// flow_rail_piece), on a D3D12 device made as d3d12/device.c makes it, with
// Flow's own profiler on: GPU time per Flow pass, Flow's CPU time, blocks.
//
// It also dumps the gas the renderer would draw at the last frame - every
// cell of every block in use, by layer and world cell, so that a variant can
// be checked against the game's settings cell by cell (--compare).
//
// From C:/Q2RTX, after setup/build_flow.py:
//   cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /I extern/agility-sdk/include
//      /I extern/flow/include/nvflow /I extern/flow/include/nvflowext
//      src/refresh/d3d12/tests/d3d12_flow_bench.c /Fe:build/tools/ /Fo:build/tools/
//   build/tools/d3d12_flow_bench.exe C:/Q2RTX/ beam|beamfire|rail|fight [variant] [dump.bin]
//   build/tools/d3d12_flow_bench.exe --compare a.bin b.bin
//
// fight (12-13): a rocket fight in a room - rockets' trails on the fire trail
// layer, their blasts on the fire layer, the walls as flow.c's collision mesh
// (flow_collision_update, collision only on the layers with gas), the shadow
// pass toward the newest blast (flow_build_offscreen). Environment:
//   FLOW_DLL_DIR      where nvflow.dll and nvflowext.dll are (default: the root)
//   FIGHT_INTERVAL    seconds between rockets (0.35)
//   FIGHT_FPS         frames a second (60: a step a frame; above, Flow's 60 Hz stepper)
//   FIGHT_SECONDS     how long (8)
//   FIGHT_RAIL        1: a railgun shot every 1.5 s as well (two more layers)
//   FIGHT_RAIL_COLLIDE 1: its trail collides too, as before 12-13 (pt_flow_rail_collide)
//   LEAN_YZ, LEAN_X   variant l's margin, in the summary's cells (layer_simulate)
//   LEAN_ALLOC        units: the fight's emitters ask for the blocks that near their gas
//   SPHERE_BATCH      0: every sphere emitter as two dispatches of its own, as Flow has
//                     it (pt_flow_sphere_batch 0); any scenario. The two must dump
//                     the same file (cmp): EmitterSphereBatchCS.hlsl's header
//   FIGHT_PARTS       bits: 1 the trails' smoke spheres, 2 their heat, 4 what quenches
//                     them (7) - to find which mix of emitters a difference needs
//   FIGHT_PRINT       1: print the first frame's sphere emitters
//   BENCH_WARP        1: Microsoft's software device instead of the GPU (slow: use
//                     FIGHT_SECONDS 0.017 for one frame). A shader that is right
//                     there and wrong on the GPU is the driver's doing; any scenario
//   FIGHT_CHECK       n: every n frames, read the gas back and look for any at a
//                     block's face with no block beyond it - gas the grid would lose
//
// jets (12-13): Doom 3's fire jets, standing in the fight's room - flow.c
// flow_jet_spheres (A FIRE JET ROARS) on the jets' own layer and 1.25-unit
// cells, burning all the time, with the walls and the shadow pass toward the
// first jet's light (a jet keeps a light, so its layer has one every frame).
// FIGHT_FPS, FIGHT_SECONDS, FIGHT_CHECK, LEAN_*, SPHERE_BATCH as the fight's.
//   JETS              how many (4; up to 8): sideways out of the pillars, and up
//   JET_SMOKE_MIN     the jets' layer's smokeThreshold (0.02, Flow's): a block
//                     with no more smoke than this anywhere in it is let go
//   JET_SHADOW        0: no shadow pass (variant s as well)
//   JET_SMOKE_FADE, JET_SMOKE_DAMPING   pt_flow_d3_jet_smoke_fade (0.5), _damping (0.4)
//   SOULS             lost souls flying circles (0; up to 16), each with its fire
//                     jet on the souls' own layer; SOUL_SPEED units a second (250)
//
// variant letters (none = the game as it is):
//   a  plasma beam layers: no blocks kept by Flow's summary (emitters only)
//   n  plasma beam layers: no neighbour blocks
//   c  plasma beam layers: no core simulation, density faded only
//   p  plasma beam layers: no pressure or vorticity
//   r  rail layers: no neighbour blocks (NOT lossless - for scale only)
//   k  fight: fire layers keep no block for speed alone (speedThresholdMinSmoke)
//   s  fight: no shadow pass
//   x  fight: no collision
//   h  fight: on the frames Flow's stepper takes no step, Flow is not run at all
//   l  every layer asks for the blocks next to its gas only on the side the gas
//      is on, along y and z as Flow does along x (enableNeighborAllocation 2)
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <math.h>

#define NV_FLOW_CPU 1
#include "NvFlowExt.h"
#include "NvFlowD3D12External.h"

// shader/flow.h
#define LAYERS              9
#define L_FIRE              0
#define L_RAIL              3
#define L_HEATBEAM          4
#define L_RAIL_FAR          5
#define L_FIRE_TRAIL        6
#define L_HEATBEAM_VIEW     7
#define L_HEATBEAM_MIRROR   8
#define IS_HEATBEAM(l)      ((l) == L_HEATBEAM || (l) == L_HEATBEAM_VIEW || (l) == L_HEATBEAM_MIRROR)
#define IS_RAIL(l)          ((l) == L_RAIL || (l) == L_RAIL_FAR)

#define MAX_BOXES           1024
#define MAX_SPHERES         2048
#define CHORDS              8

// Matt's rerelease/q2config.cfg (11-12)
#define CELL_FIRE           3.f
#define CELL_RAIL           0.75f
#define CELL_RAIL_FAR       2.f
#define CELL_HEATBEAM       1.f
#define POOL                3584
#define COUPLE_RATE         30.f

static int errors, flow_errors, flow_warnings;
static ID3D12Device *dev;

static void __stdcall msg(D3D12_MESSAGE_CATEGORY c, D3D12_MESSAGE_SEVERITY s, D3D12_MESSAGE_ID id, LPCSTR d, void *ctx)
{
    (void)c; (void)ctx; (void)id;
    if (s <= D3D12_MESSAGE_SEVERITY_ERROR) {
        errors++;
        if (errors < 20)
            printf("  [d3d12 error] %s\n", d);
    }
}

static void NV_FLOW_ABI flow_log(NvFlowLogLevel level, const char *format, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, format);
    vsnprintf(buf, sizeof(buf), format, ap);
    va_end(ap);
    if (level == eNvFlowLogLevel_error)
        flow_errors++;
    else if (level == eNvFlowLogLevel_warning)
        flow_warnings++;
    if (level != eNvFlowLogLevel_info && flow_errors + flow_warnings < 20)
        printf("  [flow %s] %s\n", level == eNvFlowLogLevel_error ? "error" : "warning", buf);
}

static float half_to_float(uint16_t h)
{
    const uint32_t e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0)
        v = ldexpf((float)m, -24);
    else if (e == 31)
        v = m ? NAN : INFINITY;
    else
        v = ldexpf((float)(m | 1024), (int)e - 25);
    return (h & 0x8000) ? -v : v;
}

static FARPROC get(HMODULE lib, const char *name)
{
    FARPROC p = GetProcAddress(lib, name);
    if (!p)
        printf("missing export %s\n", name);
    return p;
}

// ---------------------------------------------------------------- profiler

#define MAX_LABELS 256
static struct {
    const char *label;
    double gpu, cpu;
    uint64_t count;
} labels[MAX_LABELS];
static int num_labels;
static int measuring;
static uint64_t captures;

static void NV_FLOW_ABI report(void *userdata, NvFlowUint64 capture_id, NvFlowUint num, NvFlowProfilerEntry *entries)
{
    (void)userdata; (void)capture_id;
    if (!measuring)
        return;
    captures++;
    for (NvFlowUint i = 0; i < num; i++) {
        const char *l = entries[i].label ? entries[i].label : "?";
        int k;
        for (k = 0; k < num_labels; k++)
            if (!strcmp(labels[k].label, l))
                break;
        if (k == num_labels) {
            if (num_labels == MAX_LABELS)
                continue;
            labels[num_labels++].label = _strdup(l);
        }
        labels[k].gpu += entries[i].gpuDeltaTime;
        labels[k].cpu += entries[i].cpuDeltaTime;
        labels[k].count++;
    }
}

static int by_gpu(const void *a, const void *b)
{
    const double x = ((const double *)a)[1], y = ((const double *)b)[1];
    return x < y ? 1 : x > y ? -1 : 0;
}

// ---------------------------------------------------------------- vectors

typedef float vec3[3];
static void vset(vec3 v, float x, float y, float z) { v[0] = x; v[1] = y; v[2] = z; }
static void vma(const vec3 a, float s, const vec3 b, vec3 o) { o[0] = a[0] + s * b[0]; o[1] = a[1] + s * b[1]; o[2] = a[2] + s * b[2]; }
static float vdot(const vec3 a, const vec3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void vcross(const vec3 a, const vec3 b, vec3 o) { vec3 t = { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; memcpy(o, t, sizeof(t)); }
static float vnorm(vec3 v) { const float l = sqrtf(vdot(v, v)); if (l > 0.f) { v[0] /= l; v[1] /= l; v[2] /= l; } return l; }
static float vdist(const vec3 a, const vec3 b) { vec3 d = { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; return sqrtf(vdot(d, d)); }

// Quake's MakeNormalVectors
static void make_normals(const vec3 forward, vec3 right, vec3 up)
{
    right[1] = -forward[0];
    right[2] = forward[1];
    right[0] = forward[2];
    const float d = vdot(right, forward);
    vma(right, -d, forward, right);
    vnorm(right);
    vcross(right, forward, up);
}

// ---------------------------------------------------------------- emitters

static NvFlowGridEmitterBoxParams boxes[MAX_BOXES];
static NvFlowGridEmitterBoxParams *box_ptrs[MAX_BOXES];
static int num_boxes;
static NvFlowGridEmitterSphereParams spheres[MAX_SPHERES];
static NvFlowGridEmitterSphereParams *sphere_ptrs[MAX_SPHERES];
static int num_spheres;

// flow.c flow_line_box
static NvFlowGridEmitterBoxParams *line_box(uint64_t luid, int layer, const vec3 a, const vec3 b, float half_width, float pad)
{
    if (num_boxes >= MAX_BOXES)
        return NULL;
    vec3 dir = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, side, up;
    const float length = vnorm(dir);
    if (length < 0.01f)
        return NULL;
    make_normals(dir, side, up);
    vcross(dir, side, up);
    NvFlowGridEmitterBoxParams *box = &boxes[num_boxes];
    *box = NvFlowEmitterBoxParams_default;
    box->luid = luid;
    box->layer = layer;
    const NvFlowFloat4x4 to_world = {
        dir[0], dir[1], dir[2], 0.f,
        side[0], side[1], side[2], 0.f,
        up[0], up[1], up[2], 0.f,
        0.5f * (a[0] + b[0]), 0.5f * (a[1] + b[1]), 0.5f * (a[2] + b[2]), 1.f
    };
    box->localToWorld = to_world;
    box->localToWorldVelocity = to_world;
    box->velocityIsWorldSpace = NV_FLOW_TRUE;
    box->position.x = box->position.y = box->position.z = 0.f;
    box->halfSize.x = 0.5f * length + pad;
    box->halfSize.y = box->halfSize.z = half_width;
    box->velocity.x = box->velocity.y = box->velocity.z = 0.f;
    box->multisample = NV_FLOW_TRUE;
    box->coupleRateVelocity = box->coupleRateDivergence = 0.f;
    box->coupleRateTemperature = box->coupleRateFuel = box->coupleRateBurn = box->coupleRateSmoke = 0.f;
    box_ptrs[num_boxes++] = box;
    return box;
}

static NvFlowGridEmitterSphereParams *sphere(uint64_t luid, int layer, const vec3 p, float radius)
{
    if (num_spheres >= MAX_SPHERES)
        return NULL;
    NvFlowGridEmitterSphereParams *s = &spheres[num_spheres];
    *s = NvFlowEmitterSphereParams_default;
    s->luid = luid;
    s->layer = layer;
    s->position.x = p[0]; s->position.y = p[1]; s->position.z = p[2];
    s->radius = radius;
    s->multisample = NV_FLOW_TRUE;
    s->velocity.x = s->velocity.y = s->velocity.z = 0.f;
    sphere_ptrs[num_spheres++] = s;
    return s;
}

static const vec3 view_origin = { 0.f, 0.f, 0.f };

/* One plasma beam on `layer`, as flow_heatbeam lays it with no trails
   (pt_flow_heatbeam_trails 0, Matt's): core pieces with their hotter middle,
   two strands over the first 256 units, rings out from `clear`, a hot spot at
   the end. Defaults of 11-12. */
static void heatbeam(int layer, const vec3 origin, const vec3 end, float from, float clear, float age, float step_time)
{
    vec3 dir = { end[0] - origin[0], end[1] - origin[1], end[2] - origin[2] }, right, up;
    const float length = vnorm(dir);
    make_normals(dir, right, up);
    const uint64_t luid = (uint64_t)(layer + 1) << 20;
    const float cell = CELL_HEATBEAM;
    const float rate = fmaxf(5.f * COUPLE_RATE, 4.f / step_time);   // hard
    const float core_rate = 1.f / step_time;                          // soft fill
    const float to = length;

    // core
    const float core_radius = 1.5f;
    struct { vec3 a, b; } pieces[256];
    int num_pieces = 0;
    float s = from;
    for (uint64_t piece = 1; s < to - 0.01f; piece++) {
        vec3 a, b;
        vma(origin, s, dir, a);
        const float step = fminf(fmaxf(0.25f * vdist(a, view_origin), 2.f * cell), 16.f * cell);
        float t = fminf(s + step, to);
        if (to - t < 0.5f * step)
            t = to;
        vma(origin, t, dir, b);
        s = t;
        NvFlowGridEmitterBoxParams *box = line_box(luid | (piece << 32), layer, a, b, core_radius, 0.f);
        if (!box)
            return;
        box->velocity.x = dir[0] * 100.f; box->velocity.y = dir[1] * 100.f; box->velocity.z = dir[2] * 100.f;
        box->coupleRateVelocity = core_rate;
        box->divergence = 2.f * 10.f * (2.f * cell) / fmaxf(core_radius, cell);
        box->temperature = 0.88f;
        box->fuel = 1.25f;
        box->burn = 0.f;
        box->smoke = 0.15f;
        box->coupleRateDivergence = box->coupleRateTemperature = box->coupleRateFuel = box->coupleRateSmoke = core_rate;
        if (num_pieces < 256) {
            memcpy(pieces[num_pieces].a, a, sizeof(vec3));
            memcpy(pieces[num_pieces].b, b, sizeof(vec3));
            num_pieces++;
        }
    }

    // rings: spacing 225, speed 225, travel 384, radius 4, width 1
    const float ring_from = fminf(fmaxf(from, clear), to);
    const float ring_to = fminf(to, ring_from + 384.f);
    const double run = (double)age * 225.0;
    const int newest = (int)floor(run / 225.0);
    for (int n = newest - (int)floor((ring_to - fmod(run, 225.0)) / 225.0); n <= newest; n++) {
        const float rs = (float)(run - (double)n * 225.0);
        if (rs < ring_from || rs > ring_to)
            continue;
        const float r = 4.f * fminf(rs / 10.f, 1.f);
        if (r < 0.5f)
            continue;
        vec3 centre;
        vma(origin, rs, dir, centre);
        for (int c = 0; c < CHORDS; c++) {
            const float a0 = 2.f * 3.14159265f * c / CHORDS, a1 = 2.f * 3.14159265f * (c + 1) / CHORDS;
            vec3 a, b;
            vma(centre, r * cosf(a0), right, a); vma(a, r * sinf(a0), up, a);
            vma(centre, r * cosf(a1), right, b); vma(b, r * sinf(a1), up, b);
            NvFlowGridEmitterBoxParams *box = line_box(luid | (1ull << 56) | ((uint64_t)((n & 1023) * CHORDS + c + 1) << 32),
                                                       layer, a, b, 1.f, 0.5f);
            if (!box)
                return;
            box->velocity.x = dir[0] * 225.f; box->velocity.y = dir[1] * 225.f; box->velocity.z = dir[2] * 225.f;
            box->coupleRateVelocity = rate;
            box->divergence = 2.f * 4.f * (2.f * cell) / fmaxf(1.f, cell);
            box->temperature = 1.1f;
            box->fuel = 1.f;
            box->smoke = 0.3f;
            box->coupleRateDivergence = box->coupleRateTemperature = box->coupleRateFuel = box->coupleRateSmoke = rate;
        }
    }

    // hot spot
    if (vdist(end, view_origin) > 32.f) {
        vec3 p;
        vma(end, -0.5f * 6.f, dir, p);
        NvFlowGridEmitterSphereParams *sp = sphere(luid | (1ull << 48), layer, p, 6.f);
        if (sp) {
            sp->divergence = 3.f * 4.f * (2.f * cell) / 6.f;
            sp->temperature = 1.f;
            sp->fuel = 1.f;
            sp->burn = 0.f;
            sp->smoke = 0.3f;
            sp->coupleRateVelocity = 0.f;
            sp->coupleRateDivergence = sp->coupleRateTemperature = sp->coupleRateFuel = sp->coupleRateSmoke = rate;
            sp->coupleRateBurn = 0.f;
        }
    }

    // hotter middle
    for (int i = 0; i < num_pieces; i++) {
        NvFlowGridEmitterBoxParams *box = line_box(luid | (1ull << 57) | ((uint64_t)(i + 1) << 32), layer,
                                                   pieces[i].a, pieces[i].b, 0.5f * core_radius, 0.f);
        if (!box)
            return;
        box->temperature = 1.06f;
        box->fuel = 1.25f;
        box->coupleRateTemperature = box->coupleRateFuel = core_rate;
    }

    // strands: 2, pitch 48, radius 0.6, half width 0.4, over 256 units
    const float strand_to = fminf(to, from + 256.f);
    const float chord = 48.f / 8.f;
    const int first = (int)floorf(from / chord);
    for (int k = 0; k < 2; k++)
        for (int i = first; (float)i * chord < strand_to; i++) {
            const float s0 = fmaxf((float)i * chord, from), s1 = fminf((float)(i + 1) * chord, strand_to);
            if (s1 - s0 < 0.01f)
                continue;
            vec3 a, b;
            for (int e = 0; e < 2; e++) {
                const float ss = e ? s1 : s0;
                const double turns = ((double)ss - run) / 48.0 + (double)k / 2;
                const float angle = (float)(2.0 * 3.14159265358979 * (turns - floor(turns)));
                float *p = e ? b : a;
                vma(origin, ss, dir, p);
                vma(p, 0.9f * cosf(angle), right, p);
                vma(p, 0.9f * sinf(angle), up, p);
            }
            NvFlowGridEmitterBoxParams *box = line_box(luid | (1ull << 54) | ((uint64_t)(k * 4096 + (i - first) + 1) << 32),
                                                       layer, a, b, 0.4f, 0.4f);
            if (!box)
                return;
            box->temperature = 1.19f;
            box->fuel = 1.25f;
            box->coupleRateTemperature = box->coupleRateFuel = core_rate;
        }
}

/* A rail shot's boxes (flow_rail_piece), emitted for its 0.05 s burst:
   the core line and the helix, fine cells within 256 units of the view, the
   far grid past that. */
static void rail_piece(const vec3 origin, const vec3 dir, float from, float to, int piece, int layer, float cell)
{
    vec3 right, up;
    make_normals(dir, right, up);
    const uint64_t luid = (0x5ull << 20) | ((uint64_t)piece << 57);
    const float rate = 5.f * COUPLE_RATE;
    {
        const float radius = 1.5f;
        const int segments = (int)fmaxf(ceilf((to - from) / 48.f), 1.f);
        for (int s = 0; s < segments; s++) {
            vec3 a, b;
            vma(origin, from + (to - from) * s / segments, dir, a);
            vma(origin, from + (to - from) * (s + 1) / segments, dir, b);
            NvFlowGridEmitterBoxParams *box = line_box(luid | ((uint64_t)(s + 1) << 32), layer, a, b, radius, 0.f);
            if (!box)
                return;
            box->divergence = 2.f * 30.f * (2.f * cell) / fmaxf(radius, cell);
            box->temperature = 0.3f;
            box->smoke = 1.f;
            box->coupleRateDivergence = box->coupleRateTemperature = box->coupleRateFuel = box->coupleRateSmoke = rate;
        }
    }
    const float radius = 6.f, width = 1.25f, turn = 63.f, step = turn / CHORDS, k = 2.f * 3.14159265f / turn, swirl = 15.f;
    const int first = (int)floorf(from / step), last = (int)ceilf(to / step);
    for (int i = first; i < last; i++) {
        const float s0 = fmaxf(i * step, from), s1 = fminf((i + 1) * step, to);
        if (s1 - s0 < 0.5f)
            continue;
        vec3 a, b;
        vma(origin, s0, dir, a); vma(a, radius * cosf(k * s0), right, a); vma(a, radius * sinf(k * s0), up, a);
        vma(origin, s1, dir, b); vma(b, radius * cosf(k * s1), right, b); vma(b, radius * sinf(k * s1), up, b);
        NvFlowGridEmitterBoxParams *box = line_box(luid | (1ull << 56) | ((uint64_t)(i + 1) << 32), layer, a, b, width, 0.5f * width);
        if (!box)
            return;
        const float angle = k * 0.5f * (s0 + s1);
        vec3 v = { 0, 0, 0 };
        vma(v, swirl * cosf(angle), up, v);
        vma(v, -swirl * sinf(angle), right, v);
        box->velocity.x = v[0]; box->velocity.y = v[1]; box->velocity.z = v[2];
        box->coupleRateVelocity = rate;
        box->divergence = 2.f * 4.f * (2.f * cell) / fmaxf(width, cell);
        box->temperature = 0.85f;
        box->smoke = 0.5f;
        box->coupleRateDivergence = box->coupleRateTemperature = box->coupleRateFuel = box->coupleRateSmoke = rate;
    }
}

// ---------------------------------------------------------------- fight

#define ROOM_HALF       504.f
#define ROOM_HALF_Z     156.f
#define ROOM_TESS       24.f
#define MAX_ROOM_TRIS   32768
static NvFlowFloat3 room_positions[MAX_ROOM_TRIS * 3];
static int room_indices[MAX_ROOM_TRIS * 3];
static int room_counts[MAX_ROOM_TRIS];
static int room_tris;

// p0 p1 p2 p3 round a quad; wound so that cross(p1 - p0, p2 - p0) is along `out`
static void room_quad(const vec3 p0, const vec3 p1, const vec3 p2, const vec3 p3, const vec3 out)
{
    if (room_tris + 2 > MAX_ROOM_TRIS)
        return;
    vec3 e1 = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] }, e2 = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] }, n;
    vcross(e1, e2, n);
    const int flip = vdot(n, out) < 0.f;
    const float *t[2][3] = { { p0, flip ? p2 : p1, flip ? p1 : p2 }, { p0, flip ? p3 : p2, flip ? p2 : p3 } };
    for (int k = 0; k < 2; k++) {
        for (int v = 0; v < 3; v++) {
            const int i = room_tris * 3 + v;
            room_positions[i].x = t[k][v][0]; room_positions[i].y = t[k][v][1]; room_positions[i].z = t[k][v][2];
            room_indices[i] = i;
        }
        room_counts[room_tris++] = 3;
    }
}

// a wall: from `corner` along u and v, in ROOM_TESS squares, facing `out`
static void room_wall(const vec3 corner, const vec3 u, float ulen, const vec3 v, float vlen, const vec3 out)
{
    const int nu = (int)ceilf(ulen / ROOM_TESS), nv = (int)ceilf(vlen / ROOM_TESS);
    for (int j = 0; j < nv; j++)
        for (int i = 0; i < nu; i++) {
            const float u0 = ulen * i / nu, u1 = ulen * (i + 1) / nu, v0 = vlen * j / nv, v1 = vlen * (j + 1) / nv;
            vec3 a, b, c, d;
            vma(corner, u0, u, a); vma(a, v0, v, a);
            vma(corner, u1, u, b); vma(b, v0, v, b);
            vma(corner, u1, u, c); vma(c, v1, v, c);
            vma(corner, u0, u, d); vma(d, v1, v, d);
            room_quad(a, b, c, d, out);
        }
}

// a box's six sides, facing out of it (a pillar) or into it (the room)
static void room_box(const vec3 lo, const vec3 hi, int inward)
{
    static const vec3 X = { 1, 0, 0 }, Y = { 0, 1, 0 }, Z = { 0, 0, 1 };
    const float sx = hi[0] - lo[0], sy = hi[1] - lo[1], sz = hi[2] - lo[2], s = inward ? -1.f : 1.f;
    vec3 o, c;
    vset(o, -s, 0, 0); room_wall(lo, Y, sy, Z, sz, o);
    vset(o, 0, -s, 0); room_wall(lo, X, sx, Z, sz, o);
    vset(o, 0, 0, -s); room_wall(lo, X, sx, Y, sy, o);
    vset(c, hi[0], lo[1], lo[2]); vset(o, s, 0, 0); room_wall(c, Y, sy, Z, sz, o);
    vset(c, lo[0], hi[1], lo[2]); vset(o, 0, s, 0); room_wall(c, X, sx, Z, sz, o);
    vset(c, lo[0], lo[1], hi[2]); vset(o, 0, 0, s); room_wall(c, X, sx, Y, sy, o);
}

static void room_build(void)
{
    vec3 lo, hi;
    vset(lo, -ROOM_HALF, -ROOM_HALF, -ROOM_HALF_Z);
    vset(hi, ROOM_HALF, ROOM_HALF, ROOM_HALF_Z);
    room_box(lo, hi, 1);
    for (int j = -1; j <= 1; j++)
        for (int i = -1; i <= 1; i++) {
            if (!i && !j)
                continue;
            vset(lo, 252.f * i - 36.f, 252.f * j - 36.f, -ROOM_HALF_Z);
            vset(hi, 252.f * i + 36.f, 252.f * j + 36.f, ROOM_HALF_Z);
            room_box(lo, hi, 0);
        }
}

static uint32_t rng_state = 20261213u;
static float frand(void)
{
    rng_state = rng_state * 1664525u + 1013904223u;
    return (float)(rng_state >> 8) * (1.f / 16777216.f);
}
static float crand(void) { return 2.f * frand() - 1.f; }

#define MAX_ROCKETS 64
#define MAX_BLASTS  64
static struct { vec3 pos, last, dir; float left; int alive; uint64_t luid; } rockets[MAX_ROCKETS];
static struct { vec3 origin; float age; int alive; uint64_t luid; } blasts[MAX_BLASTS];
static uint64_t fight_luid = 0x1000;
static int fight_parts = 7;         // FIGHT_PARTS: 1 the trails' smoke, 2 their heat, 4 what quenches them (debugging)
static float fight_alloc_margin;    // LEAN_ALLOC: the emitters ask for the blocks within this many units of their gas
static vec3 fight_light;
static float fight_light_age = 1e9f;

static void fight_spawn(void)
{
    for (int i = 0; i < MAX_ROCKETS; i++) {
        if (rockets[i].alive)
            continue;
        vec3 p, d;
        vset(p, (ROOM_HALF - 64.f) * crand(), (ROOM_HALF - 64.f) * crand(), -100.f + 160.f * frand());
        vset(d, crand(), crand(), 0.3f * crand());
        if (vnorm(d) < 0.01f)
            vset(d, 1, 0, 0);
        // to the room's walls (the pillars are flown through: the gas is what is measured)
        const float half[3] = { ROOM_HALF, ROOM_HALF, ROOM_HALF_Z };
        float t = 1e9f;
        for (int k = 0; k < 3; k++)
            if (fabsf(d[k]) > 1e-4f)
                t = fminf(t, ((d[k] > 0.f ? half[k] : -half[k]) - p[k]) / d[k]);
        memcpy(rockets[i].pos, p, sizeof(vec3));
        memcpy(rockets[i].last, p, sizeof(vec3));
        memcpy(rockets[i].dir, d, sizeof(vec3));
        rockets[i].left = fmaxf(t - 13.f, 32.f);
        rockets[i].alive = 1;
        rockets[i].luid = fight_luid++ << 8;
        return;
    }
}

// flow.c flow_rocket_spheres and the blast's sphere of flow_build_params, at their defaults
static void fight_emit(float dt, int stepping, float step_time)
{
    const float cell = CELL_FIRE;
    for (int i = 0; i < MAX_ROCKETS; i++) {
        if (!rockets[i].alive)
            continue;
        const float fly = fminf(650.f * dt, rockets[i].left);
        vma(rockets[i].pos, fly, rockets[i].dir, rockets[i].pos);
        rockets[i].left -= fly;

        const float radius = 8.f;
        vec3 path = { rockets[i].pos[0] - rockets[i].last[0], rockets[i].pos[1] - rockets[i].last[1], rockets[i].pos[2] - rockets[i].last[2] };
        const float dist = sqrtf(vdot(path, path));
        int puffs = (int)ceilf(dist / (0.5f * radius));
        puffs = puffs < 1 ? 1 : puffs > 8 ? 8 : puffs;
        const float r = radius * fmaxf(1.f + 0.4f * crand(), 0.2f);
        vec3 offset;
        vset(offset, 0.3f * radius * crand(), 0.3f * radius * crand(), 0.3f * radius * crand());
        const float divergence = 3.f * 120.f * (2.f * cell) / r;
        const float rate = 5.f * COUPLE_RATE;
        const float heat_rate = 0.75f / fmaxf(step_time, 1e-3f);
        const float flame = r * 0.65f;
        for (int k = 0; k < puffs; k++) {
            const float f = (float)(k + 1) / puffs;
            vec3 p;
            vma(rockets[i].last, f, path, p);
            p[0] += offset[0]; p[1] += offset[1]; p[2] += offset[2];
            NvFlowGridEmitterSphereParams *sp = sphere(rockets[i].luid | ((uint64_t)k << 40), L_FIRE_TRAIL, p, r);
            if (!sp)
                return;
            if (fight_alloc_margin > 0.f)
                sp->allocationScale = 1.f + fight_alloc_margin / r;
            sp->divergence = divergence;
            sp->temperature = 3.f;
            sp->fuel = 0.f;
            sp->burn = 0.f;
            sp->smoke = 4.f;
            sp->coupleRateVelocity = 0.f;
            sp->coupleRateDivergence = rate;
            sp->coupleRateTemperature = 0.f;
            sp->coupleRateFuel = rate;
            sp->coupleRateBurn = 0.f;
            sp->coupleRateSmoke = rate;
            NvFlowGridEmitterSphereParams *heat = sphere(rockets[i].luid | (2ull << 48) | ((uint64_t)k << 40), L_FIRE_TRAIL, p, flame);
            if (!heat)
                return;
            const NvFlowUint64 heat_luid = heat->luid;
            *heat = *sp;
            heat->luid = heat_luid;
            heat->radius = flame;
            heat->allocationScale = 0.f;
            heat->coupleRateDivergence = 0.f;
            heat->coupleRateTemperature = heat_rate;
            heat->coupleRateFuel = 0.f;
            heat->coupleRateSmoke = 0.f;
        }
        const float qr = 2.f * radius, spacing = fmaxf(dist / puffs, 1.f);
        const float quench_rate = logf(fmaxf(3.f * (16.f / 1.5f), 2.f)) * spacing / (2.f * qr * fmaxf(step_time, 1e-3f));
        for (int k = 0; k < puffs; k++) {
            const float f = (float)(k + 1) / puffs;
            vec3 p;
            vma(rockets[i].last, f, path, p);
            vma(p, -12.f, rockets[i].dir, p);
            NvFlowGridEmitterSphereParams *q = sphere(rockets[i].luid | (1ull << 48) | ((uint64_t)k << 40), L_FIRE_TRAIL, p, qr);
            if (!q)
                return;
            q->multisample = NV_FLOW_FALSE;
            q->allocationScale = 0.f;
            q->divergence = 0.f;
            q->temperature = q->fuel = q->burn = q->smoke = 0.f;
            q->coupleRateVelocity = q->coupleRateDivergence = 0.f;
            q->coupleRateTemperature = quench_rate;
            q->coupleRateFuel = q->coupleRateBurn = q->coupleRateSmoke = 0.f;
        }
        if (stepping)
            memcpy(rockets[i].last, rockets[i].pos, sizeof(vec3));

        if (rockets[i].left <= 0.f) {
            rockets[i].alive = 0;
            for (int b = 0; b < MAX_BLASTS; b++)
                if (!blasts[b].alive) {
                    memcpy(blasts[b].origin, rockets[i].pos, sizeof(vec3));
                    blasts[b].age = 0.f;
                    blasts[b].alive = 1;
                    blasts[b].luid = fight_luid++ << 8;
                    memcpy(fight_light, rockets[i].pos, sizeof(vec3));
                    fight_light_age = 0.f;
                    break;
                }
        }
    }
    for (int b = 0; b < MAX_BLASTS; b++) {
        if (!blasts[b].alive)
            continue;
        if (blasts[b].age >= 0.12f) {
            blasts[b].alive = 0;
            continue;
        }
        NvFlowGridEmitterSphereParams *sp = sphere(blasts[b].luid, L_FIRE, blasts[b].origin, 24.f);
        if (!sp)
            return;
        sp->multisample = NV_FLOW_FALSE;
        if (fight_alloc_margin > 0.f)
            sp->allocationScale = 1.f + fight_alloc_margin / 24.f;
        sp->divergence = 3.f * 350.f * (2.f * cell) / 24.f;
        sp->temperature = 1.f;
        sp->fuel = 1.f;
        sp->burn = 0.f;
        sp->smoke = 0.3f;
        sp->coupleRateVelocity = 0.f;
        sp->coupleRateDivergence = sp->coupleRateTemperature = sp->coupleRateFuel = sp->coupleRateSmoke = COUPLE_RATE;
        sp->coupleRateBurn = 0.f;
        blasts[b].age += dt;
    }
    fight_light_age += dt;
}

// ---------------------------------------------------------------- jets

// On a Doom 3 map the railgun's near layer is the fire jets' (flow.c
// FLOW_LAYER_D3_FIRE), on cells of pt_flow_d3_jet_cell_size.
#define L_D3_FIRE       L_RAIL
#define CELL_D3_JET     1.25f
#define MAX_JETS        8

static int is_d3;       // the jets scenario: the layers are Doom 3's
static float jet_smoke_min = 0.02f;
static float jet_smoke_fade = 0.5f, jet_smoke_damping = 0.4f;   // pt_flow_d3_jet_smoke_fade, _damping
// On a Doom 3 map the plasma beam's layer is the lost souls' fire's (flow.c
// FLOW_LAYER_D3_SOUL): a fire jet out of the back of each skull, on a grid of
// its own.
#define L_D3_SOUL       L_HEATBEAM
#define MAX_SOULS       16
static int num_souls;

typedef struct {
    vec3 origin, axis[3];
    float half[3];      // its length, its nozzle's half width, its tip's
    float speed;
    uint32_t luid;
    int soul;           // a lost soul's: its layer, its heat and flame, pushed up
} jet_t;
static jet_t jets[MAX_JETS];
static int num_jets;

// flow.c flow_wind_hash, flow_steam_noise
static uint32_t wind_hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static float steam_noise(uint32_t seed, float t)
{
    const float f = floorf(t);
    const uint32_t n = (uint32_t)(int32_t)f;
    const float a = (float)(wind_hash(seed ^ (n * 0x9e3779b9u)) & 0xffffu) * (1.f / 65535.f);
    const float b = (float)(wind_hash(seed ^ ((n + 1u) * 0x9e3779b9u)) & 0xffffu) * (1.f / 65535.f);
    const float u = t - f;
    return a + (b - a) * u * u * (3.f - 2.f * u);
}

// client/doom3.c d3_fire_jet's firejet (ktest.prt: 128 long, 5 to 24 wide, some
// 123 units a second) and firejet_small (caverns.prt: 197 long, 4 to 15, 208)
static void jet_add(float x, float y, float z, float dx, float dy, float dz, int thin)
{
    if (num_jets >= MAX_JETS)
        return;
    jet_t *j = &jets[num_jets];
    vset(j->origin, x, y, z);
    vset(j->axis[0], dx, dy, dz);
    vnorm(j->axis[0]);
    vec3 up;
    make_normals(j->axis[0], j->axis[1], up);
    vcross(j->axis[0], j->axis[1], j->axis[2]);
    j->half[0] = thin ? 197.f : 128.f;
    j->half[1] = thin ? 4.f : 5.f;
    j->half[2] = thin ? 15.f : 24.f;
    j->speed = thin ? 208.f : 123.f;
    j->luid = 0x40 + (uint32_t)num_jets;
    num_jets++;
}

static void jets_build(int count)
{
    // out of the pillars' sides (mc_underground's blow sideways), up from the
    // floor (comm1's fire room), and one of the long thin ones
    jet_add(288.f, 0.f, -60.f, 1.f, 0.f, 0.f, 0);
    jet_add(-288.f, 0.f, -100.f, -1.f, 0.f, 0.f, 0);
    jet_add(0.f, 0.f, -150.f, 0.f, 0.f, 1.f, 0);
    jet_add(0.f, 288.f, 20.f, 0.f, 1.f, 0.f, 1);
    jet_add(0.f, -288.f, -120.f, 0.f, -1.f, 0.2f, 0);
    jet_add(140.f, 140.f, -150.f, 0.f, 0.f, 1.f, 1);
    jet_add(-288.f, 252.f, 0.f, -1.f, 0.f, 0.f, 0);
    jet_add(252.f, -288.f, -40.f, 0.f, -1.f, 0.f, 0);
    if (num_jets > count)
        num_jets = count;
}

// A lost soul's fire (client/doom3.c LOST SOULS' FIRE at the d3_soul_fire_*
// defaults): soul `i` flies a circle at SOUL_SPEED units a second, its jet out
// of the back of its skull
static float soul_speed = 250.f;
static void soul_at(int i, float t, jet_t *j)
{
    const float radius = 120.f + 45.f * (float)(i % 4);
    const float turn = (i & 1 ? -1.f : 1.f) * soul_speed / radius;
    const float a = turn * t + 2.39996f * (float)i;
    vec3 pos, fwd, up;
    vset(pos, radius * cosf(a), radius * sinf(a), -90.f + 30.f * (float)(i % 5) + 20.f * sinf(0.7f * t + (float)i));
    vset(fwd, -sinf(a) * (turn < 0.f ? -1.f : 1.f), cosf(a) * (turn < 0.f ? -1.f : 1.f), 0.f);
    memset(j, 0, sizeof(*j));
    vset(j->axis[0], -fwd[0], -fwd[1], -fwd[2]);
    vma(pos, 6.f, j->axis[0], j->origin);
    make_normals(j->axis[0], j->axis[1], up);
    vcross(j->axis[0], j->axis[1], j->axis[2]);
    j->half[0] = 17.4f;
    j->half[1] = 2.175f;
    j->half[2] = 5.8f;
    j->speed = 60.f;
    j->luid = 0x80 + (uint32_t)i;
    j->soul = 1;
}

// flow.c flow_jet_spheres, roaring, at the pt_flow_d3_jet_* defaults
static void jet_spheres(const jet_t *e, float age, float step_time)
{
    const float cell = CELL_D3_JET;
    const int tongues = 6;
    const float length = fmaxf(e->half[0], 1.f);
    const float hold = length * 0.6f;
    const int layer = e->soul ? L_D3_SOUL : L_D3_FIRE;
    // pt_flow_d3_soul_flame, _temperature, _rise; d3_soul_fire_amount
    const float lumps = 1.f, couple = 20.f, flame = e->soul ? 1.f : 0.6f, slow = 0.5f, sway = 0.8f;
    const float rise = e->soul ? 57.f : 0.f, much = e->soul ? 0.85f : 1.f;
    const float heat_rate = 0.75f / fmaxf(step_time, 1e-3f);
    const float t = age * 7.f;
    const uint32_t jet_seed = wind_hash(e->luid * 2654435761u ^ 0x5d37f1e5u);
    const float surge = 1.f + 0.4f * (2.f * steam_noise(jet_seed, 0.45f * t) - 1.f);
    const float temperature = (e->soul ? 1.19f : 1.5f) * much;
    const float fuel = 0.5f * much * surge;
    const float speed = e->speed * 2.5f * surge;

    // the root
    {
        const float r = fmaxf(e->half[1], cell);
        vec3 centre;
        vma(e->origin, 0.5f * r, e->axis[0], centre);
        NvFlowGridEmitterSphereParams *sp = sphere((0x5D39ull << 48) | ((uint64_t)e->luid << 5), layer, centre, r);
        if (!sp)
            return;
        sp->velocity.x = e->axis[0][0] * speed;
        sp->velocity.y = e->axis[0][1] * speed;
        sp->velocity.z = e->axis[0][2] * speed + rise;
        sp->divergence = 0.f;
        sp->temperature = temperature;
        sp->fuel = fuel;
        sp->burn = 0.f;
        sp->smoke = 0.f;
        sp->coupleRateVelocity = couple;
        sp->coupleRateDivergence = 0.f;
        sp->coupleRateTemperature = heat_rate;
        sp->coupleRateFuel = couple;
        sp->coupleRateBurn = 0.f;
        sp->coupleRateSmoke = 0.f;
    }

    for (int i = 0; i < tongues; i++) {
        const uint32_t seed = wind_hash(jet_seed + (uint32_t)i * 0x632be5abu);
        const float n_along = 2.f * steam_noise(seed, t) - 1.f;
        const float n_side = 2.f * steam_noise(seed ^ 0xa3b1c5u, 0.8f * t + 0.71f) - 1.f;
        const float n_up = 2.f * steam_noise(seed ^ 0x7f4a7cu, 0.8f * t + 0.13f) - 1.f;
        const float n_size = 2.f * steam_noise(seed ^ 0x51ed27u, 1.3f * t + 0.37f) - 1.f;

        const float f = fminf(fmaxf(((float)i + 0.5f + 0.4f * lumps * n_along) / (float)tongues, 0.f), 1.f);
        const float along = hold * f;
        const float width = e->half[1] + (e->half[2] - e->half[1]) * (along / length);
        const float r = fmaxf(width * fmaxf(1.f + 0.35f * lumps * n_size, 0.3f), cell);
        const float off = sway * width * f;
        vec3 centre, velocity;
        vma(e->origin, along, e->axis[0], centre);
        vma(centre, off * n_side, e->axis[1], centre);
        vma(centre, off * n_up, e->axis[2], centre);
        vset(velocity, 0.f, 0.f, 0.f);
        vma(velocity, speed * (1.f - slow * f), e->axis[0], velocity);
        vma(velocity, 0.4f * sway * speed * f * n_side, e->axis[1], velocity);
        vma(velocity, 0.4f * sway * speed * f * n_up, e->axis[2], velocity);
        velocity[2] += rise;

        NvFlowGridEmitterSphereParams *sp = sphere((0x5D38ull << 48) | ((uint64_t)e->luid << 5) | (uint64_t)(2 * i), layer, centre, r);
        if (!sp)
            return;
        sp->velocity.x = velocity[0];
        sp->velocity.y = velocity[1];
        sp->velocity.z = velocity[2];
        sp->divergence = 0.f;
        sp->temperature = temperature;
        sp->fuel = fuel;
        sp->burn = 0.f;
        sp->smoke = 0.f;
        sp->coupleRateVelocity = couple;
        sp->coupleRateDivergence = 0.f;
        sp->coupleRateTemperature = 0.f;
        sp->coupleRateFuel = couple;
        sp->coupleRateBurn = 0.f;
        sp->coupleRateSmoke = 0.f;

        // the flame, in the ball's middle
        const NvFlowGridEmitterSphereParams tongue = *sp;
        NvFlowGridEmitterSphereParams *hot = sphere(tongue.luid | 1ull, layer, centre, fmaxf(r * flame, 0.5f * cell));
        if (!hot)
            return;
        const float hot_radius = hot->radius;
        *hot = tongue;
        hot->luid = tongue.luid | 1ull;
        hot->radius = hot_radius;
        hot->allocationScale = 0.f;
        hot->coupleRateTemperature = heat_rate;
        hot->coupleRateFuel = 0.f;
    }
}

// ---------------------------------------------------------------- layers

static NvFlowGridSimulateLayerParams sim[LAYERS];
static NvFlowGridSimulateLayerParams *sim_ptrs[LAYERS];

static float cell_size(int l)
{
    if (is_d3 && (l == L_D3_FIRE || l == L_D3_SOUL))
        return CELL_D3_JET;
    return l == L_RAIL ? CELL_RAIL : l == L_RAIL_FAR ? CELL_RAIL_FAR : IS_HEATBEAM(l) ? CELL_HEATBEAM : CELL_FIRE;
}

// flow.c flow_layer_simulate, for the layers this bench uses
static void layer_simulate(int l, int every_frame, float rail_age, const char *variant)
{
    NvFlowGridSimulateLayerParams *s = &sim[l];
    *s = NvFlowGridSimulateLayerParams_default;
    s->luid = 1 + l;
    s->layer = l;
    s->densityCellSize = cell_size(l);
    if (every_frame) {
        s->enableVariableTimeStep = NV_FLOW_TRUE;
        s->maxStepsPerSimulate = 1;
    }
    else {
        s->enableVariableTimeStep = NV_FLOW_FALSE;
        s->stepsPerSecond = 60.f;
        s->maxStepsPerSimulate = 1;
    }
    s->vorticity.forceScale = 0.6f;
    s->physicsCollisionEnabled = NV_FLOW_FALSE;
    NvFlowAdvectionCombustionParams *a = &s->advection;
    if (is_d3 && (l == L_D3_FIRE || l == L_D3_SOUL)) {
        // flow_layer_simulate, a fire jet's flame, at the pt_flow_d3_jet_* defaults
        a->buoyancyPerTemp = 2.f;
        a->coolingRate = 2.8f;
        a->smokePerBurn = 1.5f;
        a->divergencePerBurn = 0.25f;
        a->smoke.damping = jet_smoke_damping;
        a->smoke.fade = jet_smoke_fade;
        a->fuel.fade = 0.25f;
        s->vorticity.forceScale = 3.5f;
        s->summaryAllocate.smokeThreshold = jet_smoke_min;
        s->summaryAllocate.speedThresholdMinSmoke = s->summaryAllocate.smokeThreshold;
    }
    else if (l == L_FIRE || l == L_FIRE_TRAIL) {
        a->buoyancyPerTemp = 2.f;
        a->coolingRate = 1.3f;
        a->smokePerBurn = 3.f;
        a->smoke.damping = 0.5f;
        a->smoke.fade = l == L_FIRE_TRAIL ? 1.25f : 0.65f;
        a->fuel.fade = 0.25f;
        if (strchr(variant, 'k'))
            s->summaryAllocate.speedThresholdMinSmoke = s->summaryAllocate.smokeThreshold;
    }
    else if (IS_RAIL(l)) {
        a->buoyancyPerTemp = 0.5f;
        a->coolingRate = 2.5f;
        a->smoke.damping = 0.8f;
        s->vorticity.forceScale = 2.f;
        a->velocity.damping = 0.5f;
        s->summaryAllocate.speedThresholdMinSmoke = s->summaryAllocate.smokeThreshold;
        // flow_rail_fade: drained to nothing over the last 0.4 s of 1.4
        a->smoke.fade = rail_age < 1.f ? 0.4f : 2.5f;
        a->temperature.fade = rail_age < 1.f ? 0.f : 2.5f;
        if (strchr(variant, 'r'))
            s->summaryAllocate.enableNeighborAllocation = NV_FLOW_FALSE;
    }
    else if (IS_HEATBEAM(l)) {
        a->ignitionTemp = 1e6f;
        a->burnPerTemp = 0.f;
        a->buoyancyPerTemp = 1.f;
        a->coolingRate = 4.f;
        a->smoke.fade = 0.5f;
        s->vorticity.forceScale = 2.f;
        a->velocity.damping = 0.5f;
        s->summaryAllocate.speedThresholdMinSmoke = s->summaryAllocate.smokeThreshold;
        a->temperature.damping = 1.f;   // no trails
        a->fuel.damping = 1.f;
        a->smoke.damping = 1.f;
        if (strchr(variant, 'a'))
            s->summaryAllocate.enabled = NV_FLOW_FALSE;
        if (strchr(variant, 'n'))
            s->summaryAllocate.enableNeighborAllocation = NV_FLOW_FALSE;
        if (strchr(variant, 'c')) {
            s->forceDisableCoreSimulation = NV_FLOW_TRUE;
            a->forceFadeEnabled = NV_FLOW_TRUE;
        }
        if (strchr(variant, 'p')) {
            s->pressure.enabled = NV_FLOW_FALSE;
            s->vorticity.enabled = NV_FLOW_FALSE;
        }
    }
    // LEAN_YZ, LEAN_X: the margin in the summary's cells (two of the density's); 0 = half the block
    if (strchr(variant, 'l') && s->summaryAllocate.enableNeighborAllocation) {
        const char *yz = getenv("LEAN_YZ"), *x = getenv("LEAN_X");
        s->summaryAllocate.enableNeighborAllocation = 2u | ((yz ? (unsigned)atoi(yz) : 0u) << 8) | ((x ? (unsigned)atoi(x) : 0u) << 16);
    }
}

// ---------------------------------------------------------------- gas dump

typedef struct {
    int32_t layer, x, y, z;
    float v[4];
} cell_t;

static int cell_cmp(const void *pa, const void *pb)
{
    const cell_t *a = pa, *b = pb;
    if (a->layer != b->layer) return a->layer < b->layer ? -1 : 1;
    if (a->z != b->z) return a->z < b->z ? -1 : 1;
    if (a->y != b->y) return a->y < b->y ? -1 : 1;
    if (a->x != b->x) return a->x < b->x ? -1 : 1;
    return 0;
}

static void *read_back(ID3D12CommandQueue *queue, ID3D12Resource *res, D3D12_RESOURCE_STATES state, int is_texture,
                       D3D12_PLACED_SUBRESOURCE_FOOTPRINT *fp_out, ID3D12Resource **rb_out)
{
    D3D12_RESOURCE_DESC rdesc;
    ID3D12Resource_GetDesc(res, &rdesc);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = { 0 };
    UINT rows; UINT64 row_size, total;
    if (is_texture)
        ID3D12Device_GetCopyableFootprints(dev, &rdesc, 0, 1, 0, &fp, &rows, &row_size, &total);
    else
        total = rdesc.Width;

    D3D12_HEAP_PROPERTIES hp = { D3D12_HEAP_TYPE_READBACK };
    D3D12_RESOURCE_DESC bd = { 0 };
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
    bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource *rb = NULL;
    ID3D12Device_CreateCommittedResource(dev, &hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                                         NULL, &IID_ID3D12Resource, (void **)&rb);
    ID3D12CommandAllocator *ca = NULL;
    ID3D12GraphicsCommandList *cl = NULL;
    ID3D12Device_CreateCommandAllocator(dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &IID_ID3D12CommandAllocator, (void **)&ca);
    ID3D12Device_CreateCommandList(dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, ca, NULL, &IID_ID3D12GraphicsCommandList, (void **)&cl);
    D3D12_RESOURCE_BARRIER b = { D3D12_RESOURCE_BARRIER_TYPE_TRANSITION };
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = state;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    if (state != D3D12_RESOURCE_STATE_COMMON || is_texture)
        ID3D12GraphicsCommandList_ResourceBarrier(cl, 1, &b);
    if (is_texture) {
        D3D12_TEXTURE_COPY_LOCATION src = { res, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
        src.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION dst = { rb, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
        dst.PlacedFootprint = fp;
        ID3D12GraphicsCommandList_CopyTextureRegion(cl, &dst, 0, 0, 0, &src, NULL);
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        b.Transition.StateAfter = state;
        ID3D12GraphicsCommandList_ResourceBarrier(cl, 1, &b);
    }
    else {
        // buffers in COMMON decay/promote implicitly
        ID3D12GraphicsCommandList_CopyBufferRegion(cl, rb, 0, res, 0, total);
    }
    ID3D12GraphicsCommandList_Close(cl);
    ID3D12CommandQueue_ExecuteCommandLists(queue, 1, (ID3D12CommandList **)&cl);
    ID3D12Fence *fence = NULL;
    ID3D12Device_CreateFence(dev, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&fence);
    ID3D12CommandQueue_Signal(queue, fence, 1);
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    ID3D12Fence_SetEventOnCompletion(fence, 1, ev);
    WaitForSingleObject(ev, INFINITE);
    CloseHandle(ev);
    ID3D12Fence_Release(fence);
    ID3D12GraphicsCommandList_Release(cl);
    ID3D12CommandAllocator_Release(ca);
    void *p = NULL;
    D3D12_RANGE range = { 0, (SIZE_T)total };
    ID3D12Resource_Map(rb, 0, &range, &p);
    if (fp_out)
        *fp_out = fp;
    *rb_out = rb;
    return p;
}

// ---------------------------------------------------------------- gas at the grid's edge

// Gas in the last cells of a block, at a face with no block beyond: what the
// advection carries across that face is lost. Flow drops a block whose most
// smoke is under 0.02 (smokeThreshold) and all in it, so that much is nothing
// to see; more than that at such a face is gas the grid is too small for.
typedef struct { int32_t x, y, z, w; } loc_t;

static int loc_cmp(const void *a, const void *b)
{
    return memcmp(a, b, sizeof(loc_t));
}

// ...and what the blocks hold (the same readback): how many by the most smoke
// anywhere in them, and of each lot how many glow (heat over 0.3 somewhere,
// well under where the fire's colour map starts). A block under the layer's
// smokeThreshold is one Flow keeps only as a neighbour, or for its emitter.
#define SMOKE_BINS 7
static const float smoke_bin[SMOKE_BINS] = { 0.02f, 0.05f, 0.1f, 0.2f, 0.5f, 1.f, 1e9f };
static struct {
    int checks;
    uint64_t open_faces, cells, over[LAYERS], hot[LAYERS];
    float max_smoke[LAYERS], max_temp[LAYERS];
    uint64_t blocks[LAYERS][SMOKE_BINS], glowing[LAYERS][SMOKE_BINS];
} edge;

static void edge_check(const uint8_t *texels, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT *fp, const uint32_t *words,
                       const NvFlowSparseLevelParams *level)
{
    const int dim[3] = { 1 << level->blockDimBits.x, 1 << level->blockDimBits.y, 1 << level->blockDimBits.z };
    const NvFlowUint n = level->numLocations;
    loc_t *sorted = malloc(sizeof(loc_t) * n);
    memcpy(sorted, words + level->locationOffset, sizeof(loc_t) * n);
    qsort(sorted, n, sizeof(loc_t), loc_cmp);
    edge.checks++;
    for (NvFlowUint i = 0; i < n; i++) {
        loc_t loc;
        memcpy(&loc, words + level->locationOffset + 4 * i, sizeof(loc));
        const int layer = loc.w & 0x00FFFFFF;
        if (layer < 0 || layer >= LAYERS)
            continue;
        const uint32_t alloc = words[level->allocationOffset + i];
        const int a[3] = { (int)(alloc & 0x3FF) * (dim[0] + 2) + 1, (int)((alloc >> 10) & 0x3FF) * (dim[1] + 2) + 1,
                           (int)((alloc >> 20) & 0x3FF) * (dim[2] + 2) + 1 };
        {
            float most_smoke = 0.f, most_temp = 0.f;
            for (int z = 0; z < dim[2]; z++)
                for (int y = 0; y < dim[1]; y++) {
                    const uint16_t *row = (const uint16_t *)(texels + fp->Offset +
                        ((uint64_t)(a[2] + z) * fp->Footprint.Height + (a[1] + y)) * fp->Footprint.RowPitch) + a[0] * 4;
                    for (int x = 0; x < dim[0]; x++) {
                        most_temp = fmaxf(most_temp, half_to_float(row[x * 4]));
                        most_smoke = fmaxf(most_smoke, half_to_float(row[x * 4 + 3]));
                    }
                }
            int bin = 0;
            while (bin < SMOKE_BINS - 1 && most_smoke > smoke_bin[bin])
                bin++;
            edge.blocks[layer][bin]++;
            if (most_temp > 0.3f)
                edge.glowing[layer][bin]++;
        }
        for (int axis = 0; axis < 3; axis++)
            for (int side = 0; side < 2; side++) {
                loc_t nb = loc;
                (&nb.x)[axis] += side ? 1 : -1;
                if (bsearch(&nb, sorted, n, sizeof(loc_t), loc_cmp))
                    continue;
                edge.open_faces++;
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                int c[3];
                c[axis] = side ? dim[axis] - 1 : 0;
                for (c[v] = 0; c[v] < dim[v]; c[v]++)
                    for (c[u] = 0; c[u] < dim[u]; c[u]++) {
                        const uint16_t *row = (const uint16_t *)(texels + fp->Offset +
                            ((uint64_t)(a[2] + c[2]) * fp->Footprint.Height + (a[1] + c[1])) * fp->Footprint.RowPitch);
                        const uint16_t *px = row + (a[0] + c[0]) * 4;
                        const float temp = half_to_float(px[0]), smoke = half_to_float(px[3]);
                        edge.cells++;
                        if (smoke > (is_d3 && (layer == L_D3_FIRE || layer == L_D3_SOUL) ? jet_smoke_min : 0.02f))
                            edge.over[layer]++;
                        if (temp > 0.05f)
                            edge.hot[layer]++;
                        if (smoke > edge.max_smoke[layer])
                            edge.max_smoke[layer] = smoke;
                        if (temp > edge.max_temp[layer])
                            edge.max_temp[layer] = temp;
                    }
            }
    }
    free(sorted);
}

static int compare(const char *pa, const char *pb)
{
    FILE *fa = fopen(pa, "rb"), *fb = fopen(pb, "rb");
    if (!fa || !fb) {
        printf("cannot open %s\n", !fa ? pa : pb);
        return 2;
    }
    uint64_t na = 0, nb = 0;
    fread(&na, 8, 1, fa);
    fread(&nb, 8, 1, fb);
    cell_t *a = malloc(sizeof(cell_t) * (na + 1)), *b = malloc(sizeof(cell_t) * (nb + 1));
    fread(a, sizeof(cell_t), na, fa);
    fread(b, sizeof(cell_t), nb, fb);
    fclose(fa); fclose(fb);

    uint64_t i = 0, j = 0, only_a = 0, only_b = 0, both = 0, differ = 0, any = 0, digit = 0;
    double max_diff = 0.0, sum_a[LAYERS][4] = { 0 }, sum_b[LAYERS][4] = { 0 };
    float only_peak = 0.f;
    while (i < na || j < nb) {
        const int c = i == na ? 1 : j == nb ? -1 : cell_cmp(&a[i], &b[j]);
        if (c < 0) {
            only_a++;
            for (int k = 0; k < 4; k++) only_peak = fmaxf(only_peak, fabsf(a[i].v[k]));
            if (a[i].layer >= 0 && a[i].layer < LAYERS) for (int k = 0; k < 4; k++) sum_a[a[i].layer][k] += a[i].v[k];
            i++;
        }
        else if (c > 0) {
            only_b++;
            for (int k = 0; k < 4; k++) only_peak = fmaxf(only_peak, fabsf(b[j].v[k]));
            if (b[j].layer >= 0 && b[j].layer < LAYERS) for (int k = 0; k < 4; k++) sum_b[b[j].layer][k] += b[j].v[k];
            j++;
        }
        else {
            both++;
            double d = 0.0;
            // a cell that differs at all, and one that differs by no more than a 16-bit
            // float's last digit or two (one part in 1024 at most; 3 allowed here)
            int same = 1, last_digit = 1;
            for (int k = 0; k < 4; k++) {
                const double va = a[i].v[k], vb = b[j].v[k];
                if (va != vb) {
                    same = 0;
                    if (fabs(va - vb) > 3.0 / 1024.0 * fmax(fabs(va), fabs(vb)) + 1e-7)
                        last_digit = 0;
                }
            }
            if (!same) {
                any++;
                if (last_digit)
                    digit++;
            }
            for (int k = 0; k < 4; k++) {
                d = fmax(d, fabs((double)a[i].v[k] - b[j].v[k]));
                if (a[i].layer >= 0 && a[i].layer < LAYERS) {
                    sum_a[a[i].layer][k] += a[i].v[k];
                    sum_b[b[j].layer][k] += b[j].v[k];
                }
            }
            if (d > 1e-3)
                differ++;
            max_diff = fmax(max_diff, d);
            i++; j++;
        }
    }
    printf("cells with gas: %llu vs %llu; in both %llu (%llu differ by > 1e-3, largest difference %.5f); "
           "only in one: %llu + %llu (largest value %.5f)\n",
           (unsigned long long)na, (unsigned long long)nb, (unsigned long long)both, (unsigned long long)differ, max_diff,
           (unsigned long long)only_a, (unsigned long long)only_b, only_peak);
    printf("  cells in both that differ at all: %llu; of those, by a 16-bit float's last digit or so: %llu\n",
           (unsigned long long)any, (unsigned long long)digit);
    for (int l = 0; l < LAYERS; l++) {
        if (sum_a[l][0] == 0 && sum_a[l][1] == 0 && sum_a[l][3] == 0 && sum_b[l][0] == 0 && sum_b[l][1] == 0 && sum_b[l][3] == 0)
            continue;
        printf("  layer %d sums: temperature %.2f / %.2f, fuel %.2f / %.2f, smoke %.2f / %.2f\n", l,
               sum_a[l][0], sum_b[l][0], sum_a[l][1], sum_b[l][1], sum_a[l][3], sum_b[l][3]);
    }
    return 0;
}

// ---------------------------------------------------------------- main

int main(int argc, char **argv)
{
    if (argc > 3 && !strcmp(argv[1], "--compare"))
        return compare(argv[2], argv[3]);

    const char *root = argc > 1 ? argv[1] : "C:/Q2RTX/";
    const char *scenario = argc > 2 ? argv[2] : "beam";
    const char *variant = argc > 3 ? argv[3] : "";
    const char *dump = argc > 4 ? argv[4] : NULL;
    if (!strcmp(variant, "-"))
        variant = "";
    const int is_beam = !strncmp(scenario, "beam", 4);
    const int with_fire = !strcmp(scenario, "beamfire");
    const int is_rail = !strcmp(scenario, "rail");
    const int is_fight = !strcmp(scenario, "fight");
    const int is_jets = !strcmp(scenario, "jets");
    const int is_room = is_fight || is_jets;    // in the fight's room: its walls, its frame rates
    if (!is_beam && !is_rail && !is_room) {
        printf("scenario: beam, beamfire, rail, fight or jets\n");
        return 2;
    }
    is_d3 = is_jets;
    const char *env;
    const float fight_interval = (env = getenv("FIGHT_INTERVAL")) != NULL ? (float)atof(env) : 0.35f;
    const float fight_fps = (env = getenv("FIGHT_FPS")) != NULL ? (float)atof(env) : 60.f;
    const float fight_seconds = (env = getenv("FIGHT_SECONDS")) != NULL ? (float)atof(env) : 8.f;
    const char *dll_dir = (env = getenv("FLOW_DLL_DIR")) != NULL ? env : root;
    const int fight_rail = is_fight && (env = getenv("FIGHT_RAIL")) != NULL && atoi(env);
    const int fight_rail_collide = (env = getenv("FIGHT_RAIL_COLLIDE")) != NULL && atoi(env);
    fight_alloc_margin = (env = getenv("LEAN_ALLOC")) != NULL ? (float)atof(env) : 0.f;
    const int fight_check = (env = getenv("FIGHT_CHECK")) != NULL ? atoi(env) : 0;   // any scenario
    const int sphere_batch = (env = getenv("SPHERE_BATCH")) == NULL || atoi(env);   // any scenario
    if ((env = getenv("FIGHT_PARTS")) != NULL)
        fight_parts = atoi(env);
    const int jet_count = (env = getenv("JETS")) != NULL ? atoi(env) : 4;
    const int jet_shadow = (env = getenv("JET_SHADOW")) == NULL || atoi(env);
    if ((env = getenv("JET_SMOKE_MIN")) != NULL)
        jet_smoke_min = (float)atof(env);
    if ((env = getenv("JET_SMOKE_FADE")) != NULL)
        jet_smoke_fade = (float)atof(env);
    if ((env = getenv("JET_SMOKE_DAMPING")) != NULL)
        jet_smoke_damping = (float)atof(env);
    if ((env = getenv("SOULS")) != NULL)
        num_souls = atoi(env) < 0 ? 0 : atoi(env) > MAX_SOULS ? MAX_SOULS : atoi(env);
    if ((env = getenv("SOUL_SPEED")) != NULL)
        soul_speed = (float)atof(env);
    char path[MAX_PATH];

    HMODULE d3d12 = LoadLibraryExA("d3d12.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE dxgi = LoadLibraryExA("dxgi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    PFN_D3D12_GET_INTERFACE getif = (PFN_D3D12_GET_INTERFACE)(void *)GetProcAddress(d3d12, "D3D12GetInterface");
    HRESULT (WINAPI *mkdxgi)(UINT, REFIID, void **) = (void *)GetProcAddress(dxgi, "CreateDXGIFactory2");
    ID3D12SDKConfiguration1 *cfg = NULL;
    getif(&CLSID_D3D12SDKConfiguration, &IID_ID3D12SDKConfiguration1, (void **)&cfg);
    ID3D12DeviceFactory *f = NULL;
    snprintf(path, sizeof(path), "%sD3D12\\", root);
    if (FAILED(ID3D12SDKConfiguration1_CreateDeviceFactory(cfg, D3D12_SDK_VERSION, path, &IID_ID3D12DeviceFactory, (void **)&f))) {
        printf("no Agility runtime at %s\n", path);
        return 1;
    }
    IDXGIFactory6 *xf = NULL; mkdxgi(0, &IID_IDXGIFactory6, (void **)&xf);
    IDXGIAdapter4 *ad = NULL;
    // BENCH_WARP=1: Microsoft's software device, to tell a driver's doing from the shader's
    if (getenv("BENCH_WARP") && atoi(getenv("BENCH_WARP")))
        IDXGIFactory6_EnumWarpAdapter(xf, &IID_IDXGIAdapter4, (void **)&ad);
    else
        IDXGIFactory6_EnumAdapterByGpuPreference(xf, 0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, &IID_IDXGIAdapter4, (void **)&ad);
    if (ad && getenv("BENCH_WARP")) {
        DXGI_ADAPTER_DESC1 add; IDXGIAdapter4_GetDesc1(ad, &add);
        printf("adapter: %ls\n", add.Description);
    }
    if (FAILED(ID3D12DeviceFactory_CreateDevice(f, (IUnknown *)ad, D3D_FEATURE_LEVEL_12_0, &IID_ID3D12Device, (void **)&dev))) {
        printf("CreateDevice failed\n");
        return 1;
    }
    ID3D12InfoQueue1 *iq = NULL;
    if (SUCCEEDED(ID3D12Device_QueryInterface(dev, &IID_ID3D12InfoQueue1, (void **)&iq))) {
        DWORD cookie; ID3D12InfoQueue1_RegisterMessageCallback(iq, msg, D3D12_MESSAGE_CALLBACK_FLAG_NONE, NULL, &cookie);
    }
    D3D12_COMMAND_QUEUE_DESC qd = { D3D12_COMMAND_LIST_TYPE_DIRECT };
    ID3D12CommandQueue *queue = NULL;
    ID3D12Device_CreateCommandQueue(dev, &qd, &IID_ID3D12CommandQueue, (void **)&queue);
    ID3D12Device_SetStablePowerState(dev, FALSE);

    snprintf(path, sizeof(path), "%snvflow.dll", dll_dir);
    HMODULE lib = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    snprintf(path, sizeof(path), "%snvflowext.dll", dll_dir);
    HMODULE ext = lib ? LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH) : NULL;
    if (!lib || !ext) {
        printf("could not load %s (error %lu)\n", path, GetLastError());
        return 1;
    }
    PFN_NvFlowGetOpList get_op_list = (PFN_NvFlowGetOpList)get(lib, "NvFlowGetOpList");
    PFN_NvFlowGetExtOpList get_ext_op_list = (PFN_NvFlowGetExtOpList)get(ext, "NvFlowGetExtOpList");
    PFN_NvFlowGetGridInterface get_grid = (PFN_NvFlowGetGridInterface)get(ext, "NvFlowGetGridInterface");
    PFN_NvFlowGetGridParamsInterface get_params = (PFN_NvFlowGetGridParamsInterface)get(ext, "NvFlowGetGridParamsInterface");
    PFN_NvFlowGetDeviceInterface get_device = (PFN_NvFlowGetDeviceInterface)get(ext, "NvFlowGetDeviceInterface");
    PFN_NvFlowD3D12ExternalCreateDeviceManager create_manager =
        (PFN_NvFlowD3D12ExternalCreateDeviceManager)get(ext, "NvFlowD3D12ExternalCreateDeviceManager");
    PFN_NvFlowD3D12ExternalCreateDevice create_device = (PFN_NvFlowD3D12ExternalCreateDevice)get(ext, "NvFlowD3D12ExternalCreateDevice");
    PFN_NvFlowD3D12ExternalGetTexture get_texture = (PFN_NvFlowD3D12ExternalGetTexture)get(ext, "NvFlowD3D12ExternalGetTexture");
    PFN_NvFlowD3D12ExternalGetBuffer get_buffer = (PFN_NvFlowD3D12ExternalGetBuffer)get(ext, "NvFlowD3D12ExternalGetBuffer");
    if (!get_op_list || !get_ext_op_list || !get_grid || !get_params || !get_device ||
        !create_manager || !create_device || !get_texture || !get_buffer)
        return 1;

    NvFlowOpList *op_list = get_op_list();
    NvFlowExtOpList *ext_op_list = get_ext_op_list();
    NvFlowGridInterface *gi = get_grid();
    NvFlowGridParamsInterface *pi = get_params();
    NvFlowDeviceInterface *di = get_device(eNvFlowContextApi_d3d12);
    NvFlowD3D12ExternalDesc desc = { dev, queue, flow_log };
    NvFlowDeviceManager *manager = create_manager(&desc);
    NvFlowDevice *device = manager ? create_device(manager, &desc) : NULL;
    if (!device) {
        printf("NvFlowD3D12ExternalCreateDevice failed\n");
        return 1;
    }
    NvFlowDeviceQueue *dq = di->getDeviceQueue(device);
    NvFlowContextInterface *ci = di->getContextInterface(dq);
    NvFlowContext *ctx = di->getContext(dq);

    NvFlowGridDesc grid_desc = NvFlowGridDesc_default;
    grid_desc.maxLocations = POOL;
    grid_desc.maxLocationsIsosurface = 16;
    NvFlowGrid *grid = gi->createGrid(ci, ctx, op_list, ext_op_list, &grid_desc);
    NvFlowGridParamsNamed *named = pi->createGridParamsNamed("d3d12_flow_bench");
    NvFlowGridParams *params = named ? pi->mapGridParamsNamed(named) : NULL;
    if (!grid || !params) {
        printf("createGrid failed\n");
        return 1;
    }
    di->enableProfiler(ctx, NULL, report);

    for (int l = 0; l < LAYERS; l++)
        sim_ptrs[l] = &sim[l];

    // Beam: Matt firing at ~90 fps (one Flow step a frame, flow_every_frame)
    // at a wall 900 units off, for 3 s; rail: a shot every 1.5 s, three of
    // them, at 90 fps with Flow's 60 Hz stepper.
    const float dt = is_room ? 1.f / fight_fps : 1.f / 90.f;
    const int frames = is_room ? (int)(fight_seconds * fight_fps) : is_beam ? 270 : 405;
    // the jets' smoke takes some seconds to get as far as it goes
    const int warmup = is_jets ? (int)(fminf(4.f, 0.5f * fight_seconds) * fight_fps) : is_fight ? (int)(2.f * fight_fps) : is_beam ? 45 : 0;
    // a step a frame at 60 fps and under (flow_layer_simulate), Flow's 60 Hz stepper above
    const int fight_every = fight_fps <= 60.f;
    float step_error = 0.f, held_dt = 0.f, fight_next = 0.f;
    int held_frames = 0;
    uint64_t layer_sum[LAYERS] = { 0 };
    NvFlowUint layer_last[LAYERS] = { 0 };
    static NvFlowGridEmitterMeshParams mesh;
    NvFlowGridEmitterMeshParams *mesh_ptr = &mesh;
    static NvFlowGridOffscreenLayerParams off[LAYERS];
    static NvFlowGridOffscreenLayerParams *off_ptrs[LAYERS];
    static const float x_points[2] = { 0.f, 1.f };
    static const NvFlowFloat4 rgba_points[2] = { { 1.f, 1.f, 1.f, 1.f }, { 1.f, 1.f, 1.f, 1.f } };
    static const float color_scale_points[2] = { 1.f, 1.f };
    if (is_room)
        room_build();
    if (is_fight)
        printf("fight: %d collision triangles, a rocket every %.2f s, %.0f fps, %.0f s\n", room_tris, fight_interval, fight_fps, fight_seconds);
    if (is_jets) {
        jets_build(jet_count);
        printf("jets: %d fire jets, %d lost souls, %d collision triangles, %.0f fps, %.0f s\n", num_jets, num_souls, room_tris, fight_fps, fight_seconds);
    }
    vec3 beam_dir; vset(beam_dir, 1.f, 0.25f, -0.08f); vnorm(beam_dir);
    vec3 rail_dir; vset(rail_dir, 1.f, -0.2f, 0.05f); vnorm(rail_dir);
    vec3 fwd_right, fwd_up;
    make_normals(beam_dir, fwd_right, fwd_up);

    NvFlowTexture *density = NULL;
    NvFlowBuffer *table = NULL;
    NvFlowSparseLevelParams level = { 0 };
    uint64_t block_sum = 0, block_frames = 0;
    NvFlowUint max_blocks = 0;
    NvFlowUint64 version = 0;
    double sim_time = 0.0, cpu_sim = 0.0;
    LARGE_INTEGER qf, q0, q1;
    QueryPerformanceFrequency(&qf);

    for (int frame = 0; frame < frames; frame++) {
        const float t = frame * dt;
        num_boxes = num_spheres = 0;
        measuring = frame >= warmup;

        float rail_age = 0.f;
        if (is_beam) {
            // the view layer from the barrel mouth (cl_flow_heatbeam_muzzle
            // "14 -5.1 -7.8"), core from 16 units, rings from 80; the mirror
            // layer from the gun the body holds, all of it
            vec3 o7, o8, end;
            vma(view_origin, 14.f, beam_dir, o7);
            vma(o7, 5.1f, fwd_right, o7);
            vma(o7, -7.8f, fwd_up, o7);
            vma(view_origin, -1.f, beam_dir, o8);
            vma(o8, -20.f, fwd_up, o8);
            vma(view_origin, 900.f, beam_dir, end);
            heatbeam(L_HEATBEAM_VIEW, o7, end, 16.f, 80.f, t, dt);
            heatbeam(L_HEATBEAM_MIRROR, o8, end, 0.f, 0.f, t, dt);
            if (with_fire) {
                // the wall burning where it hits (flow_burn_spheres): puffs
                // of heat on the fire trail layer
                for (int p = 0; p < 3; p++) {
                    vec3 c;
                    vma(end, -8.f, beam_dir, c);
                    c[2] += 4.f * p;
                    NvFlowGridEmitterSphereParams *sp = sphere(0x900 + p, L_FIRE_TRAIL, c, 6.6f);
                    if (sp) {
                        sp->temperature = 1.5f;
                        sp->fuel = 0.f;
                        sp->smoke = 0.5f;
                        sp->coupleRateTemperature = sp->coupleRateSmoke = 5.f * COUPLE_RATE;
                        sp->coupleRateFuel = sp->coupleRateBurn = sp->coupleRateVelocity = sp->coupleRateDivergence = 0.f;
                    }
                }
            }
        }
        else if (is_rail || fight_rail) {
            rail_age = fmodf(t, 1.5f);
            if (rail_age < 0.05f) {
                vec3 o;
                vma(view_origin, 8.f, rail_dir, o);
                rail_piece(o, rail_dir, 0.f, 256.f, 1, L_RAIL, CELL_RAIL);
                rail_piece(o, rail_dir, 256.f, 1500.f, 2, L_RAIL_FAR, CELL_RAIL_FAR);
            }
        }
        int shadow_pass = 0, collide = 0, hold = 0;
        float frame_dt = dt;
        if (is_fight) {
            // flow.c flow_step_mirror
            int stepping = 1;
            float step_time = dt;
            if (!fight_every) {
                step_error += dt;
                const int steps = (int)floorf(step_error * 60.f) > 0 ? 1 : 0;
                step_error = fminf(step_error - steps / 60.f, 4.f / 60.f);
                stepping = steps;
                step_time = 1.f / 60.f;
            }
            if (t >= fight_next) {
                fight_spawn();
                fight_next += fight_interval;
            }
            fight_emit(dt, stepping, step_time);
            // variant h: a frame with no step is not given to Flow at all; its
            // time goes into the next frame's
            if (strchr(variant, 'h') && !stepping) {
                hold = 1;
                held_dt += dt;
                held_frames++;
            }
            else {
                frame_dt = dt + held_dt;
                held_dt = 0.f;
            }
        }
        if (is_jets) {
            // flow.c flow_step_mirror
            float step_time = dt;
            if (!fight_every)
                step_time = 1.f / 60.f;
            for (int j = 0; j < num_jets; j++)
                jet_spheres(&jets[j], t, step_time);
            for (int j = 0; j < num_souls; j++) {
                jet_t soul;
                soul_at(j, t, &soul);
                jet_spheres(&soul, t, step_time);
            }
            // flow_build_params THE BLOCKS NEXT TO THE GAS, an emitter's own
            if (fight_alloc_margin > 0.f)
                for (int i = 0; i < num_spheres; i++)
                    if (sphere_ptrs[i]->allocationScale > 0.f)
                        sphere_ptrs[i]->allocationScale *= 1.f + fight_alloc_margin / sphere_ptrs[i]->radius;
        }
        for (int l = 0; l < LAYERS; l++)
            layer_simulate(l, is_room ? fight_every : is_beam, rail_age, variant);

        if (is_room) {
            // flow_build_params COLLISION ONLY WHERE THERE IS GAS
            int active[LAYERS];
            for (int l = 0; l < LAYERS; l++)
                active[l] = layer_last[l] > 0;
            for (int i = 0; i < num_spheres; i++)
                active[sphere_ptrs[i]->layer] = 1;
            if (!strchr(variant, 'x'))
                for (int l = 0; l < LAYERS; l++)
                    if (active[l] && (!IS_HEATBEAM(l) || (is_d3 && l == L_D3_SOUL)) && (fight_rail_collide || !IS_RAIL(l) || is_d3)) {
                        sim[l].physicsCollisionEnabled = NV_FLOW_TRUE;
                        collide = 1;
                    }
            // flow_collision_update
            mesh = NvFlowEmitterMeshParams_default;
            mesh.luid = 0x300;
            mesh.minDistance = -12.f;
            mesh.maxDistance = 3.f;
            mesh.allocateMask = NV_FLOW_FALSE;
            mesh.velocityIsWorldSpace = NV_FLOW_TRUE;
            mesh.velocity.x = mesh.velocity.y = mesh.velocity.z = 0.f;
            mesh.divergence = 0.f;
            mesh.coupleRateVelocity = 1000.f;
            mesh.coupleRateDivergence = 1000.f;
            mesh.coupleRateTemperature = mesh.coupleRateFuel = mesh.coupleRateBurn = mesh.coupleRateSmoke = 0.f;
            mesh.meshPositions = room_positions;
            mesh.meshPositionCount = (NvFlowUint64)room_tris * 3;
            mesh.meshPositionVersion = 1;
            mesh.meshFaceVertexIndices = room_indices;
            mesh.meshFaceVertexIndexCount = (NvFlowUint64)room_tris * 3;
            mesh.meshFaceVertexIndexVersion = 1;
            mesh.meshFaceVertexCounts = room_counts;
            mesh.meshFaceVertexCountCount = (NvFlowUint64)room_tris;
            mesh.meshFaceVertexCountVersion = 1;
            mesh.applyPostPressure = NV_FLOW_TRUE;
            mesh.isPhysicsCollision = NV_FLOW_TRUE;
            // flow_build_offscreen: the fire's layers toward the newest blast, while it lights
            for (int l = 0; l < LAYERS; l++) {
                off[l] = NvFlowGridOffscreenLayerParams_default;
                off[l].luid = 0x200 + l;
                off[l].layer = l;
                off[l].level = 0;
                off[l].colormap.resolution = 2;
                off[l].colormap.xPoints = x_points;
                off[l].colormap.xPointCount = 2;
                off[l].colormap.rgbaPoints = rgba_points;
                off[l].colormap.rgbaPointCount = 2;
                off[l].colormap.colorScalePoints = color_scale_points;
                off[l].colormap.colorScalePointCount = 2;
                off[l].colormap.colorScale = 1.f;
                off[l].debugVolume.enabled = NV_FLOW_FALSE;
                off[l].shadow.enabled = NV_FLOW_FALSE;
                off_ptrs[l] = &off[l];
                // a jet keeps a light (flow_jet_light), so its layer has one every
                // frame (flow_lights_collect's layer_shadow): the first jet's, at its middle
                const int jet_lit = is_jets && jet_shadow && ((l == L_D3_FIRE && num_jets > 0) || (l == L_D3_SOUL && num_souls > 0));
                if (jet_lit && l == L_D3_FIRE)
                    vma(jets[0].origin, 0.5f * jets[0].half[0], jets[0].axis[0], fight_light);
                if (jet_lit && l == L_D3_SOUL) {
                    jet_t soul;
                    soul_at(0, t, &soul);
                    vma(soul.origin, 0.5f * soul.half[0], soul.axis[0], fight_light);
                }
                if ((((l == L_FIRE || l == L_FIRE_TRAIL) && fight_light_age < 1.2f && is_fight) || jet_lit) && !strchr(variant, 's')) {
                    off[l].shadow.enabled = NV_FLOW_TRUE;
                    off[l].shadow.isPointLight = NV_FLOW_TRUE;
                    off[l].shadow.lightPosition.x = fight_light[0];
                    off[l].shadow.lightPosition.y = fight_light[1];
                    off[l].shadow.lightPosition.z = fight_light[2];
                    off[l].shadow.attenuation = 0.01f / CELL_FIRE;
                    off[l].shadow.minIntensity = 0.15f;
                    shadow_pass = 1;
                }
            }
        }

        // FIGHT_PARTS: only some of a trail's three kinds of sphere, told apart by their luid
        if (is_fight && fight_parts != 7) {
            int kept = 0;
            for (int i = 0; i < num_spheres; i++) {
                const unsigned kind = (unsigned)((sphere_ptrs[i]->luid >> 48) & 3);   // 0 smoke, 2 heat, 1 quench
                const int bit = kind == 0 ? 1 : kind == 2 ? 2 : 4;
                if (sphere_ptrs[i]->layer != L_FIRE_TRAIL || (fight_parts & bit))
                    sphere_ptrs[kept++] = sphere_ptrs[i];
            }
            num_spheres = kept;
        }

        if (getenv("FIGHT_PRINT") && frame == 0)
            for (int i = 0; i < num_spheres; i++) {
                const NvFlowGridEmitterSphereParams *sp = sphere_ptrs[i];
                printf("SPHERE %d layer %d pos %.9g %.9g %.9g radius %.9g multisample %d target %.9g %.9g %.9g %.9g rate %.9g %.9g %.9g %.9g dt %.9g\n",
                       i, sp->layer, sp->position.x, sp->position.y, sp->position.z, sp->radius, (int)sp->multisample,
                       sp->temperature, sp->fuel, sp->burn, sp->smoke,
                       sp->coupleRateTemperature, sp->coupleRateFuel, sp->coupleRateBurn, sp->coupleRateSmoke, dt);
            }
        // flow_build_params THE SPHERE EMITTERS OF A STEP IN TWO PASSES
        if (!sphere_batch)
            for (int i = 0; i < num_spheres; i++)
                sphere_ptrs[i]->traceDeltaTime = -1.f;

        version++;
        NvFlowDatabaseTypeSnapshot types[5];
        types[0] = (NvFlowDatabaseTypeSnapshot) { version, &NvFlowGridSimulateLayerParams_NvFlowReflectDataType, (NvFlowUint8 **)sim_ptrs, LAYERS };
        types[1] = (NvFlowDatabaseTypeSnapshot) { version, &NvFlowGridEmitterSphereParams_NvFlowReflectDataType, (NvFlowUint8 **)sphere_ptrs, (NvFlowUint64)num_spheres };
        types[2] = (NvFlowDatabaseTypeSnapshot) { version, &NvFlowGridEmitterBoxParams_NvFlowReflectDataType, (NvFlowUint8 **)box_ptrs, (NvFlowUint64)num_boxes };
        types[3] = (NvFlowDatabaseTypeSnapshot) { version, &NvFlowGridEmitterMeshParams_NvFlowReflectDataType, (NvFlowUint8 **)&mesh_ptr, collide ? 1u : 0u };
        types[4] = (NvFlowDatabaseTypeSnapshot) { version, &NvFlowGridOffscreenLayerParams_NvFlowReflectDataType, (NvFlowUint8 **)off_ptrs, LAYERS };
        if (!hold)
            sim_time += frame_dt;
        NvFlowGridParamsDescSnapshot snap = { { version, types, is_room ? 5 : 3 }, sim_time, frame_dt, NV_FLOW_FALSE };

        QueryPerformanceCounter(&q0);
        if (!hold)
            pi->commitParams(params, &snap);
        NvFlowGridParamsSnapshot *snapshot = pi->getParamsSnapshot(params, sim_time, 0);
        NvFlowGridParamsDesc pd = { 0 };
        NvFlowTextureAcquire *density_acquire = NULL;
        NvFlowBufferAcquire *table_acquire = NULL;
        NvFlowUint num = 0;
        if (pi->mapParamsDesc(params, snapshot, &pd)) {
            NvFlowGridRenderData rd = { 0 };
            if (!hold) {
                gi->simulate(ctx, grid, &pd, NV_FLOW_FALSE);
                if (shadow_pass)
                    gi->offscreen(ctx, grid, &pd);
            }
            gi->getRenderData(ctx, grid, &rd);
            if (rd.densityTexture && rd.sparseBuffer && rd.sparseParams.levelCount > 0) {
                num = rd.sparseParams.levels[0].numLocations;
                memset(layer_last, 0, sizeof(layer_last));
                for (NvFlowUint i = 0; i < rd.sparseParams.layerCount; i++)
                    for (int l = 0; l < LAYERS; l++)
                        if (rd.sparseParams.layers[i].layerAndLevel == NvFlow_packLayerAndLevel(l, 0))
                            layer_last[l] = rd.sparseParams.layers[i].numLocations;
                if ((frame == frames - 1 || (fight_check && frame % fight_check == 0 && (!is_jets || measuring))) && num > 0) {
                    level = rd.sparseParams.levels[0];
                    density_acquire = ci->enqueueAcquireTexture(ctx, rd.densityTexture);
                    table_acquire = ci->enqueueAcquireBuffer(ctx, rd.sparseBuffer);
                }
            }
            pi->unmapParamsDesc(params, snapshot);
        }
        NvFlowUint64 flushed;
        if (di->flush(dq, &flushed, NULL, NULL)) {
            printf("frame %d: device removed\n", frame);
            return 1;
        }
        QueryPerformanceCounter(&q1);
        if (measuring) {
            cpu_sim += (double)(q1.QuadPart - q0.QuadPart) / qf.QuadPart;
            block_sum += num;
            block_frames++;
            for (int l = 0; l < LAYERS; l++)
                layer_sum[l] += layer_last[l];
        }
        if (num > max_blocks)
            max_blocks = num;
        // one frame in flight, so Flow's readbacks land the same frame every
        // run: allocation is the same from run to run
        di->waitIdle(dq);
        if (density_acquire) {
            ci->getAcquiredTexture(ctx, density_acquire, &density);
            ci->getAcquiredBuffer(ctx, table_acquire, &table);
            if (fight_check && density && table) {
                NvFlowD3D12ExternalTexture tex = { 0 };
                NvFlowD3D12ExternalBuffer buf = { 0 };
                get_texture(density, &tex);
                get_buffer(table, &buf);
                D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
                ID3D12Resource *rb_tex = NULL, *rb_buf = NULL;
                const uint8_t *texels = read_back(queue, (ID3D12Resource *)tex.resource, (D3D12_RESOURCE_STATES)tex.state, 1, &fp, &rb_tex);
                const uint32_t *words = read_back(queue, (ID3D12Resource *)buf.resource, (D3D12_RESOURCE_STATES)buf.state, 0, NULL, &rb_buf);
                edge_check(texels, &fp, words, &level);
                D3D12_RANGE none = { 0, 0 };
                ID3D12Resource_Unmap(rb_tex, 0, &none);
                ID3D12Resource_Unmap(rb_buf, 0, &none);
                ID3D12Resource_Release(rb_tex);
                ID3D12Resource_Release(rb_buf);
                if (frame != frames - 1) {
                    ci->destroyTexture(ctx, density);
                    ci->destroyBuffer(ctx, table);
                    density = NULL;
                    table = NULL;
                }
            }
        }
    }
    di->waitIdle(dq);
    NvFlowUint64 flushed;
    di->flush(dq, &flushed, NULL, NULL);   // the last captures
    di->waitIdle(dq);
    di->flush(dq, &flushed, NULL, NULL);
    di->waitIdle(dq);

    printf("%s, variant \"%s\": %d frames (%d measured), blocks %.0f a frame on average, at most %u\n",
           scenario, variant, frames, frames - warmup, block_frames ? (double)block_sum / block_frames : 0.0, max_blocks);
    double gpu_total = 0.0;
    double order[MAX_LABELS][2];
    for (int k = 0; k < num_labels; k++) {
        gpu_total += labels[k].gpu;
        order[k][0] = k;
        order[k][1] = labels[k].gpu;
    }
    qsort(order, num_labels, sizeof(order[0]), by_gpu);
    const double per = block_frames ? 1000.0 / block_frames : 0.0;
    printf("Flow GPU %.3f ms a frame, Flow CPU (commit + simulate + flush) %.3f ms a frame; %llu captures\n",
           gpu_total * per, cpu_sim * per, (unsigned long long)captures);
    {
        printf("blocks a frame by layer:");
        for (int l = 0; l < LAYERS; l++)
            if (layer_sum[l])
                printf(" %d: %.0f", l, (double)layer_sum[l] / block_frames);
        printf("; frames held back from Flow: %d\n", held_frames);
        if (edge.checks) {
            printf("gas at a face with no block beyond (%d checks, %llu such faces, %llu cells):\n", edge.checks,
                   (unsigned long long)edge.open_faces, (unsigned long long)edge.cells);
            for (int l = 0; l < LAYERS; l++)
                if (layer_sum[l])
                    printf("  layer %d: most smoke %.4f, cells over 0.02: %llu; most temperature %.4f, cells over 0.05: %llu\n", l,
                           edge.max_smoke[l], (unsigned long long)edge.over[l], edge.max_temp[l], (unsigned long long)edge.hot[l]);
            printf("blocks a check by the most smoke in them (of those, with heat over 0.3):\n");
            for (int l = 0; l < LAYERS; l++) {
                if (!layer_sum[l])
                    continue;
                printf("  layer %d:", l);
                for (int b = 0; b < SMOKE_BINS; b++) {
                    if (b < SMOKE_BINS - 1)
                        printf(" <=%.2g: %.0f (%.0f)", smoke_bin[b], (double)edge.blocks[l][b] / edge.checks, (double)edge.glowing[l][b] / edge.checks);
                    else
                        printf(" more: %.0f (%.0f)", (double)edge.blocks[l][b] / edge.checks, (double)edge.glowing[l][b] / edge.checks);
                }
                printf("\n");
            }
        }
    }
    for (int k = 0; k < num_labels && k < 24; k++) {
        const int i = (int)order[k][0];
        if (labels[i].gpu * per < 0.001)
            break;
        printf("  %-40s %7.3f ms  (%5.1f passes a frame)\n", labels[i].label, labels[i].gpu * per,
               (double)labels[i].count / (block_frames ? block_frames : 1));
    }

    // the gas, cell by cell
    if (dump && density && table && level.numLocations > 0) {
        NvFlowD3D12ExternalTexture tex = { 0 };
        NvFlowD3D12ExternalBuffer buf = { 0 };
        get_texture(density, &tex);
        get_buffer(table, &buf);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp;
        ID3D12Resource *rb_tex = NULL, *rb_buf = NULL;
        const uint8_t *texels = read_back(queue, (ID3D12Resource *)tex.resource, (D3D12_RESOURCE_STATES)tex.state, 1, &fp, &rb_tex);
        const uint32_t *words = read_back(queue, (ID3D12Resource *)buf.resource, (D3D12_RESOURCE_STATES)buf.state, 0, NULL, &rb_buf);
        const int bx = 1 << level.blockDimBits.x, by = 1 << level.blockDimBits.y, bz = 1 << level.blockDimBits.z;
        uint64_t cap = 1 << 20, n = 0;
        cell_t *cells = malloc(sizeof(cell_t) * cap);
        for (NvFlowUint i = 0; i < level.numLocations; i++) {
            const int32_t lx = (int32_t)words[level.locationOffset + 4 * i + 0];
            const int32_t ly = (int32_t)words[level.locationOffset + 4 * i + 1];
            const int32_t lz = (int32_t)words[level.locationOffset + 4 * i + 2];
            const int32_t lw = (int32_t)words[level.locationOffset + 4 * i + 3];
            const uint32_t alloc = words[level.allocationOffset + i];
            const int ax = (alloc & 0x3FF) * (bx + 2) + 1, ay = ((alloc >> 10) & 0x3FF) * (by + 2) + 1, az = ((alloc >> 20) & 0x3FF) * (bz + 2) + 1;
            for (int z = 0; z < bz; z++)
                for (int y = 0; y < by; y++) {
                    const uint16_t *row = (const uint16_t *)(texels + fp.Offset +
                        ((uint64_t)(az + z) * fp.Footprint.Height + (ay + y)) * fp.Footprint.RowPitch);
                    for (int x = 0; x < bx; x++) {
                        float v[4];
                        int any = 0;
                        for (int c = 0; c < 4; c++) {
                            v[c] = half_to_float(row[(ax + x) * 4 + c]);
                            any |= fabsf(v[c]) > 1e-4f;
                        }
                        if (!any)
                            continue;
                        if (n == cap) {
                            cap *= 2;
                            cells = realloc(cells, sizeof(cell_t) * cap);
                        }
                        cell_t *cl = &cells[n++];
                        cl->layer = lw & 0x00FFFFFF;
                        cl->x = lx * bx + x;
                        cl->y = ly * by + y;
                        cl->z = lz * bz + z;
                        memcpy(cl->v, v, sizeof(v));
                    }
                }
        }
        qsort(cells, n, sizeof(cell_t), cell_cmp);
        FILE *fo = fopen(dump, "wb");
        if (fo) {
            fwrite(&n, 8, 1, fo);
            fwrite(cells, sizeof(cell_t), n, fo);
            fclose(fo);
            printf("gas dumped: %llu cells with gas in %u blocks to %s\n", (unsigned long long)n, level.numLocations, dump);
        }
        free(cells);
        D3D12_RANGE none = { 0, 0 };
        ID3D12Resource_Unmap(rb_tex, 0, &none);
        ID3D12Resource_Unmap(rb_buf, 0, &none);
        ID3D12Resource_Release(rb_tex);
        ID3D12Resource_Release(rb_buf);
    }

    di->disableProfiler(ctx);
    di->waitIdle(dq);
    if (density)
        ci->destroyTexture(ctx, density);
    if (table)
        ci->destroyBuffer(ctx, table);
    gi->destroyGrid(ctx, grid);
    pi->destroyGridParamsNamed(named);
    di->flush(dq, &flushed, NULL, NULL);
    di->waitIdle(dq);
    di->destroyDevice(manager, device);
    di->destroyDeviceManager(manager);
    printf("d3d12 errors: %d; Flow errors: %d, warnings: %d\n", errors, flow_errors, flow_warnings);
    return errors || flow_errors ? 1 : 0;
}
