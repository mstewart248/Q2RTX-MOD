/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2008 Andrey Nazarov

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

#include "sw.h"

//static float        sky_rotate;
//static vec3_t       sky_axis;

static int          r_skyframe;
static mface_t      r_skyfaces[6];
static cplane_t     r_skyplanes[6];
static mtexinfo_t   r_skytexinfo[6];
static mvertex_t    r_skyverts[8];
static medge_t      r_skyedges[12];
static msurfedge_t  r_skysurfedges[24];

// 3dstudio environment map names
static const char       r_skysidenames[6][3] = { "rt", "bk", "lf", "ft", "up", "dn" };
static const int        r_skysideimage[6] = { 5, 2, 4, 1, 0, 3 };

// I just copied this data from a box map...
static const int box_planes[12] = {
    2, -128, 0, -128, 2, 128, 1, 128, 0, 128, 1, -128
};
static const int box_surfedges[24] = {
    1, 2, 3, 4,  1, 5, 6, 7,  8, 9, 6, 10,  2, 7, 9, 11, 12, 3, 11, 8,  12, 10, 5, 4
};
static const int box_surfverts[24] = {
    0, 0, 0, 0,  1, 0, 0, 0,  0, 0, 1, 0,  1, 1, 1, 0,  0, 1, 1, 1,  1, 1, 1, 1
};
static const int box_edges[24] = {
    1, 2, 2, 3, 3, 4, 4, 1, 1, 5, 5, 6, 6, 2, 7, 8, 8, 6, 5, 7, 8, 3, 7, 4
};
static const int box_flags[6] = {
    0, 0, 1, 1, 1, 0
};
static const vec3_t box_axis[6][2] = {
    { {0, -1, 0}, { -1, 0, 0} },
    { {0, 1, 0}, {0, 0, -1} },
    { {0, -1, 0}, {1, 0, 0} },
    { {1, 0, 0}, {0, 0, -1} },
    { {0, -1, 0}, {0, 0, -1} },
    { { -1, 0, 0}, {0, 0, -1} }
};
static const vec3_t box_verts[8] = {
    { -1, -1, -1},
    { -1, 1, -1},
    {1, 1, -1},
    {1, -1, -1},
    { -1, -1, 1},
    { -1, 1, 1},
    {1, -1, 1},
    {1, 1, 1}
};

/*
================
R_InitSkyBox
================
*/
void R_InitSkyBox(void)
{
    int i;

    for (i = 0; i < 6; i++) {
        r_skyplanes[i].normal[box_planes[i * 2]] = 1;
        r_skyplanes[i].dist = box_planes[i * 2 + 1];

        VectorCopy(box_axis[i][0], r_skytexinfo[i].axis[0]);
        VectorCopy(box_axis[i][1], r_skytexinfo[i].axis[1]);

        r_skyfaces[i].plane = &r_skyplanes[i];
        r_skyfaces[i].drawflags = box_flags[i] | DSURF_SKY;
        r_skyfaces[i].numsurfedges = 4;
        r_skyfaces[i].firstsurfedge = &r_skysurfedges[i * 4];
        r_skyfaces[i].texinfo = &r_skytexinfo[i];
        r_skyfaces[i].texturemins[0] = -128;
        r_skyfaces[i].texturemins[1] = -128;
        r_skyfaces[i].extents[0] = 256;
        r_skyfaces[i].extents[1] = 256;
    }

    for (i = 0; i < 24; i++) {
        r_skysurfedges[i].edge = &r_skyedges[box_surfedges[i] - 1];
        r_skysurfedges[i].vert = box_surfverts[i];
    }

    for (i = 0; i < 12; i++) {
        r_skyedges[i].v[0] = &r_skyverts[box_edges[i * 2 + 0] - 1];
        r_skyedges[i].v[1] = &r_skyverts[box_edges[i * 2 + 1] - 1];
        r_skyedges[i].cachededgeoffset = 0;
    }
}

