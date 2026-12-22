/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2008 Andrey Nazarov
Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.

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

#ifndef BSP_H
#define BSP_H

#include "shared/list.h"
#include "common/error.h"
#include "system/hunk.h"
#include "format/bsp.h"

#if REF_SOFT
// mip levels the software renderer keeps of every wall texture and surface
#define MIPLEVELS   4
#endif

// maximum size of a PVS row, in bytes
#define VIS_MAX_BYTES   (MAX_MAP_LEAFS >> 3)

// take advantage of 64-bit systems
#define VIS_FAST_LONGS(bsp) \
    (((bsp)->visrowsize + sizeof(size_t) - 1) / sizeof(size_t))

typedef struct mtexinfo_s {  // used internally due to name len probs //ZOID
    csurface_t          c;
    // MAX_QPATH rather than the on-disk MAX_TEXNAME: a Quake III map names its
    // surfaces by shader path ("base_wall/c_met5_2" with "textures/" taken
    // off, or "../models/mapobjects/..."), and those run past 32 characters.
    // Twice that since 2026-12-17: a Doom 3 map's is "../doom3/<material>"
    // (bsp_d3.c), and mars_city1's loading platform under the crates,
    // "models/mapobjects/lab/loadingplatform/loadingplatformtex", came to 65 -
    // cut short, it found no material and drew nothing, though it still stood
    // there to walk on (Matt: "These boxes in mars city are floating").
    char                name[MAX_QPATH * 2];

#if USE_REF
    int                 radiance;
    vec3_t              axis[2];
    vec2_t              offset;
#if REF_VKPT
	struct pbr_material_s *material;
#endif
#if REF_GL || REF_SOFT
	struct image_s      *image; // used for texturing
#endif
#if REF_SOFT
    vec_t               mipadjust;  // texels per world unit, for mip selection
#endif
    int                 numframes;
    struct mtexinfo_s   *next; // used for animation
    // Quake 1: the first frame of the OTHER set ("+a.." for "+0..", and back),
    // which a brush entity whose frame is not 0 draws instead - a pressed
    // button, a toggled func_wall. NULL elsewhere (bsp_q1.c).
    struct mtexinfo_s   *alt;
#endif
} mtexinfo_t;

#if USE_REF
typedef struct {
    vec3_t      point;
} mvertex_t;

typedef struct {
    // indices into the bsp->basisvectors array
    uint32_t normal;
    uint32_t tangent;
    uint32_t bitangent;
} mbasis_t;

// A Quake III fog brush: its box, and its shader's "fogparms ( r g b ) distance"
typedef struct {
    vec3_t      mins, maxs;
    vec3_t      color;
    float       distance;       // how far in it turns opaque
} mfogvolume_t;

typedef struct {
    mvertex_t   *v[2];
#if REF_SOFT
    uintptr_t   cachededgeoffset;   // software renderer: edge emitted this frame
#endif
} medge_t;

typedef struct {
    medge_t     *edge;
    int         vert;
} msurfedge_t;

#define SURF_TRANS_MASK (SURF_TRANS33 | SURF_TRANS66)
#define SURF_COLOR_MASK (SURF_TRANS_MASK | SURF_WARP)
#define SURF_NOLM_MASK  (SURF_COLOR_MASK | SURF_FLOWING | SURF_SKY)

#define DSURF_PLANEBACK     1

// for lightmap block calculation
#define S_MAX(surf) ((surf)->lm_width ? (surf)->lm_width : ((surf)->extents[0] >> 4) + 1)
#define T_MAX(surf) ((surf)->lm_height ? (surf)->lm_height : ((surf)->extents[1] >> 4) + 1)

