/*
Copyright (C) 2026 Matt Stewart

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/
//
// d3model.c -- Doom 3's static models, .lwo and .ase (see d3model.h)
//
// Written from the file formats, not from Doom 3's source.
//
// LWO2 (LightWave 6+): an IFF file, big-endian. TAGS names the surfaces - for
// Doom 3, its materials. Each LAYR starts a layer, whose PNTS are its points,
// POLS its polygons (FACE: a count and point indices), PTAG which tag each
// polygon wears, VMAP a UV per point and VMAD a UV per polygon corner where
// one point has two. SURF gives a surface's smoothing angle (SMAN).
// LightWave is y-up: Doom 3's (x, y, z) is LightWave's (x, z, y).
//
// ASE (3ds Max's text export): a material list, whose diffuse BITMAP's path
// after "base/" is the Doom 3 material, and GEOMOBJECTs with their mesh in
// world space - vertices, faces (with a smoothing group and a sub-material
// id), texture vertices and texture faces. Max is z-up like Doom 3.
//
// Both measure v up the image; Doom 3's t runs down it: t = 1 - v.
//
#include "shared/shared.h"
#include "common/cmd.h"
#include "common/common.h"
#include "common/d3model.h"
#include "common/d3material.h"
#include "common/files.h"
#include "common/zone.h"

// Corner order turned round to the .proc's winding (d3model.h)? Measured
// 2026-11-27 on every closed model in base + d3xp, by the sign of its volume:
// .lwo (after the axis swap) already winds as the .proc does (293 of 295),
// .ase the other way round (63 of 63).
#define LWO_REVERSE     0
#define ASE_REVERSE     1

/* AN ASE MESH WITH NO NORMALS OF ITS OWN (no *MESH_NORMALS) IS SMOOTH ALL OVER.
   Doom 3 makes the normals of such a mesh itself: every corner at the same
   point, in the same material, takes the sum of the faces round it - across
   texture seams, and whatever its smoothing groups say. Its normal map was
   baked against those smooth normals. Read by the smoothing groups, the
   washroom toilet (models/mapobjects/washroom/toilet.ase: 385 of 412 faces in
   no group) was all flat facets under a normal map made for a round bowl -
   "super boxy" (Matt, 2026-11-27). 28 of the 205 .ase files have no normals.
   One that has them keeps its smoothing groups, which its normals follow.
   smooth_normals: this as a triangle's groups. */
#define ASE_SMOOTH_ALL  0xFFFFFFFFu

/* RENDERBUMP: A MODEL WHOSE MATERIAL HAS A "renderbump" LINE HAS DOOM 3'S OWN
   NORMALS. Doom 3 throws a model's normals away for such a material
   (Model.cpp: "completely ignore any explicit normals on surfaces with a
   renderbump command") and makes them itself, as for an .ase with none: every
   corner at the same point (its points welded within r_slopVertex, 0.01) in
   the same material takes the sum of the unit normals of the faces round it -
   across texture seams and hard edges, whatever the .lwo's smoothing angle or
   the .ase's normals say. renderbump baked the normal map against those, so
   the map carries the model's edges and curves. Read by its smoothing angle,
   washroom/airtank.lwo (SMAN 0) was flat facets: "This oxygen tank model looks
   pretty boxy" (Matt, 2026-11-29). 426 surfaces of 346 .lwo models in base +
   d3xp have such a material and an angle under 179 degrees (ammo, keycards,
   crates, chairs, the airlocks). smooth_normals: SMOOTH_ALL_COS as an .lwo
   material's angle, ASE_SMOOTH_ALL as an .ase triangle's groups. */
#define SMOOTH_ALL_COS      -3.0f
#define SLOP_VERTEX         0.01f

// whether the material `name` of the model at `path` ("doom3/...", "d3xp/...") has a renderbump line
static bool renders_bump(const char *path, const char *name)
{
    char full[MAX_QPATH * 2];
    const char *game = !Q_strncasecmp(path, "d3xp/", 5) ? "d3xp" : !Q_strncasecmp(path, "doom3/", 6) ? "doom3" : NULL;
    if (!game || !name || !name[0] || !strcmp(name, "_default"))
        return false;
    if (Q_concat(full, sizeof(full), game, "/", name) >= sizeof(full))
        return false;
    const d3material_t *m = D3Material_Find(full);
    return m && m->render_bump;
}

/* Doom 3 welds a model's points that stand within SLOP_VERTEX of each other
   (Model.cpp vertexSubset): rep[i], the first point that close to point i */
static void weld_points(vec3_t *pts, int n, int *rep)
{
    const float cell = SLOP_VERTEX * 2;
    int size = 64;
    while (size < n * 2)
        size *= 2;
    int *head = Z_Malloc(sizeof(int) * size);
    int *next = Z_Malloc(sizeof(int) * max(n, 1));
    for (int i = 0; i < size; i++)
        head[i] = -1;

    for (int i = 0; i < n; i++) {
        int c[3];
        for (int k = 0; k < 3; k++)
            c[k] = (int)floorf(pts[i][k] / cell);
        rep[i] = i;
        // a point within SLOP_VERTEX is in this cell or one next to it
        for (int dx = -1; dx <= 1 && rep[i] == i; dx++)
            for (int dy = -1; dy <= 1 && rep[i] == i; dy++)
                for (int dz = -1; dz <= 1 && rep[i] == i; dz++) {
                    unsigned h = ((unsigned)(c[0] + dx) * 73856093u ^ (unsigned)(c[1] + dy) * 19349663u ^
                                  (unsigned)(c[2] + dz) * 83492791u) & (size - 1);
                    for (int j = head[h]; j >= 0; j = next[j]) {
                        if (fabsf(pts[j][0] - pts[i][0]) <= SLOP_VERTEX && fabsf(pts[j][1] - pts[i][1]) <= SLOP_VERTEX &&
                            fabsf(pts[j][2] - pts[i][2]) <= SLOP_VERTEX && (rep[i] == i || j < rep[i])) {
                            rep[i] = j;
                        }
                    }
                }
        if (rep[i] == i) {
            unsigned h = ((unsigned)c[0] * 73856093u ^ (unsigned)c[1] * 19349663u ^ (unsigned)c[2] * 83492791u) & (size - 1);
            next[i] = head[h];
            head[h] = i;
        }
    }
    Z_Free(head);
    Z_Free(next);
}

/*
===============================================================================

THE MESH

===============================================================================
*/

typedef struct {
    d3mesh_t    *m;
    int         alloctris;
    int         allocmaterials;
    int         *keys;          // per corner: the point it was, for smoothing
    int         allockeys;
} build_t;

static int mesh_material(build_t *b, const char *name)
{
    char lower[MAX_QPATH * 2];
    d3mesh_t *m = b->m;

    Q_strlcpy(lower, name, sizeof(lower));
    for (char *s = lower; *s; s++)
        *s = *s == '\\' ? '/' : Q_tolower(*s);

    for (int i = 0; i < m->nummaterials; i++)
        if (!strcmp(m->materials[i], lower))
            return i;
    if (m->nummaterials == b->allocmaterials) {
        b->allocmaterials = b->allocmaterials ? b->allocmaterials * 2 : 8;
        m->materials = Z_Realloc(m->materials, sizeof(char *) * b->allocmaterials);
    }
    m->materials[m->nummaterials] = Z_CopyString(lower);
    return m->nummaterials++;
}