/*
================
R_EmitSkyBox
================
*/
void R_EmitSkyBox(void)
{
    int i, j;
    int oldkey;

    if (insubmodel)
        return;        // submodels should never have skies
    if (r_skyframe == r_framecount)
        return;        // already set this frame

    r_skyframe = r_framecount;

    // set the eight fake vertexes
    for (i = 0; i < 8; i++)
        for (j = 0; j < 3; j++)
            r_skyverts[i].point[j] = r_origin[j] + box_verts[i][j] * 128;

    // set the six fake planes
    for (i = 0; i < 6; i++)
        if (box_planes[i * 2 + 1] > 0)
            r_skyplanes[i].dist = r_origin[box_planes[i * 2]] + 128;
        else
            r_skyplanes[i].dist = r_origin[box_planes[i * 2]] - 128;

    // fix texture offsets
    for (i = 0; i < 6; i++) {
        r_skytexinfo[i].offset[0] = -DotProduct(r_origin, r_skytexinfo[i].axis[0]);
        r_skytexinfo[i].offset[1] = -DotProduct(r_origin, r_skytexinfo[i].axis[1]);
    }

    // emit the six faces
    oldkey = r_currentkey;
    r_currentkey = 0x7ffffff0;
    for (i = 0; i < 6; i++) {
        R_RenderFace(&r_skyfaces[i], 15);
    }
    r_currentkey = oldkey;  // bsp sorting order
}

/*
===============================================================================

QUAKE 1'S SKY (the arcade machine's Quake: client/arcade.c, Matt 2026-12-09:
"lets implement Quake1 on the arcade machine"). A Quake map's sky is one
texture of two layers of cloud - 256x128 in id's maps: its right half the
back one, solid; its left half the front one, colour 0 see-through - which
Quake's software renderer drew on every sky pixel by the pixel's direction, as
if on a flattened dome (d_sky.c D_Sky_uv_To_st: the direction's height
tripled, 6 x 63 texels across the unit circle), the back one drifting 8
texels a second and the front 16 (GLQuake's EmitSkyPolys the same).
precache.c CL_Q1Sky names it "%<texture>"; the box's faces are drawn so, in
its own colours (Quake's palette). A map naming a skybox of its own gives
its path ("id1/gfx/env/<sky>"): six faces, found where it says.

===============================================================================
*/

#define Q1SKY_SIZE      128     // a layer's side, as Quake's (SKYSIZE)
#define Q1SKY_MASK      (Q1SKY_SIZE - 1)
#define Q1SKY_STEP      16      // pixels between two directions worked out

static struct {
    bool        active;
    uint32_t    back[Q1SKY_SIZE * Q1SKY_SIZE];      // 0x00RRGGBB, as the 32-bit view's
    uint32_t    front[Q1SKY_SIZE * Q1SKY_SIZE];
    byte        back8[Q1SKY_SIZE * Q1SKY_SIZE];     // the 8-bit view's (R_Quantize)
    byte        front8[Q1SKY_SIZE * Q1SKY_SIZE];
    byte        clear[Q1SKY_SIZE * Q1SKY_SIZE];     // the front layer's see-through texels
    // this frame's (R_Q1SkyFrame): the threads drawing spans read them
    int         frame;
    vec3_t      vpn, vright, vup;
    float       xcenter, ycenter, xscaleinv, yscaleinv;
    float       back_scroll, front_scroll;
} q1sky;

// the texture's two layers, each resampled to Q1SKY_SIZE square
static bool R_Q1SkyLoad(const char *texture)
{
    int w, h;
    const byte *pix = BSP_Q1FindMiptex(texture, &w, &h);
    if (!pix || h < 1 || w < 2 * h) {
        Com_WPrintf("Quake 1 sky texture %s not found in the map\n", texture);
        return false;
    }

    byte *pal;
    const int len = FS_LoadFile("id1/gfx/palette.lmp", (void **)&pal);
    if (!pal)
        return false;
    if (len < 768) {
        FS_FreeFile(pal);
        return false;
    }

    const int half = w / 2;
    for (int y = 0; y < Q1SKY_SIZE; y++) {
        const int sy = y * h / Q1SKY_SIZE;
        for (int x = 0; x < Q1SKY_SIZE; x++) {
            const int sx = x * half / Q1SKY_SIZE, i = y * Q1SKY_SIZE + x;
            const byte b = pix[sy * w + half + sx], f = pix[sy * w + sx];
            q1sky.back[i] = (pal[b * 3] << 16) | (pal[b * 3 + 1] << 8) | pal[b * 3 + 2];
            q1sky.front[i] = (pal[f * 3] << 16) | (pal[f * 3 + 1] << 8) | pal[f * 3 + 2];
            q1sky.back8[i] = R_Quantize(pal[b * 3], pal[b * 3 + 1], pal[b * 3 + 2]);
            q1sky.front8[i] = R_Quantize(pal[f * 3], pal[f * 3 + 1], pal[f * 3 + 2]);
            q1sky.clear[i] = f == 0;
        }
    }
    FS_FreeFile(pal);
    return true;
}