typedef struct mface_s {
    msurfedge_t     *firstsurfedge;
    int             numsurfedges;

    cplane_t        *plane;
    int             drawflags; // DSURF_PLANEBACK, etc

    byte            *lightmap;
    byte            styles[MAX_LIGHTMAPS];
    int             numstyles;
    // the lightmap's layers' styles, which the GL and software renderers
    // light it by: = styles, but a Quake 1 face's styles are the path
    // tracer's (bsp_q1.c q1_own_styles), its own lamps only
    byte            lmstyles[MAX_LIGHTMAPS];

    // a Doom 3 map's (bsp_d3.c light_pass): the light this face is the fixture
    // of, as bsp_t.d3lights index + 1 (0 none); it glows as that light is lit
    // now (LIVE LIGHTS, refdef_t.d3_lights)
    uint16_t        d3light;

    // BSPX DECOUPLED_LM, which is where the rerelease's maps keep all their
    // lighting: the lightmap's own size, and u = DotProduct(point, lm_axis[0])
    // + lm_axis[0][3] in luxels, one sample at each whole u from 0 to
    // lm_width - 1 (v likewise). lm_width 0 is the classic mapping, a luxel
    // per 16 texinfo units from texturemins.
    int             lm_width, lm_height;
    float           lm_axis[2][4];

    mtexinfo_t      *texinfo;
    int             texturemins[2];
    int             extents[2];

    // Quake III maps (bsp_q3.c): every face is one triangle carrying its own
    // texture mapping, because Quake III stores a UV per vertex instead of
    // texinfo axes. u = DotProduct(point, uv_axis[0]) + uv_axis[0][3], in
    // 0..1 units of the image (v likewise) - not texels, so the renderer does
    // not divide by the image size. texinfo->axis is unused when uv_mapped.
    bool            uv_mapped;
    float           uv_axis[2][4];

#if REF_GL
    int             texnum[2];
    int             statebits;
    int             firstvert;
    int             light_s, light_t;
    float           stylecache[MAX_LIGHTMAPS];
#endif
#if REF_SOFT
    struct surfcache_s    *cachespots[MIPLEVELS]; // surface generation data
    // The lightmap on the classic 16-texel grid from texturemins, which is
    // the only layout the surface cache builds from. Same as `lightmap` for
    // a classic face; resampled from it for a DECOUPLED_LM one.
    byte            *sw_lightmap;
#endif

    int             firstbasis;

    int             drawframe;

    int             dlightframe;
    int             dlightbits;
    struct mface_s  *next;
} mface_t;
#endif

typedef struct mnode_s {
    /* ======> */
    cplane_t            *plane;     // never NULL to differentiate from leafs
#if USE_REF
    vec3_t              mins;
    vec3_t              maxs;

    int                 visframe;
#endif
    struct mnode_s      *parent;
    /* <====== */

    struct mnode_s      *children[2];

#if USE_REF
    int                 numfaces;
    mface_t             *firstface;
#endif
} mnode_t;

typedef struct {
    cplane_t            *plane;
    mtexinfo_t          *texinfo;
} mbrushside_t;

typedef struct {
    int                 contents;
    int                 numsides;
    mbrushside_t        *firstbrushside;
    int                 checkcount;        // to avoid repeated testings
} mbrush_t;

typedef struct {
    /* ======> */
    cplane_t            *plane;     // always NULL to differentiate from nodes
#if USE_REF
    vec3_t              mins;
    vec3_t              maxs;

    int                 visframe;
#endif
    struct mnode_s      *parent;
    /* <====== */

    int             contents;
    int             cluster;
    int             area;
    mbrush_t        **firstleafbrush;
    int             numleafbrushes;

    // Quake III maps (bsp_q3.c). A Quake III leaf has no contents of its own -
    // detail brushes do not split the tree, so one leaf can be part water,
    // part solid and part air - and its point contents come from testing the
    // point against the leaf's brushes (pointtest). `contents` is then only
    // the best single answer for the whole leaf (solid for an opaque leaf, a
    // liquid when the leaf's centre is in one), which is what the renderer's
    // leaf-level checks want. brushcontents is every contents bit any listed
    // brush has, for the trace code's "can anything here stop me" early-out.
    // Zero for a Quake II map, where `contents` already answers both.
    int             brushcontents;
    bool            pointtest;
#if USE_REF
    mface_t         **firstleafface;
    int             numleaffaces;
#endif
#if REF_SOFT
    unsigned        key;    // software renderer: BSP order, for sorting bmodels
#endif
} mleaf_t;