static d3mtri_t *mesh_push(build_t *b, int k0, int k1, int k2)
{
    d3mesh_t *m = b->m;
    if (m->numtris == b->alloctris) {
        b->alloctris = b->alloctris ? b->alloctris * 2 : 256;
        m->tris = Z_Realloc(m->tris, sizeof(d3mtri_t) * b->alloctris);
        b->keys = Z_Realloc(b->keys, sizeof(int) * 3 * b->alloctris);
    }
    b->keys[m->numtris * 3 + 0] = k0;
    b->keys[m->numtris * 3 + 1] = k1;
    b->keys[m->numtris * 3 + 2] = k2;
    d3mtri_t *t = &m->tris[m->numtris++];
    memset(t, 0, sizeof(*t));
    return t;
}

// face normal, as the .proc winds: (v2 - v0) x (v1 - v0), area-weighted
static void face_normal(const d3mtri_t *t, vec3_t n)
{
    vec3_t e1, e2;
    VectorSubtract(t->v[1].xyz, t->v[0].xyz, e1);
    VectorSubtract(t->v[2].xyz, t->v[0].xyz, e2);
    CrossProduct(e2, e1, n);
}

/*
Corner normals: the face normals of the triangles round the same point, those
the rule lets in - (cosang) per material, the smoothing angle's cosine (> 1 for
none), or (groups) per triangle, smoothing groups that must share a bit.
*/
static void smooth_normals(build_t *b, int numkeys, const float *cosang, const uint32_t *groups)
{
    d3mesh_t *m = b->m;
    int numtris = m->numtris;
    vec3_t *fn = Z_Malloc(sizeof(vec3_t) * max(numtris, 1));
    vec3_t *unit = Z_Malloc(sizeof(vec3_t) * max(numtris, 1));
    int *count = Z_Mallocz(sizeof(int) * (numkeys + 1));
    int *list = Z_Malloc(sizeof(int) * max(numtris * 3, 1));

    for (int t = 0; t < numtris; t++) {
        face_normal(&m->tris[t], fn[t]);
        VectorCopy(fn[t], unit[t]);
        VectorNormalize(unit[t]);
    }

    // triangles per point, packed
    for (int c = 0; c < numtris * 3; c++)
        count[b->keys[c] + 1]++;
    for (int k = 0; k < numkeys; k++)
        count[k + 1] += count[k];
    int *fill = Z_Mallocz(sizeof(int) * max(numkeys, 1));
    for (int c = 0; c < numtris * 3; c++) {
        int k = b->keys[c];
        list[count[k] + fill[k]++] = c / 3;
    }
    Z_Free(fill);

    for (int t = 0; t < numtris; t++) {
        d3mtri_t *tri = &m->tris[t];
        float limit = cosang ? cosang[tri->material] : 2.0f;
        bool flat = groups ? groups[t] == 0 : limit > 1.0f;
        // Doom 3's own normals add each face's UNIT normal (not by its area),
        // and its normal map was baked against those (RENDERBUMP)
        const vec3_t *face = (groups ? groups[t] == ASE_SMOOTH_ALL : limit <= SMOOTH_ALL_COS) ? unit : fn;

        for (int k = 0; k < 3; k++) {
            vec3_t sum;
            VectorCopy(face[t], sum);
            if (!flat) {
                int key = b->keys[t * 3 + k];
                for (int i = count[key]; i < count[key + 1]; i++) {
                    int u = list[i];
                    if (u == t)
                        continue;
                    if (groups) {
                        if (!(groups[u] & groups[t]))
                            continue;
                        // Doom 3's own normals: within one material
                        if (groups[t] == ASE_SMOOTH_ALL && m->tris[u].material != tri->material)
                            continue;
                    } else if (m->tris[u].material != tri->material || DotProduct(unit[u], unit[t]) < limit) {
                        continue;
                    }
                    VectorAdd(sum, face[u], sum);
                }
            }
            if (VectorNormalize(sum) < 1e-12f)
                VectorCopy(unit[t], sum);
            VectorCopy(sum, tri->v[k].normal);
        }
    }

    Z_Free(fn);
    Z_Free(unit);
    Z_Free(count);
    Z_Free(list);
}

static void mesh_finish(d3mesh_t *m)
{
    ClearBounds(m->mins, m->maxs);
    for (int t = 0; t < m->numtris; t++)
        for (int k = 0; k < 3; k++)
            AddPointToBounds(m->tris[t].v[k].xyz, m->mins, m->maxs);
}

void D3Model_Free(d3mesh_t *mesh)
{
    for (int i = 0; i < mesh->nummaterials; i++)
        Z_Free(mesh->materials[i]);
    Z_Free(mesh->materials);
    Z_Free(mesh->tris);
    memset(mesh, 0, sizeof(*mesh));
}

/*
===============================================================================

LWO2

===============================================================================
*/