bool R_Q1SkyActive(void)
{
    return q1sky.active;
}

// main thread, before this frame's sky spans are drawn
void R_Q1SkyFrame(void)
{
    if (q1sky.frame == r_framecount)
        return;
    q1sky.frame = r_framecount;
    VectorCopy(base_vpn, q1sky.vpn);
    VectorCopy(base_vright, q1sky.vright);
    VectorCopy(base_vup, q1sky.vup);
    q1sky.xcenter = r_refdef.xcenter;
    q1sky.ycenter = r_refdef.ycenter;
    q1sky.xscaleinv = r_refdef.xscaleinv;
    q1sky.yscaleinv = r_refdef.yscaleinv;
    // whole turns of both, so the drift stays small numbers
    const float t = fmodf(r_newrefdef.time, Q1SKY_SIZE);
    q1sky.back_scroll = t * 8.0f;
    q1sky.front_scroll = t * 16.0f;
}

// where the pixel at (u, v) looks, on the dome, in texels (before the drift)
static void R_Q1SkyAt(float u, float v, float *s, float *t)
{
    const float a = (u - q1sky.xcenter) * q1sky.xscaleinv;
    const float b = (q1sky.ycenter - v) * q1sky.yscaleinv;
    vec3_t d;
    for (int j = 0; j < 3; j++)
        d[j] = q1sky.vpn[j] + a * q1sky.vright[j] + b * q1sky.vup[j];
    d[2] *= 3.0f;
    const float len = sqrtf(DotProduct(d, d));
    const float k = 6.0f * (Q1SKY_SIZE / 2 - 1) / max(len, 1e-6f);
    *s = d[0] * k;
    *t = d[1] * k;
}

// any thread: spans of the sky
void D_DrawQ1SkySpans(espan_t *span)
{
    for (; span; span = span->pnext) {
        int u = span->u, count = span->count;
        const int v = span->v;
        byte *row = d_spantable[v];
        float s0, t0;
        R_Q1SkyAt(u, v, &s0, &t0);
        while (count > 0) {
            const int n = min(count, Q1SKY_STEP);
            float s1, t1;
            R_Q1SkyAt(u + n, v, &s1, &t1);
            // 16.16, the two layers' drift on
            int bs = (int)((s0 + q1sky.back_scroll) * 65536.0f), bt = (int)((t0 + q1sky.back_scroll) * 65536.0f);
            int fs = (int)((s0 + q1sky.front_scroll) * 65536.0f), ft = (int)((t0 + q1sky.front_scroll) * 65536.0f);
            const int ds = (int)((s1 - s0) * 65536.0f / n), dt = (int)((t1 - t0) * 65536.0f / n);
            for (int i = 0; i < n; i++, u++) {
                const int fi = ((ft >> 16) & Q1SKY_MASK) * Q1SKY_SIZE + ((fs >> 16) & Q1SKY_MASK);
                const int bi = ((bt >> 16) & Q1SKY_MASK) * Q1SKY_SIZE + ((bs >> 16) & Q1SKY_MASK);
                if (r_8bit)
                    row[u] = q1sky.clear[fi] ? q1sky.back8[bi] : q1sky.front8[fi];
                else
                    ((uint32_t *)row)[u] = q1sky.clear[fi] ? q1sky.back[bi] : q1sky.front[fi];
                bs += ds; bt += dt;
                fs += ds; ft += dt;
            }
            count -= n;
            s0 = s1;
            t0 = t1;
        }
    }
}

/*
============
R_SetSky
============
*/
void R_SetSky_SW(const char *name, float rotate, int autorotate, const vec3_t axis)
{
    int     i;
    char    path[MAX_QPATH];

//    sky_rotate = rotate;
//    VectorCopy(axis, sky_axis);

    q1sky.active = false;
    q1sky.frame = -1;
    if (name[0] == '%') {
        q1sky.active = R_Q1SkyLoad(name + 1);
        for (i = 0; i < 6; i++)
            r_skytexinfo[i].image = NULL;
        return;
    }

    for (i = 0; i < 6; i++) {
        // a path of its own (a Quake 1 map's skybox): the faces where it says
        if (strchr(name, '/'))
            Q_concat(path, sizeof(path), name, r_skysidenames[r_skysideimage[i]], ".tga");
        else
            Q_concat(path, sizeof(path), "env/", name, r_skysidenames[r_skysideimage[i]], ".tga");
        FS_NormalizePath(path);
        r_skytexinfo[i].image = IMG_Find(path, IT_SKY, IF_NONE);
    }
}