typedef struct {
    unsigned    portalnum;
    unsigned    otherarea;
} mareaportal_t;

typedef struct {
    int             numareaportals;
    mareaportal_t   *firstareaportal;
    int             floodvalid;
} marea_t;

typedef struct mmodel_s {
#if USE_REF
    /* ======> */
    int             type;
    /* <====== */
#endif
    vec3_t          mins, maxs;
    vec3_t          origin;        // for sounds or lights
    mnode_t         *headnode;

#if USE_REF
    float           radius;

    int             numfaces;
    mface_t         *firstface;

#if USE_REF == REF_GL
    int             drawframe;
#endif
#endif
} mmodel_t;

/*
QUAKE 1 MAPS (bsp_q1.c). Quake collides through precomputed clipping hulls:
the draw tree for points (hull 0), and two clipnode trees the compiler made
with every brush - "clip" brushes included, which the draw tree never sees -
already grown by a player-sized box (hull 1) and a shambler-sized one (hull
2). A box trace picks a hull by the box's width, as Quake does, and runs the
point through it (BSP_Q1BoxTrace, called from cmodel.c for a Quake 1
model's headnode).
*/
#define Q1_MAX_HULLS        4

// Quake 1's contents numbers, as its leaves and clipnodes store them
#define Q1_CONTENTS_EMPTY   -1
#define Q1_CONTENTS_SOLID   -2
#define Q1_CONTENTS_WATER   -3
#define Q1_CONTENTS_SLIME   -4
#define Q1_CONTENTS_LAVA    -5
#define Q1_CONTENTS_SKY     -6

typedef struct {
    int         planenum;
    int         children[2];    // >= 0 a clipnode, < 0 Quake 1 contents
} mclipnode_t;

typedef struct {
    mclipnode_t *clipnodes;
    int         firstclipnode;
    int         lastclipnode;
    vec3_t      clip_mins, clip_maxs;
} mhull_t;

typedef struct {
    char        name[32];       // the texinfo spelling: lower case, '*' -> '#'
    int         width, height;
    int         offset;         // of the first mip's pixels in q1bsp_t.texdata
} mq1miptex_t;

typedef struct q1bsp_s {
    int             version;        // 29, or the BSP2 / 2PSB ident
    int             numclipnodes;   // the map's, then hull 0's made from the nodes
    mclipnode_t     *clipnodes;
    int             hull0;          // where hull 0's begin in clipnodes
    mhull_t         (*hulls)[Q1_MAX_HULLS];     // per model
    int             *node_model;    // per node: the model it heads, else -1
    signed char     *leafcontents;  // per mleaf_t: Quake 1 contents
    int             numvisleafs;    // leafs 1..numvisleafs have clusters
    int             leafspercluster;    // leaf i is in cluster (i - 1) / this
    int             nummiptex;
    mq1miptex_t     *miptex;
    byte            *texdata;
    int             texdatalen;
} q1bsp_t;