static inline uint32_t be_u4(const byte *p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static inline uint16_t be_u2(const byte *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static inline float be_f4(const byte *p) { union { uint32_t u; float f; } v; v.u = be_u4(p); return v.f; }

// a variable-length index; -1 past the end
static int lwo_vx(const byte **p, const byte *end)
{
    const byte *s = *p;
    if (s + 2 > end)
        return -1;
    if (s[0] == 0xff) {
        if (s + 4 > end)
            return -1;
        *p = s + 4;
        return (int)(be_u4(s) & 0xffffff);
    }
    *p = s + 2;
    return be_u2(s);
}

// a NUL-terminated string, padded to an even length
static const char *lwo_s0(const byte **p, const byte *end)
{
    const char *s = (const char *)*p;
    const byte *q = *p;
    while (q < end && *q)
        q++;
    if (q >= end)
        return NULL;
    size_t len = (size_t)(q - *p) + 1;
    *p += (len + 1) & ~(size_t)1;
    return s;
}

#define GROW(ptr, count, alloc, type) do { \
        if ((count) >= (alloc)) { \
            (alloc) = (alloc) ? (alloc) * 2 : 256; \
            while ((alloc) <= (count)) (alloc) *= 2; \
            (ptr) = Z_Realloc((ptr), sizeof(type) * (alloc)); \
        } } while (0)

/*
UV maps. A model can have many ("textures/rock/lanrock1_0",
"textures/mcity/mchangar10_0"... in hangar1b.lwo), and each surface's texture
block (SURF > BLOK > VMAP) names the one its polygons use. A map holds a UV
per point (VMAP) and, where one point needs two, per polygon corner (VMAD).
Taking the first map for everything left most of hangar1b with no UVs at all:
one flat colour, faceted by a degenerate tangent frame (Matt, 2026-11-27).
*/
#define LWO_MAX_UVMAPS  64

typedef struct {
    char    name[64];
    vec2_t  *uv;    byte *has;      int alloc;      // per point
    vec2_t  *cuv;   byte *chas;     int calloc;     // per polygon corner
} lwo_uvmap_t;

typedef struct {
    vec3_t  *pts;       int numpts, allocpts;
    int     *pfirst, *pcount, *ptag;    int numpolys, allocpolys;
    int     *pv;        int numpv, allocpv;
    const char *tags[1024]; int numtags;
    const char *surfname[256]; float surfsman[256]; const char *surfuv[256]; int numsurfs;
    lwo_uvmap_t maps[LWO_MAX_UVMAPS];   int nummaps;
} lwo_t;

static void lwo_free(lwo_t *L)
{
    Z_Free(L->pts);
    Z_Free(L->pfirst);
    Z_Free(L->pcount);
    Z_Free(L->ptag);
    Z_Free(L->pv);
    for (int i = 0; i < L->nummaps; i++) {
        Z_Free(L->maps[i].uv);
        Z_Free(L->maps[i].has);
        Z_Free(L->maps[i].cuv);
        Z_Free(L->maps[i].chas);
    }
}

// the UV map of that name, made if new; NULL past LWO_MAX_UVMAPS
static lwo_uvmap_t *lwo_uvmap(lwo_t *L, const char *name)
{
    for (int i = 0; i < L->nummaps; i++)
        if (!strcmp(L->maps[i].name, name))
            return &L->maps[i];
    if (L->nummaps == LWO_MAX_UVMAPS)
        return NULL;
    lwo_uvmap_t *m = &L->maps[L->nummaps++];
    memset(m, 0, sizeof(*m));
    Q_strlcpy(m->name, name, sizeof(m->name));
    return m;
}

// room for (count) entries, the new ones empty
static void lwo_uv_reserve(vec2_t **uv, byte **has, int *alloc, int count)
{
    if (count <= *alloc)
        return;
    int n = *alloc ? *alloc : 256;
    while (n < count)
        n *= 2;
    *uv = Z_Realloc(*uv, sizeof(vec2_t) * n);
    *has = Z_Realloc(*has, n);
    memset(*has + *alloc, 0, n - *alloc);
    *alloc = n;
}

// a corner's UV: from (map) if it has one, else from any map that does
static const float *lwo_map_uv(const lwo_uvmap_t *m, int corner, int point)
{
    if (corner < m->calloc && m->chas[corner])
        return m->cuv[corner];
    if (point < m->alloc && m->has[point])
        return m->uv[point];
    return NULL;
}

static const float *lwo_corner_uv(const lwo_t *L, const lwo_uvmap_t *map, int corner, int point)
{
    const float *uv = map ? lwo_map_uv(map, corner, point) : NULL;
    for (int i = 0; i < L->nummaps && !uv; i++)
        uv = lwo_map_uv(&L->maps[i], corner, point);
    return uv ? uv : vec3_origin;
}

// the UV map a surface's colour block names (SURF > BLOK > VMAP), or NULL
static const char *lwo_surf_uvmap(const byte *q, const byte *dend)
{
    const char *found = NULL;
    while (q + 6 <= dend) {
        const byte *sid = q;
        int ssize = be_u2(q + 4);
        const byte *body = q + 6, *bend = body + ssize;
        if (bend > dend)
            break;
        q = bend + (ssize & 1);
        if (memcmp(sid, "BLOK", 4))
            continue;

        // the block's header (IMAP, PROC...) first: an ordinal, then its
        // own sub-chunks, CHAN among them; then the block's sub-chunks
        bool colour = true;
        const char *name = NULL;
        bool header = true;
        for (const byte *b = body; b + 6 <= bend; ) {
            const byte *bid = b;
            int bsize = be_u2(b + 4);
            const byte *bbody = b + 6, *bbend = bbody + bsize;
            if (bbend > bend)
                break;
            b = bbend + (bsize & 1);
            if (header) {
                header = false;
                const byte *h = bbody;
                if (!lwo_s0(&h, bbend))
                    continue;
                while (h + 6 <= bbend) {
                    int hsize = be_u2(h + 4);
                    if (!memcmp(h, "CHAN", 4) && hsize >= 4)
                        colour = !memcmp(h + 6, "COLR", 4);
                    h += 6 + hsize + (hsize & 1);
                }
            } else if (!memcmp(bid, "VMAP", 4)) {
                const byte *s = bbody;
                name = lwo_s0(&s, bbend);
            }
        }
        if (name && (colour || !found)) {
            found = name;
            if (colour)
                break;
        }
    }
    return found;
}

static bool load_lwo(const byte *buf, size_t len, d3mesh_t *out, const char *path)
{
    lwo_t L;
    const byte *end = buf + len;

    if (len < 12 || memcmp(buf, "FORM", 4) || memcmp(buf + 8, "LWO2", 4)) {
        Com_DPrintf("%s: not an LWO2 file\n", path);
        return false;
    }
    if (be_u4(buf + 4) + 8 < len)
        end = buf + be_u4(buf + 4) + 8;

    memset(&L, 0, sizeof(L));
    int layer_pts = 0;          // the current layer's first point
    int pols_first = 0;         // the last POLS chunk's first polygon
    bool pols_faces = false;    // ...and whether it held faces

    for (const byte *p = buf + 12; p + 8 <= end; ) {
        const byte *id = p;
        uint32_t size = be_u4(p + 4);
        const byte *data = p + 8;
        const byte *dend = data + size;
        if (dend > end)
            break;
        p = dend + (size & 1);

        if (!memcmp(id, "LAYR", 4)) {
            layer_pts = L.numpts;
        } else if (!memcmp(id, "TAGS", 4)) {
            const byte *q = data;
            const char *s;
            while (q < dend && L.numtags < q_countof(L.tags) && (s = lwo_s0(&q, dend)))
                L.tags[L.numtags++] = s;
        } else if (!memcmp(id, "PNTS", 4)) {
            for (const byte *q = data; q + 12 <= dend; q += 12) {
                GROW(L.pts, L.numpts, L.allocpts, vec3_t);
                // LightWave y up -> Doom 3 z up
                L.pts[L.numpts][0] = be_f4(q);
                L.pts[L.numpts][1] = be_f4(q + 8);
                L.pts[L.numpts][2] = be_f4(q + 4);
                L.numpts++;
            }
        } else if (!memcmp(id, "VMAP", 4) && size >= 6) {
            const byte *q = data + 6;
            int dim = be_u2(data + 4);
            const char *name = lwo_s0(&q, dend);
            lwo_uvmap_t *map;
            if (memcmp(data, "TXUV", 4) || dim != 2 || !name || !(map = lwo_uvmap(&L, name)))
                continue;
            lwo_uv_reserve(&map->uv, &map->has, &map->alloc, L.numpts);
            while (q < dend) {
                int v = lwo_vx(&q, dend);
                if (v < 0 || q + 8 > dend)
                    break;
                v += layer_pts;
                if (v < L.numpts) {
                    map->uv[v][0] = be_f4(q);
                    map->uv[v][1] = be_f4(q + 4);
                    map->has[v] = 1;
                }
                q += 8;
            }
        } else if (!memcmp(id, "POLS", 4) && size >= 4) {
            pols_first = L.numpolys;
            pols_faces = !memcmp(data, "FACE", 4);
            for (const byte *q = data + 4; q + 2 <= dend; ) {
                int n = be_u2(q) & 0x03ff;
                q += 2;
                if (L.numpolys == L.allocpolys) {
                    L.allocpolys = L.allocpolys ? L.allocpolys * 2 : 256;
                    L.pfirst = Z_Realloc(L.pfirst, sizeof(int) * L.allocpolys);
                    L.pcount = Z_Realloc(L.pcount, sizeof(int) * L.allocpolys);
                    L.ptag = Z_Realloc(L.ptag, sizeof(int) * L.allocpolys);
                }
                L.pfirst[L.numpolys] = L.numpv;
                L.pcount[L.numpolys] = pols_faces ? n : 0;
                L.ptag[L.numpolys] = -1;
                for (int k = 0; k < n; k++) {
                    int v = lwo_vx(&q, dend);
                    if (v < 0)
                        break;
                    if (!pols_faces)
                        continue;
                    if (L.numpv >= L.allocpv) {
                        L.allocpv = L.allocpv ? L.allocpv * 2 : 1024;
                        L.pv = Z_Realloc(L.pv, sizeof(int) * L.allocpv);
                    }
                    L.pv[L.numpv++] = v + layer_pts;
                }
                L.numpolys++;
            }
        } else if (!memcmp(id, "PTAG", 4) && size >= 4) {
            if (memcmp(data, "SURF", 4) || !pols_faces)
                continue;
            for (const byte *q = data + 4; q < dend; ) {
                int poly = lwo_vx(&q, dend);
                if (poly < 0 || q + 2 > dend)
                    break;
                int tag = be_u2(q);
                q += 2;
                poly += pols_first;
                if (poly < L.numpolys)
                    L.ptag[poly] = tag;
            }
        } else if (!memcmp(id, "VMAD", 4) && size >= 6) {
            const byte *q = data + 6;
            int dim = be_u2(data + 4);
            const char *name = lwo_s0(&q, dend);
            lwo_uvmap_t *map;
            if (memcmp(data, "TXUV", 4) || dim != 2 || !name || !pols_faces || !(map = lwo_uvmap(&L, name)))
                continue;
            lwo_uv_reserve(&map->cuv, &map->chas, &map->calloc, L.numpv);
            while (q < dend) {
                int v = lwo_vx(&q, dend);
                int poly = v < 0 ? -1 : lwo_vx(&q, dend);
                if (poly < 0 || q + 8 > dend)
                    break;
                v += layer_pts;
                poly += pols_first;
                if (poly < L.numpolys) {
                    for (int k = 0; k < L.pcount[poly]; k++) {
                        int c = L.pfirst[poly] + k;
                        if (L.pv[c] == v) {
                            map->cuv[c][0] = be_f4(q);
                            map->cuv[c][1] = be_f4(q + 4);
                            map->chas[c] = 1;
                        }
                    }
                }
                q += 8;
            }
        } else if (!memcmp(id, "SURF", 4)) {
            const byte *q = data;
            const char *name = lwo_s0(&q, dend);
            if (!name || !lwo_s0(&q, dend) || L.numsurfs == q_countof(L.surfname))
                continue;
            float sman = 0;
            L.surfuv[L.numsurfs] = lwo_surf_uvmap(q, dend);
            while (q + 6 <= dend) {
                const byte *sid = q;
                int ssize = be_u2(q + 4);
                if (!memcmp(sid, "SMAN", 4) && ssize >= 4)
                    sman = be_f4(q + 6);
                q += 6 + ssize + (ssize & 1);
            }
            L.surfname[L.numsurfs] = name;
            L.surfsman[L.numsurfs] = sman;
            L.numsurfs++;
        }
    }

    // the triangles: a fan round each face
    build_t b;
    memset(&b, 0, sizeof(b));
    b.m = out;
    memset(out, 0, sizeof(*out));

    for (int poly = 0; poly < L.numpolys; poly++) {
        int n = L.pcount[poly];
        if (n < 3)
            continue;
        int tag = L.ptag[poly];
        const char *tagname = tag >= 0 && tag < L.numtags ? L.tags[tag] : "_default";
        int mat = mesh_material(&b, tagname);

        // the UV map its surface names
        const lwo_uvmap_t *map = NULL;
        for (int s = 0; s < L.numsurfs && !map; s++) {
            if (L.surfuv[s] && !strcmp(L.surfname[s], tagname)) {
                for (int i = 0; i < L.nummaps && !map; i++)
                    if (!strcmp(L.maps[i].name, L.surfuv[s]))
                        map = &L.maps[i];
            }
        }

        for (int i = 1; i + 1 < n; i++) {
            int c[3] = { L.pfirst[poly], L.pfirst[poly] + i, L.pfirst[poly] + i + 1 };
            if (LWO_REVERSE) {
                int t = c[1];
                c[1] = c[2];
                c[2] = t;
            }
            bool bad = false;
            for (int k = 0; k < 3; k++)
                bad |= L.pv[c[k]] < 0 || L.pv[c[k]] >= L.numpts;
            if (bad)
                continue;
            d3mtri_t *tri = mesh_push(&b, L.pv[c[0]], L.pv[c[1]], L.pv[c[2]]);
            tri->material = mat;
            for (int k = 0; k < 3; k++) {
                int pt = L.pv[c[k]];
                const float *uv = lwo_corner_uv(&L, map, c[k], pt);
                VectorCopy(L.pts[pt], tri->v[k].xyz);
                tri->v[k].st[0] = uv[0];
                tri->v[k].st[1] = 1.0f - uv[1];
            }
        }
    }

    // smoothing angle per material, from the surface of its name - or Doom 3's
    // own normals (RENDERBUMP)
    float *cosang = Z_Malloc(sizeof(float) * max(out->nummaterials, 1));
    bool any_bump = false;
    for (int i = 0; i < out->nummaterials; i++) {
        cosang[i] = 2.0f;   // flat
        if (renders_bump(path, out->materials[i])) {
            cosang[i] = SMOOTH_ALL_COS;
            any_bump = true;
            continue;
        }
        for (int s = 0; s < L.numsurfs; s++) {
            if (!Q_stricmp(L.surfname[s], out->materials[i]) && L.surfsman[s] > 0) {
                cosang[i] = cosf(min(L.surfsman[s], (float)M_PI));
                break;
            }
        }
    }
    // ... whose points are welded
    if (any_bump && L.numpts > 0) {
        int *rep = Z_Malloc(sizeof(int) * L.numpts);
        weld_points(L.pts, L.numpts, rep);
        for (int t = 0; t < out->numtris; t++)
            if (cosang[out->tris[t].material] <= SMOOTH_ALL_COS)
                for (int k = 0; k < 3; k++)
                    b.keys[t * 3 + k] = rep[b.keys[t * 3 + k]];
        Z_Free(rep);
    }
    smooth_normals(&b, max(L.numpts, 1), cosang, NULL);
    Z_Free(cosang);
    Z_Free(b.keys);
    lwo_free(&L);
    mesh_finish(out);
    return out->numtris > 0;
}

/*
===============================================================================

ASE

===============================================================================
*/

typedef struct {
    const char  *p, *end;
    char        tok[MAX_OSPATH];
} ase_lex_t;

static bool ase_next(ase_lex_t *x)
{
    size_t n = 0;
    while (x->p < x->end && (byte)*x->p <= ' ')
        x->p++;
    if (x->p >= x->end) {
        x->tok[0] = 0;
        return false;
    }
    if (*x->p == '"') {
        x->p++;
        while (x->p < x->end && *x->p != '"') {
            if (n + 1 < sizeof(x->tok))
                x->tok[n++] = *x->p;
            x->p++;
        }
        if (x->p < x->end)
            x->p++;
    } else {
        while (x->p < x->end && (byte)*x->p > ' ') {
            if (n + 1 < sizeof(x->tok))
                x->tok[n++] = *x->p;
            x->p++;
        }
    }
    x->tok[n] = 0;
    return true;
}

static bool ase_peek(const ase_lex_t *x, char *out, size_t size)
{
    ase_lex_t copy = *x;
    if (!ase_next(&copy))
        return false;
    Q_strlcpy(out, copy.tok, size);
    return true;
}

static float ase_float(ase_lex_t *x)
{
    ase_next(x);
    return (float)atof(x->tok);
}

static int ase_int(ase_lex_t *x)
{
    ase_next(x);
    return atoi(x->tok);
}

// past the "}" closing a "{" just read
static void ase_skip_block(ase_lex_t *x)
{
    int depth = 1;
    while (depth > 0 && ase_next(x)) {
        if (!strcmp(x->tok, "{"))
            depth++;
        else if (!strcmp(x->tok, "}"))
            depth--;
    }
}

typedef struct ase_mat_s {
    char                name[MAX_QPATH * 2];    // the Doom 3 material, from the bitmap
    float               uoff, voff, utile, vtile;
    int                 numsubs;
    struct ase_mat_s    *subs;
} ase_mat_t;

static void ase_free_mat(ase_mat_t *m)
{
    for (int i = 0; i < m->numsubs; i++)
        ase_free_mat(&m->subs[i]);
    Z_Free(m->subs);
}

// "//purgatory/doom/base/models/mapobjects/washroom/toilet.tga" ->
// "models/mapobjects/washroom/toilet": after the first "/base/" or "/d3xp/"
// that "models/" or "textures/" follows (a model's own path may hold another
// "/base/": models/mapobjects/base/misc), else from the first of those two.
// 732 of the 742 bitmaps in base + d3xp come out a material or an image
// (2026-11-27); the rest are artists' desktop paths on helper primitives.
static void ase_material_name(const char *bitmap, char *out, size_t size)
{
    char path[MAX_OSPATH];
    Q_strlcpy(path, bitmap, sizeof(path));
    for (char *s = path; *s; s++)
        *s = *s == '\\' ? '/' : Q_tolower(*s);

    const char *rel = NULL;
    static const char *const roots[] = { "/base/", "/d3xp/" };
    static const char *const dirs[] = { "models/", "textures/" };
    for (int i = 0; i < q_countof(roots) && !rel; i++) {
        for (const char *s = strstr(path, roots[i]); s && !rel; s = strstr(s + 1, roots[i])) {
            const char *rest = s + strlen(roots[i]);
            for (int d = 0; d < q_countof(dirs) && !rel; d++)
                if (!strncmp(rest, dirs[d], strlen(dirs[d])))
                    rel = rest;
        }
    }
    for (int i = 0; i < q_countof(dirs) && !rel; i++)
        rel = strstr(path, dirs[i]);
    if (!rel)
        rel = path;
    Q_strlcpy(out, rel, size);
    char *slash = strrchr(out, '/');
    char *dot = strrchr(slash ? slash : out, '.');
    if (dot)
        *dot = 0;
}

static void ase_parse_material(ase_lex_t *x, ase_mat_t *m)
{
    m->utile = m->vtile = 1;
    while (ase_next(x)) {
        if (!strcmp(x->tok, "}"))
            break;
        if (!strcmp(x->tok, "{")) {
            ase_skip_block(x);
        } else if (!strcmp(x->tok, "*MAP_DIFFUSE")) {
            if (!ase_next(x) || strcmp(x->tok, "{"))
                continue;
            while (ase_next(x)) {
                if (!strcmp(x->tok, "}"))
                    break;
                if (!strcmp(x->tok, "{"))
                    ase_skip_block(x);
                else if (!strcmp(x->tok, "*BITMAP") && ase_next(x))
                    ase_material_name(x->tok, m->name, sizeof(m->name));
                else if (!strcmp(x->tok, "*UVW_U_OFFSET"))
                    m->uoff = ase_float(x);
                else if (!strcmp(x->tok, "*UVW_V_OFFSET"))
                    m->voff = ase_float(x);
                else if (!strcmp(x->tok, "*UVW_U_TILING"))
                    m->utile = ase_float(x);
                else if (!strcmp(x->tok, "*UVW_V_TILING"))
                    m->vtile = ase_float(x);
            }
        } else if (!strcmp(x->tok, "*NUMSUBMTLS")) {
            int n = ase_int(x);
            if (n > 0 && n < 256 && !m->subs) {
                m->numsubs = n;
                m->subs = Z_Mallocz(sizeof(ase_mat_t) * n);
            }
        } else if (!strcmp(x->tok, "*SUBMATERIAL")) {
            int i = ase_int(x);
            if (!ase_next(x) || strcmp(x->tok, "{"))
                continue;
            if (i >= 0 && i < m->numsubs)
                ase_parse_material(x, &m->subs[i]);
            else
                ase_skip_block(x);
        }
    }
}

typedef struct {
    int     v[3];
    int     tv[3];
    int     mtlid;
    uint32_t groups;
} ase_face_t;

static bool load_ase(const char *text, size_t len, d3mesh_t *out, const char *path)
{
    ase_lex_t x;
    ase_mat_t *mats = NULL;
    int nummats = 0;
    build_t b;
    uint32_t *groups = NULL;
    int allocgroups = 0;
    int keybase = 0;
    bool *bump = NULL;          // per material: renderbump (RENDERBUMP)
    int numbump = 0;

    memset(&x, 0, sizeof(x));
    x.p = text;
    x.end = text + len;
    memset(&b, 0, sizeof(b));
    b.m = out;
    memset(out, 0, sizeof(*out));

    while (ase_next(&x)) {
        if (!strcmp(x.tok, "{")) {
            ase_skip_block(&x);
        } else if (!strcmp(x.tok, "*MATERIAL_LIST")) {
            if (!ase_next(&x) || strcmp(x.tok, "{"))
                continue;
            while (ase_next(&x)) {
                if (!strcmp(x.tok, "}"))
                    break;
                if (!strcmp(x.tok, "{")) {
                    ase_skip_block(&x);
                } else if (!strcmp(x.tok, "*MATERIAL_COUNT")) {
                    int n = ase_int(&x);
                    if (n > 0 && n < 1024 && !mats) {
                        nummats = n;
                        mats = Z_Mallocz(sizeof(ase_mat_t) * n);
                    }
                } else if (!strcmp(x.tok, "*MATERIAL")) {
                    int i = ase_int(&x);
                    if (!ase_next(&x) || strcmp(x.tok, "{"))
                        continue;
                    if (i >= 0 && i < nummats)
                        ase_parse_material(&x, &mats[i]);
                    else
                        ase_skip_block(&x);
                }
            }
        } else if (!strcmp(x.tok, "*GEOMOBJECT")) {
            if (!ase_next(&x) || strcmp(x.tok, "{"))
                continue;

            vec3_t *verts = NULL, *tverts = NULL;
            ase_face_t *faces = NULL;
            int numverts = 0, numtverts = 0, numfaces = 0, matref = 0;
            bool has_normals = false;   // ASE_SMOOTH_ALL without

            while (ase_next(&x)) {
                if (!strcmp(x.tok, "}"))
                    break;
                if (!strcmp(x.tok, "{")) {
                    ase_skip_block(&x);
                } else if (!strcmp(x.tok, "*MATERIAL_REF")) {
                    matref = ase_int(&x);
                } else if (!strcmp(x.tok, "*MESH")) {
                    if (!ase_next(&x) || strcmp(x.tok, "{"))
                        continue;
                    // the lists (*MESH_VERTEX_LIST { ... } and the rest) are
                    // entered, not skipped: their entries are read below
                    int depth = 0;
                    while (ase_next(&x)) {
                        if (!strcmp(x.tok, "}")) {
                            if (!depth--)
                                break;
                        } else if (!strcmp(x.tok, "{")) {
                            depth++;
                        } else if (!strcmp(x.tok, "*MESH_NORMALS")) {
                            has_normals = true;
                        } else if (!strcmp(x.tok, "*MESH_NUMVERTEX")) {
                            int n = ase_int(&x);
                            if (n > 0 && !verts) {
                                numverts = n;
                                verts = Z_Mallocz(sizeof(vec3_t) * n);
                            }
                        } else if (!strcmp(x.tok, "*MESH_NUMFACES")) {
                            int n = ase_int(&x);
                            if (n > 0 && !faces) {
                                numfaces = n;
                                faces = Z_Mallocz(sizeof(ase_face_t) * n);
                                for (int i = 0; i < n; i++)
                                    faces[i].tv[0] = faces[i].tv[1] = faces[i].tv[2] = -1;
                            }
                        } else if (!strcmp(x.tok, "*MESH_NUMTVERTEX")) {
                            int n = ase_int(&x);
                            if (n > 0 && !tverts) {
                                numtverts = n;
                                tverts = Z_Mallocz(sizeof(vec3_t) * n);
                            }
                        } else if (!strcmp(x.tok, "*MESH_VERTEX")) {
                            int i = ase_int(&x);
                            vec3_t v;
                            v[0] = ase_float(&x);
                            v[1] = ase_float(&x);
                            v[2] = ase_float(&x);
                            if (i >= 0 && i < numverts)
                                VectorCopy(v, verts[i]);
                        } else if (!strcmp(x.tok, "*MESH_TVERT")) {
                            int i = ase_int(&x);
                            vec3_t v;
                            v[0] = ase_float(&x);
                            v[1] = ase_float(&x);
                            v[2] = ase_float(&x);
                            if (i >= 0 && i < numtverts)
                                VectorCopy(v, tverts[i]);
                        } else if (!strcmp(x.tok, "*MESH_FACE")) {
                            int i = ase_int(&x);     // "12:"
                            ase_face_t f = { { 0, 0, 0 }, { -1, -1, -1 }, 0, 0 };
                            char peek[64];
                            // A: a B: b C: c AB: . BC: . CA: . *MESH_SMOOTHING g *MESH_MTLID id
                            while (ase_peek(&x, peek, sizeof(peek)) && strcmp(peek, "*MESH_FACE") && strcmp(peek, "}")) {
                                ase_next(&x);
                                if (!strcmp(x.tok, "A:"))
                                    f.v[0] = ase_int(&x);
                                else if (!strcmp(x.tok, "B:"))
                                    f.v[1] = ase_int(&x);
                                else if (!strcmp(x.tok, "C:"))
                                    f.v[2] = ase_int(&x);
                                else if (!strcmp(x.tok, "*MESH_MTLID"))
                                    f.mtlid = ase_int(&x);
                                else if (!strcmp(x.tok, "*MESH_SMOOTHING")) {
                                    if (ase_peek(&x, peek, sizeof(peek)) && peek[0] != '*' && strcmp(peek, "}")) {
                                        ase_next(&x);
                                        for (const char *s = x.tok; *s; ) {
                                            int g = atoi(s);
                                            if (g > 0)
                                                f.groups |= 1u << ((g - 1) & 31);
                                            while (*s && *s != ',')
                                                s++;
                                            if (*s == ',')
                                                s++;
                                        }
                                    }
                                }
                            }
                            if (i >= 0 && i < numfaces) {
                                f.tv[0] = faces[i].tv[0];
                                f.tv[1] = faces[i].tv[1];
                                f.tv[2] = faces[i].tv[2];
                                faces[i] = f;
                            }
                        } else if (!strcmp(x.tok, "*MESH_TFACE")) {
                            int i = ase_int(&x);
                            int a = ase_int(&x), c1 = ase_int(&x), c2 = ase_int(&x);
                            if (i >= 0 && i < numfaces) {
                                faces[i].tv[0] = a;
                                faces[i].tv[1] = c1;
                                faces[i].tv[2] = c2;
                            }
                        }
                    }
                }
            }

            // the faces, in the material their MATERIAL_REF and sub-material id say
            for (int i = 0; i < numfaces; i++) {
                const ase_face_t *f = &faces[i];
                const ase_mat_t *m = (matref >= 0 && matref < nummats) ? &mats[matref] : NULL;
                if (m && m->numsubs)
                    m = &m->subs[((f->mtlid % m->numsubs) + m->numsubs) % m->numsubs];
                const char *name = (m && m->name[0]) ? m->name
                    : (matref >= 0 && matref < nummats && mats[matref].name[0]) ? mats[matref].name : "_default";

                int c[3] = { 0, 1, 2 };
                if (ASE_REVERSE) {
                    c[1] = 2;
                    c[2] = 1;
                }
                bool bad = false;
                for (int k = 0; k < 3; k++)
                    bad |= f->v[k] < 0 || f->v[k] >= numverts;
                if (bad)
                    continue;

                d3mtri_t *tri = mesh_push(&b, keybase + f->v[c[0]], keybase + f->v[c[1]], keybase + f->v[c[2]]);
                tri->material = mesh_material(&b, name);
                // Doom 3's own normals for a renderbump material (RENDERBUMP)
                if (tri->material >= numbump) {
                    bump = Z_Realloc(bump, sizeof(bool) * out->nummaterials);
                    for (; numbump < out->nummaterials; numbump++)
                        bump[numbump] = renders_bump(path, out->materials[numbump]);
                }
                for (int k = 0; k < 3; k++) {
                    VectorCopy(verts[f->v[c[k]]], tri->v[k].xyz);
                    int tv = f->tv[c[k]];
                    if (tv >= 0 && tv < numtverts) {
                        float u = tverts[tv][0], v = tverts[tv][1];
                        if (m) {
                            u = u * m->utile + m->uoff;
                            v = v * m->vtile + m->voff;
                        }
                        tri->v[k].st[0] = u;
                        tri->v[k].st[1] = 1.0f - v;
                    }
                }
                if (out->numtris > allocgroups) {
                    allocgroups = b.alloctris;
                    groups = Z_Realloc(groups, sizeof(uint32_t) * allocgroups);
                }
                groups[out->numtris - 1] = has_normals && !bump[tri->material] ? f->groups : ASE_SMOOTH_ALL;
            }
            keybase += numverts;

            Z_Free(verts);
            Z_Free(tverts);
            Z_Free(faces);
        }
    }

    if (out->numtris)
        smooth_normals(&b, max(keybase, 1), NULL, groups);
    Z_Free(groups);
    Z_Free(bump);
    Z_Free(b.keys);
    for (int i = 0; i < nummats; i++)
        ase_free_mat(&mats[i]);
    Z_Free(mats);
    mesh_finish(out);
    if (!out->numtris)
        Com_DPrintf("%s: no triangles\n", path);
    return out->numtris > 0;
}

/*
===============================================================================

MD5MESH (MD5Version 10), in its bind pose

Joints: name, parent, ( position ) ( quaternion x y z ), all in model space -
w is the negative root that makes it unit length. A mesh: its material
("shader"), its corners ("vert": index ( s t ) first weight, weight count),
triangles ("tri": index and three corners) and weights ("weight": index,
joint, bias, ( position in the joint's space )). A corner sits at the sum
over its weights of bias x (joint position + joint rotation x weight
position). Its s t are Doom 3's own, t down the image. Measured 2026-11-27 on
the swinglights by the sign of their volume: the triangles already wind as
the .proc does.

Only the shape at rest - an articulated figure (the swinglights) hangs that
way. What moves is the game's (the Doom 3 plan's second step).

===============================================================================
*/

#define MD5_MAX_JOINTS      256
#define MD5_SMOOTH_COS      0.5f        // corners smoothed under 60 degrees

typedef struct {
    const char  *p, *end;
    char        tok[MAX_QPATH * 2];
    bool        error;
} md5_lex_t;

static bool md5_next(md5_lex_t *x)
{
    size_t len = 0;

    for (;;) {
        while (x->p < x->end && (*x->p == ' ' || *x->p == '\t' || *x->p == '\r' || *x->p == '\n'))
            x->p++;
        if (x->p + 1 < x->end && x->p[0] == '/' && x->p[1] == '/') {
            while (x->p < x->end && *x->p != '\n')
                x->p++;
            continue;
        }
        break;
    }
    x->tok[0] = 0;
    if (x->p >= x->end)
        return false;

    if (*x->p == '"') {
        x->p++;
        while (x->p < x->end && *x->p != '"') {
            if (len + 1 < sizeof(x->tok))
                x->tok[len++] = *x->p;
            x->p++;
        }
        if (x->p < x->end)
            x->p++;
    } else if (*x->p == '(' || *x->p == ')' || *x->p == '{' || *x->p == '}') {
        x->tok[len++] = *x->p++;
    } else {
        while (x->p < x->end && !strchr(" \t\r\n(){}\"", *x->p)) {
            if (len + 1 < sizeof(x->tok))
                x->tok[len++] = *x->p;
            x->p++;
        }
    }
    x->tok[len] = 0;
    return true;
}

static void md5_expect(md5_lex_t *x, const char *what)
{
    if (x->error)
        return;
    if (!md5_next(x) || Q_stricmp(x->tok, what))
        x->error = true;
}

static float md5_float(md5_lex_t *x)
{
    if (x->error || !md5_next(x)) {
        x->error = true;
        return 0;
    }
    char *stop;
    float f = strtof(x->tok, &stop);
    if (stop == x->tok)
        x->error = true;
    return f;
}

static int md5_int(md5_lex_t *x)
{
    return (int)md5_float(x);
}

// "( a b c )"
static void md5_vec(md5_lex_t *x, float *out, int n)
{
    md5_expect(x, "(");
    for (int i = 0; i < n; i++)
        out[i] = md5_float(x);
    md5_expect(x, ")");
}

// q (x y z w) applied to v
static void md5_rotate(const float q[4], const vec3_t v, vec3_t out)
{
    float xx = 2 * q[0] * q[0], yy = 2 * q[1] * q[1], zz = 2 * q[2] * q[2];
    float xy = 2 * q[0] * q[1], xz = 2 * q[0] * q[2], yz = 2 * q[1] * q[2];
    float wx = 2 * q[3] * q[0], wy = 2 * q[3] * q[1], wz = 2 * q[3] * q[2];

    out[0] = (1 - (yy + zz)) * v[0] + (xy - wz) * v[1] + (xz + wy) * v[2];
    out[1] = (xy + wz) * v[0] + (1 - (xx + zz)) * v[1] + (yz - wx) * v[2];
    out[2] = (xz - wy) * v[0] + (yz + wx) * v[1] + (1 - (xx + yy)) * v[2];
}

typedef struct {
    float   st[2];
    int     first, count;
} md5_vert_t;

typedef struct {
    int     joint;
    float   bias;
    vec3_t  pos;
} md5_weight_t;

static bool load_md5mesh(const char *text, size_t len, d3mesh_t *out, const char *path)
{
    md5_lex_t x = { text, text + len, "", false };
    build_t b;
    int numjoints = 0, nummeshes = 0, numkeys = 0;
    vec3_t *jpos = NULL;
    float (*jrot)[4] = NULL;
    md5_vert_t *verts = NULL;
    md5_weight_t *weights = NULL;
    int (*tris)[3] = NULL;
    float *cosang = NULL;
    bool ok = false;

    memset(&b, 0, sizeof(b));
    b.m = out;

    md5_expect(&x, "MD5Version");
    if (md5_int(&x) != 10 || x.error)
        goto done;

    // the header: commandline, numJoints, numMeshes, in any order
    while (!x.error && md5_next(&x) && Q_stricmp(x.tok, "joints")) {
        if (!Q_stricmp(x.tok, "commandline"))
            md5_next(&x);
        else if (!Q_stricmp(x.tok, "numJoints"))
            numjoints = md5_int(&x);
        else if (!Q_stricmp(x.tok, "numMeshes"))
            nummeshes = md5_int(&x);
    }
    if (x.error || numjoints < 1 || numjoints > MD5_MAX_JOINTS || nummeshes < 1)
        goto done;

    jpos = Z_Malloc(sizeof(vec3_t) * numjoints);
    jrot = Z_Malloc(sizeof(*jrot) * numjoints);
    md5_expect(&x, "{");
    for (int j = 0; j < numjoints && !x.error; j++) {
        md5_next(&x);           // name
        md5_int(&x);            // parent
        md5_vec(&x, jpos[j], 3);
        md5_vec(&x, jrot[j], 3);
        float t = 1 - (jrot[j][0] * jrot[j][0] + jrot[j][1] * jrot[j][1] + jrot[j][2] * jrot[j][2]);
        jrot[j][3] = t > 0 ? -sqrtf(t) : 0;
    }
    md5_expect(&x, "}");

    for (int m = 0; m < nummeshes && !x.error; m++) {
        char shader[MAX_QPATH * 2] = "";
        int numverts = 0, numtris = 0, numweights = 0;

        md5_expect(&x, "mesh");
        md5_expect(&x, "{");
        while (!x.error && md5_next(&x) && strcmp(x.tok, "}")) {
            if (!Q_stricmp(x.tok, "shader")) {
                md5_next(&x);
                Q_strlcpy(shader, x.tok, sizeof(shader));
            } else if (!Q_stricmp(x.tok, "numverts")) {
                numverts = md5_int(&x);
                if (numverts < 0 || numverts > 65536) {
                    x.error = true;
                    break;
                }
                Z_Free(verts);
                verts = Z_Mallocz(sizeof(*verts) * max(numverts, 1));
            } else if (!Q_stricmp(x.tok, "vert")) {
                int i = md5_int(&x);
                float st[2];
                md5_vec(&x, st, 2);
                int first = md5_int(&x), count = md5_int(&x);
                if (!verts || i < 0 || i >= numverts) {
                    x.error = true;
                    break;
                }
                verts[i].st[0] = st[0];
                verts[i].st[1] = st[1];
                verts[i].first = first;
                verts[i].count = count;
            } else if (!Q_stricmp(x.tok, "numtris")) {
                numtris = md5_int(&x);
                if (numtris < 0 || numtris > 131072) {
                    x.error = true;
                    break;
                }
                Z_Free(tris);
                tris = Z_Mallocz(sizeof(*tris) * max(numtris, 1));
            } else if (!Q_stricmp(x.tok, "tri")) {
                int i = md5_int(&x);
                int a = md5_int(&x), c1 = md5_int(&x), c2 = md5_int(&x);
                if (!tris || i < 0 || i >= numtris) {
                    x.error = true;
                    break;
                }
                tris[i][0] = a;
                tris[i][1] = c1;
                tris[i][2] = c2;
            } else if (!Q_stricmp(x.tok, "numweights")) {
                numweights = md5_int(&x);
                if (numweights < 0 || numweights > 262144) {
                    x.error = true;
                    break;
                }
                Z_Free(weights);
                weights = Z_Mallocz(sizeof(*weights) * max(numweights, 1));
            } else if (!Q_stricmp(x.tok, "weight")) {
                int i = md5_int(&x);
                int joint = md5_int(&x);
                float bias = md5_float(&x);
                vec3_t pos;
                md5_vec(&x, pos, 3);
                if (!weights || i < 0 || i >= numweights || joint < 0 || joint >= numjoints) {
                    x.error = true;
                    break;
                }
                weights[i].joint = joint;
                weights[i].bias = bias;
                VectorCopy(pos, weights[i].pos);
            }
        }
        if (x.error || !verts || !tris || !weights)
            break;

        // the corners at rest
        vec3_t *pos = Z_Mallocz(sizeof(vec3_t) * max(numverts, 1));
        for (int i = 0; i < numverts; i++) {
            const md5_vert_t *v = &verts[i];
            if (v->first < 0 || v->count < 0 || v->first + v->count > numweights) {
                x.error = true;
                break;
            }
            for (int w = 0; w < v->count; w++) {
                const md5_weight_t *wt = &weights[v->first + w];
                vec3_t r;
                md5_rotate(jrot[wt->joint], wt->pos, r);
                VectorAdd(r, jpos[wt->joint], r);
                VectorMA(pos[i], wt->bias, r, pos[i]);
            }
        }

        int material = mesh_material(&b, shader[0] ? shader : "_default");
        for (int t = 0; t < numtris && !x.error; t++) {
            int k[3];
            for (int c = 0; c < 3; c++) {
                k[c] = tris[t][c];
                if (k[c] < 0 || k[c] >= numverts)
                    x.error = true;
            }
            if (x.error)
                break;
            d3mtri_t *tri = mesh_push(&b, numkeys + k[0], numkeys + k[1], numkeys + k[2]);
            tri->material = material;
            for (int c = 0; c < 3; c++) {
                VectorCopy(pos[k[c]], tri->v[c].xyz);
                tri->v[c].st[0] = verts[k[c]].st[0];
                tri->v[c].st[1] = verts[k[c]].st[1];
            }
        }
        numkeys += numverts;
        Z_Free(pos);
    }

    if (x.error || !out->numtris) {
        Com_DPrintf("%s: not an md5mesh this reader can read\n", path);
        goto done;
    }

    // Doom 3 smooths a model's corners; here, those under 60 degrees apart
    cosang = Z_Malloc(sizeof(float) * max(out->nummaterials, 1));
    for (int i = 0; i < out->nummaterials; i++)
        cosang[i] = MD5_SMOOTH_COS;
    smooth_normals(&b, numkeys, cosang, NULL);
    mesh_finish(out);
    ok = true;

done:
    Z_Free(jpos);
    Z_Free(jrot);
    Z_Free(verts);
    Z_Free(weights);
    Z_Free(tris);
    Z_Free(cosang);
    Z_Free(b.keys);
    return ok;
}

/*
===============================================================================

LOAD

===============================================================================
*/

bool D3Model_Load(const char *path, d3mesh_t *out)
{
    void *buf = NULL;
    const char *ext = COM_FileExtension(path);
    bool ok = false;

    memset(out, 0, sizeof(*out));
    if (Q_stricmp(ext, ".lwo") && Q_stricmp(ext, ".ase") && Q_stricmp(ext, ".md5mesh"))
        return false;

    int len = FS_LoadFile(path, &buf);
    if (!buf) {
        Com_DPrintf("%s: not found\n", path);
        return false;
    }
    if (!Q_stricmp(ext, ".lwo"))
        ok = load_lwo(buf, len, out, path);
    else if (!Q_stricmp(ext, ".md5mesh"))
        ok = load_md5mesh(buf, len, out, path);
    else
        ok = load_ase(buf, len, out, path);
    FS_FreeFile(buf);

    if (!ok)
        D3Model_Free(out);
    return ok;
}

/*
d3model_normals <path>: per material of a model ("doom3/models/.../x.lwo"), its
triangles, whether it has Doom 3's own normals (RENDERBUMP), and how far its
corner normals lean from their faces' - 0 everywhere is flat facets.
*/
static void D3Model_Normals_f(void)
{
    d3mesh_t m;
    if (Cmd_Argc() < 2) {
        Com_Printf("usage: d3model_normals <doom3/models/.../x.lwo>\n");
        return;
    }
    if (!D3Model_Load(Cmd_Argv(1), &m)) {
        Com_Printf("%s: not loaded\n", Cmd_Argv(1));
        return;
    }
    for (int i = 0; i < m.nummaterials; i++) {
        int tris = 0, leaning = 0, corners = 0;
        double sum = 0, worst = 0;
        for (int t = 0; t < m.numtris; t++) {
            const d3mtri_t *tri = &m.tris[t];
            if (tri->material != i)
                continue;
            tris++;
            vec3_t fn;
            face_normal(tri, fn);
            if (VectorNormalize(fn) < 1e-12f)
                continue;
            for (int k = 0; k < 3; k++) {
                float d = DotProduct(fn, tri->v[k].normal);
                double a = acos(max(-1.0f, min(d, 1.0f))) * (180.0 / M_PI);
                sum += a;
                worst = max(worst, a);
                leaning += a > 1.0;
                corners++;
            }
        }
        Com_Printf("%s: %d tris, renderbump %s, corners off their face %.1f deg mean, %.1f max, %d of %d over 1 deg\n",
                   m.materials[i], tris, renders_bump(Cmd_Argv(1), m.materials[i]) ? "yes" : "no",
                   corners ? sum / corners : 0.0, worst, leaning, corners);
    }
    D3Model_Free(&m);
}

void D3Model_Init(void)
{
    Cmd_AddCommand("d3model_normals", D3Model_Normals_f);
}