typedef struct bsp_s {
    list_t      entry;
    int         refcount;

    unsigned    checksum;

    memhunk_t   hunk;

    int             numbrushsides;
    mbrushside_t    *brushsides;

    int             numtexinfo;
    mtexinfo_t      *texinfo;

    int             numplanes;
    cplane_t        *planes;

    int             numnodes;
    mnode_t         *nodes;

    int             numleafs;
    mleaf_t         *leafs;

    int             numleafbrushes;
    mbrush_t        **leafbrushes;

    int             nummodels;
    mmodel_t        *models;

    int             numbrushes;
    mbrush_t        *brushes;

    int             numvisibility;
    int             visrowsize;
    dvis_t          *vis;

    int             numentitychars;
    char            *entitystring;

    int             numareas;
    marea_t         *areas;

    int             lastareaportal; // largest portal number used
    int             numareaportals; // size of the array below
    mareaportal_t   *areaportals;

#if USE_REF
    int             numfaces;
    mface_t         *faces;

    int             numleaffaces;
    mface_t         **leaffaces;

    int             numlightmapbytes;
    byte            *lightmap;

    int             numvertices;
    mvertex_t       *vertices;

    int             numedges;
    medge_t         *edges;

    int             numsurfedges;
    msurfedge_t     *surfedges;

    int             numbasisvectors;
    vec3_t          *basisvectors;

    int             numbases;
    mbasis_t        *bases;

    // Quake III maps (bsp_q3.c): each face corner's vertex alpha, 0..255,
    // indexed as the bases (firstbasis + corner) - alphaGen vertex. NULL for
    // the rest.
    byte            *corner_alpha;

    // Quake III fog brushes (bsp_q3.c) - a box of the map's own coloured fog
    int             numfogvolumes;
    mfogvolume_t    *fogvolumes;
#endif

	byte            *pvs_matrix;
	byte            *pvs2_matrix;
	bool            pvs_patched;

    bool            extended;
    bool            q3;             // transcoded from a Quake III IBSP 46 (bsp_q3.c)
    bool            q1;             // transcoded from a Quake 1 BSP 29 / BSP2 (bsp_q1.c)
    q1bsp_t         *q1d;           // its clip hulls and textures
    bool            d3;             // a Doom 3 map's .proc, for drawing (bsp_d3.c)
    bool            d3_arcade_quake;    // baked without the arcade move list (BSP_D3ArcadeQuake)
    // Doom 3's flickers, as light styles on the faces that glow with them
    // (bsp_d3.c): the client sets each style every frame from the material
    // (client effects.c, common/d3material.c D3Material_Level / full)
    int             numd3styles;
    struct bspd3style_s *d3styles;
    // the lights whose style reads their sound (bspd3style_t.sound)
    int             numd3soundlights;
    struct bspd3soundlight_s *d3soundlights;
    // the .map's lights (bspd3light_t)
    int             numd3lights;
    struct bspd3light_s *d3lights;
    // When Doom 3's own game runs (d3_game 1, client/doom3.c), it draws what
    // moves: each brush entity it moves is an inline model "*1".. here, by its
    // .proc model's name (d3modelnames[n], [0] the world's ""), and the model
    // files baked into the world where they stand are listed so the client
    // leaves the game's copies out (d3baked)
    bool            d3game;
    char            (*d3modelnames)[MAX_QPATH * 2];
    int             numd3baked;
    struct bspd3baked_s *d3baked;
    // the GUI screens: surfaces the engine draws a GUI on, each with a
    // material of its own (d3guis[k] is "<material>@k", D3Material_GuiSlot)
    int             numd3guis;
    struct bspd3gui_s *d3guis;
    // the faces baked from a model file (.lwo, .ase) where an entity stands:
    // per face, the file and its triangle there (d3facesrc, NULL when none
    // is), so a split face (.mat split_faces, 'mat split_face_emissive')
    // reaches a baked desk lamp as it does a drawn one
    int             numd3filemodels;
    char            (*d3filemodels)[MAX_QPATH * 2];    // "doom3/models/.../desklamp.lwo", lower case
    struct bspd3facesrc_s *d3facesrc;                 // numfaces

	// WARNING: the 'name' string is actually longer than this, and the bsp_t structure is allocated larger than sizeof(bsp_t) in BSP_Load
    char            name[1];
} bsp_t;

int BSP_Load(const char *name, bsp_t **bsp_p);
void BSP_Free(bsp_t *bsp);

// bsp_q3.c: fills `bsp` (name, refcount and checksum already set, hunk not yet
// begun) from a whole Quake III .bsp file. BSP_Load calls it for IBSP 46 and
// does the validation and PVS work that follows for either format.
int BSP_LoadQ3(bsp_t *bsp, const byte *buf, size_t filelen);
void BSP_Q3_Init(void);

// A Doom 3 flicker: light style `style` is D3Material_Level(material, time,
// parms) / full - the glow's own expression, or the expression of the light
// (lights/...) the glow belongs to, with that light entity's shaderParms.
// `full` is the level the surface is drawn at still: a glow's own average
// (its still colour reads its tables at their averages), a light's peak (the
// fixture's glow is the light full on).
#define BSP_D3_FIRST_STYLE  12      // 0-11 are Quake II's, set by its worldspawn
#define BSP_D3_LAST_STYLE   62      // 63 the game's test style; 6 bits in the renderer
typedef struct bspd3style_s {
    int         style;
    char        material[MAX_QPATH * 2];    // "doom3/lights/...", for D3Material_Find
    float       parms[12];
    float       full;
    // it reads its light's "sound" (d3material_t.anim_sound): how loud the
    // sound of the nearest of its lights (bspd3soundlight_t) is now, as the
    // engine hears it (client doom3.c CL_D3_StyleSound)
    bool        sound;
    // not a flicker: the glows seen only in spectrum N's light (d3material_t.
    // spectrum), as lit as the engine's lights of that spectrum are now
    // (client doom3.c CL_D3_SpectrumLevel); material and parms unused
    int         spectrum;
    // the fixtures of lights the game changes (bsp_d3.c SCRIPTED LIGHTS): as
    // lit as the brightest of its lights (bspd3light_t.style) is now against
    // its _color - off, fading, broken - times its flicker as above
    bool        scripted;
} bspd3style_t;

// a light of the .map (bsp_t.d3lights): what the client knows it by in the
// engine's list of the world's lights as they are now (d3e_world_light_t,
// matched by where it stands)
#define BSP_D3LIGHT_START_OFF   1
#define BSP_D3LIGHT_BOUND       2       // rides another entity ("bind")
#define BSP_D3LIGHT_SCRIPTED    4       // the game changes it (bsp_d3.c light_changers)
#define BSP_D3LIGHT_OWN_FLICKER 8       // its fixture flickers by its own material
#define BSP_D3LIGHT_FIXTURE     16      // faces stand for it (mface_t.d3light)
#define BSP_D3LIGHT_GLOBAL      64      // its material reads the global shader parms: a map's power (client/doom3.c THE POWER)
#define BSP_D3LIGHT_ON_LAMP     32      // BOUND to a swinging fixture or a desk lamp (bsp_d3.c LAMPS LIGHT THEMSELVES)
// how many a map's faces can name (mface_t.d3light): vkpt's MAX_D3_LIGHTS
#define BSP_D3_MAX_LIVE_LIGHTS  2048
typedef struct bspd3light_s {
    vec3_t      origin;
    float       spawn;                  // its _color's brightest channel (at least 1/255)
    vec3_t      colour;                 // its _color: what it is lit to at spawn
    // its material's flicker: the client's level is the engine's shade over its
    // colour times this (its _color's brightest channel over its material's
    // peak at that colour), so the flicker's peak is 1; 0 it holds still
    float       flicker;
    int         style;                  // the scripted style of its fixture, 0 none
    int         flags;                  // BSP_D3LIGHT_*
    char        material[64];           // "lights/roundfire2", lower case
    // lights standing where it does share one fixture (bsp_d3.c SHARED
    // FIXTURES): the slot its faces name (mface_t.d3light), after the map's
    // lights - their colours now summed, against the brightest one's _color
    // (client/doom3.c d3sl_shares); 0 none
    int         share;
    // the light entity: its name, and where it stood as the map started -
    // its origin and axis (rows) - so one that rides something (BOUND) is
    // followed where the game moves it (client/doom3.c LIGHTS THAT RIDE)
    char        name[64];
    vec3_t      ent_origin;
    vec3_t      ent_axis[3];
    // the particle system of the func_emitter nearest where it shines from,
    // if one is near ("firejet", lower case, "" none): a fire jet's lamp
    // (client/doom3.c FIRE JETS' LAMPS)
    char        emitter[32];
} bspd3light_t;

// a light whose style reads its sound: where it stands (its entity's origin,
// as Doom 3's renderLight_t has it - d3e_light_sound_t)
typedef struct bspd3soundlight_s {
    int         style;
    vec3_t      origin;
} bspd3soundlight_t;

// a model file the map loader baked into the world (bsp_t.d3baked)
typedef struct bspd3baked_s {
    char        model[MAX_QPATH * 2];       // as the .map names it, lower case, '/'
    vec3_t      origin;
} bspd3baked_t;

// where a face came from, if a model file baked into the world (bsp_t.d3facesrc)
typedef struct bspd3facesrc_s {
    uint32_t    model;      // bsp_t.d3filemodels index + 1, 0 not from a model file
    int32_t     tri;        // its triangle in the file, in D3Model_Load's order
} bspd3facesrc_t;

// a GUI screen (bsp_t.d3guis): what the client knows the engine's GUI by
// (inc/doom3/d3engine.h d3e_gui_t) - the material, and where the surface is:
// in the world for one baked into it (model ""), else in the space of the
// brush model the game moves (model = its .proc model's name)
typedef struct bspd3gui_s {
    char        model[MAX_QPATH * 2];
    char        material[MAX_QPATH * 2];    // "textures/common/entitygui", lower case
    vec3_t      center;                     // the middle of its bounds
    // the plane it lies in (its first triangle's, either way up) and half its
    // bounds' diagonal, in the same space as the centre: the arcade machine's
    // screen is clicked by aiming at it (client/arcade.c, doom3.c)
    vec3_t      normal;
    float       radius;
} bspd3gui_t;

// bsp_d3.c: a Doom 3 map - the .proc files.c gives for "maps/d3/<map>.bsp"
// ("maps/d3xp/..." for Resurrection of Evil), with the entities from its .map.
bool BSP_IsD3Header(const byte *buf, size_t filelen);
int BSP_LoadD3(bsp_t *bsp, const byte *buf, size_t filelen);
bool BSP_D3ArcadeQuake(const char *name);

// bsp_q1.c: the same for a Quake 1 map. BSP_IsQ1Header says whether the
// file's first four bytes name one (version 29, "BSP2" or "2PSB").
bool BSP_IsQ1Header(const byte *buf, size_t filelen);
int BSP_LoadQ1(bsp_t *bsp, const byte *buf, size_t filelen, const byte *lit, size_t litlen);

// The Quake 1 map whose model `headnode` heads, and which model - so the
// trace functions can use its clip hulls. NULL for everything else, which is
// every Quake II and Quake III map and the box headnode (bsp.c).
bsp_t *BSP_Q1ForHeadnode(const mnode_t *headnode, int *model);
void BSP_Q1BoxTrace(trace_t *trace, bsp_t *bsp, int model,
                    const vec3_t start, const vec3_t end,
                    const vec3_t mins, const vec3_t maxs, int brushmask);
// Quake 1 contents at `p` in the world (point hull), for Quake's own game code
int BSP_Q1PointContents(bsp_t *bsp, const vec3_t p);
// A Quake 1 map's wall texture, as 8-bit palette indices: the first mip of
// the miptex `name` ("q1/..." texinfo spelling without the prefix), from the
// most recently loaded Quake 1 map that has it. NULL when none does.
const byte *BSP_Q1FindMiptex(const char *name, int *width, int *height);
// the same from one map (bsp_q1.c); BSP_Q1FindMiptex searches the loaded ones
const byte *BSP_Q1MiptexFrom(const bsp_t *bsp, const char *name, int *width, int *height);
int BSP_Q1ContentsToQ2(int q1);
const char *BSP_GetError(void);

#if USE_REF
typedef struct {
    mface_t     *surf;
    cplane_t    plane;
    int         s, t;
    float       fraction;
} lightpoint_t;

void BSP_LightPoint(lightpoint_t *point, const vec3_t start, const vec3_t end, mnode_t *headnode);
void BSP_TransformedLightPoint(lightpoint_t *point, const vec3_t start, const vec3_t end,
                               mnode_t *headnode, const vec3_t origin, const vec3_t angles);
#endif

byte *BSP_ClusterVis(bsp_t *bsp, byte *mask, int cluster, int vis);
mleaf_t *BSP_PointLeaf(mnode_t *node, const vec3_t p);
mmodel_t *BSP_InlineModel(bsp_t *bsp, const char *name);

byte* BSP_GetPvs(bsp_t *bsp, int cluster);
byte* BSP_GetPvs2(bsp_t *bsp, int cluster);

bool BSP_SavePatchedPVS(bsp_t *bsp);

void BSP_Init(void);

#endif // BSP_H
