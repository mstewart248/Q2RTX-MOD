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
// bsp_d3.c -- a Doom 3 map, drawn by the path tracers as a Quake II bsp_t
//
// Written from the file formats, not from Doom 3's source: this file is part
// of the engine, which stays "GPL v2 or later" (Doom 3's own code is GPL v3
// and lives only in its own library - see the Doom 3 notes in files.c).
//
// A Doom 3 map is three files under maps/game/: <map>.proc (what is drawn),
// <map>.cm (collision) and <map>.map (the entities, brushes and all). "map
// d3/<map>" loads base's, "map d3xp/<map>" Resurrection of Evil's: files.c
// answers "maps/d3/<map>.bsp" with the .proc, and the .map is read here.
//
// This is the map viewer (step 1 of the Doom 3 plan): the world as the path
// tracer draws it, flown through with noclip. Doom 3's game code - which
// does its own collision, entities and everything else - is a later step and
// does not run here. So:
//
//  * Drawing. The .proc's areas ("_area<N>" models) are triangle lists with a
//    UV and a normal per vertex. Every triangle becomes one mface_t carrying
//    its own UV mapping (mface_t.uv_axis), as Quake III maps do (bsp_q3.c).
//    Brush entities (func_static, doors, movers...) have their own .proc
//    model in their own space; each is placed where its entity stands
//    ("origin", "rotation"/"angle") and drawn as part of the world. So is
//    every entity whose "model" is a model file (.lwo, .ase: d3model.c) -
//    the doors, frames, consoles, props and much of the outdoors - with its
//    "skin" swapping materials. Hidden ("hide") ones wait for the game.
//
//  * Materials. A surface names a Doom 3 material ("textures/base_wall/
//    lfwall13f3"); its texinfo is "../doom3/<material>" (or "../d3xp/..."),
//    which the renderers turn into "doom3/<material>.wal" - a name no other
//    game has, which vkpt/material.c reads as a Doom 3 material.
//
//  * The tree. The .proc's "nodes" are Doom 3's area BSP: a child of 0 is
//    solid, a negative child is an area. Each child that is not a node
//    becomes a leaf of its own (Quake II code walks parents); the areas are
//    the clusters.
//
//  * Vis. Doom 3 keeps no PVS - its renderer flows through the area portals
//    every frame. One is made here the same way, once, at load (build_vis):
//    an area sees another when some line passes through the portals between
//    them. The path tracer's light lists are built from it.
//
//  * Collision. None: there are no brushes, and the viewer flies (the game
//    puts the player in noclip on a Doom 3 map).
//
#include "shared/shared.h"
#include "common/bsp.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/d3material.h"
#include "common/d3model.h"
#include "common/files.h"
#include "common/math.h"
#include "common/utils.h"
#include "common/zone.h"
#include "system/hunk.h"
#include <float.h>

extern mtexinfo_t nulltexinfo;

#define D3_PROC_IDENT       "mapProcFile003"
#define D3_MAX_WINDING      64      // portal points after clipping
#define D3_MAX_FLOW_DEPTH   48
#define D3_FLOW_BUDGET      4000000 // recursion steps per source area

/*
===============================================================================

SCRATCH

===============================================================================
*/

typedef struct {
    void    *data;
    int     count;
    int     alloc;
    size_t  elem;
} d3array_t;

static void *array_push(d3array_t *a)
{
    if (a->count == a->alloc) {
        a->alloc = a->alloc ? a->alloc * 2 : 1024;
        a->data = Z_Realloc(a->data, a->alloc * a->elem);
    }
    return (byte *)a->data + (size_t)(a->count++) * a->elem;
}

static void array_free(d3array_t *a)
{
    Z_Free(a->data);
    memset(a, 0, sizeof(*a));
}

#define ARRAY(type) { NULL, 0, 0, sizeof(type) }
#define ARRAY_AT(a, type, i) (((type *)(a).data)[i])

typedef struct {
    vec3_t  xyz;
    vec2_t  st;
    vec3_t  normal;
} d3vert_t;

typedef struct {
    d3vert_t v[3];
    int     material;
    int     ent;                // the entity it came with (d3load_t.ents), -1 the world's
    int     surf;               // the .proc surface it came from (d3load_t.surfs), -1 a model file's
    int     filemodel;          // a model file's: d3load_t.filemodels index + 1, else 0 (bsp_t.d3facesrc)
    int     filetri;            // ...and its triangle in the file (D3Model_Load's order)
} d3tri_t;

typedef struct {
    int     material;
    int     firstvert, numverts;
    int     firstindex, numindexes;
} d3surf_t;

typedef struct {
    char    name[MAX_QPATH * 2];
    int     firstsurf, numsurfs;
} d3model_t;

typedef struct {
    int     numpoints, firstpoint;
    int     area[2];            // positive side, negative side
} d3iap_t;

typedef struct {
    float   plane[4];           // a b c d: a*x + b*y + c*z + d = 0
    int     children[2];        // > 0 node, 0 solid, < 0 area -1-child
} d3node_t;

typedef struct {
    char    name[MAX_QPATH * 2];
    char    model[MAX_QPATH * 2];
    char    classname[MAX_QPATH];
    char    skin[MAX_QPATH * 2];
    vec3_t  origin;
    vec3_t  axis[3];            // rows: the model's x, y, z in the world
    float   angle;
    bool    has_angle;
    bool    hide;               // "hide": shown later by the game
    bool    hide_key;           // any "hide" key, "0" too: the game shows and hides it when triggered
    bool    inlined;            // "inline": dmap put it in the areas already
    bool    bound;              // "bind": rides another entity
    char    bind[64];           // ... the one it rides: its name
    bool    script_moved;       // the map's script moves, shows, hides or recolours it (SCRIPT-MOVED)
    bool    script_carried;     // ... moves it: binds it, moves or turns it

    // its shader parms: "_color" is 0-2, "shaderParm<N>" any - what a
    // material's parm<N> reads (1 1 1 1, then 0, unset)
    float   parms[12];

    // a light's (classname "light")
    char    texture[MAX_QPATH * 2]; // its material, "" = lights/squarelight1 (light_material)
    vec3_t  light_radius;       // half its box, default 300 all round
    vec3_t  light_center;       // where in it the light comes from, from its origin
    vec3_t  light_origin;       // "light_origin": where the light is, a light with a model
    bool    has_light_origin;
    bool    start_off;
    bool    fixture;            // a glowing surface stands for it (light_pass)
    bool    sound_noted;        // in d3load_t.soundlights (note_sound_light)
    bool    breakable;          // "health" or "break": the player can break it
    int     scripted_style;     // its fixture's scripted style (light_pass), 0 none
    bool    scripted;           // the game changes it (light_changers)
    bool    own_flicker;        // a fixture of it flickers by its own material
    int     live;               // bsp_t.d3lights index + 1 (light_pass), 0 none
} d3ent_t;

// who can change a light (SCRIPTED LIGHTS): an entity that targets it ("ent:"
// and its name), or a function of the map's script that names it ("fn:")
typedef struct {
    uint32_t    target;         // d3_name_hash("", the light's name)
    uint32_t    source;         // d3_name_hash("ent:" / "fn:", who)
} d3link_t;

// a string of the map's script, and the function it is in: an entity's name,
// or the start of names it numbers - sys.getEntity ( "comm_light_" + j )
typedef struct {
    char        text[64];       // lower case
    uint32_t    source;         // d3_name_hash("fn:", the function)
} d3scriptstr_t;

// entities the script changes by a name it puts together (SCRIPT-MOVED):
// getEntity( "dl_" + i + "_a" ) - its start, a number, its end
typedef struct {
    char    start[48], end[16];
    bool    numbered;
    int     how;                // script_changes
} d3scriptname_t;

typedef struct {
    int     n;
    vec3_t  p[D3_MAX_WINDING];
} winding_t;

// a portal as seen from one of its areas: its normal points away from it
typedef struct {
    int         from, to;
    winding_t   w;
    vec3_t      normal;
    float       dist;
} d3portal_t;

typedef struct {
    // the .proc
    const char  *text, *end;
    d3array_t   verts;          // d3vert_t
    d3array_t   indexes;        // int
    d3array_t   surfs;          // d3surf_t
    d3array_t   models;         // d3model_t
    d3array_t   iaps;           // d3iap_t
    d3array_t   iappoints;      // vec3_t
    d3array_t   nodes;          // d3node_t
    int         numareas;

    // material names, each once
    char        **materials;
    int         nummaterials, allocmaterials;
    int         *mathash;       // MAT_HASH buckets: material index + 1
    int         *matnext;

    // the .map
    d3array_t   ents;           // d3ent_t
    char        **skintexts;    // the .skin files, read when an entity has a skin
    int         numskintexts;
    bool        skinsloaded;
    char        **deftexts;     // the .def files, read when an entity's model is a declaration
    int         numdeftexts;
    bool        defsloaded;
    d3array_t   decls;          // d3decl_t: their entityDefs and models
    int         *declhash;      // DECL_HASH buckets: decl index + 1
    int         *declnext;
    bool        have_start;
    vec3_t      start_origin;
    float       start_angle;

    // Doom 3's own game runs (d3_game 1): it draws what moves (engine_draws)
    bool        game_mode;
    bool        arcade_quake;   // THE ARCADE MACHINE's move list left out (arcade_sticker)

    // what is drawn
    d3array_t   tris;           // d3tri_t
    // the game's brush models, after the world's triangles: tris from
    // firstsubtri on, in their own model space, one run per submodel
    int         firstsubtri;
    int         numsubs;
    int         *subfirst, *subcount;
    char        (*subname)[MAX_QPATH * 2];
    int         *subent;        // the entity it stands for (ents index): where it is in the world
    // per material of theirs (the first nummodealt): its copy in mode 1 + 1, 0
    // for none, -1 for checked and none (BRUSH MODELS IN A MODE)
    int         *modealt;
    int         nummodealt;
    // the model files baked where they stand
    d3array_t   baked;          // bspd3baked_t
    d3array_t   filemodels;     // char[MAX_QPATH * 2]: the model files baked (d3tri_t.filemodel)
    // the GUI screens (gui_pass)
    d3array_t   guis;           // bspd3gui_t
    vec3_t      *areamins, *areamaxs;

    // Doom 3's flickers as light styles (light_pass): per triangle its style,
    // 0 none; the styles, BSP_D3_FIRST_STYLE on
    byte        *tristyle;
    // per triangle the light it is the fixture of (LIVE LIGHTS): d3lights
    // index + 1, 0 none
    uint16_t    *trilight;
    // per triangle the light (light_pass's index) a piece of a fixture is
    // the fixture of (SPLIT FIXTURES), -1 its nearest; NULL none were cut
    int         *tripin;
    bspd3style_t styles[BSP_D3_LAST_STYLE - BSP_D3_FIRST_STYLE + 1];
    bool        stylefill[BSP_D3_LAST_STYLE - BSP_D3_FIRST_STYLE + 1];  // a fill light's
    bool        styleown[BSP_D3_LAST_STYLE - BSP_D3_FIRST_STYLE + 1];   // a glow's own
    int         numstyles;
    int         numfill;        // lights written as the game's fill lights
    d3array_t   soundlights;    // bspd3soundlight_t: the lights a style hears
    d3array_t   links;          // d3link_t: who changes which light (SCRIPTED LIGHTS)
    d3array_t   scriptstrs;     // d3scriptstr_t: the script's strings (SCRIPTED LIGHTS)
    int         darkstyle;      // A LAMP ITS MAPPER PUT OUT: its style, 0 none yet
    d3array_t   scriptnames;    // d3scriptname_t: and by a name put together
    d3array_t   scriptmoved;    // uint32_t d3_name_hash("", name): what the script moves (SCRIPT-MOVED)
    char        scriptns[4][MAX_QPATH];    // worldspawn's "call" "<ns>::main": the map script's namespaces (read_map_scripts)
    int         numscriptns;
    d3array_t   outlights;      // bspd3light_t: the .map's lights, for the client

    // the tree, as it will be laid out
    int         numoutleafs;
    int         *leafarea;      // per output leaf: area, or -1 solid

    // vis
    int         visrowsize;
    byte        *viscompressed;
    int         viscompressedlen;

    // welded geometry
    vec3_t      *weldverts;     int numweldverts;
    int         (*edges)[2];    int numedges;
    int         *surfedgeedge;
    byte        *surfedgevert;

    // the entity string handed to the game
    char        *entstring;
    size_t      entlen;
} d3load_t;

#define MAT_HASH    4096
#define DECL_HASH   4096

// an entityDef or model declaration in the .def files
typedef struct {
    char        name[MAX_QPATH * 2];    // lower case
    bool        entity;                 // entityDef; else a model
    const char  *body, *end;            // inside its braces
} d3decl_t;

static void free_load(d3load_t *L)
{
    array_free(&L->verts);
    array_free(&L->indexes);
    array_free(&L->surfs);
    array_free(&L->models);
    array_free(&L->iaps);
    array_free(&L->iappoints);
    array_free(&L->nodes);
    array_free(&L->ents);
    for (int i = 0; i < L->numskintexts; i++)
        FS_FreeFile(L->skintexts[i]);
    Z_Free(L->skintexts);
    for (int i = 0; i < L->numdeftexts; i++)
        FS_FreeFile(L->deftexts[i]);
    Z_Free(L->deftexts);
    array_free(&L->decls);
    Z_Free(L->declhash);
    Z_Free(L->declnext);
    Z_Free(L->tristyle);
    Z_Free(L->trilight);
    Z_Free(L->tripin);
    array_free(&L->tris);
    Z_Free(L->subfirst);
    Z_Free(L->subcount);
    Z_Free(L->subname);
    Z_Free(L->subent);
    Z_Free(L->modealt);
    array_free(&L->baked);
    array_free(&L->filemodels);
    array_free(&L->guis);
    array_free(&L->soundlights);
    array_free(&L->links);
    array_free(&L->scriptstrs);
    array_free(&L->scriptmoved);
    array_free(&L->scriptnames);
    array_free(&L->outlights);
    for (int i = 0; i < L->nummaterials; i++)
        Z_Free(L->materials[i]);
    Z_Free(L->materials);
    Z_Free(L->mathash);
    Z_Free(L->matnext);
    Z_Free(L->areamins);
    Z_Free(L->areamaxs);
    Z_Free(L->leafarea);
    Z_Free(L->viscompressed);
    Z_Free(L->weldverts);
    Z_Free(L->edges);
    Z_Free(L->surfedgeedge);
    Z_Free(L->surfedgevert);
    Z_Free(L->entstring);
}

/*
===============================================================================

TEXT

Doom 3's text files: "quoted strings", ( ) { } as tokens of their own, words
and numbers between whitespace, block and line comments.

===============================================================================
*/

typedef struct {
    const char  *p, *end;
    char        tok[MAX_QPATH * 4];
    bool        quoted;
} lex_t;

static void lex_skip(lex_t *x)
{
    while (x->p < x->end) {
        char c = *x->p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            x->p++;
        } else if (c == '/' && x->p + 1 < x->end && x->p[1] == '*') {
            const char *e = x->p + 2;
            while (e + 1 < x->end && !(e[0] == '*' && e[1] == '/'))
                e++;
            x->p = (e + 1 < x->end) ? e + 2 : x->end;
        } else if (c == '/' && x->p + 1 < x->end && x->p[1] == '/') {
            while (x->p < x->end && *x->p != '\n')
                x->p++;
        } else {
            break;
        }
    }
}

// the next token in x->tok; false at the end
static bool lex_next(lex_t *x)
{
    size_t len = 0;

    lex_skip(x);
    x->quoted = false;
    x->tok[0] = 0;
    if (x->p >= x->end)
        return false;

    char c = *x->p;
    if (c == '"') {
        x->quoted = true;
        x->p++;
        while (x->p < x->end && *x->p != '"') {
            if (len + 1 < sizeof(x->tok))
                x->tok[len++] = *x->p;
            x->p++;
        }
        if (x->p < x->end)
            x->p++;
    } else if (c == '(' || c == ')' || c == '{' || c == '}') {
        x->tok[len++] = c;
        x->p++;
    } else {
        while (x->p < x->end) {
            c = *x->p;
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '(' || c == ')' ||
                c == '{' || c == '}' || c == '"')
                break;
            if (c == '/' && x->p + 1 < x->end && (x->p[1] == '*' || x->p[1] == '/'))
                break;
            if (len + 1 < sizeof(x->tok))
                x->tok[len++] = c;
            x->p++;
        }
    }
    x->tok[len] = 0;
    return true;
}

static bool lex_expect(lex_t *x, const char *what)
{
    if (!lex_next(x) || strcmp(x->tok, what)) {
        Com_DPrintf("%s: expected '%s', found '%s'\n", __func__, what, x->tok);
        return false;
    }
    return true;
}

// a number, read straight from the text (the .proc holds millions)
static bool lex_float(lex_t *x, float *out)
{
    char *stop;

    lex_skip(x);
    if (x->p >= x->end)
        return false;
    *out = strtof(x->p, &stop);
    if (stop == x->p)
        return false;
    x->p = stop;
    return true;
}

static bool lex_int(lex_t *x, int *out)
{
    float f;
    if (!lex_float(x, &f))
        return false;
    *out = (int)f;
    return true;
}

// past the closing brace of a section whose "{" was just read
static void lex_skip_braced(lex_t *x)
{
    int depth = 1;
    while (depth > 0 && lex_next(x)) {
        if (x->quoted)
            continue;
        if (x->tok[0] == '{' && !x->tok[1])
            depth++;
        else if (x->tok[0] == '}' && !x->tok[1])
            depth--;
    }
}

/*
===============================================================================

THE .PROC

===============================================================================
*/

static int material_index(d3load_t *L, const char *name)
{
    char lower[MAX_QPATH * 2];
    Q_strlcpy(lower, name, sizeof(lower));
    Q_strlwr(lower);
    for (char *s = lower; *s; s++)
        if (*s == '\\')
            *s = '/';

    unsigned hash = Com_HashString(lower, MAT_HASH);
    for (int i = L->mathash[hash]; i; i = L->matnext[i - 1]) {
        if (!strcmp(L->materials[i - 1], lower))
            return i - 1;
    }

    if (L->nummaterials == L->allocmaterials) {
        L->allocmaterials = L->allocmaterials ? L->allocmaterials * 2 : 256;
        L->materials = Z_Realloc(L->materials, sizeof(char *) * L->allocmaterials);
        L->matnext = Z_Realloc(L->matnext, sizeof(int) * L->allocmaterials);
    }
    int idx = L->nummaterials++;
    L->materials[idx] = Z_CopyString(lower);
    L->matnext[idx] = L->mathash[hash];
    L->mathash[hash] = idx + 1;
    return idx;
}

static bool parse_model(d3load_t *L, lex_t *x)
{
    d3model_t *m;
    int numsurfs;

    if (!lex_expect(x, "{") || !lex_next(x))
        return false;
    m = array_push(&L->models);
    Q_strlcpy(m->name, x->tok, sizeof(m->name));
    Q_strlwr(m->name);
    if (!lex_int(x, &numsurfs) || numsurfs < 0)
        return false;
    m->firstsurf = L->surfs.count;
    m->numsurfs = 0;

    for (int s = 0; s < numsurfs; s++) {
        int numverts, numindexes;

        if (!lex_expect(x, "{") || !lex_next(x))
            return false;
        int material = material_index(L, x->tok);
        if (!lex_int(x, &numverts) || !lex_int(x, &numindexes) || numverts < 0 || numindexes < 0)
            return false;

        d3surf_t *surf = array_push(&L->surfs);
        surf->material = material;
        surf->firstvert = L->verts.count;
        surf->numverts = numverts;
        surf->firstindex = L->indexes.count;
        surf->numindexes = numindexes;
        m->numsurfs++;

        for (int v = 0; v < numverts; v++) {
            d3vert_t *out = array_push(&L->verts);
            float f[8];
            if (!lex_expect(x, "("))
                return false;
            for (int k = 0; k < 8; k++)
                if (!lex_float(x, &f[k]))
                    return false;
            if (!lex_expect(x, ")"))
                return false;
            VectorCopy(f, out->xyz);
            out->st[0] = f[3];
            out->st[1] = f[4];
            VectorCopy(f + 5, out->normal);
        }
        for (int i = 0; i < numindexes; i++) {
            int *out = array_push(&L->indexes);
            if (!lex_int(x, out) || *out < 0 || *out >= numverts)
                return false;
        }
        if (!lex_expect(x, "}"))
            return false;
    }
    return lex_expect(x, "}");
}

static bool parse_portals(d3load_t *L, lex_t *x)
{
    int numiaps;

    if (!lex_expect(x, "{") || !lex_int(x, &L->numareas) || !lex_int(x, &numiaps))
        return false;
    if (L->numareas < 1 || L->numareas > MAX_MAP_LEAFS || numiaps < 0)
        return false;

    for (int i = 0; i < numiaps; i++) {
        d3iap_t *iap = array_push(&L->iaps);
        if (!lex_int(x, &iap->numpoints) || !lex_int(x, &iap->area[0]) || !lex_int(x, &iap->area[1]))
            return false;
        if (iap->numpoints < 3 || iap->numpoints > D3_MAX_WINDING / 2 ||
            iap->area[0] < 0 || iap->area[0] >= L->numareas ||
            iap->area[1] < 0 || iap->area[1] >= L->numareas)
            return false;
        iap->firstpoint = L->iappoints.count;
        for (int k = 0; k < iap->numpoints; k++) {
            float *p = array_push(&L->iappoints);
            if (!lex_expect(x, "(") || !lex_float(x, &p[0]) || !lex_float(x, &p[1]) ||
                !lex_float(x, &p[2]) || !lex_expect(x, ")"))
                return false;
        }
    }
    return lex_expect(x, "}");
}

static bool parse_nodes(d3load_t *L, lex_t *x)
{
    int numnodes;

    if (!lex_expect(x, "{") || !lex_int(x, &numnodes) || numnodes < 0)
        return false;
    for (int i = 0; i < numnodes; i++) {
        d3node_t *n = array_push(&L->nodes);
        if (!lex_expect(x, "("))
            return false;
        for (int k = 0; k < 4; k++)
            if (!lex_float(x, &n->plane[k]))
                return false;
        if (!lex_expect(x, ")") || !lex_int(x, &n->children[0]) || !lex_int(x, &n->children[1]))
            return false;
    }
    return lex_expect(x, "}");
}

static int parse_proc(d3load_t *L)
{
    lex_t x;

    x.p = L->text;
    x.end = L->end;
    if (!lex_next(&x) || strcmp(x.tok, D3_PROC_IDENT))
        return Q_ERR_UNKNOWN_FORMAT;

    while (lex_next(&x)) {
        if (!strcmp(x.tok, "model")) {
            if (!parse_model(L, &x))
                return Q_ERR_INVALID_FORMAT;
        } else if (!strcmp(x.tok, "interAreaPortals")) {
            if (!parse_portals(L, &x))
                return Q_ERR_INVALID_FORMAT;
        } else if (!strcmp(x.tok, "nodes")) {
            if (!parse_nodes(L, &x))
                return Q_ERR_INVALID_FORMAT;
        } else if (!strcmp(x.tok, "shadowModel")) {
            // stencil shadow volumes: the path tracer casts its own
            if (!lex_expect(&x, "{"))
                return Q_ERR_INVALID_FORMAT;
            lex_skip_braced(&x);
        } else if (x.tok[0] == '{' && !x.tok[1]) {
            lex_skip_braced(&x);
        }
    }

    if (!L->numareas) {
        // no portals section: one area
        L->numareas = 1;
    }
    return Q_ERR_SUCCESS;
}

/*
===============================================================================

THE .MAP: entities

===============================================================================
*/

static void entity_finish(d3load_t *L, d3ent_t *e)
{
    if (!e->classname[0])
        return;

    if (!Q_stricmp(e->classname, "info_player_start") && !L->have_start) {
        L->have_start = true;
        VectorCopy(e->origin, L->start_origin);
        L->start_angle = e->has_angle ? e->angle : 0;
    }

    *(d3ent_t *)array_push(&L->ents) = *e;
}

static void skin_name(char *s);

// a name, lower case, after a prefix (d3link_t)
static uint32_t d3_name_hash(const char *prefix, const char *name, size_t len)
{
    uint32_t h = 2166136261u;
    for (const char *p = prefix; *p; p++)
        h = (h ^ (byte)Q_tolower(*p)) * 16777619u;
    for (size_t i = 0; i < len && name[i]; i++)
        h = (h ^ (byte)Q_tolower(name[i])) * 16777619u;
    return h ? h : 1;
}

static void parse_map(d3load_t *L, const char *text, size_t len)
{
    lex_t x;
    d3ent_t e;
    char targets[32][MAX_QPATH];
    int numtargets;
    char calls[4][MAX_QPATH];
    int numcalls;

    x.p = text;
    x.end = text + len;

    while (lex_next(&x)) {
        if (x.quoted || strcmp(x.tok, "{"))
            continue;   // "Version 2", stray tokens

        memset(&e, 0, sizeof(e));
        VectorSet(e.axis[0], 1, 0, 0);
        VectorSet(e.axis[1], 0, 1, 0);
        VectorSet(e.axis[2], 0, 0, 1);
        for (int k = 0; k < 4; k++)
            e.parms[k] = 1;
        VectorSet(e.light_radius, 300, 300, 300);
        bool rotation = false;
        numtargets = 0;
        numcalls = 0;

        while (lex_next(&x)) {
            if (!x.quoted) {
                if (!strcmp(x.tok, "}"))
                    break;
                if (!strcmp(x.tok, "{"))
                    lex_skip_braced(&x);    // a brush or patch
                continue;
            }

            char key[MAX_QPATH];
            Q_strlcpy(key, x.tok, sizeof(key));
            if (!lex_next(&x))
                break;
            const char *value = x.tok;

            if (!Q_stricmp(key, "classname")) {
                Q_strlcpy(e.classname, value, sizeof(e.classname));
            } else if (!Q_stricmp(key, "name")) {
                Q_strlcpy(e.name, value, sizeof(e.name));
                Q_strlwr(e.name);
            } else if (!Q_stricmp(key, "model")) {
                Q_strlcpy(e.model, value, sizeof(e.model));
                Q_strlwr(e.model);
                for (char *s = e.model; *s; s++)
                    if (*s == '\\')
                        *s = '/';
            } else if (!Q_stricmp(key, "origin")) {
                sscanf(value, "%f %f %f", &e.origin[0], &e.origin[1], &e.origin[2]);
            } else if (!Q_stricmp(key, "rotation")) {
                float m[9];
                if (sscanf(value, "%f %f %f %f %f %f %f %f %f",
                           &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &m[6], &m[7], &m[8]) == 9) {
                    for (int r = 0; r < 3; r++)
                        VectorCopy(m + r * 3, e.axis[r]);
                    rotation = true;
                }
            } else if (!Q_stricmp(key, "angle")) {
                e.angle = atof(value);
                e.has_angle = true;
            } else if (!Q_stricmp(key, "skin")) {
                Q_strlcpy(e.skin, value, sizeof(e.skin));
            } else if (!Q_stricmp(key, "hide")) {
                e.hide = atoi(value) != 0;
                e.hide_key = true;
            } else if (!Q_stricmp(key, "inline")) {
                e.inlined = atoi(value) != 0;
            } else if (!Q_stricmp(key, "bind")) {
                e.bound = value[0] != 0;
                Q_strlcpy(e.bind, value, sizeof(e.bind));
            } else if (!Q_stricmp(key, "_color")) {
                sscanf(value, "%f %f %f", &e.parms[0], &e.parms[1], &e.parms[2]);
            } else if (!Q_strncasecmp(key, "shaderParm", 10) && Q_isdigit(key[10])) {
                int n = atoi(key + 10);
                if (n >= 0 && n < 12)
                    e.parms[n] = atof(value);
            } else if (!Q_stricmp(key, "texture")) {
                Q_strlcpy(e.texture, value, sizeof(e.texture));
                skin_name(e.texture);
            } else if (!Q_stricmp(key, "light_radius")) {
                sscanf(value, "%f %f %f", &e.light_radius[0], &e.light_radius[1], &e.light_radius[2]);
            } else if (!Q_stricmp(key, "light")) {
                // an old map's radius, all round
                float r = atof(value);
                if (r > 0)
                    VectorSet(e.light_radius, r, r, r);
            } else if (!Q_stricmp(key, "light_origin")) {
                // a light with a model of its own: the light here, the model at
                // its origin (game/Light.cpp: renderLight.origin)
                if (sscanf(value, "%f %f %f", &e.light_origin[0], &e.light_origin[1], &e.light_origin[2]) == 3)
                    e.has_light_origin = true;
            } else if (!Q_stricmp(key, "light_center")) {
                sscanf(value, "%f %f %f", &e.light_center[0], &e.light_center[1], &e.light_center[2]);
            } else if (!Q_stricmp(key, "start_off")) {
                e.start_off = atoi(value) != 0;
            } else if (!Q_stricmp(key, "health") || !Q_stricmp(key, "break")) {
                if (atoi(value) > 0)
                    e.breakable = true;
            } else if (!Q_strncasecmp(key, "target", 6) && value[0] && numtargets < q_countof(targets)) {
                // target, target1, ...: what it triggers (SCRIPTED LIGHTS)
                Q_strlcpy(targets[numtargets++], value, sizeof(targets[0]));
            } else if (!Q_strncasecmp(key, "call", 4) && numcalls < q_countof(calls)) {
                // worldspawn's "call" "map_mc_underground::main": its script's namespace
                const char *sep = strstr(value, "::");
                if (sep && sep > value && sep - value < MAX_QPATH)
                    Q_strlcpy(calls[numcalls++], value, sep - value + 1);   // up to the "::"
            }
        }

        if (!Q_stricmp(e.classname, "worldspawn")) {
            for (int c = 0; c < numcalls && L->numscriptns < q_countof(L->scriptns); c++)
                Q_strlcpy(L->scriptns[L->numscriptns++], calls[c], sizeof(L->scriptns[0]));
        }

        // who it changes (a light it targets among them)
        for (int t = 0; t < numtargets; t++) {
            d3link_t *link = array_push(&L->links);
            link->target = d3_name_hash("", targets[t], SIZE_MAX);
            link->source = d3_name_hash("ent:", e.name, SIZE_MAX);
        }

        /* REMOVED, REMODELLED OR FADED BY THE MAP: what these do to their
           targets when triggered (game/Target.cpp) a baked func_static cannot
           follow - func_remove (idTarget_Remove) takes it out of the game,
           target_setmodel (idTarget_SetModel) swaps its model,
           target_entity_fadeout/fadein/setcolor (idTarget_FadeEntity) fade
           its colour. Its targets are the game's, as SCRIPT-MOVED's are
           (changed, not moved: the low bit clear). mars_city2's burst pipe
           (trigger_relay_96): func_remove_1 takes the whole pipes
           (func_static_5053) away as the burst model and a hidden blocker
           (func_static_5052, _5320) come in; baked, the whole pipes stayed
           in front of the blocker (Matt, 2026-12-01: "it looks like these
           pipes should be broken but they are not. I thought I was
           blocked"). And target_setshaderparm (idTarget_SetShaderParm) sets
           a parm on its targets: enpro's hazard door's lock lights
           (func_static_3373, "shaderparm7" "1": red, doorlight_red_to_green)
           go green when hazdoortrigger fires target_setshaderparm_2
           (shaderparm7 0) with the door's unlock; baked, they were drawn in
           mode 0, green, while the door said Locked (Matt, 2026-12-06: "this
           door on the enpro map has green lights even though it's still
           locked"). */
        if (!Q_stricmp(e.classname, "func_remove") || !Q_stricmp(e.classname, "target_setmodel") ||
            !Q_stricmp(e.classname, "target_entity_fadeout") || !Q_stricmp(e.classname, "target_entity_fadein") ||
            !Q_stricmp(e.classname, "target_entity_setcolor") || !Q_stricmp(e.classname, "target_setshaderparm")) {
            for (int t = 0; t < numtargets; t++) {
                uint32_t *h = array_push(&L->scriptmoved);
                *h = d3_name_hash("", targets[t], SIZE_MAX) & ~1u;
            }
        }

        // "angle" alone turns the model about z
        if (!rotation && e.has_angle) {
            float a = DEG2RAD(e.angle);
            VectorSet(e.axis[0], cosf(a), sinf(a), 0);
            VectorSet(e.axis[1], -sinf(a), cosf(a), 0);
            VectorSet(e.axis[2], 0, 0, 1);
        }

        entity_finish(L, &e);
    }
}

/*
===============================================================================

DRAWING

===============================================================================
*/

// a model's corner, where its entity puts it (no entity: as it is)
static void place_vert(const d3ent_t *ent, const float *xyz, const float *st, const float *normal, d3vert_t *out)
{
    if (ent) {
        // model space -> world: x' = origin + x*axis[0] + y*axis[1] + z*axis[2]
        for (int c = 0; c < 3; c++) {
            out->xyz[c] = ent->origin[c] + xyz[0] * ent->axis[0][c] +
                          xyz[1] * ent->axis[1][c] + xyz[2] * ent->axis[2][c];
            out->normal[c] = normal[0] * ent->axis[0][c] +
                             normal[1] * ent->axis[1][c] + normal[2] * ent->axis[2][c];
        }
    } else {
        VectorCopy(xyz, out->xyz);
        VectorCopy(normal, out->normal);
    }
    out->st[0] = st[0];
    out->st[1] = st[1];
}

// into the drawn triangles, unless it is a sliver
static void push_tri(d3load_t *L, const d3tri_t *tri)
{
    vec3_t e1, e2, n;
    VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, e1);
    VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, e2);
    CrossProduct(e2, e1, n);
    if (VectorLength(n) < 1e-6f)
        return;
    *(d3tri_t *)array_push(&L->tris) = *tri;
}

/*
WHEN DOOM 3'S OWN GAME RUNS (d3_game 1, client/doom3.c) it draws everything
that can move - doors, lifts, monsters, items, things knocked about, things
bound to movers - from its own entity list each frame. What stays baked in
the world is what never moves: the areas, and every func_static that rides
nothing. A hidden one ("hide": the game shows it later) is the game's too -
and so is one with "hide" "0": Doom 3 toggles a func_static that has the key
at all each time it is triggered (idStaticEntity::Event_Activate).
mars_city1's func_static_gui_hide, a panel over func_door_1's east screen
that the hangar dropship's landing hides (trigger_remove_gui_block): baked,
it covered that screen for good (Matt, 2026-11-28: "Still no screen on this
door").
*/
static bool engine_draws(const d3load_t *L, const d3ent_t *e)
{
    if (!L->game_mode)
        return false;
    if (Q_stricmp(e->classname, "func_static"))
        return true;
    return e->bound || e->hide || e->hide_key || e->script_moved;
}

/* SCRIPT-MOVED. A func_static is baked when nothing in the .map moves it, but
   the map's script can: mc_underground's energy machine binds its liquid tube
   to the arm ($underarm_tube.bind ($underarm_lower)), turns it red, and lifts
   it; baked, the tube floated mid-bridge in its spawn colour (Matt,
   2026-11-29: "the liquid model is just floating the middle of the bridge").
   A script call on an entity by name that moves it, shows or hides it, or
   changes its colour or model makes it the game's (engine_draws), and a light
   so moved one that rides something (BSP_D3LIGHT_BOUND). */
// 1: it changes it, 2: it moves it; 0 neither
static int script_changes(const char *m, size_t n)
{
    static const char *const calls[] = {
        "bind", "bindposition", "bindtojoint", "unbind", "move", "moveto", "movetopos",
        "rotate", "rotateonce", "rotateto", "rotateupto", "rotatedownto", "sway", "bob",
        "hide", "show", "remove", "setorigin", "setangles", "setworldorigin", "setcolor",
        "setshaderparm", "setshaderparms", "setmodel", "setskin",
    };
    for (size_t i = 0; i < q_countof(calls); i++)
        if (strlen(calls[i]) == n && !Q_strncasecmp(calls[i], m, n))
            return i < 14 ? 2 : 1;  // bind ... bob move it
    return 0;
}

/* BRUSH MODELS IN A MODE (D3_MODE). A material of a .proc model that reads
   parm7, as an entity in (mode) draws it: its "<material>%<mode>" copy, else
   itself. Only model files had it (add_file_models), so a brush func_static
   was drawn in mode 0 whatever its "shaderparm7" - enpro's hazard door's lock
   lights (doorlight_red_to_green) green while locked (Matt, 2026-12-06). A
   baked one takes its mode here; the game's take mode 1 as their faces'
   other texinfo (modealt -> mtexinfo_t.alt), drawn while the entity's parm7
   is 1 (client/doom3.c, vkpt process_bsp_entity). */
static int moded_material(d3load_t *L, const char *game, int material, int mode)
{
    char path[MAX_QPATH * 2], moded[MAX_QPATH * 2];
    if (!mode || material < 0 || material >= L->nummaterials)
        return material;
    if (Q_concat(path, sizeof(path), game, "/", L->materials[material]) >= sizeof(path))
        return material;
    const d3material_t *dm = D3Material_Find(path);
    if (!dm || !dm->reads_mode ||
        Q_snprintf(moded, sizeof(moded), "%s%c%d", L->materials[material], D3_MODE, mode) >= sizeof(moded))
        return material;
    return material_index(L, moded);
}

/*
THE ARCADE MACHINE (client/arcade.c, d3_arcade). With a Quake game chosen for
Mars City's cabinet, its move list - arcade_decal1, the Turkey Puncher's
fighters (JOE, MIKE, BOB...) on a sticker over the bottom of its screen - is
left out of the world: it covered the game's status bar (Matt, 2026-12-09:
"can we remove this decal covering the bottom of the screen which looks like
it's supposed to be a move lists"). Baked, it goes or comes back with the
next map load. The cabinet is a model file (.lwo), so add_file_models is the
one that meets it; the model's own material name is asked, before any skin.
*/
static bool arcade_sticker(const d3load_t *L, const char *model, const char *material)
{
    return L->arcade_quake && model && material &&
           !Q_stricmp(material, "models/mapobjects/arcade_machine/arcade_decal1") &&
           !Q_stricmp(model, "models/mapobjects/arcade_machine/arcade_machine.lwo");
}

static void add_model_tris(d3load_t *L, const char *game, const d3model_t *m, const d3ent_t *ent)
{
    const int mode = ent ? (int)ent->parms[7] : 0;
    for (int s = 0; s < m->numsurfs; s++) {
        const d3surf_t *surf = &ARRAY_AT(L->surfs, d3surf_t, m->firstsurf + s);
        if (ent && surf->material >= 0 && surf->material < L->nummaterials &&
            arcade_sticker(L, ent->model, L->materials[surf->material]))
            continue;
        const d3vert_t *verts = &ARRAY_AT(L->verts, d3vert_t, surf->firstvert);
        const int *idx = &ARRAY_AT(L->indexes, int, surf->firstindex);
        const int material = moded_material(L, game, surf->material, mode);

        for (int i = 0; i + 2 < surf->numindexes; i += 3) {
            d3tri_t tri;
            for (int k = 0; k < 3; k++) {
                const d3vert_t *in = &verts[idx[i + k]];
                place_vert(ent, in->xyz, in->st, in->normal, &tri.v[k]);
            }
            tri.material = material;
            tri.ent = ent ? (int)(ent - &ARRAY_AT(L->ents, d3ent_t, 0)) : -1;
            tri.surf = m->firstsurf + s;
            tri.filemodel = 0;
            tri.filetri = -1;
            push_tri(L, &tri);
        }
    }
}

/*
Skins: material swaps a model entity names with "skin". The .skin files under
skins/ hold "skin <name> { <from> <to> ... }" - a "model <path>" line says
which model the skin was made for, and a <from> of "*" swaps every material.
*/

#define D3_MAX_SKIN_PAIRS   64

typedef struct {
    char    from[MAX_QPATH * 2];
    char    to[MAX_QPATH * 2];
} d3skinpair_t;

static void skin_name(char *s)
{
    Q_strlwr(s);
    for (; *s; s++)
        if (*s == '\\')
            *s = '/';
}

static int name_cmp(const void *a, const void *b)
{
    return Q_stricmp(*(const char *const *)a, *(const char *const *)b);
}

static void load_skins(d3load_t *L, const char *game)
{
    int count = 0;
    int gamenum = !strcmp(game, "d3xp") ? 2 : 1;

    L->skinsloaded = true;
    void **list = FS_Doom3ListFiles(gamenum, "skins", ".skin", &count);
    if (!list)
        return;
    // in name order, so the first definition of a skin is always the same one
    // (a name both games have is d3xp's file, as "d3xp/<path>" loads it)
    qsort(list, count, sizeof(list[0]), name_cmp);
    L->skintexts = Z_Mallocz(sizeof(char *) * count);
    for (int i = 0; i < count; i++) {
        char path[MAX_OSPATH];
        void *buf = NULL;
        Q_concat(path, sizeof(path), game, "/", (const char *)list[i]);
        FS_LoadFile(path, &buf);    // NUL-terminated
        if (buf)
            L->skintexts[L->numskintexts++] = buf;
    }
    FS_FreeList(list);
}

// the pairs of skin (name), or 0 if there is no such skin
static int find_skin(d3load_t *L, const char *game, const char *name, d3skinpair_t *pairs)
{
    char want[MAX_QPATH * 2];
    lex_t x;

    if (!L->skinsloaded)
        load_skins(L, game);

    Q_strlcpy(want, name, sizeof(want));
    skin_name(want);

    for (int t = 0; t < L->numskintexts; t++) {
        x.p = L->skintexts[t];
        x.end = x.p + strlen(x.p);
        while (lex_next(&x)) {
            if (x.quoted || Q_stricmp(x.tok, "skin"))
                continue;
            if (!lex_next(&x))
                break;
            skin_name(x.tok);
            bool match = !strcmp(x.tok, want);
            if (!lex_expect(&x, "{"))
                break;
            if (!match) {
                lex_skip_braced(&x);
                continue;
            }

            int numpairs = 0;
            while (lex_next(&x)) {
                if (!x.quoted && !strcmp(x.tok, "}"))
                    break;
                if (!x.quoted && !Q_stricmp(x.tok, "model")) {
                    lex_next(&x);
                    continue;
                }
                char from[MAX_QPATH * 2];
                Q_strlcpy(from, x.tok, sizeof(from));
                if (!lex_next(&x))
                    break;
                if (numpairs < D3_MAX_SKIN_PAIRS) {
                    Q_strlcpy(pairs[numpairs].from, from, sizeof(pairs[numpairs].from));
                    Q_strlcpy(pairs[numpairs].to, x.tok, sizeof(pairs[numpairs].to));
                    skin_name(pairs[numpairs].from);
                    skin_name(pairs[numpairs].to);
                    numpairs++;
                }
            }
            return numpairs;
        }
    }
    Com_DPrintf("Doom 3 map: no skin %s\n", name);
    return 0;
}

typedef struct {
    char        path[MAX_QPATH * 2];
    bool        ok;
    int         index;      // d3load_t.filemodels index + 1 (d3tri_t.filemodel)
    d3mesh_t    mesh;
} d3filemodel_t;

static bool is_model_file(const char *name)
{
    const char *ext = COM_FileExtension(name);
    return !Q_stricmp(ext, ".lwo") || !Q_stricmp(ext, ".ase");
}

/*
Declarations: an entity whose model is not a file names a model declaration
- by its own "model" key, or its class's entityDef's - and that declaration
names the mesh ("mesh models/md5/environments/swinglight_long_wbulbs.md5mesh").
Both live in def/*.def, read the first time an entity needs them.
*/

static void load_defs(d3load_t *L, const char *game)
{
    int count = 0;
    int gamenum = !strcmp(game, "d3xp") ? 2 : 1;

    L->defsloaded = true;
    L->decls = (d3array_t)ARRAY(d3decl_t);
    L->declhash = Z_Mallocz(sizeof(int) * DECL_HASH);

    void **list = FS_Doom3ListFiles(gamenum, "def", ".def", &count);
    if (!list)
        return;
    // in name order, so the first declaration of a name is always the same one
    qsort(list, count, sizeof(list[0]), name_cmp);
    L->deftexts = Z_Mallocz(sizeof(char *) * count);
    for (int i = 0; i < count; i++) {
        char path[MAX_OSPATH];
        void *buf = NULL;
        Q_concat(path, sizeof(path), game, "/", (const char *)list[i]);
        int len = FS_LoadFile(path, &buf);
        if (!buf)
            continue;
        L->deftexts[L->numdeftexts++] = buf;

        lex_t x;
        x.p = buf;
        x.end = x.p + len;
        while (lex_next(&x)) {
            if (x.quoted)
                continue;
            if (!strcmp(x.tok, "{")) {
                lex_skip_braced(&x);
                continue;
            }
            bool entity = !Q_stricmp(x.tok, "entityDef");
            if (!entity && Q_stricmp(x.tok, "model"))
                continue;
            if (!lex_next(&x))
                break;
            char name[MAX_QPATH * 2];
            Q_strlcpy(name, x.tok, sizeof(name));
            skin_name(name);
            if (!lex_next(&x))
                break;
            if (strcmp(x.tok, "{"))
                continue;
            const char *body = x.p;
            lex_skip_braced(&x);

            d3decl_t *d = array_push(&L->decls);
            Q_strlcpy(d->name, name, sizeof(d->name));
            d->entity = entity;
            d->body = body;
            d->end = x.p;
        }
    }
    FS_FreeList(list);

    // the first of each name stands: chains in file order, searched from the
    // front
    L->declnext = Z_Malloc(sizeof(int) * max(L->decls.count, 1));
    for (int i = L->decls.count - 1; i >= 0; i--) {
        const d3decl_t *d = &ARRAY_AT(L->decls, d3decl_t, i);
        unsigned h = Com_HashString(d->name, DECL_HASH);
        L->declnext[i] = L->declhash[h];
        L->declhash[h] = i + 1;
    }
}

static const d3decl_t *find_decl(d3load_t *L, const char *game, bool entity, const char *name)
{
    char want[MAX_QPATH * 2];

    if (!L->defsloaded)
        load_defs(L, game);
    if (!L->declhash)
        return NULL;
    Q_strlcpy(want, name, sizeof(want));
    skin_name(want);
    for (int i = L->declhash[Com_HashString(want, DECL_HASH)]; i; i = L->declnext[i - 1]) {
        const d3decl_t *d = &ARRAY_AT(L->decls, d3decl_t, i - 1);
        if (d->entity == entity && !strcmp(d->name, want))
            return d;
    }
    return NULL;
}

// an entityDef's "key" "value", through its "inherit"s
static bool def_key(d3load_t *L, const char *game, const char *classname, const char *key,
                    char *out, size_t size)
{
    char name[MAX_QPATH * 2];
    Q_strlcpy(name, classname, sizeof(name));

    for (int depth = 0; depth < 8; depth++) {
        const d3decl_t *d = find_decl(L, game, true, name);
        if (!d)
            return false;
        char inherit[MAX_QPATH * 2] = "";
        lex_t x;
        x.p = d->body;
        x.end = d->end;
        while (lex_next(&x)) {
            if (!x.quoted)
                continue;
            char k[MAX_QPATH];
            Q_strlcpy(k, x.tok, sizeof(k));
            if (!lex_next(&x))
                break;
            if (!Q_stricmp(k, key)) {
                Q_strlcpy(out, x.tok, size);
                return true;
            }
            if (!Q_stricmp(k, "inherit"))
                Q_strlcpy(inherit, x.tok, sizeof(inherit));
        }
        if (!inherit[0])
            return false;
        Q_strlcpy(name, inherit, sizeof(name));
    }
    return false;
}

// a model declaration's mesh and offset, through its "inherit"s
static bool decl_mesh(d3load_t *L, const char *game, const char *model, char *out, size_t size, vec3_t offset)
{
    char name[MAX_QPATH * 2];
    bool have_offset = false;

    VectorClear(offset);
    Q_strlcpy(name, model, sizeof(name));
    for (int depth = 0; depth < 8; depth++) {
        const d3decl_t *d = find_decl(L, game, false, name);
        if (!d)
            return false;
        char inherit[MAX_QPATH * 2] = "";
        bool mesh = false;
        lex_t x;
        x.p = d->body;
        x.end = d->end;
        while (lex_next(&x)) {
            if (x.quoted)
                continue;
            if (!strcmp(x.tok, "{")) {
                lex_skip_braced(&x);        // an anim's frame commands
            } else if (!Q_stricmp(x.tok, "mesh")) {
                if (lex_next(&x) && !mesh) {
                    Q_strlcpy(out, x.tok, size);
                    mesh = true;
                }
            } else if (!Q_stricmp(x.tok, "offset")) {
                vec3_t o;
                if (lex_expect(&x, "(") && lex_float(&x, &o[0]) && lex_float(&x, &o[1]) &&
                    lex_float(&x, &o[2]) && lex_expect(&x, ")") && !have_offset) {
                    VectorCopy(o, offset);
                    have_offset = true;
                }
            } else if (!Q_stricmp(x.tok, "inherit")) {
                if (lex_next(&x))
                    Q_strlcpy(inherit, x.tok, sizeof(inherit));
            }
        }
        if (mesh) {
            skin_name(out);
            return true;
        }
        if (!inherit[0])
            return false;
        Q_strlcpy(name, inherit, sizeof(name));
    }
    return false;
}

/*
A mesh drawn where its entity stands for now - in the bind pose, the game not
running: the props an environment mesh makes (models/md5/environments/: the
swinglights, which hang at rest that way - Matt, 2026-11-27: "these lights
should have a fixture" - storage cabinets, airlock doors, platforms). Not a
creature, a character or a cinematic's actor, which would stand in their
bind pose's T; nor a ragdoll; nor gibs, which the game drops. Those wait for
the game (the Doom 3 plan's second step).
*/
static bool is_prop_mesh(const char *mesh, const char *classname)
{
    if (Q_stricmp(COM_FileExtension(mesh), ".md5mesh"))
        return false;
    if (Q_strncasecmp(mesh, "models/md5/environments/", 24) && Q_strncasecmp(mesh, "models/md5/enviroments/", 23))
        return false;
    return !Q_stristr(mesh, "ai_dummy") && !Q_stristr(classname, "ragdoll") && !Q_stristr(mesh, "ragdoll");
}

// the file an entity's model is drawn from, and how far its declaration moves it
static bool entity_model_file(d3load_t *L, const char *game, const d3ent_t *e, char *out, size_t size,
                              vec3_t offset)
{
    char decl[MAX_QPATH * 2];

    VectorClear(offset);
    if (e->model[0] && is_model_file(e->model)) {
        Q_strlcpy(out, e->model, size);
        return true;
    }
    // a brush entity's own: build_tris
    if (e->model[0] && e->name[0] && !strcmp(e->model, e->name))
        return false;

    if (e->model[0]) {
        if (!Q_stricmp(COM_FileExtension(e->model), ".md5mesh")) {
            Q_strlcpy(out, e->model, size);
            return is_prop_mesh(out, e->classname);
        }
        if (strchr(e->model, '.'))
            return false;           // a file of a kind not drawn here (.prt, .md3...)
        Q_strlcpy(decl, e->model, sizeof(decl));
    } else {
        // only an environment's (env_*) for its class's
        if (Q_strncasecmp(e->classname, "env_", 4) || !def_key(L, game, e->classname, "model", decl, sizeof(decl)))
            return false;
        skin_name(decl);
        if (is_model_file(decl)) {
            Q_strlcpy(out, decl, size);
            return true;
        }
    }

    return decl_mesh(L, game, decl, out, size, offset) && is_prop_mesh(out, e->classname);
}

// every entity whose model is a model file, where it stands
static int add_file_models(d3load_t *L, const char *game)
{
    d3filemodel_t *cache = NULL;
    int numcache = 0, alloccache = 0;
    int placed = 0, missing = 0;
    d3skinpair_t *pairs = Z_Malloc(sizeof(d3skinpair_t) * D3_MAX_SKIN_PAIRS);

    for (int i = 0; i < L->ents.count; i++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, i);
        char file[MAX_QPATH * 2];
        vec3_t offset;
        if (e->hide || e->inlined || engine_draws(L, e) || !entity_model_file(L, game, e, file, sizeof(file), offset))
            continue;
        // the game draws md5 props itself, posed
        if (L->game_mode && !Q_stricmp(COM_FileExtension(file), ".md5mesh"))
            continue;

        d3filemodel_t *fm = NULL;
        for (int j = 0; j < numcache && !fm; j++)
            if (!strcmp(cache[j].path, file))
                fm = &cache[j];
        if (!fm) {
            char path[MAX_OSPATH];
            if (numcache == alloccache) {
                alloccache = alloccache ? alloccache * 2 : 64;
                cache = Z_Realloc(cache, sizeof(d3filemodel_t) * alloccache);
            }
            fm = &cache[numcache++];
            memset(fm, 0, sizeof(*fm));
            Q_strlcpy(fm->path, file, sizeof(fm->path));
            Q_concat(path, sizeof(path), game, "/", file);
            fm->ok = D3Model_Load(path, &fm->mesh);
            if (!fm->ok) {
                Com_DPrintf("Doom 3 map: no model %s\n", path);
                missing++;
            } else {
                // named as the renderers load it ("doom3/models/...lwo"), the
                // name a split's split_faces gives (bsp_t.d3facesrc)
                char *name = array_push(&L->filemodels);
                Q_strlcpy(name, path, MAX_QPATH * 2);
                Q_strlwr(name);
                for (char *c = name; *c; c++)
                    if (*c == '\\')
                        *c = '/';
                fm->index = L->filemodels.count;
            }
        }
        if (!fm->ok)
            continue;

        // the model's materials as this entity wears them
        const d3mesh_t *mesh = &fm->mesh;
        int numpairs = e->skin[0] ? find_skin(L, game, e->skin, pairs) : 0;
        int *matmap = Z_Malloc(sizeof(int) * max(mesh->nummaterials, 1));
        for (int m = 0; m < mesh->nummaterials; m++) {
            const char *name = mesh->materials[m];
            if (arcade_sticker(L, file, name)) {
                matmap[m] = -1;     // left out (THE ARCADE MACHINE)
                continue;
            }
            for (int p = 0; p < numpairs; p++) {
                if (!strcmp(pairs[p].from, "*") || !strcmp(pairs[p].from, name)) {
                    name = pairs[p].to;
                    break;
                }
            }
            // in the entity's mode (its "shaderparm7", D3_MODE), where that
            // draws it differently: a door frame's lock light green
            char moded[MAX_QPATH * 2], path[MAX_QPATH * 2];
            const int mode = (int)e->parms[7];
            if (mode && Q_concat(path, sizeof(path), game, "/", name) < sizeof(path)) {
                const d3material_t *dm = D3Material_Find(path);
                if (dm && dm->reads_mode &&
                    Q_snprintf(moded, sizeof(moded), "%s%c%d", name, D3_MODE, mode) < sizeof(moded))
                    name = moded;
            }
            matmap[m] = material_index(L, name);
        }

        for (int t = 0; t < mesh->numtris; t++) {
            const d3mtri_t *in = &mesh->tris[t];
            d3tri_t tri;
            if (matmap[in->material] < 0)
                continue;
            for (int k = 0; k < 3; k++) {
                vec3_t xyz;
                VectorAdd(in->v[k].xyz, offset, xyz);
                place_vert(e, xyz, in->v[k].st, in->v[k].normal, &tri.v[k]);
            }
            tri.material = matmap[in->material];
            tri.ent = i;
            tri.surf = -1;
            tri.filemodel = fm->index;
            tri.filetri = t;
            push_tri(L, &tri);
        }
        Z_Free(matmap);
        placed++;

        if (L->game_mode) {
            bspd3baked_t *b = array_push(&L->baked);
            Q_strlcpy(b->model, file, sizeof(b->model));
            Q_strlwr(b->model);
            VectorCopy(e->origin, b->origin);
        }
    }

    for (int j = 0; j < numcache; j++)
        if (cache[j].ok)
            D3Model_Free(&cache[j].mesh);
    Z_Free(cache);
    Z_Free(pairs);

    if (missing)
        Com_DPrintf("Doom 3 map: %d model files missing or unreadable\n", missing);
    return placed;
}

/*
CRACKS IN THE MAP. dmap rounds a corner to 1/16 of a unit in some triangles and
leaves the long edge it lay on straight in the ones beside them: mars_city1's
reception has a corner of its platform's trim at x -847.9375, on a grate edge
14 units long at x -848. Doom 3 hides the sliver between them in the dark; the
path tracer shows the lit space under the floor through it (Matt, 2026-12-23:
"Can we fix the seams in the geometry?", two orange slits at the platform's
corners). A triangle whose open edge (no other triangle has it) passes within
D3_CRACK_GAP of an open corner is cut in two there, so both sides meet at the
corner. 16 cuts on mars_city1, of 49278 triangles. Corners exactly on the edge
leave no gap and are left alone. The world's own triangles only (build_tris calls
this before any entity's). d3_seal_cracks 0 (read at map load): as the map has it.
*/
#define D3_CRACK_GAP        0.1f
#define D3_CRACK_MIN        0.001f
#define D3_CRACK_END        0.25f       // a corner this near the edge's own end is that end's business
#define D3_CRACK_PASSES     8           // an edge can have several corners: one a pass

typedef struct {
    const float *p;
    int         id;
} d3corner_t;

static int corner_cmp(const void *a, const void *b)
{
    const float x = ((const d3corner_t *)a)->p[0], y = ((const d3corner_t *)b)->p[0];
    return (x > y) - (x < y);
}

static uint32_t crack_hash(uint32_t h, uint32_t v)
{
    h = (h ^ v) * 0x9E3779B1u;
    return h ^ (h >> 15);
}

static int seal_cracks_pass(d3load_t *L)
{
    const int numtris = L->tris.count, numcorners = numtris * 3;
    uint32_t size = 1;
    while (size < (uint32_t)numcorners * 2)
        size <<= 1;

    // corners at one place are one, `corner` its first; edges between the same two are one
    int *vhash = Z_Mallocz(sizeof(int) * size);
    int *ehash = Z_Mallocz(sizeof(int) * size);
    int *corner = Z_Malloc(sizeof(int) * numcorners);
    int *users = Z_Mallocz(sizeof(int) * numcorners);     // by the edge's first corner
    int *edge = Z_Malloc(sizeof(int) * numcorners);
#define CORNER_POS(c) (ARRAY_AT(L->tris, d3tri_t, (c) / 3).v[(c) % 3].xyz)
    for (int c = 0; c < numcorners; c++) {
        const float *p = CORNER_POS(c);
        uint32_t h = 2166136261u;
        for (int k = 0; k < 3; k++) {
            union { float f; uint32_t u; } v;
            v.f = p[k] + 0.0f;      // -0 and +0 alike
            h = crack_hash(h, v.u);
        }
        uint32_t slot = h & (size - 1);
        while (vhash[slot] && !VectorCompare(CORNER_POS(vhash[slot] - 1), p))
            slot = (slot + 1) & (size - 1);
        if (!vhash[slot])
            vhash[slot] = c + 1;
        corner[c] = vhash[slot] - 1;
    }
#define EDGE_NEXT(c) ((c) - (c) % 3 + ((c) + 1) % 3)
    for (int c = 0; c < numcorners; c++) {
        const int a = corner[c], b = corner[EDGE_NEXT(c)];
        uint32_t slot = crack_hash(crack_hash(2166136261u, min(a, b)), max(a, b)) & (size - 1);
        while (ehash[slot]) {
            const int o = ehash[slot] - 1, oa = corner[o], ob = corner[EDGE_NEXT(o)];
            if (min(a, b) == min(oa, ob) && max(a, b) == max(oa, ob))
                break;
            slot = (slot + 1) & (size - 1);
        }
        if (!ehash[slot])
            ehash[slot] = c + 1;
        edge[c] = ehash[slot] - 1;
        users[edge[c]]++;
    }

    // the open edges' corners, by x
    d3corner_t *open = Z_Malloc(sizeof(d3corner_t) * numcorners);
    byte *taken = Z_Mallocz(numcorners);
    int numopen = 0;
    for (int c = 0; c < numcorners; c++) {
        if (users[edge[c]] != 1)
            continue;
        const int ends[2] = { corner[c], corner[EDGE_NEXT(c)] };
        for (int k = 0; k < 2; k++) {
            if (taken[ends[k]])
                continue;
            taken[ends[k]] = 1;
            open[numopen].p = CORNER_POS(ends[k]);
            open[numopen++].id = ends[k];
        }
    }
    qsort(open, numopen, sizeof(*open), corner_cmp);

    d3array_t cuts = ARRAY(d3tri_t);        // each cut triangle's two halves
    int *cut = Z_Malloc(sizeof(int) * max(numtris, 1));
    int numcut = 0;
    for (int t = 0; t < numtris; t++) {
        const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        for (int k = 0; k < 3; k++) {
            const int c = t * 3 + k;
            if (users[edge[c]] != 1)
                continue;
            const d3vert_t *a = &tri->v[k], *b = &tri->v[(k + 1) % 3], *apex = &tri->v[(k + 2) % 3];
            vec3_t dir, side, lo, hi, at;
            VectorSubtract(b->xyz, a->xyz, dir);
            const float len = VectorNormalize(dir);
            if (len < 2 * D3_CRACK_END)
                continue;
            // the apex over the edge: a sliver has no room to cut
            VectorSubtract(apex->xyz, a->xyz, side);
            const float along = DotProduct(side, dir);
            VectorMA(side, -along, dir, side);
            const float height = VectorNormalize(side);
            if (height < 4 * D3_CRACK_GAP)
                continue;
            for (int i = 0; i < 3; i++) {
                lo[i] = min(a->xyz[i], b->xyz[i]) - D3_CRACK_GAP;
                hi[i] = max(a->xyz[i], b->xyz[i]) + D3_CRACK_GAP;
            }
            int first = 0, last = numopen;
            while (first < last) {
                const int mid = (first + last) / 2;
                if (open[mid].p[0] < lo[0])
                    first = mid + 1;
                else
                    last = mid;
            }
            const float *found = NULL;
            float s = 0;
            for (int i = first; i < numopen && open[i].p[0] <= hi[0]; i++) {
                const float *p = open[i].p;
                if (p[1] < lo[1] || p[1] > hi[1] || p[2] < lo[2] || p[2] > hi[2])
                    continue;
                vec3_t d;
                VectorSubtract(p, a->xyz, d);
                s = DotProduct(d, dir);
                if (s < D3_CRACK_END || s > len - D3_CRACK_END)
                    continue;
                VectorMA(d, -s, dir, d);
                const float gap = VectorLength(d);
                if (gap < D3_CRACK_MIN || gap > D3_CRACK_GAP)
                    continue;
                found = p;
                break;
            }
            if (!found)
                continue;

            // the texture where the corner is in the triangle's own mapping
            VectorSubtract(found, a->xyz, at);
            const float w = DotProduct(at, side) / height, u = (s - w * along) / len;
            d3vert_t v;
            VectorCopy(found, v.xyz);
            for (int i = 0; i < 2; i++)
                v.st[i] = a->st[i] * (1 - u - w) + b->st[i] * u + apex->st[i] * w;
            for (int i = 0; i < 3; i++)
                v.normal[i] = a->normal[i] * (1 - u - w) + b->normal[i] * u + apex->normal[i] * w;
            if (VectorNormalize(v.normal) < 1e-6f)
                VectorCopy(a->normal, v.normal);

            d3tri_t half = *tri;
            half.v[(k + 1) % 3] = v;
            *(d3tri_t *)array_push(&cuts) = half;
            half = *tri;
            half.v[k] = v;
            *(d3tri_t *)array_push(&cuts) = half;
            cut[numcut++] = t;
            break;
        }
    }
#undef EDGE_NEXT
#undef CORNER_POS

    // one half in its place, the other at the end
    for (int i = 0; i < numcut; i++) {
        ARRAY_AT(L->tris, d3tri_t, cut[i]) = ARRAY_AT(cuts, d3tri_t, i * 2);
        *(d3tri_t *)array_push(&L->tris) = ARRAY_AT(cuts, d3tri_t, i * 2 + 1);
    }
    array_free(&cuts);
    Z_Free(cut);
    Z_Free(taken);
    Z_Free(open);
    Z_Free(edge);
    Z_Free(users);
    Z_Free(corner);
    Z_Free(ehash);
    Z_Free(vhash);
    return numcut;
}

static void seal_cracks(d3load_t *L)
{
    if (!L->tris.count || !Cvar_Get("d3_seal_cracks", "1", 0)->integer)
        return;
    int total = 0, n;
    for (int pass = 0; pass < D3_CRACK_PASSES && (n = seal_cracks_pass(L)) != 0; pass++)
        total += n;
    if (total)
        Com_DPrintf("Doom 3 map: %d cracks sealed\n", total);
}

static void build_tris(d3load_t *L, const char *game)
{
    int nummodels = L->models.count;

    L->areamins = Z_Malloc(sizeof(vec3_t) * L->numareas);
    L->areamaxs = Z_Malloc(sizeof(vec3_t) * L->numareas);
    for (int a = 0; a < L->numareas; a++) {
        VectorSet(L->areamins[a], FLT_MAX, FLT_MAX, FLT_MAX);
        VectorSet(L->areamaxs[a], -FLT_MAX, -FLT_MAX, -FLT_MAX);
    }

    // the areas
    for (int i = 0; i < nummodels; i++) {
        const d3model_t *m = &ARRAY_AT(L->models, d3model_t, i);
        int area;
        if (Q_strncasecmp(m->name, "_area", 5) || sscanf(m->name + 5, "%d", &area) != 1)
            continue;
        if (area < 0 || area >= L->numareas)
            continue;

        int first = L->tris.count;
        add_model_tris(L, game, m, NULL);
        for (int t = first; t < L->tris.count; t++) {
            const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
            for (int k = 0; k < 3; k++)
                AddPointToBounds(tri->v[k].xyz, L->areamins[area], L->areamaxs[area]);
        }
    }

    seal_cracks(L);

    // the brush entities, where they stand
    int placed = 0;
    for (int i = 0; i < L->ents.count; i++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, i);
        if (!e->model[0] || !e->name[0] || strcmp(e->model, e->name) || e->hide || engine_draws(L, e))
            continue;
        for (int j = 0; j < nummodels; j++) {
            const d3model_t *m = &ARRAY_AT(L->models, d3model_t, j);
            if (!strcmp(m->name, e->model)) {
                add_model_tris(L, game, m, e);
                placed++;
                break;
            }
        }
    }

    // the model-file entities, where they stand
    int filemodels = add_file_models(L, game);

    // the game's brush models, last, each in its own space (engine_draws)
    L->firstsubtri = L->tris.count;
    if (L->game_mode) {
        int maxsubs = L->ents.count;
        L->subfirst = Z_Malloc(sizeof(int) * max(maxsubs, 1));
        L->subcount = Z_Malloc(sizeof(int) * max(maxsubs, 1));
        L->subname = Z_Malloc(sizeof(*L->subname) * max(maxsubs, 1));
        L->subent = Z_Malloc(sizeof(int) * max(maxsubs, 1));
        for (int i = 0; i < L->ents.count; i++) {
            const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, i);
            if (!e->model[0] || !e->name[0] || strcmp(e->model, e->name) || e->inlined || !engine_draws(L, e))
                continue;
            for (int j = 0; j < nummodels; j++) {
                const d3model_t *m = &ARRAY_AT(L->models, d3model_t, j);
                if (strcmp(m->name, e->model))
                    continue;
                int first = L->tris.count;
                add_model_tris(L, game, m, NULL);
                if (L->tris.count > first) {
                    L->subfirst[L->numsubs] = first;
                    L->subcount[L->numsubs] = L->tris.count - first;
                    Q_strlcpy(L->subname[L->numsubs], m->name, sizeof(L->subname[0]));
                    L->subent[L->numsubs] = i;
                    L->numsubs++;
                }
                break;
            }
        }

        // their materials' copies in mode 1, for the faces' other texinfo
        // (BRUSH MODELS IN A MODE); materials added here need none
        L->nummodealt = L->nummaterials;
        L->modealt = Z_Mallocz(sizeof(int) * max(L->nummodealt, 1));
        for (int t = L->firstsubtri; t < L->tris.count; t++) {
            const int m = ARRAY_AT(L->tris, d3tri_t, t).material;
            if (m < 0 || m >= L->nummodealt || L->modealt[m])
                continue;
            const int alt = moded_material(L, game, m, 1);
            L->modealt[m] = alt != m ? alt + 1 : -1;
        }
    }

    // an area with nothing drawn takes its portals' extent
    for (int i = 0; i < L->iaps.count; i++) {
        const d3iap_t *iap = &ARRAY_AT(L->iaps, d3iap_t, i);
        for (int s = 0; s < 2; s++) {
            int a = iap->area[s];
            for (int k = 0; k < iap->numpoints; k++)
                AddPointToBounds(ARRAY_AT(L->iappoints, vec3_t, iap->firstpoint + k),
                                 L->areamins[a], L->areamaxs[a]);
        }
    }
    for (int a = 0; a < L->numareas; a++) {
        if (L->areamins[a][0] > L->areamaxs[a][0]) {
            VectorClear(L->areamins[a]);
            VectorClear(L->areamaxs[a]);
        }
    }

    Com_DPrintf("Doom 3 map: %d triangles, %d brush entities and %d model files placed, %d brush models for the game\n",
                L->tris.count, placed, filemodels, L->numsubs);
}

/*
===============================================================================

LIGHTS AND DECALS

Doom 3 lights a map with its light entities and draws its glowing surfaces
on top; the path tracer lights it with the glowing surfaces alone. So
(light_pass):

 * A light with a glowing surface near it (D3_FIXTURE_REACH of where its
   light comes from) is that surface's: if the light's material flickers
   (lights/square_flicker2, round_sin, blamplight...), so does the surface -
   a light style (bsp.h bspd3style_t) set every frame by the client from the
   light's own expression with the light's parms.

 * A surface whose own glow changes (time, a table) has its own style.

 * A light with nothing glowing near it is a fill light: Doom 3 lighting the
   room from nowhere. Each is written for the game as a light (build_entity_
   string) that the client keeps dormant (dynamiclights.c) - lit by
   cl_dynamic_lights or the light editor. Matt, 2026-11-27: "if there is any
   kind of fill lights not from the textures or sky we should set them as
   dormant lights".

 * A decal is lifted off the wall it is laid on (D3_DECAL_LIFT), so a ray meets
   it first - Doom 3 draws them with a depth offset instead.

===============================================================================
*/

#define D3_FIXTURE_REACH    64.0f
// A GLARE ON A GLOW (light_pass): a fogs/ glare this small (half its box, at
// most), its light point this near a glowing triangle, colours it
#define D3_GLARE_SIZE       64.0f
#define D3_GLARE_REACH      16.0f
#define D3_SCRIPTED_KEEP    12      // styles left to the flickers (SCRIPTED LIGHTS)
#define D3_DECAL_LIFT       0.1f
#define D3_DECAL_LAYER      0.05f   // each decal over another in its plane, this much higher (COPLANAR DECALS)
#define D3_DECAL_MAX_LAYER  8
#define D3_MAX_FILL_LIGHTS  512

// squared distance from p to the triangle
static float point_tri_dist2(const vec3_t p, const vec3_t a, const vec3_t b, const vec3_t c)
{
    vec3_t ab, ac, ap, bp, cp, q;
    VectorSubtract(b, a, ab);
    VectorSubtract(c, a, ac);
    VectorSubtract(p, a, ap);
    float d1 = DotProduct(ab, ap), d2 = DotProduct(ac, ap);
    if (d1 <= 0 && d2 <= 0)
        return DistanceSquared(p, a);
    VectorSubtract(p, b, bp);
    float d3 = DotProduct(ab, bp), d4 = DotProduct(ac, bp);
    if (d3 >= 0 && d4 <= d3)
        return DistanceSquared(p, b);
    float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        float v = d1 / (d1 - d3);
        VectorMA(a, v, ab, q);
        return DistanceSquared(p, q);
    }
    VectorSubtract(p, c, cp);
    float d5 = DotProduct(ab, cp), d6 = DotProduct(ac, cp);
    if (d6 >= 0 && d5 <= d6)
        return DistanceSquared(p, c);
    float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        float w = d2 / (d2 - d6);
        VectorMA(a, w, ac, q);
        return DistanceSquared(p, q);
    }
    float va = d3 * d6 - d5 * d4;
    if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        vec3_t bc;
        VectorSubtract(c, b, bc);
        VectorMA(b, w, bc, q);
        return DistanceSquared(p, q);
    }
    float den = 1.0f / (va + vb + vc);
    float v = vb * den, w = vc * den;
    VectorMA(a, v, ab, q);
    VectorMA(q, w, ac, q);
    return DistanceSquared(p, q);
}

static const d3material_t *find_material(const char *game, const char *name)
{
    char path[MAX_QPATH * 2];
    if (Q_concat(path, sizeof(path), game, "/", name) >= sizeof(path))
        return NULL;
    return D3Material_Find(path);
}

// where a light is: its light_origin if it has a model of its own
static const float *light_base(const d3ent_t *e)
{
    return e->has_light_origin ? e->light_origin : e->origin;
}

// where a light's light comes from
static void light_point(const d3ent_t *e, vec3_t out)
{
    const float *base = light_base(e);
    for (int c = 0; c < 3; c++)
        out[c] = base[c] + e->light_center[0] * e->axis[0][c] +
                 e->light_center[1] * e->axis[1][c] + e->light_center[2] * e->axis[2][c];
}

/* its material: with no "texture", lights/squarelight1, as Doom 3's game
   spawns it (Light.cpp: args->GetString("texture", "lights/squarelight1")) -
   the name the engine's list of the world's lights has it by (d3e_world_light_t
   .material), which the client matches it by (doom3.c d3sl_find). Read as
   lights/defaultpointlight, no light of mc_underground's without one matched
   by name: 2026-11-29, the power-out's light_5171, light_5174, light_2525. */
static const char *light_material(const d3ent_t *e)
{
    return e->texture[0] ? e->texture : "lights/squarelight1";
}

// Doom 3's fog and blend "lights" light nothing
static bool is_light_entity(const d3ent_t *e)
{
    return !Q_stricmp(e->classname, "light") && Q_strncasecmp(light_material(e), "fogs/", 5);
}

/* A FOG LIGHT'S OWN LAMP (Matt, 2026-12-15, comm1's annex, the two big
   window panes high on its east wall: "The first two should flicker"). A fog
   light lights nothing, but a model of its own is still its lamp: idLight
   gives the model its material as the reference shader whatever material
   that is (Light.cpp:343), and the renderer puts that material's stage-0
   colour now in the model's parm0-2 (tr_light.cpp:1255-1270), so a "colored"
   glow on it pulses with the light. comm1's light_4663 is fogs/glare_snd,
   "red sound * Parm0" with the hum light_broken_06, and its brush model is
   those two whiteblock panes; cpuboss's four cpillar*_glare (fogs/glare) are
   the only others in both campaigns. Such a light joins light_pass's list
   after the real lights, for its own model only: never a nearest glow's, a
   split or shared fixture's, a borrowed lamp's, the light a surface was lit
   by, or a fill light. d3_fog_lamps 0 (read at map load): left out, its lamp
   steady (as before). */
static bool fog_lamp(const d3ent_t *e)
{
    return !Q_stricmp(e->classname, "light") && !Q_strncasecmp(light_material(e), "fogs/", 5) && e->model[0];
}

/* A SPECTRUM'S LIGHT LIGHTS ONLY ITS SPECTRUM (d3_spectrum_lights 0, read at
   map load). A light whose material says "spectrum N" - admin's
   lights/roundfire_spectrumLight over the hell office's pentagram (light_5496,
   orange, no shadows), mc_underground's biground1_snd_spectrum in the
   invasion - shows in Doom 3 the surfaces of that spectrum and lights nothing
   else; those glow by it already (spectrum_style, client CL_D3_SpectrumLevel).
   As a fill light it lit the room round it: light_5496 was a 300-unit orange
   light over admin's floor (Matt, 2026-12-02). d3_spectrum_lights 1: a fill
   light again, as before. */
static bool spectrum_light(const char *game, const d3ent_t *e)
{
    const d3material_t *m = find_material(game, light_material(e));
    return m && m->spectrum > 0 && !Cvar_Get("d3_spectrum_lights", "0", 0)->integer;
}

/* THE POWER (client/doom3.c): whether a light's material reads the global
   shader parms, its level the map's power now */
static bool on_power(const char *game, const d3ent_t *light)
{
    const d3material_t *m = find_material(game, light_material(light));
    return m && m->reads_global;
}

// the style for (material, parms), a new one if there is room; 0 if not, or
// if it holds still (a sound's light, which nothing here hears). A fill
// light's style is its own: bsp_mesh.c's light_style_reaches_surf holds a
// styled light's reach against the surfaces of its style. `own`: the glow's
// own material, drawn still at its average; else a light's, whose fixture is
// drawn as the light at its peak (bsp.h bspd3style_t).
static int find_style(d3load_t *L, const char *game, const char *material, const float *parms, bool fill, bool own)
{
    char path[MAX_QPATH * 2];
    float p[12];

    if (Q_concat(path, sizeof(path), game, "/", material) >= sizeof(path))
        return 0;
    for (int k = 0; k < 12; k++)
        p[k] = parms ? parms[k] : (k < 4 ? 1.0f : 0.0f);

    /* A LIGHT FLICKERING WITH ITS SOUND (Matt, 2026-11-28: "Some of these
       blue lights near the ceiling are supposed to flicker (really subtle and
       fast flicker)"): lights/squarelight1_snd_mod reads ( 0.75 + ( 0.25 *
       sound ) ) * Parm0, the light's own hum - which this used to read as a
       steady 0.75, so it held still and had no style. The client now hears it
       (d3material_t.anim_sound, CL_D3_StyleSound). Its lights' colours (parm
       0-2) only scale it, and the style is against its peak, so one style
       serves every light of the material whatever its colour: a map has up to
       115 of them (delta2a) and 51 styles. Lights with one sound started it
       together as the map spawned, so in Doom 3 too they flicker as one. */
    const d3material_t *m = D3Material_Find(path);
    const bool sound = m && m->anim && m->anim_sound && !own;
    // on the map's power (THE POWER): the colour only scales it, so one style
    // serves them all, against full power
    const bool power = m && m->reads_global;
    if (power)
        p[0] = p[1] = p[2] = 1;
    const size_t from = sound ? 3 : 0;
    for (int i = 0; i < L->numstyles; i++)
        if (L->stylefill[i] == fill && L->styleown[i] == own && !strcmp(L->styles[i].material, path) &&
            !memcmp(L->styles[i].parms + from, p + from, sizeof(p) - from * sizeof(p[0])))
            return L->styles[i].style;
    if (L->numstyles >= q_countof(L->styles))
        return 0;

    if (!m || !m->anim)
        return 0;
    float mean, peak, low;
    D3Material_LevelStats(m, p, &mean, &peak, &low);
    if (!power && peak - low <= 0.02f * peak)
        return 0;
    bspd3style_t *st = &L->styles[L->numstyles];
    st->style = BSP_D3_FIRST_STYLE + L->numstyles;
    Q_strlcpy(st->material, path, sizeof(st->material));
    memcpy(st->parms, p, sizeof(p));
    st->full = own ? mean : max(peak, 0.01f);
    st->sound = sound;
    L->stylefill[L->numstyles] = fill;
    L->styleown[L->numstyles] = own;
    L->numstyles++;
    return st->style;
}

/* A LAMP ITS MAPPER PUT OUT. Doom 3 drew a "colored" glow at its entity's
   _color; here only the hue of it is kept (tint_material), so one the mapper
   coloured nearly black shone at full: delta1's three broken strips,
   striplight3_break in mode 1, _color 0.04 to 0.07 (Matt, 2026-12-21: "This
   white light should start off"). Under D3_DARK_GLOW of Doom 3's screen it is
   on one steady style at D3_DARK_LEVEL, and no light's fixture. */
#define D3_DARK_GLOW    0.2f
#define D3_DARK_LEVEL   0.01f
static bool dark_glow(const d3material_t *m, const d3ent_t *owner)
{
    if (!m->glow[0] || !m->glow_colored || m->anim || !owner)
        return false;
    const float glow = max(m->glow_color[0], max(m->glow_color[1], m->glow_color[2]));
    return max(owner->parms[0], max(owner->parms[1], owner->parms[2])) * (glow > 0 ? glow : 1) < D3_DARK_GLOW;
}

static int dark_style(d3load_t *L, const char *game, const char *material)
{
    if (L->darkstyle)
        return L->darkstyle;
    if (L->numstyles >= q_countof(L->styles))
        return 0;
    bspd3style_t *st = &L->styles[L->numstyles];
    memset(st, 0, sizeof(*st));
    if (Q_concat(st->material, sizeof(st->material), game, "/", material) >= sizeof(st->material))
        return 0;
    st->style = BSP_D3_FIRST_STYLE + L->numstyles;
    st->full = 1 / D3_DARK_LEVEL;   // its material holds still: a level of 1, over this
    L->stylefill[L->numstyles] = false;
    L->styleown[L->numstyles] = true;
    L->numstyles++;
    return L->darkstyle = st->style;
}

// the style of the glows seen only in spectrum (n)'s light (bspd3style_t.spectrum);
// 0 when there is no room
static int spectrum_style(d3load_t *L, int n)
{
    for (int i = 0; i < L->numstyles; i++)
        if (L->styles[i].spectrum == n)
            return L->styles[i].style;
    if (L->numstyles >= q_countof(L->styles))
        return 0;
    bspd3style_t *st = &L->styles[L->numstyles];
    memset(st, 0, sizeof(*st));
    st->style = BSP_D3_FIRST_STYLE + L->numstyles;
    st->full = 1;
    st->spectrum = n;
    L->stylefill[L->numstyles] = false;
    L->styleown[L->numstyles] = true;
    L->numstyles++;
    return st->style;
}

// a light whose style hears it (bspd3style_t.sound): once, where it stands
static void note_sound_light(d3load_t *L, int style, d3ent_t *light)
{
    if (!style || light->sound_noted)
        return;
    const int i = style - BSP_D3_FIRST_STYLE;
    if (i < 0 || i >= L->numstyles || !L->styles[i].sound)
        return;
    bspd3soundlight_t *s = array_push(&L->soundlights);
    s->style = style;
    VectorCopy(light->origin, s->origin);
    light->sound_noted = true;
}

/* A FIXTURE IN ITS LIGHT'S COLOUR (Matt 2026-11-28: "the emissive lights are
   the wrong colors in a lot of areas" - the lights behind the fence should be
   red, those under the walkway yellow; "Is there any way to figure out what
   color the lights are from the game data"). Doom 3 coloured a light by its
   entity's _color; its fixture's glow is drawn white, and here the glow IS the
   light. So a glowing triangle that is a light's fixture gets its material in
   that colour: "<material>#rrggbb" (D3_TINT), the hue only (the brightest
   channel 1: how bright stays pt_d3_emissive's), which vkpt material.c
   d3_glow_tint multiplies its glow by. -1: white enough (every channel 95%),
   or the name would not fit a texinfo. */
static int tint_material(d3load_t *L, const char *game, int material, const float *colour)
{
    const float peak = max(colour[0], max(colour[1], colour[2]));
    if (peak <= 0)
        return -1;
    byte c[3];
    for (int k = 0; k < 3; k++) {
        const float v = colour[k] / peak;
        c[k] = (byte)Q_rint((v < 0 ? 0 : v > 1 ? 1 : v) * 255);
    }
    if (min(c[0], min(c[1], c[2])) >= 242)
        return -1;
    char name[MAX_QPATH * 2];
    Q_snprintf(name, sizeof(name), "%s%c%02x%02x%02x", L->materials[material], D3_TINT, c[0], c[1], c[2]);
    if (strlen(game) + strlen(name) + 4 >= sizeof(((mtexinfo_t *)0)->name))
        return -1;
    return material_index(L, name);
}

// a colour tint_material would tint by (not white enough to leave alone)
static bool tinting_colour(const float *colour)
{
    const float peak = max(colour[0], max(colour[1], colour[2]));
    return peak > 0 && min(colour[0], min(colour[1], colour[2])) < peak * (241.5f / 255);
}

/* A FIXTURE'S FLARE. Doom 3 put a camera-facing halo ("deform flare":
   textures/sfx/flare, flaresizeable) on many fixtures, coloured by its own
   entity's _color - 172 on mars_city1. We draw no halos, so that colour went
   with them: the hangar's hanging modules (Matt 2026-11-28: "These lights
   should be a more blue color") have white strips, no light within reach, and
   teal flares (0.17 0.40 0.40) along each. A glow with no light of its own
   takes its flare's colour. */
typedef struct {
    vec3_t  mid;
    float   rad;
    int     tri, ent;
} d3flare_t;

/*
SCRIPTED LIGHTS. Matt, 2026-11-29: "Lots of lights flicker, strobe and change
colors. that should all be scripted to work" - and the hell invasion's lights
go out before its flash. The game changes a light it names: an entity that
targets it (a relay turning it on or off, target_light_fadein/out,
target_entity_setcolor, target_setinfluence), its map script ($light.On(),
fadeOutLight), a shot that breaks it; a "start_off" light is off until one
does. Here a fixture stood for its light at the light's full colour, always.

Now the fixture of such a light is on a style of its own, which the client
holds at how lit the light is now (engine API 18, d3e_world_light_t: its
colour against its _color, 0 while off) times its flicker. Styles are few
(BSP_D3_FIRST_STYLE..LAST, shared with the flickers), so the lights changed
together share one: those with the same changers (the entities that target
it and the script functions that name it), the same start, and, flickering,
the same flicker. A breakable light, which only a shot changes, is its own.
The most triangles first; past the styles' room, a light is drawn as before.
*/
typedef struct {
    uint32_t    key;            // its changers, summed
    int         light;          // the light it was found with (its flicker, start)
    int         tris;           // fixture triangles
    int         style;
} d3scripted_t;

#define D3_SCRIPTED_GROUPS  256

// the changers of light entity `e`, summed once each; 0: nothing changes it
static uint32_t light_changers(const d3load_t *L, const d3ent_t *e)
{
    uint32_t seen[64];
    int numseen = 0;
    uint32_t key = 0;
    if (e->name[0]) {
        const uint32_t self = d3_name_hash("", e->name, SIZE_MAX);
        for (int i = 0; i < L->links.count; i++) {
            const d3link_t *link = &ARRAY_AT(L->links, d3link_t, i);
            if (link->target != self)
                continue;
            int k;
            for (k = 0; k < numseen && seen[k] != link->source; k++)
                ;
            if (k < numseen)
                continue;
            if (numseen < q_countof(seen))
                seen[numseen++] = link->source;
            key += link->source * 2654435761u + 0x9e3779b9u;
        }
        // named by a string of the script: whole, or its start and a number
        const size_t namelen = strlen(e->name);
        for (int i = 0; i < L->scriptstrs.count; i++) {
            const d3scriptstr_t *str = &ARRAY_AT(L->scriptstrs, d3scriptstr_t, i);
            const size_t n = strlen(str->text);
            if (n > namelen || strncmp(e->name, str->text, n))
                continue;
            bool numbered = n < namelen;
            for (size_t c = n; c < namelen && numbered; c++)
                numbered = Q_isdigit(e->name[c]);
            if (n < namelen && !numbered)
                continue;
            int k;
            for (k = 0; k < numseen && seen[k] != str->source; k++)
                ;
            if (k < numseen)
                continue;
            if (numseen < q_countof(seen))
                seen[numseen++] = str->source;
            key += str->source * 2654435761u + 0x9e3779b9u;
        }
    }
    if (!key && e->breakable && e->name[0])
        key = d3_name_hash("break:", e->name, SIZE_MAX);
    if (!key && e->start_off)
        key = d3_name_hash("off:", e->name[0] ? e->name : "?", SIZE_MAX);
    if (key && e->start_off)
        key = key * 31u + 17u;
    return key;
}

// the style a scripted light's fixture is drawn on: its group's, made if there
// is room (scripted_groups)
static int scripted_style(d3load_t *L, const char *game, d3scripted_t *g)
{
    if (g->style)
        return g->style > 0 ? g->style : 0;
    if (L->numstyles >= q_countof(L->styles)) {
        g->style = -1;
        return 0;
    }
    const d3ent_t *light = &ARRAY_AT(L->ents, d3ent_t, g->light);
    char path[MAX_QPATH * 2];
    if (Q_concat(path, sizeof(path), game, "/", light_material(light)) >= sizeof(path)) {
        g->style = -1;
        return 0;
    }
    const d3material_t *m = D3Material_Find(path);
    float peak = 1;
    if (m && m->anim)
        D3Material_LevelStats(m, light->parms, NULL, &peak, NULL);
    bspd3style_t *st = &L->styles[L->numstyles];
    memset(st, 0, sizeof(*st));
    st->style = BSP_D3_FIRST_STYLE + L->numstyles;
    Q_strlcpy(st->material, path, sizeof(st->material));
    memcpy(st->parms, light->parms, sizeof(st->parms));
    st->full = max(peak, 0.01f);
    st->sound = m && m->anim && m->anim_sound;
    st->scripted = true;
    L->stylefill[L->numstyles] = false;
    L->styleown[L->numstyles] = false;
    L->numstyles++;
    g->style = st->style;
    return g->style;
}

// the group of scripted light `l` (an index into L->ents), -1 none
static int scripted_group(d3load_t *L, const char *game, d3scripted_t *groups, int *numgroups, int l)
{
    d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, l);
    const uint32_t key = light_changers(L, e);
    if (!key)
        return -1;
    // a flicker of its own: grouped only with the same flicker
    char path[MAX_QPATH * 2];
    const d3material_t *m = NULL;
    if (Q_concat(path, sizeof(path), game, "/", light_material(e)) < sizeof(path))
        m = D3Material_Find(path);
    for (int i = 0; i < *numgroups; i++) {
        d3scripted_t *g = &groups[i];
        if (g->key != key)
            continue;
        const d3ent_t *o = &ARRAY_AT(L->ents, d3ent_t, g->light);
        if (o->start_off != e->start_off)
            continue;
        if (m && m->anim && (Q_stricmp(light_material(o), light_material(e)) ||
                             memcmp(o->parms, e->parms, sizeof(e->parms))))
            continue;
        return i;
    }
    if (*numgroups >= D3_SCRIPTED_GROUPS)
        return -1;
    d3scripted_t *g = &groups[(*numgroups)++];
    memset(g, 0, sizeof(*g));
    g->key = key;
    g->light = l;
    return *numgroups - 1;
}

/* A NAME PUT TOGETHER (SCRIPT-MOVED). delta1's power turns its door lamps red
   and back to white by "dl_ent1 = sys.getEntity ("dl_" + i);" then
   "dl_ent1.setColor( 1, 1, 1 );", its emergency lamps (sl_1..5) off the same
   way: no $name to go by, and those not changed by an entity too were baked,
   in one colour for good (Matt, 2026-12-21: "this red light in the middle
   should have turned white when the power is supposed to come on"). What each
   variable was last given is kept, and a call on it noted. */
typedef struct {
    char            var[32];
    d3scriptname_t  name;
} d3scriptvar_t;

static const char *script_space(const char *p, const char *end)
{
    while (p < end && Q_isspace(*p))
        p++;
    return p;
}

// a "string" at p into out; past it, or NULL
static const char *script_string(const char *p, const char *end, char *out, size_t size)
{
    if (p >= end || *p != '"')
        return NULL;
    const char *s = ++p;
    while (p < end && *p != '"')
        p++;
    if (p >= end || (size_t)(p - s) >= size)
        return NULL;
    memcpy(out, s, p - s);
    out[p - s] = 0;
    Q_strlwr(out);
    return p + 1;
}

// "= sys.getEntity ( "start" [+ number [+ "end"]] )" at p
static bool script_get_entity(const char *p, const char *end, d3scriptname_t *n)
{
    static const char *const words[] = { "=", "sys", ".", "getentity", "(" };
    memset(n, 0, sizeof(*n));
    for (int i = 0; i < q_countof(words); i++) {
        const size_t len = strlen(words[i]);
        p = script_space(p, end);
        if ((size_t)(end - p) < len || Q_strncasecmp(p, words[i], len))
            return false;
        p += len;
    }
    p = script_string(script_space(p, end), end, n->start, sizeof(n->start));
    if (!p || !n->start[0])
        return false;
    p = script_space(p, end);
    if (p < end && *p == ')')
        return true;
    if (p >= end || *p != '+')
        return false;
    p = script_space(p + 1, end);
    const char *v = p;
    while (p < end && (Q_isalnum(*p) || *p == '_'))
        p++;
    if (p == v)
        return false;
    n->numbered = true;
    p = script_space(p, end);
    if (p < end && *p == ')')
        return true;
    if (p >= end || *p != '+')
        return false;
    p = script_string(script_space(p + 1, end), end, n->end, sizeof(n->end));
    if (!p)
        return false;
    p = script_space(p, end);
    return p < end && *p == ')';
}

static bool script_names(const d3scriptname_t *n, const char *name)
{
    const size_t len = strlen(n->start);
    if (Q_strncasecmp(name, n->start, len))
        return false;
    name += len;
    if (n->numbered) {
        if (!Q_isdigit(*name))
            return false;
        while (Q_isdigit(*name))
            name++;
    }
    return !Q_stricmp(name, n->end);
}

// the map script's functions and the entities each names ($name): links
static void parse_script(d3load_t *L, const char *p, const char *end)
{
    char func[MAX_QPATH] = "?";
    d3scriptvar_t vars[16];
    int numvars = 0;
    while (p < end) {
        if (p[0] == '/' && p + 1 < end && p[1] == '/') {
            while (p < end && *p != '\n')
                p++;
            continue;
        }
        if (p[0] == '/' && p + 1 < end && p[1] == '*') {
            p += 2;
            while (p + 1 < end && !(p[0] == '*' && p[1] == '/'))
                p++;
            p += 2;
            continue;
        }
        if (*p == '"') {
            const char *s = p + 1;
            for (p++; p < end && *p != '"'; p++)
                if (*p == '\\' && p + 1 < end)
                    p++;
            if (p - s > 0 && (size_t)(p - s) < sizeof(((d3scriptstr_t *)0)->text)) {
                d3scriptstr_t *str = array_push(&L->scriptstrs);
                memcpy(str->text, s, p - s);
                str->text[p - s] = 0;
                Q_strlwr(str->text);
                str->source = d3_name_hash("fn:", func, SIZE_MAX);
            }
            p++;
            continue;
        }
        if (*p == '$') {
            const char *s = ++p;
            while (p < end && (Q_isalnum(*p) || *p == '_'))
                p++;
            if (p > s) {
                d3link_t *link = array_push(&L->links);
                link->target = d3_name_hash("", s, p - s);
                link->source = d3_name_hash("fn:", func, SIZE_MAX);
                // "$name.call (": what the call does to it (SCRIPT-MOVED)
                const char *q = p;
                while (q < end && Q_isspace(*q))
                    q++;
                if (q < end && *q == '.') {
                    q++;
                    while (q < end && Q_isspace(*q))
                        q++;
                    const char *c = q;
                    while (q < end && (Q_isalnum(*q) || *q == '_'))
                        q++;
                    const int how = q > c ? script_changes(c, q - c) : 0;
                    if (how) {
                        uint32_t *h = array_push(&L->scriptmoved);
                        *h = (link->target & ~1u) | (how == 2 ? 1u : 0u);
                    }
                }
            }
            continue;
        }
        if (Q_isalpha(*p) || *p == '_') {
            const char *s = p;
            while (p < end && (Q_isalnum(*p) || *p == '_'))
                p++;
            // "void <name> (": a function from here on
            if (p - s == 4 && !strncmp(s, "void", 4)) {
                const char *q = p;
                while (q < end && Q_isspace(*q))
                    q++;
                const char *n = q;
                while (q < end && (Q_isalnum(*q) || *q == '_'))
                    q++;
                const char *name_end = q;
                while (q < end && Q_isspace(*q))
                    q++;
                if (name_end > n && q < end && *q == '(' && (size_t)(name_end - n) < sizeof(func)) {
                    memcpy(func, n, name_end - n);
                    func[name_end - n] = 0;
                    numvars = 0;
                }
                continue;
            }
            // a variable given an entity by name, or a call on one
            // (A NAME PUT TOGETHER)
            if ((size_t)(p - s) >= sizeof(vars[0].var))
                continue;
            int var = 0;
            while (var < numvars && (strlen(vars[var].var) != (size_t)(p - s) || strncmp(vars[var].var, s, p - s)))
                var++;
            const char *q = script_space(p, end);
            d3scriptname_t name;
            if (q < end && *q == '=' && script_get_entity(q, end, &name)) {
                if (var < q_countof(vars)) {
                    memcpy(vars[var].var, s, p - s);
                    vars[var].var[p - s] = 0;
                    vars[var].name = name;
                    numvars = max(numvars, var + 1);
                }
            } else if (q < end && *q == '.' && var < numvars) {
                const char *call = q = script_space(q + 1, end);
                while (q < end && (Q_isalnum(*q) || *q == '_'))
                    q++;
                const int how = q > call ? script_changes(call, q - call) : 0;
                if (how) {
                    d3scriptname_t *n = array_push(&L->scriptnames);
                    *n = vars[var].name;
                    n->how = how;
                }
            }
            continue;
        }
        p++;
    }
}

/*
SPLIT FIXTURES. A glowing triangle is the fixture of the one light nearest it
(light_pass), but one long strip can be under several: mc_underground's
corridor by the maintenance office is a lfwall2glow strip of four 104-unit
triangles under six lights, one of them lights/square_flicker (light 82) -
nearer another light all over each triangle as a whole, so no face stood for
it and its flicker showed nowhere (Matt, 2026-11-29: "none of the flickering
light styles have been implemented", "still alot not working. Especially
with the light styles and lights going on and off when they are supposed
to"). 150 of mc_underground's lights that flicker, switch or fade had a glow
within 128 units that a neighbour had all of. Where a glowing world triangle
is in reach of two or more lights, one of which the game or its material
changes, and its parts are nearest different ones, it is cut into a grid of
pieces about D3_SPLIT_SIZE across, each the fixture of the light nearest it
(a piece no light reaches stays its whole triangle's) - as Doom 3 lights each
part of the strip by the light over it. d3_split_fixtures 0 (read at map
load): whole, as before.
*/
#define D3_SPLIT_SIZE       16.0f
#define D3_SPLIT_MAX        16          // pieces along an edge at most
#define D3_SPLIT_CANDIDATES 16
#define D3_SPLIT_BUDGET     65536       // pieces a map can add

// the point (u along v0->v1, w along v0->v2) of a triangle
static void split_vert(const d3tri_t *tri, int n, int a, int b, d3vert_t *out)
{
    if (a == 0 && b == 0) {
        *out = tri->v[0];
        return;
    }
    if (a == n && b == 0) {
        *out = tri->v[1];
        return;
    }
    if (a == 0 && b == n) {
        *out = tri->v[2];
        return;
    }
    const float u = (float)a / n, w = (float)b / n, z = 1 - u - w;
    for (int c = 0; c < 3; c++) {
        out->xyz[c] = tri->v[0].xyz[c] * z + tri->v[1].xyz[c] * u + tri->v[2].xyz[c] * w;
        out->normal[c] = tri->v[0].normal[c] * z + tri->v[1].normal[c] * u + tri->v[2].normal[c] * w;
    }
    for (int c = 0; c < 2; c++)
        out->st[c] = tri->v[0].st[c] * z + tri->v[1].st[c] * u + tri->v[2].st[c] * w;
    if (VectorNormalize(out->normal) < 1e-6f)
        VectorCopy(tri->v[0].normal, out->normal);
}

// a piece of the n by n grid: (i, j) up, or the one down between it and its neighbours
static void split_piece(const d3tri_t *tri, int n, int i, int j, bool down, d3tri_t *out)
{
    static const int up[3][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 } };
    static const int dn[3][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 } };
    const int (*c)[2] = down ? dn : up;
    *out = *tri;
    for (int k = 0; k < 3; k++)
        split_vert(tri, n, i + c[k][0], j + c[k][1], &out->v[k]);
}

// of `cand`, the light nearest the triangle in reach (light_pass's rule), -1 none
static int split_nearest(const d3tri_t *tri, const int *cand, int numcand, const vec3_t *points)
{
    float best2 = D3_FIXTURE_REACH * D3_FIXTURE_REACH;
    int best = -1;
    for (int k = 0; k < numcand; k++) {
        const float d2 = point_tri_dist2(points[cand[k]], tri->v[0].xyz, tri->v[1].xyz, tri->v[2].xyz);
        if (d2 < best2) {
            best2 = d2;
            best = cand[k];
        }
    }
    return best;
}

static bool split_sliver(const d3tri_t *tri)
{
    vec3_t e1, e2, n;
    VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, e1);
    VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, e2);
    CrossProduct(e2, e1, n);
    return VectorLength(n) < 1e-6f;
}

static void split_fixtures(d3load_t *L, const char *game, const d3material_t **mats, const int *lights,
                           const vec3_t *points, int numlights, const int *entlight)
{
    if (!numlights || !Cvar_Get("d3_split_fixtures", "1", 0)->integer)
        return;

    // the lights that change: the game's (light_changers), off at the start,
    // breakable, carried, or flickering by their material
    bool *changes = Z_Mallocz(sizeof(bool) * numlights);
    int numchanging = 0;
    for (int l = 0; l < numlights; l++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
        char path[MAX_QPATH * 2];
        const d3material_t *lm = NULL;
        if (Q_concat(path, sizeof(path), game, "/", light_material(e)) < sizeof(path))
            lm = D3Material_Find(path);
        changes[l] = light_changers(L, e) != 0 || e->start_off || e->breakable || e->bound ||
                     e->script_carried || (lm && lm->anim);
        numchanging += changes[l];
    }
    if (!numchanging) {
        Z_Free(changes);
        return;
    }

    const int world = L->firstsubtri;
    d3array_t out = ARRAY(d3tri_t), pin = ARRAY(int);
    int cut = 0, pieces = 0;
    for (int t = 0; t < L->tris.count; t++) {
        const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        const d3material_t *m = mats[tri->material];
        int cand[D3_SPLIT_CANDIDATES], numcand = 0, n = 0;
        bool changing = false;
        if (t < world && m && m->glow[0] && m->spectrum <= 0 && !(tri->ent >= 0 && entlight[tri->ent] >= 0) &&
            pieces < D3_SPLIT_BUDGET) {
            vec3_t mid;
            float rad2 = 0, edge = 0;
            VectorAdd(tri->v[0].xyz, tri->v[1].xyz, mid);
            VectorAdd(mid, tri->v[2].xyz, mid);
            VectorScale(mid, 1.0f / 3, mid);
            for (int k = 0; k < 3; k++) {
                rad2 = max(rad2, DistanceSquared(mid, tri->v[k].xyz));
                edge = max(edge, Distance(tri->v[k].xyz, tri->v[(k + 1) % 3].xyz));
            }
            const float rad = sqrtf(rad2);
            for (int l = 0; l < numlights && numcand < D3_SPLIT_CANDIDATES; l++) {
                if (Distance(points[l], mid) - rad > D3_FIXTURE_REACH)
                    continue;
                if (point_tri_dist2(points[l], tri->v[0].xyz, tri->v[1].xyz, tri->v[2].xyz) >=
                    D3_FIXTURE_REACH * D3_FIXTURE_REACH)
                    continue;
                cand[numcand++] = l;
                changing |= changes[l];
            }
            // a lamp on the map's power, between its power lights (THE POWER)
            if (m->reads_global) {
                int on = 0;
                for (int k = 0; k < numcand; k++)
                    if (on_power(game, &ARRAY_AT(L->ents, d3ent_t, lights[cand[k]])))
                        cand[on++] = cand[k];
                if (on)
                    numcand = on;
            }
            if (numcand >= 2 && changing)
                n = min((int)ceilf(edge / D3_SPLIT_SIZE), D3_SPLIT_MAX);
        }
        if (n >= 2) {
            // its pieces' lights: all the one light = it stays whole
            const int whole = split_nearest(tri, cand, numcand, points);
            bool differ = false;
            for (int i = 0; i < n && !differ; i++)
                for (int j = 0; i + j < n && !differ; j++)
                    for (int down = 0; down < 2 && !differ; down++) {
                        if (down && i + j > n - 2)
                            continue;
                        d3tri_t piece;
                        split_piece(tri, n, i, j, down, &piece);
                        const int l = split_nearest(&piece, cand, numcand, points);
                        differ = l >= 0 && l != whole;
                    }
            if (differ) {
                for (int i = 0; i < n; i++)
                    for (int j = 0; i + j < n; j++)
                        for (int down = 0; down < 2; down++) {
                            if (down && i + j > n - 2)
                                continue;
                            d3tri_t piece;
                            split_piece(tri, n, i, j, down, &piece);
                            if (split_sliver(&piece))
                                continue;
                            const int l = split_nearest(&piece, cand, numcand, points);
                            *(d3tri_t *)array_push(&out) = piece;
                            *(int *)array_push(&pin) = l >= 0 ? l : whole;
                            pieces++;
                        }
                cut++;
                continue;
            }
        }
        *(d3tri_t *)array_push(&out) = *tri;
        *(int *)array_push(&pin) = -1;
    }
    Z_Free(changes);
    if (!cut) {
        array_free(&out);
        array_free(&pin);
        return;
    }

    // the game's brush models after the world's, as before
    const int added = out.count - L->tris.count;
    for (int s = 0; s < L->numsubs; s++)
        L->subfirst[s] += added;
    L->firstsubtri += added;
    array_free(&L->tris);
    L->tris = out;
    Z_Free(L->tripin);
    L->tripin = pin.data;   // the array's own, freed with L
    Com_DPrintf("Doom 3 map: %d glowing triangles under several lights cut into %d pieces\n", cut, pieces);
}

/*
SHARED FIXTURES. Two lights in one place, one lamp: mc_underground's
light_2414 and light_51499 stand together over a console, red and on, green
and off, and red2green_relay toggles both - the lamp goes from red to green.
Its faces were the red one's (the first, nearest), and went dark. Lights
within D3_SHARE_DIST of each other share their fixture: a slot of its own
after the map's lights (bspd3light_t.share), their colours now summed against
the brightest one's _color, the faces untinted (client/doom3.c d3sl_shares).
*/
#define D3_SHARE_DIST       1.0f

/*
FLICKERING LIGHTS BORROW A LAMP (d3_flicker_lamps, d3_flicker_reach; read at
map load). Matt, 2026-11-29, mc_underground: "This light should be
flickering", then "I am not seeing these two emissive lights flicker at all".
Doom 3 lights a room with its light entities; a hum light (lights/*_snd: "red
sound * Parm0"), square_flicker, round_flicker, round_sin or rotate pulses the
light it CASTS, and the room pulses with it. Here the glows are the light, and
a light is only a glow's when it stands within D3_FIXTURE_REACH of it. 70 of
the map's flickering lights had none: the mapper put them 50-200 units off the
lamp, which a steady light placed nearer had (light 375, a biground1_snd 79
units from the ceiling strip of the steady biground1 376, by the electrical
box at 646 -720) - so nothing near them pulsed at all.

Now such a light - a hum, a flicker, a slow pulse or a broken lamp (not a
fire, a vent's pattern, a beacon), on from the start, standing still, nothing
glowing in its reach - takes the nearest LAMP within d3_flicker_reach that is
no light's or a plain steady light's (never one the game switches or fades:
a power-out still darkens it), and whose colour is its own (D3_BORROW_HUE: a
green pulse does not turn a white strip green): that lamp's triangles of the
same material around it become its fixture (it glows as the flickering light
is lit, LIVE LIGHTS). A
lamp is a glow under base_light/ or lfwall*, or a model under
mapobjects/lights/ - never a console, screen, door light or sign: those were
steady in Doom 3, and blinking would be new. A steady light left with no
fixture becomes a dormant fill light, as every lampless light is. 0: as
before; 2: also lists each one in the console.
*/
#define D3_BORROW_SPAN      48.0f   // a lamp's triangles: this near the nearest one's middle
#define D3_BORROW_HUE       0.35f   // a channel against the brightest: this far apart at most

/* The particle system of the func_emitter nearest `at`, within
   D3_LAMP_EMITTER_REACH (bspd3light_t.emitter): mc_underground's fire jets
   (firejet.prt) each have a lamp of their own beside them, lights/roundfire2,
   46 to 76 units off - Doom 3's light for its fire's particles. */
#define D3_LAMP_EMITTER_REACH   160.0f

static void nearest_emitter(const d3load_t *L, const vec3_t at, char *out, size_t size)
{
    float best = D3_LAMP_EMITTER_REACH * D3_LAMP_EMITTER_REACH;
    *out = 0;
    for (int i = 0; i < L->ents.count; i++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, i);
        if (Q_stricmp(e->classname, "func_emitter") || !e->model[0])
            continue;
        const char *ext = COM_FileExtension(e->model);
        if (Q_stricmp(ext, ".prt"))
            continue;
        const float d2 = DistanceSquared(e->origin, at);
        if (d2 >= best)
            continue;
        best = d2;
        COM_StripExtension(out, COM_SkipPath(e->model), size);
        Q_strlwr(out);
    }
}

static bool lamp_material(const char *name)
{
    char lower[MAX_QPATH * 2];
    Q_strlcpy(lower, name, sizeof(lower));
    Q_strlwr(lower);
    if (strstr(lower, "blinky"))
        return false;
    return strstr(lower, "/base_light/") || strstr(lower, "/lfwall") || strstr(lower, "mapobjects/lights/");
}

// a light that flickers as a lamp does: a hum, a flicker, a slow pulse, a
// broken lamp - not a fire, a vent's pattern, a turning beacon
static bool lamp_flicker_material(const char *name)
{
    char lower[MAX_QPATH * 2];
    Q_strlcpy(lower, name, sizeof(lower));
    Q_strlwr(lower);
    return strstr(lower, "_snd") || strstr(lower, "flicker") || strstr(lower, "round_sin") ||
           strstr(lower, "blamplight");
}

// a lamp keeps its colour: the light that takes it has the colour it shows
// (its light's, or none, white), each against its brightest channel
static bool lamp_colour_matches(const float *a, const float *b)
{
    static const float white[3] = { 1, 1, 1 };
    if (!b)
        b = white;
    const float ma = max(max(a[0], a[1]), max(a[2], 1e-3f));
    const float mb = max(max(b[0], b[1]), max(b[2], 1e-3f));
    for (int c = 0; c < 3; c++)
        if (fabsf(a[c] / ma - b[c] / mb) > D3_BORROW_HUE)
            return false;
    return true;
}

static void tri_middle(const d3tri_t *tri, vec3_t mid)
{
    VectorAdd(tri->v[0].xyz, tri->v[1].xyz, mid);
    VectorAdd(mid, tri->v[2].xyz, mid);
    VectorScale(mid, 1.0f / 3, mid);
}

static void borrow_lamps(d3load_t *L, const char *game, const d3material_t **mats, const int *lights,
                         const vec3_t *points, int numlights, const int *entlight, int *tribest,
                         const int *lightgroup, d3scripted_t *groups)
{
    const int mode = Cvar_Get("d3_flicker_lamps", "1", 0)->integer;
    if (!numlights || !mode)
        return;
    const float reach = Cvar_Get("d3_flicker_reach", "160", 0)->value;
    if (reach <= 0)
        return;
    const int numtris = L->tris.count;

    // the lights that flicker by their material, and how many triangles each has
    bool *flickers = Z_Mallocz(sizeof(bool) * numlights);
    bool *borrower = Z_Mallocz(sizeof(bool) * numlights);
    bool *lender = Z_Mallocz(sizeof(bool) * numlights);
    int *owned = Z_Mallocz(sizeof(int) * numlights);
    for (int l = 0; l < numlights; l++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
        char path[MAX_QPATH * 2];
        const d3material_t *lm = NULL;
        if (Q_concat(path, sizeof(path), game, "/", light_material(e)) < sizeof(path))
            lm = D3Material_Find(path);
        flickers[l] = lm && lm->anim;
        borrower[l] = flickers[l] && lamp_flicker_material(light_material(e)) && !e->start_off &&
                      !e->breakable && !e->bound && !e->script_carried;
        // a lamp is only taken from a light that just shines: never from one
        // the game switches, fades or carries (a power-out still darkens it)
        lender[l] = !flickers[l] && !e->scripted && !e->start_off && !e->breakable && !e->bound &&
                    !e->script_carried;
    }
    // (a fog light's own lamp, past numlights, is never lent or borrowed)
    for (int t = 0; t < numtris; t++)
        if (tribest[t] >= 0 && tribest[t] < numlights)
            owned[tribest[t]]++;

    // the lamps: glowing world triangles of a lamp's material, not a light's own model's
    bool *lamp = Z_Mallocz(max(numtris, 1));
    bool *lampmat = Z_Mallocz(max(L->nummaterials, 1));
    for (int i = 0; i < L->nummaterials; i++)
        lampmat[i] = mats[i] && mats[i]->glow[0] && mats[i]->spectrum <= 0 &&
                     lamp_material(L->materials[i]);
    for (int t = 0; t < min(numtris, L->firstsubtri); t++) {
        const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        lamp[t] = lampmat[tri->material] && !(tri->ent >= 0 && entlight[tri->ent] >= 0);
    }

    int borrowers = 0, borrowed = 0;
    for (int l = 0; l < numlights; l++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
        if (!borrower[l] || owned[l])
            continue;
        // the nearest lamp it can take: no light's, or a steady light's of its colour
        float best2 = reach * reach;
        int near = -1;
        for (int t = 0; t < min(numtris, L->firstsubtri); t++) {
            if (!lamp[t])
                continue;
            const int o = tribest[t];
            if (o >= 0 && !lender[o])
                continue;
            if (!lamp_colour_matches(e->parms, o >= 0 ? ARRAY_AT(L->ents, d3ent_t, lights[o]).parms : NULL))
                continue;
            const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
            const float d2 = point_tri_dist2(points[l], tri->v[0].xyz, tri->v[1].xyz, tri->v[2].xyz);
            if (d2 < best2) {
                best2 = d2;
                near = t;
            }
        }
        if (near < 0)
            continue;
        // it and its fellows: the same material, the same light, round it
        const d3tri_t *first = &ARRAY_AT(L->tris, d3tri_t, near);
        const int from = tribest[near], material = first->material;
        vec3_t centre;
        tri_middle(first, centre);
        int took = 0;
        for (int t = 0; t < min(numtris, L->firstsubtri); t++) {
            const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
            if (!lamp[t] || tri->material != material || tribest[t] != from)
                continue;
            vec3_t mid;
            tri_middle(tri, mid);
            if (Distance(mid, centre) > D3_BORROW_SPAN)
                continue;
            if (from >= 0) {
                owned[from]--;
                if (lightgroup[from] >= 0)
                    groups[lightgroup[from]].tris--;
            }
            tribest[t] = l;
            owned[l]++;
            if (lightgroup[l] >= 0)
                groups[lightgroup[l]].tris++;
            took++;
        }
        if (mode >= 2)  // 2: and which
            Com_Printf("Doom 3 map: flickering light %d (%s, %s) took %d triangles of %s %.0f units off%s%s\n",
                       l + 1, e->name, light_material(e), took, L->materials[material],
                       sqrtf(best2), from >= 0 ? " from light " : "", from >= 0 ? va("%d", from + 1) : "");
        borrowers++;
        borrowed += took;
    }
    if (borrowers)
        Com_Printf("Doom 3 map: %d flickering lights borrowed a lamp (%d triangles)\n", borrowers, borrowed);
    Z_Free(lampmat);
    Z_Free(lamp);
    Z_Free(owned);
    Z_Free(lender);
    Z_Free(borrower);
    Z_Free(flickers);
}

/*
LIT, NOT GLOWING. A surface Doom 3 drew no glow on - a door frame's painted
strip, a sign - looks lit only by the lights on it: when they go out, it goes
dark. Given a glow of its own here (a .mat texture_emissive, as Matt's
techdr1frame_mcu_d_emit on mc_underground's door frames) it glowed on through
the power cut (Matt, 2026-11-30: "What about this door light? It's suppose to
turn off when the other lights in the room cut out"; he lights the maps with
emissives in place of Doom 3's lights, so every glow he adds stands for the
light that lit that spot). So every world triangle with no Doom 3 glow
follows the light that lit it most (LIVE LIGHTS): one it is inside the box
of, facing where the light comes from, brightest there - its colour times
the falloff to the box's edge times the angle. On, off, faded, flickering as
that light is. A triangle with no glow of any kind shows no change: the
level scales emission only. Lights that ride things, start off or are hidden
are passed over - they light it somewhere else or later. Shadows are not
traced: through a wall inside its box a light could win.
*/
static int lit_by(const d3load_t *L, const int *lights, const vec3_t *points, int numlights, const d3tri_t *tri)
{
    vec3_t mid, e1, e2, n;
    VectorAdd(tri->v[0].xyz, tri->v[1].xyz, mid);
    VectorAdd(mid, tri->v[2].xyz, mid);
    VectorScale(mid, 1.0f / 3, mid);
    // its front (as D3_DECAL_LIFT lifts a decal toward it)
    VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, e1);
    VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, e2);
    CrossProduct(e2, e1, n);
    if (VectorNormalize(n) <= 0)
        return -1;

    int best = -1;
    float best_score = 0;
    for (int l = 0; l < numlights; l++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
        if (!e->live || e->start_off || e->hide || e->bound || e->script_carried)
            continue;
        const float bright = max(e->parms[0], max(e->parms[1], e->parms[2]));
        if (bright <= 0)
            continue;
        const float *base = light_base(e);
        vec3_t d;
        VectorSubtract(mid, base, d);
        float q = 0;
        int k;
        for (k = 0; k < 3; k++) {
            const float r = e->light_radius[k];
            const float x = DotProduct(d, e->axis[k]);
            if (r <= 0 || fabsf(x) >= r)
                break;
            q += (x / r) * (x / r);
        }
        if (k < 3 || q >= 1)
            continue;
        vec3_t to;
        VectorSubtract(points[l], mid, to);
        const float c = VectorNormalize(to) > 0 ? DotProduct(n, to) : 1.0f;
        if (c <= 0.05f)
            continue;
        const float score = bright * (1.0f - sqrtf(q)) * c;
        if (score > best_score) {
            best_score = score;
            best = l;
        }
    }
    return best;
}

/*
A LAMP'S OWN LIGHT. A light standing right at a surface Doom 3 drew no glow
on is that lamp's own light: Doom 3 put it there to make the lamp look lit, and
nothing else - mars_city2's emergency lights (func_static_4457/4460, emerlight.ase)
have a 12x12x16 light inside each head (light_4781/4782, 4784/4785), off until
the blackout's relay_24 turns them on. Matt gave the heads' glass a glow of its
own (stained glass with a lamp behind it, emerlight_light in mars_city2.mat) and
took away the lights placed there (Matt, 2026-12-05: "When these are supposed to
come on can we just switch the emissive on on the lights instead of spawning the
sphere lights?"). LIT, NOT GLOWING (lit_by) passes over lights that start off,
so the glass followed a room light or none: lit before the blackout, and one of
them went out with the room. Now a light that starts off (or hidden) and lights
little more than the lamp - every radius at most D3_LAMP_LIGHT_SIZE - standing
within d3_lamp_light_reach units of the triangle (16; the heads' glass is 1-9
units from its light, the floods 4783/4786 are bigger and further) is its light,
the nearest of them; lit_by when there is none. On mars_city2 that is the glass
of all 7 emergency lights, every one of them off until its script turns it on,
and nothing else Matt's .mats light; on mc_underground nothing (offline loader,
2026-12-05: with any light at all, not only small ones that start off, door
frames there took round_sin lock lights and start_off alarm lights). Lights that
ride things are still passed over: the triangle stays where the map put it.
d3_lamp_light_reach 0 (read at map load): lit_by only, as before.
*/
#define D3_LAMP_LIGHT_SIZE  32.0f

static int lamp_light(const d3load_t *L, const int *lights, const vec3_t *points, int numlights,
                      const d3tri_t *tri, float reach)
{
    if (reach <= 0)
        return -1;
    vec3_t mid;
    float rad2 = 0;
    VectorAdd(tri->v[0].xyz, tri->v[1].xyz, mid);
    VectorAdd(mid, tri->v[2].xyz, mid);
    VectorScale(mid, 1.0f / 3, mid);
    for (int k = 0; k < 3; k++)
        rad2 = max(rad2, DistanceSquared(mid, tri->v[k].xyz));
    const float rad = sqrtf(rad2);

    int best = -1;
    float best2 = reach * reach;
    for (int l = 0; l < numlights; l++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
        if (!e->live || e->bound || e->script_carried || !(e->start_off || e->hide))
            continue;
        if (max(e->light_radius[0], max(e->light_radius[1], e->light_radius[2])) > D3_LAMP_LIGHT_SIZE)
            continue;
        if (Distance(points[l], mid) - rad > reach)
            continue;
        const float d2 = point_tri_dist2(points[l], tri->v[0].xyz, tri->v[1].xyz, tri->v[2].xyz);
        if (d2 <= best2) {
            best2 = d2;
            best = l;
        }
    }
    return best;
}

// a decal, lifted off its wall: those the script says are, and the cut-outs
// under decals/ that it does not (pipe caps, signs, vents)
static bool is_lifted_decal(const d3load_t *L, const d3material_t *m, int material)
{
    return m && (m->decal || (m->overlay && !m->ghost) || strstr(L->materials[material], "decals/"));
}

/* COPLANAR DECALS, ONE ABOVE THE OTHER. Matt, 2026-12-01, mc_underground's
   airlock 1: "a square the follows the player around on the floor", "that
   dark block that moves with the camera". Doom 3 lays decals over one another
   in one plane - stainwall, stainwallfade and stainwallfadered on that floor,
   all at z -231.5 (the .proc) - and GL blends every one of them. Lifted alike
   (D3_DECAL_LIFT) they stayed in one plane: the camera ray met one, and
   skip_multiply_decals (primary_rays.rgen) went on from 0.01 past it, so the
   others at the same distance were never met. Which decal a pixel got was
   down to the rounding of each ray's hit distance: straight-edged blocks of
   one stain or the other, moving as the view moved (self-test 31: the same
   with lamps, sphere lights or bounces off - the albedo, not the light).
   Now, in .proc order, a decal surface that overlaps an earlier one in its
   plane goes D3_DECAL_LAYER above the highest of them, so the ray meets each
   in turn. d3_decal_layers 0 (at map load): one lift for all, as before. */
typedef struct {
    vec3_t  mins, maxs;
    int     first, count;   // its decal triangles in decal_tris
    bool    set;
} d3decalsurf_t;

static bool decal_tris_overlap(const d3tri_t *a, const d3tri_t *b)
{
    vec3_t e1, e2, na, nb, amins, amaxs, bmins, bmaxs;
    VectorSubtract(a->v[1].xyz, a->v[0].xyz, e1);
    VectorSubtract(a->v[2].xyz, a->v[0].xyz, e2);
    CrossProduct(e2, e1, na);
    VectorSubtract(b->v[1].xyz, b->v[0].xyz, e1);
    VectorSubtract(b->v[2].xyz, b->v[0].xyz, e2);
    CrossProduct(e2, e1, nb);
    if (VectorNormalize(na) <= 0 || VectorNormalize(nb) <= 0 || DotProduct(na, nb) < 0.999f)
        return false;
    // the same plane, near enough: Doom 3 lays a decal on its wall's plane
    if (fabsf(DotProduct(na, a->v[0].xyz) - DotProduct(na, b->v[0].xyz)) > 0.25f)
        return false;
    ClearBounds(amins, amaxs);
    ClearBounds(bmins, bmaxs);
    for (int k = 0; k < 3; k++) {
        AddPointToBounds(a->v[k].xyz, amins, amaxs);
        AddPointToBounds(b->v[k].xyz, bmins, bmaxs);
    }
    // over each other by more than a sliver in two directions; meeting at an
    // edge (two decals side by side) is not over
    int wide = 0;
    for (int k = 0; k < 3; k++) {
        const float over = min(amaxs[k], bmaxs[k]) - max(amins[k], bmins[k]);
        if (over < -0.01f)
            return false;
        wide += over > 0.5f;
    }
    return wide >= 2;
}

/* A decal triangle where it is in the world. The game's brush models' are in
   their own space (add_model_tris; the entity moves them), so theirs are put
   where their entity stands: mc_underground's invasion blood (func_static_52965,
   "hide", splat6/7/8) came out in the floor's stains' planes - stainwall,
   stainwallfade, skid_turn, 16 pairs - for, compared where it was modelled, it
   was over none of them (Matt, 2026-12-02: "now that there is blood decales on
   it there are a bunch of squares and noisy boxes"). `sub` walks the brush
   models along with t, which only goes up. */
static const d3tri_t *decal_tri_world(const d3load_t *L, int t, int *sub, d3tri_t *buf)
{
    const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
    if (t < L->firstsubtri || !L->subent)
        return tri;
    while (*sub < L->numsubs && t >= L->subfirst[*sub] + L->subcount[*sub])
        (*sub)++;
    if (*sub >= L->numsubs || t < L->subfirst[*sub])
        return tri;
    const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, L->subent[*sub]);
    *buf = *tri;
    for (int k = 0; k < 3; k++)
        place_vert(e, tri->v[k].xyz, tri->v[k].st, tri->v[k].normal, &buf->v[k]);
    return buf;
}

static int decal_layers(const d3load_t *L, const d3material_t **mats, byte *layer)
{
    const int numsurfs = L->surfs.count;
    const int numtris = L->tris.count;
    d3decalsurf_t *ds = Z_Mallocz(sizeof(*ds) * max(numsurfs, 1));
    int *order = Z_Malloc(sizeof(int) * max(numsurfs, 1));   // the decal surfaces, in .proc order
    int numorder = 0;
    d3tri_t placed;
    int sub = 0;

    // each surface's decal triangles, counted, then gathered together - where
    // they are in the world (decal_tri_world)
    for (int t = 0; t < numtris; t++) {
        const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        if (tri->surf < 0 || tri->surf >= numsurfs || !is_lifted_decal(L, mats[tri->material], tri->material))
            continue;
        tri = decal_tri_world(L, t, &sub, &placed);
        d3decalsurf_t *s = &ds[tri->surf];
        if (!s->set) {
            ClearBounds(s->mins, s->maxs);
            s->set = true;
        }
        for (int k = 0; k < 3; k++)
            AddPointToBounds(tri->v[k].xyz, s->mins, s->maxs);
        s->count++;
    }
    int numdecal = 0;
    for (int i = 0; i < numsurfs; i++) {
        if (!ds[i].set)
            continue;
        order[numorder++] = i;
        ds[i].first = numdecal;
        numdecal += ds[i].count;
        ds[i].count = 0;
    }
    d3tri_t *decal_tris = Z_Malloc(sizeof(d3tri_t) * max(numdecal, 1));    // world copies
    sub = 0;
    for (int t = 0; t < numtris; t++) {
        const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        if (tri->surf < 0 || tri->surf >= numsurfs || !ds[tri->surf].set ||
            !is_lifted_decal(L, mats[tri->material], tri->material))
            continue;
        d3decalsurf_t *s = &ds[tri->surf];
        decal_tris[s->first + s->count++] = *decal_tri_world(L, t, &sub, &placed);
    }

    int raised = 0;
    for (int oi = 0; oi < numorder; oi++) {
        const int i = order[oi];
        int top = -1;
        for (int oj = 0; oj < oi; oj++) {
            const int j = order[oj];
            if (layer[j] <= top)
                continue;
            int k;
            for (k = 0; k < 3; k++)
                if (ds[i].mins[k] > ds[j].maxs[k] + 0.01f || ds[j].mins[k] > ds[i].maxs[k] + 0.01f)
                    break;
            if (k < 3)
                continue;
            bool over = false;
            for (int a = 0; a < ds[i].count && !over; a++)
                for (int b = 0; b < ds[j].count && !over; b++)
                    over = decal_tris_overlap(&decal_tris[ds[i].first + a], &decal_tris[ds[j].first + b]);
            if (over)
                top = layer[j];
        }
        layer[i] = (byte)min(top + 1, D3_DECAL_MAX_LAYER);
        raised += layer[i] > 0;
    }

    Z_Free(order);
    Z_Free(decal_tris);
    Z_Free(ds);
    return raised;
}

/*
LAMPS LIGHT THEMSELVES (Matt, 2026-12-02): "can we get rid of all the placed
lights on the swinging light fixtures and desk lamps. I have been manually
deleting all them but now everything is setup with emissive textures that look
more realistic". Doom 3 hangs a light under each swinging fixture - the
env_swinglight_* entity defs: long, _32, _128, _192, sl64, sl128, round, ~160
lights over the SP maps - and beside each moveable_desklamp (26) by "bind".
A light that rides one, directly or down its bind chain, is marked ON_LAMP:
the light editor makes no light of it (lightedit.c LE_D3BoundLights,
light_d3_lamps 0), so it stays dormant and the lamp's own glow lights the room.
*/
static bool light_on_lamp(const d3load_t *L, const d3ent_t *e)
{
    const char *carrier = e->bind;
    for (int depth = 0; depth < 4 && carrier[0]; depth++) {
        const d3ent_t *c = NULL;
        for (int i = 0; i < L->ents.count && !c; i++) {
            const d3ent_t *o = &ARRAY_AT(L->ents, d3ent_t, i);
            if (!Q_stricmp(o->name, carrier))
                c = o;
        }
        if (!c)
            return false;
        if (!Q_strncasecmp(c->classname, "env_swinglight", 14) || !Q_stricmp(c->classname, "moveable_desklamp"))
            return true;
        carrier = c->bound ? c->bind : "";
    }
    return false;
}

static void light_pass(d3load_t *L, const char *game)
{
    const d3material_t **mats = Z_Mallocz(sizeof(*mats) * max(L->nummaterials, 1));
    int lifted = 0, styled = 0, fixtures = 0, tinted = 0, flared = 0;
    int sub_glow = 0, sub_glow_tris = 0;     // the brush models walked along with t (GLOW OF THEIR OWN)
    // the old way, A/B: scripted lights' fixtures on shared styles (51 at most)
    // as well as following their lights (d3_scripted_styles 1, at map load)
    const bool d3_scripted_styles = Cvar_VariableInteger("d3_scripted_styles") != 0;

    for (int i = 0; i < L->nummaterials; i++)
        mats[i] = find_material(game, L->materials[i]);

    // the lights, and where their light comes from
    int numlights = 0;
    int *lights = Z_Malloc(sizeof(int) * max(L->ents.count, 1));
    vec3_t *points = Z_Malloc(sizeof(vec3_t) * max(L->ents.count, 1));
    for (int i = 0; i < L->ents.count; i++) {
        d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, i);
        if (!is_light_entity(e))
            continue;
        light_point(e, points[numlights]);
        lights[numlights++] = i;
    }
    // and after them the fog lights with a lamp of their own (A FOG LIGHT'S
    // OWN LAMP): lights[numlights..numall-1], reached through entlight only
    int numall = numlights;
    if (Cvar_Get("d3_fog_lamps", "1", 0)->integer) {
        for (int i = 0; i < L->ents.count; i++) {
            d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, i);
            if (!fog_lamp(e))
                continue;
            light_point(e, points[numall]);
            lights[numall++] = i;
        }
    }

    // a light with a model of its own (comm_light_3: the lamp the light hangs
    // in, a brush model of the game's): its glows are the light's fixture
    int *entlight = Z_Malloc(sizeof(int) * max(L->ents.count, 1));
    for (int i = 0; i < L->ents.count; i++)
        entlight[i] = -1;
    for (int l = 0; l < numall; l++)
        entlight[lights[l]] = l;

    split_fixtures(L, game, mats, lights, (const vec3_t *)points, numlights, entlight);
    const int numtris = L->tris.count;

    // SHARED FIXTURES: the lights in one place, and their slot (light + 1
    // numbers after the map's lights - all of them, fog lamps too: the
    // client's list, bsp_t.d3lights); a fog light shares none
    int *share = Z_Mallocz(sizeof(int) * max(numall, 1));
    int numshares = 0;
    for (int l = 0; l < numlights; l++) {
        for (int k = 0; k < l; k++) {
            if (Distance(points[k], points[l]) >= D3_SHARE_DIST)
                continue;
            if (!share[k] && numall + numshares + 1 <= BSP_D3_MAX_LIVE_LIGHTS)
                share[k] = numall + ++numshares;
            share[l] = share[k];
            break;
        }
    }

    /* A GLARE ON A GLOW (Matt, 2026-12-15, comm1's annex: the six low
       whiteblock panels along the west wall drawn red - "these panels
       shouldn't be red"). Each has three small lights of its own: a red
       squarelight1 (0.45 0.02 0) 38 units out in front of it at the floor,
       which lit the recess red in Doom 3 and was taken for its fixture's light
       (the nearest light); a grate light under the floor; and a cyan fogs/glare
       (0.02 0.48 0.55, box 16x48x24) right on the panel - a blend light that
       lights nothing, the mapper's colour for the panel itself. A glow with a
       glare that small standing on it (D3_GLARE_REACH) takes the glare's
       colour over its light's; the light it follows stays its light (on, off,
       its flicker: LIVE LIGHTS). Its own entity's colour still comes first.
       d3_glare_tint 0 (read at map load): its light's colour, as before. */
    int numglares = 0;
    int *glares = Z_Malloc(sizeof(int) * max(L->ents.count, 1));
    vec3_t *glare_at = Z_Malloc(sizeof(vec3_t) * max(L->ents.count, 1));
    if (Cvar_Get("d3_glare_tint", "1", 0)->integer) {
        for (int i = 0; i < L->ents.count; i++) {
            const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, i);
            if (Q_stricmp(e->classname, "light") || Q_strncasecmp(light_material(e), "fogs/", 5) ||
                !Q_stristr(light_material(e), "glare") || e->start_off || e->hide ||
                max(e->light_radius[0], max(e->light_radius[1], e->light_radius[2])) > D3_GLARE_SIZE ||
                !tinting_colour(e->parms))
                continue;
            light_point(e, glare_at[numglares]);
            glares[numglares++] = i;
        }
    }
    int glare_tris = 0;

    // the flares, and whose colour they carry
    int numflares = 0;
    d3flare_t *flares = NULL;
    for (int pass = 0; pass < 2; pass++) {
        for (int t = 0; t < min(numtris, L->firstsubtri); t++) {
            const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
            const d3material_t *m = mats[tri->material];
            if (!m || !m->flare || tri->ent < 0 || !tinting_colour(ARRAY_AT(L->ents, d3ent_t, tri->ent).parms))
                continue;
            if (pass) {
                d3flare_t *f = &flares[numflares];
                VectorAdd(tri->v[0].xyz, tri->v[1].xyz, f->mid);
                VectorAdd(f->mid, tri->v[2].xyz, f->mid);
                VectorScale(f->mid, 1.0f / 3, f->mid);
                f->rad = 0;
                for (int k = 0; k < 3; k++)
                    f->rad = max(f->rad, Distance(f->mid, tri->v[k].xyz));
                f->tri = t;
                f->ent = tri->ent;
            }
            numflares++;
        }
        if (!pass) {
            flares = Z_Malloc(sizeof(*flares) * max(numflares, 1));
            numflares = 0;
        }
    }

    L->tristyle = Z_Mallocz(max(numtris, 1));
    L->trilight = Z_Mallocz(sizeof(L->trilight[0]) * max(numtris, 1));

    /* each glowing world triangle's light (the nearest it could be the fixture
       of), and the scripted lights' groups by how many triangles stand for
       them (SCRIPTED LIGHTS) */
    int *tribest = Z_Malloc(sizeof(int) * max(numtris, 1));
    int *lightgroup = Z_Malloc(sizeof(int) * max(numall, 1));
    d3scripted_t *groups = Z_Mallocz(sizeof(*groups) * D3_SCRIPTED_GROUPS);
    int numgroups = 0, scripted_lights = 0, scripted_tris = 0, linked_tris = 0, lit_tris = 0, lamp_tris = 0;
    const float lamp_reach = Cvar_Get("d3_lamp_light_reach", "16", 0)->value;
    for (int l = 0; l < numall; l++) {
        d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
        lightgroup[l] = scripted_group(L, game, groups, &numgroups, lights[l]);
        e->scripted = light_changers(L, e) != 0;
        scripted_lights += e->scripted;
        // its index in the client's list (bsp_t.d3lights, below), which the
        // faces that stand for it name (LIVE LIGHTS)
        e->live = l < BSP_D3_MAX_LIVE_LIGHTS ? l + 1 : 0;
    }
    for (int t = 0; t < numtris; t++) {
        tribest[t] = -1;
        const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        const d3material_t *m = mats[tri->material];
        if (!m || !m->glow[0] || (m->spectrum > 0 && m->glow[0]))
            continue;
        if (tri->ent >= 0 && entlight[tri->ent] >= 0) {
            tribest[t] = entlight[tri->ent];
            if (lightgroup[tribest[t]] >= 0)
                groups[lightgroup[tribest[t]]].tris++;
            continue;
        }
        if (t >= L->firstsubtri)
            continue;
        // a piece of a fixture cut between its lights (SPLIT FIXTURES)
        if (L->tripin && L->tripin[t] >= 0) {
            tribest[t] = L->tripin[t];
            if (lightgroup[tribest[t]] >= 0)
                groups[lightgroup[tribest[t]]].tris++;
            continue;
        }
        vec3_t mid;
        float rad2 = 0;
        VectorAdd(tri->v[0].xyz, tri->v[1].xyz, mid);
        VectorAdd(mid, tri->v[2].xyz, mid);
        VectorScale(mid, 1.0f / 3, mid);
        for (int k = 0; k < 3; k++)
            rad2 = max(rad2, DistanceSquared(mid, tri->v[k].xyz));
        const float rad = sqrtf(rad2);
        // a lamp on the map's power is a power light's if one is in reach: delta1's
        // stood nearer a red emergency light, which goes out as it comes on
        for (int power = m->reads_global; power >= 0 && tribest[t] < 0; power--) {
            float best2 = D3_FIXTURE_REACH * D3_FIXTURE_REACH;
            for (int l = 0; l < numlights; l++) {
                float d = Distance(points[l], mid) - rad;
                if (d > D3_FIXTURE_REACH || (d > 0 && d * d > best2))
                    continue;
                if (power && !on_power(game, &ARRAY_AT(L->ents, d3ent_t, lights[l])))
                    continue;
                float d2 = point_tri_dist2(points[l], tri->v[0].xyz, tri->v[1].xyz, tri->v[2].xyz);
                if (d2 < best2) {
                    best2 = d2;
                    tribest[t] = l;
                }
            }
        }
        if (tribest[t] >= 0 && lightgroup[tribest[t]] >= 0)
            groups[lightgroup[tribest[t]]].tris++;
    }
    borrow_lamps(L, game, mats, lights, points, numlights, entlight, tribest, lightgroup, groups);
    // the groups with the most triangles get the styles there is room for,
    // after the room the flickers took before (the styles are made as their
    // triangles come, below): a group's style is made here, up front
    {
        int order[D3_SCRIPTED_GROUPS];
        for (int i = 0; i < numgroups; i++)
            order[i] = i;
        for (int i = 1; i < numgroups; i++)
            for (int j = i; j > 0 && groups[order[j]].tris > groups[order[j - 1]].tris; j--) {
                const int k = order[j];
                order[j] = order[j - 1];
                order[j - 1] = k;
            }
        const int room = (int)q_countof(L->styles) - D3_SCRIPTED_KEEP;
        for (int i = 0; i < numgroups && d3_scripted_styles; i++) {
            d3scripted_t *g = &groups[order[i]];
            if (!g->tris || L->numstyles >= room)
                continue;
            scripted_style(L, game, g);
        }
    }

    // decals over others in their plane, a layer up each (COPLANAR DECALS);
    // worked out before any is lifted
    byte *layer = Z_Mallocz(max(L->surfs.count, 1));
    const int layered = Cvar_Get("d3_decal_layers", "1", 0)->integer ? decal_layers(L, mats, layer) : 0;

    for (int t = 0; t < numtris; t++) {
        d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        const d3material_t *m = mats[tri->material];
        if (!m)
            continue;

        // a decal, off its wall
        if (is_lifted_decal(L, m, tri->material)) {
            vec3_t e1, e2, n;
            VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, e1);
            VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, e2);
            CrossProduct(e2, e1, n);
            if (VectorNormalize(n) > 0) {
                const int up = tri->surf >= 0 && tri->surf < L->surfs.count ? layer[tri->surf] : 0;
                const float lift = D3_DECAL_LIFT + D3_DECAL_LAYER * up;
                for (int k = 0; k < 3; k++)
                    VectorMA(tri->v[k].xyz, lift, n, tri->v[k].xyz);
                lifted++;
            }
        }

        // seen only in its spectrum's light, the game's brush models too (the
        // invasion's pentagrams are func_statics the game removes): on that
        // spectrum's style, and no light's fixture
        if (m->spectrum > 0 && m->glow[0]) {
            const int style = spectrum_style(L, m->spectrum);
            if (style) {
                L->tristyle[t] = (byte)style;
                styled++;
            }
            continue;
        }

        // a light's own model: on its scripted style (SCRIPTED LIGHTS), and
        // its light's (LIVE LIGHTS)
        if (m->glow[0] && tri->ent >= 0 && entlight[tri->ent] >= 0) {
            const int l = entlight[tri->ent];
            d3ent_t *owner_light = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
            if (owner_light->live) {
                L->trilight[t] = (uint16_t)owner_light->live;
                owner_light->fixture = true;
                linked_tris++;
            }
            if (lightgroup[l] >= 0 && groups[lightgroup[l]].style > 0) {
                L->tristyle[t] = (byte)groups[lightgroup[l]].style;
                ARRAY_AT(L->ents, d3ent_t, lights[l]).scripted_style = L->tristyle[t];
                styled++;
                scripted_tris++;
                if (t >= L->firstsubtri)
                    continue;
            }
        }

        /* the game's brush models are in their own space: no fixtures there.
           A GLOW OF THEIR OWN THAT CHANGES still takes its style, with its
           entity's parms - a style is a level, not a place (Matt, 2026-12-09,
           commoutside: two blinkydec1 panels, ".2 * sintable[.002 + time] +
           .2", on the wall section *227 held still while the one on the world
           beside them pulsed). The renderer gives a brush model's faces their
           styles as the world's (bsp_mesh.c collect_surfaces); the spectrum's
           pentagrams above ride them the same way. */
        if (t >= L->firstsubtri) {
            if (m->glow[0] && m->anim) {
                while (sub_glow < L->numsubs && t >= L->subfirst[sub_glow] + L->subcount[sub_glow])
                    sub_glow++;
                const d3ent_t *owner = L->subent && sub_glow < L->numsubs && t >= L->subfirst[sub_glow]
                    ? &ARRAY_AT(L->ents, d3ent_t, L->subent[sub_glow]) : NULL;
                // a light's own on the map's power: its light carries it (THE POWER)
                const bool carried = m->reads_global && L->trilight[t] && tri->ent >= 0 && entlight[tri->ent] >= 0 &&
                    on_power(game, &ARRAY_AT(L->ents, d3ent_t, lights[entlight[tri->ent]]));
                const int style = carried ? 0 :
                    find_style(L, game, L->materials[tri->material], owner ? owner->parms : NULL, false, true);
                if (style) {
                    L->tristyle[t] = (byte)style;
                    styled++;
                    sub_glow_tris++;
                }
            }
            continue;
        }

        // no glow of Doom 3's: the light that lit it, for a glow a .mat gives
        // it (LIT, NOT GLOWING)
        if (!m->glow[0]) {
            if (m->sky || m->no_draw)
                continue;
            // the light standing right at it (A LAMP'S OWN LIGHT), else the
            // one that lit it most
            int lit = lamp_light(L, lights, (const vec3_t *)points, numlights, tri, lamp_reach);
            if (lit >= 0)
                lamp_tris++;
            else
                lit = lit_by(L, lights, (const vec3_t *)points, numlights, tri);
            if (lit >= 0) {
                const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[lit]);
                L->trilight[t] = (uint16_t)(share[lit] ? share[lit] : e->live);
                lit_tris++;
            }
            continue;
        }

        // A LAMP ITS MAPPER PUT OUT (a light's own model follows its light)
        if (tri->ent >= 0 && entlight[tri->ent] < 0 && dark_glow(m, &ARRAY_AT(L->ents, d3ent_t, tri->ent))) {
            const int dark = dark_style(L, game, L->materials[tri->material]);
            if (dark) {
                L->tristyle[t] = (byte)dark;
                styled++;
                continue;
            }
        }

        // the nearest light it could be the fixture of (found above)
        vec3_t mid;
        float rad2 = 0;
        VectorAdd(tri->v[0].xyz, tri->v[1].xyz, mid);
        VectorAdd(mid, tri->v[2].xyz, mid);
        VectorScale(mid, 1.0f / 3, mid);
        for (int k = 0; k < 3; k++)
            rad2 = max(rad2, DistanceSquared(mid, tri->v[k].xyz));
        const float rad = sqrtf(rad2);
        const int best = tribest[t];

        /* THE POWER (client/doom3.c; Matt, 2026-12-21, delta1: "all the regular
           lights on this level were supposed to be off"): a glow and its light
           both on the map's power follow it once, the light's level; a glow on
           it whose light is not takes a style of its own; and a glow Doom 3 drew
           whatever the power (a console, a blue wall strip) beside a light on it
           stays lit, unless the script switches that light too. But a lamp
           (textures/base_light) follows its light all the same: delta1's five
           striplight3_break ceiling strips each stand at a globalfadelight, with
           a flare on the power, and only their glow is not (Matt, 2026-12-21:
           "the white lights on the ceiling should pulse in this room too"). */
        const bool light_power = best >= 0 && on_power(game, &ARRAY_AT(L->ents, d3ent_t, lights[best]));
        const bool power_carried = m->reads_global && light_power;
        const bool lamp = !m->anim && !Q_strncasecmp(L->materials[tri->material], "textures/base_light/", 20);
        const bool steady = !m->reads_global && !lamp && light_power && !ARRAY_AT(L->ents, d3ent_t, lights[best]).scripted &&
            !(tri->ent >= 0 && entlight[tri->ent] >= 0);

        int style = 0;
        // a light the game changes: its group's style, over any flicker of
        // the glow's own (SCRIPTED LIGHTS; only with d3_scripted_styles, the
        // faces follow their own lights now)
        if (best >= 0 && lightgroup[best] >= 0 && groups[lightgroup[best]].style > 0) {
            style = groups[lightgroup[best]].style;
            ARRAY_AT(L->ents, d3ent_t, lights[best]).scripted_style = style;
            note_sound_light(L, style, &ARRAY_AT(L->ents, d3ent_t, lights[best]));
            scripted_tris++;
        }
        if (!style && m->anim && !power_carried) {
            // its own glow changes, with its own entity's parms
            const d3ent_t *owner = tri->ent >= 0 ? &ARRAY_AT(L->ents, d3ent_t, tri->ent) : NULL;
            style = find_style(L, game, L->materials[tri->material], owner ? owner->parms : NULL, false, true);
        }
        /* its own entity's colour, when Doom 3 coloured its glow by it: it
           follows its own light then, not a shared slot (whose colour is its
           lights') */
        const d3ent_t *owner = tri->ent >= 0 ? &ARRAY_AT(L->ents, d3ent_t, tri->ent) : NULL;
        const bool owner_colour = m->glow_colored && owner && tinting_colour(owner->parms);
        const bool shared = best >= 0 && share[best] && !owner_colour;
        if (best >= 0) {
            d3ent_t *light = &ARRAY_AT(L->ents, d3ent_t, lights[best]);
            if (!light->fixture)
                fixtures++;
            light->fixture = true;
            if (shared) {
                /* SHARED FIXTURES: as lit as the lights standing there are
                   now, together; each of them has a fixture */
                L->trilight[t] = (uint16_t)share[best];
                for (int l = 0; l < numlights; l++) {
                    if (share[l] != share[best])
                        continue;
                    d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
                    e->fixture = true;
                    if (style && !m->reads_global && !steady)
                        e->own_flicker = true;
                }
                linked_tris++;
            } else if (light->live) {
                /* LIVE LIGHTS: it glows as its light is lit now, whatever
                   lights it - its flicker, the script's on and off, a fade, a
                   new colour (the client reads them from the engine every
                   frame, refdef_t.d3_lights). A flicker of its own stays its
                   style; the light then only switches and dims it. */
                L->trilight[t] = (uint16_t)light->live;
                if (style && !m->reads_global && !steady)
                    light->own_flicker = true;
                linked_tris++;
            } else if (!style && !light->start_off) {
                style = find_style(L, game, light_material(light), light->parms, false, false);
                note_sound_light(L, style, light);
            }
        }
        // THE POWER: lit whatever its light's level; and one on the power by its
        // own style is not also some other light's near it
        if (steady || (m->reads_global && style && !light_power && !(tri->ent >= 0 && entlight[tri->ent] >= 0)))
            L->trilight[t] = 0;
        if (style) {
            L->tristyle[t] = (byte)style;
            styled++;
        }
        /* its colour: a glow Doom 3 coloured by its entity (red parm0, green
           parm1, blue parm2: striplight3) is that entity's _color, as Doom 3
           drew it; else its light's (none for a shared fixture: its slot is
           its lights' colours); else, with no light in reach, its flare's
           (d3flare_t) */
        const float *colour = NULL;
        float glare2 = D3_GLARE_REACH * D3_GLARE_REACH;
        int glare = -1;
        if (!owner_colour && !shared) {
            for (int g = 0; g < numglares; g++) {
                if (Distance(glare_at[g], mid) - rad > D3_GLARE_REACH)
                    continue;
                const float d2 = point_tri_dist2(glare_at[g], tri->v[0].xyz, tri->v[1].xyz, tri->v[2].xyz);
                if (d2 < glare2) {
                    glare2 = d2;
                    glare = glares[g];
                }
            }
        }
        if (owner_colour)
            colour = owner->parms;
        else if (shared)
            ;
        else if (glare >= 0) {
            // A GLARE ON A GLOW
            colour = ARRAY_AT(L->ents, d3ent_t, glare).parms;
            glare_tris++;
        } else if (best >= 0)
            colour = ARRAY_AT(L->ents, d3ent_t, lights[best]).parms;
        else {
            float flare2 = D3_FIXTURE_REACH * D3_FIXTURE_REACH;
            for (int f = 0; f < numflares; f++) {
                const float d = Distance(flares[f].mid, mid) - rad - flares[f].rad;
                if (d > D3_FIXTURE_REACH || (d > 0 && d * d > flare2))
                    continue;
                const d3tri_t *ft = &ARRAY_AT(L->tris, d3tri_t, flares[f].tri);
                const float d2 = point_tri_dist2(mid, ft->v[0].xyz, ft->v[1].xyz, ft->v[2].xyz);
                if (d2 < flare2) {
                    flare2 = d2;
                    colour = ARRAY_AT(L->ents, d3ent_t, flares[f].ent).parms;
                }
            }
            if (colour)
                flared++;
        }
        if (colour) {
            const int material = tint_material(L, game, tri->material, colour);
            if (material >= 0) {
                tri->material = material;
                tinted++;
            }
        }
    }

    // the .map's lights, for the client (bspd3light_t): every light it can
    // find in the engine's list, its scripted style if it has one; the fog
    // lamps last (A FOG LIGHT'S OWN LAMP: client/doom3.c d3sl_own_light finds
    // the model by the light's name)
    int on_lamps = 0;
    for (int l = 0; l < numall; l++) {
        const d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, lights[l]);
        bspd3light_t *out = array_push(&L->outlights);
        memset(out, 0, sizeof(*out));
        VectorCopy(light_base(e), out->origin);
        out->spawn = max(max(e->parms[0], e->parms[1]), max(e->parms[2], 1.0f / 255));
        VectorCopy(e->parms, out->colour);
        out->style = e->scripted_style;
        out->flags = (e->start_off ? BSP_D3LIGHT_START_OFF : 0) | (e->bound || e->script_carried ? BSP_D3LIGHT_BOUND : 0) |
                     (e->scripted ? BSP_D3LIGHT_SCRIPTED : 0) | (e->own_flicker ? BSP_D3LIGHT_OWN_FLICKER : 0) |
                     (e->fixture ? BSP_D3LIGHT_FIXTURE : 0);
        if (e->bound && light_on_lamp(L, e)) {
            out->flags |= BSP_D3LIGHT_ON_LAMP;
            on_lamps++;
        }
        out->share = share[l];
        Q_strlcpy(out->name, e->name, sizeof(out->name));
        VectorCopy(e->origin, out->ent_origin);
        for (int k = 0; k < 3; k++)
            VectorCopy(e->axis[k], out->ent_axis[k]);
        Q_strlcpy(out->material, light_material(e), sizeof(out->material));
        Q_strlwr(out->material);
        nearest_emitter(L, out->origin, out->emitter, sizeof(out->emitter));
        /* its flicker against its peak at its own colour (bspd3light_t.flicker):
           the engine's shade is its stage's colour, "red flicker[time] * Parm0"
           and its like, so shade over colour is the table and this makes its
           peak 1; one that ignores its colour ("rgb flicker[time]") comes out
           the same at its spawn colour */
        char path[MAX_QPATH * 2];
        const d3material_t *lm = NULL;
        if (Q_concat(path, sizeof(path), game, "/", light_material(e)) < sizeof(path))
            lm = D3Material_Find(path);
        /* A light that spawns BLACK (_color 0 0 0) and is faded in later -
           mc_underground's chamber1 bclight_51318-21, red 0.84 0.03 0 after the
           invasion - has no peak at its own colour: its table is measured at
           white, and its colour is the engine's when it is on (d3sl_live) */
        const bool black = max(e->parms[0], max(e->parms[1], e->parms[2])) < 1.0f / 255;
        if (lm && lm->reads_global)
            out->flags |= BSP_D3LIGHT_GLOBAL;
        if (lm && lm->anim) {
            float white[12], peak;
            memcpy(white, e->parms, sizeof(white));
            white[0] = white[1] = white[2] = 1.0f;
            D3Material_LevelStats(lm, black ? white : e->parms, NULL, &peak, NULL);
            if (peak > 0.01f)
                out->flicker = (black ? 1.0f : out->spawn) / peak;
        }
    }
    if (on_lamps)
        Com_DPrintf("Doom 3 map: %d lights ride swinging fixtures or desk lamps (ON_LAMP)\n", on_lamps);
    int scripted_styles = 0;
    for (int i = 0; i < L->numstyles; i++)
        scripted_styles += L->styles[i].scripted;
    Com_Printf("Doom 3 map: %d scripted lights in %d groups; %d styles for them, %d triangles "
               "(%d styles in all); %d fixture triangles follow their lights, %d more the light that lit them "
               "(%d a lamp's own light); %d brush-model triangles glow on their own style\n",
               scripted_lights, numgroups, scripted_styles, scripted_tris, L->numstyles, linked_tris, lit_tris, lamp_tris,
               sub_glow_tris);

    Z_Free(tribest);
    Z_Free(share);
    Z_Free(entlight);
    Z_Free(lightgroup);
    Z_Free(groups);
    Z_Free(layer);
    Z_Free(mats);
    Z_Free(lights);
    Z_Free(points);
    Z_Free(flares);
    Z_Free(glares);
    Z_Free(glare_at);
    if (glare_tris)
        Com_Printf("Doom 3 map: %d glow triangles in the colour of a glare on them (d3_glare_tint)\n", glare_tris);

    Com_DPrintf("Doom 3 map: %d decal surfaces layered over others\n", layered);
    Com_DPrintf("Doom 3 map: %d decal triangles lifted, %d lights with a glowing fixture, "
                "%d triangles on %d flicker styles, %d in their light's colour "
                "(%d their flare's, of %d flare triangles)\n",
                lifted, fixtures, styled, L->numstyles, tinted, flared, numflares);
}

/*
===============================================================================

THE TREE

Output leaves: 0 is a solid leaf of our own, as Quake II code expects; then
one per node child that is not a node, in node order (children[0] first).

===============================================================================
*/

/*
===============================================================================

GUI SCREENS

Doom 3 draws a GUI - a console's screen, a door's panel, a video on a monitor
- on every surface whose material has a guiSurf: the GUI of the entity it is
on ("guisurf entity", its "gui" key), or the material's own .gui. When the
game runs, its engine draws each GUI it sees into an image (d3e_gui_t, the
engine DLL's d3e_gui.cpp). So each such surface gets a material of its own
here, "<material>@<k>" (D3Material_GuiSlot), which vkpt material.c draws with
the image the client fills for slot k (client/doom3.c), and is listed for
the client (bsp_t.d3guis) by what it can be matched with: its material, and
the middle of its bounds - in the world, or in its model's space for a brush
model the game moves.

A surface is what Doom 3 draws as one: a .proc surface, or a model file's
triangles of one material, on one entity. A world area's surface shows only a
GUI of its own material's: an area is no entity, and has no "gui".
===============================================================================
*/

#define D3_MAX_GUIS     256

typedef struct {
    int     sub, ent, surf, material;
    vec3_t  mins, maxs;         // in the surface's model's space
    int     slotmaterial;
    vec3_t  normal;             // its first whole triangle's, as the triangles lie (0 0 0 none yet)
} d3guigroup_t;

// into its entity's space (its origin and axis rows: place_vert, backwards)
static void unplace_point(const d3ent_t *ent, const vec3_t world, vec3_t out)
{
    vec3_t d;
    VectorSubtract(world, ent->origin, d);
    for (int j = 0; j < 3; j++)
        out[j] = DotProduct(d, ent->axis[j]);
}

static void gui_pass(d3load_t *L, const char *game)
{
    if (!L->game_mode)
        return;

    const int nummats = L->nummaterials;
    byte *kind = Z_Mallocz(max(nummats, 1));    // 0 none, 1 the entity's GUI, 2 its own
    bool any = false;
    for (int i = 0; i < nummats; i++) {
        const d3material_t *m = find_material(game, L->materials[i]);
        if (m && m->gui) {
            kind[i] = m->gui_global ? 2 : 1;
            any = true;
        }
    }
    if (!any) {
        Z_Free(kind);
        return;
    }

    d3guigroup_t *groups = Z_Malloc(sizeof(d3guigroup_t) * D3_MAX_GUIS);
    int numgroups = 0, over = 0, sub = 0;
    for (int t = 0; t < L->tris.count; t++) {
        d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        if (tri->material >= nummats || !kind[tri->material])
            continue;

        // the brush model the game moves it with, -1 none
        int s = -1;
        if (t >= L->firstsubtri) {
            while (sub < L->numsubs && t >= L->subfirst[sub] + L->subcount[sub])
                sub++;
            if (sub < L->numsubs && t >= L->subfirst[sub])
                s = sub;
        }
        if (s < 0 && tri->ent < 0 && kind[tri->material] != 2)
            continue;       // an area's: no entity to have a GUI

        d3guigroup_t *g = NULL;
        for (int i = 0; i < numgroups && !g; i++)
            if (groups[i].sub == s && groups[i].ent == tri->ent && groups[i].surf == tri->surf &&
                groups[i].material == tri->material)
                g = &groups[i];
        if (!g) {
            if (numgroups == D3_MAX_GUIS) {
                over++;
                continue;
            }
            g = &groups[numgroups];
            g->sub = s;
            g->ent = tri->ent;
            g->surf = tri->surf;
            g->material = tri->material;
            ClearBounds(g->mins, g->maxs);
            char name[MAX_QPATH * 2];
            Q_snprintf(name, sizeof(name), "%s%c%d", L->materials[tri->material], D3_GUI_SLOT, numgroups);
            g->slotmaterial = material_index(L, name);
            VectorClear(g->normal);
            numgroups++;
        }

        // its plane: the first triangle that has one (the centre goes out in
        // the space the triangles are in, so the normal is taken there too)
        if (VectorEmpty(g->normal)) {
            vec3_t e1, e2, n;
            VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, e1);
            VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, e2);
            CrossProduct(e1, e2, n);
            if (VectorNormalize(n) > 0.0001f)
                VectorCopy(n, g->normal);
        }

        // its bounds where the engine measures them: in its model's space
        const d3ent_t *ent = s < 0 && tri->ent >= 0 ? &ARRAY_AT(L->ents, d3ent_t, tri->ent) : NULL;
        for (int k = 0; k < 3; k++) {
            vec3_t p;
            if (ent)
                unplace_point(ent, tri->v[k].xyz, p);
            else
                VectorCopy(tri->v[k].xyz, p);
            AddPointToBounds(p, g->mins, g->maxs);
        }
        tri->material = g->slotmaterial;
    }

    for (int i = 0; i < numgroups; i++) {
        const d3guigroup_t *g = &groups[i];
        bspd3gui_t *out = array_push(&L->guis);
        memset(out, 0, sizeof(*out));
        Q_strlcpy(out->material, L->materials[g->material], sizeof(out->material));
        VectorCopy(g->normal, out->normal);
        out->radius = 0.5f * Distance(g->mins, g->maxs);
        vec3_t c;
        VectorAvg(g->mins, g->maxs, c);
        if (g->sub >= 0) {
            Q_strlcpy(out->model, L->subname[g->sub], sizeof(out->model));
            VectorCopy(c, out->center);
        } else if (g->ent >= 0) {
            // back into the world, as the engine's centre is
            const d3ent_t *ent = &ARRAY_AT(L->ents, d3ent_t, g->ent);
            vec3_t xyz = { c[0], c[1], c[2] };
            const vec2_t st = { 0, 0 };
            d3vert_t v;
            place_vert(ent, xyz, st, vec3_origin, &v);
            VectorCopy(v.xyz, out->center);
        } else {
            VectorCopy(c, out->center);
        }
    }

    if (over)
        Com_WPrintf("Doom 3 map: %d GUI screen triangles past the %d screens a map may have\n", over, D3_MAX_GUIS);
    Com_DPrintf("Doom 3 map: %d GUI screens\n", numgroups);
    Z_Free(groups);
    Z_Free(kind);
}

static int count_leaves(d3load_t *L)
{
    int numnodes = L->nodes.count;
    int count = 1;

    for (int i = 0; i < numnodes; i++) {
        const d3node_t *n = &ARRAY_AT(L->nodes, d3node_t, i);
        for (int j = 0; j < 2; j++)
            if (n->children[j] <= 0)
                count++;
    }
    if (!numnodes)
        count += 2;     // the dummy root's two area-0 leaves (build_tree)

    L->numoutleafs = count;
    L->leafarea = Z_Malloc(sizeof(int) * count);
    L->leafarea[0] = -1;

    int out = 1;
    for (int i = 0; i < numnodes; i++) {
        const d3node_t *n = &ARRAY_AT(L->nodes, d3node_t, i);
        for (int j = 0; j < 2; j++) {
            int c = n->children[j];
            if (c > 0) {
                if (c >= numnodes)
                    return Q_ERR_BAD_INDEX;
                continue;
            }
            int area = c == 0 ? -1 : -1 - c;
            if (area >= L->numareas)
                return Q_ERR_BAD_INDEX;
            L->leafarea[out++] = area;
        }
    }
    if (!numnodes) {
        L->leafarea[1] = 0;
        L->leafarea[2] = 0;
    }
    return Q_ERR_SUCCESS;
}

/*
===============================================================================

VIS

An area sees another when a line can pass from one to the other through the
area portals between them. From each portal leaving a source area, the flow
goes on through every portal of the next area that a line from the source
portal could still reach: the target portal is clipped to the far side of
the source portal's plane, and to the planes that separate the source portal
from the last portal passed. What remains is where a sight line could go
through; when nothing remains, nothing beyond is seen that way. Rows are then
made symmetric.

===============================================================================
*/

#define VIS_EPSILON 0.1f

// keeps the part of (w) in front of the plane (or behind it, with back)
static bool clip_winding(winding_t *w, const vec3_t normal, float dist, bool back)
{
    float d[D3_MAX_WINDING + 1];
    int sides[D3_MAX_WINDING + 1];
    int counts[3] = { 0, 0, 0 };
    winding_t out;

    for (int i = 0; i < w->n; i++) {
        d[i] = DotProduct(w->p[i], normal) - dist;
        if (back)
            d[i] = -d[i];
        sides[i] = d[i] > VIS_EPSILON ? 0 : d[i] < -VIS_EPSILON ? 1 : 2;
        counts[sides[i]]++;
    }
    if (!counts[0])
        return false;       // nothing in front
    if (!counts[1])
        return true;        // all of it

    d[w->n] = d[0];
    sides[w->n] = sides[0];
    out.n = 0;
    // (VectorCopy is a macro that names its target three times: an out.n++
    // inside it counted every point three times over, leaving garbage in the
    // winding and a vis that changed from run to run - found 2026-11-27)
    for (int i = 0; i < w->n; i++) {
        const float *p1 = w->p[i];
        if (out.n >= D3_MAX_WINDING - 1)
            break;
        if (sides[i] == 2) {
            VectorCopy(p1, out.p[out.n]);
            out.n++;
            continue;
        }
        if (sides[i] == 0) {
            VectorCopy(p1, out.p[out.n]);
            out.n++;
        }
        if (sides[i + 1] == 2 || sides[i + 1] == sides[i])
            continue;
        const float *p2 = w->p[(i + 1) % w->n];
        float t = d[i] / (d[i] - d[i + 1]);
        for (int k = 0; k < 3; k++)
            out.p[out.n][k] = p1[k] + t * (p2[k] - p1[k]);
        out.n++;
    }
    if (out.n < 3)
        return false;
    *w = out;
    return true;
}

// clips (target) to the planes separating (source) from (pass); flip keeps
// the source's side instead
static bool clip_to_separators(const winding_t *source, const winding_t *pass, winding_t *target, bool flip)
{
    for (int i = 0; i < source->n; i++) {
        int l = (i + 1) % source->n;
        vec3_t v1;
        VectorSubtract(source->p[l], source->p[i], v1);

        for (int j = 0; j < pass->n; j++) {
            vec3_t v2, normal;
            VectorSubtract(pass->p[j], source->p[i], v2);
            CrossProduct(v1, v2, normal);
            if (VectorNormalize(normal) < 0.01f)
                continue;
            float dist = DotProduct(pass->p[j], normal);

            // which side the source is on
            int k;
            bool fliptest = false;
            for (k = 0; k < source->n; k++) {
                if (k == i || k == l)
                    continue;
                float d = DotProduct(source->p[k], normal) - dist;
                if (d < -VIS_EPSILON) {
                    fliptest = false;
                    break;
                }
                if (d > VIS_EPSILON) {
                    fliptest = true;
                    break;
                }
            }
            if (k == source->n)
                continue;   // in the source's plane
            if (fliptest) {
                VectorNegate(normal, normal);
                dist = -dist;
            }

            // a separator has all of the pass on its front
            int front = 0;
            for (k = 0; k < pass->n; k++) {
                if (k == j)
                    continue;
                float d = DotProduct(pass->p[k], normal) - dist;
                if (d < -VIS_EPSILON)
                    break;
                if (d > VIS_EPSILON)
                    front++;
            }
            if (k != pass->n || !front)
                continue;

            if (flip) {
                VectorNegate(normal, normal);
                dist = -dist;
            }
            if (!clip_winding(target, normal, dist, false))
                return false;
        }
    }
    return true;
}

typedef struct {
    d3portal_t  *portals;
    int         numportals;
    int         *areafirst, *areacount;     // portals leaving each area
    int         *areaportal;                // portal indexes, grouped by area
    byte        *row;
    byte        *inpath;
    int         budget;
} flow_t;

static void flow(flow_t *F, int area, const winding_t *source, const vec3_t srcnormal, float srcdist,
                 const winding_t *pass, int depth)
{
    if (depth >= D3_MAX_FLOW_DEPTH || F->budget <= 0)
        return;
    F->inpath[area] = 1;

    for (int i = 0; i < F->areacount[area]; i++) {
        const d3portal_t *p = &F->portals[F->areaportal[F->areafirst[area] + i]];
        if (F->inpath[p->to])
            continue;
        if (--F->budget <= 0)
            break;

        // the target, beyond the source portal
        winding_t target = p->w;
        if (!clip_winding(&target, srcnormal, srcdist, false))
            continue;

        // the part of the source that can look through the target
        winding_t src = *source;
        if (!clip_winding(&src, p->normal, p->dist, true))
            continue;

        if (pass) {
            if (!clip_to_separators(&src, pass, &target, false))
                continue;
            if (!clip_to_separators(pass, &src, &target, true))
                continue;
        }

        Q_SetBit(F->row, p->to);
        flow(F, p->to, &src, srcnormal, srcdist, &target, depth + 1);
    }

    F->inpath[area] = 0;
}

static void winding_plane(const winding_t *w, vec3_t normal, float *dist)
{
    // Newell's method
    VectorClear(normal);
    for (int i = 0; i < w->n; i++) {
        const float *a = w->p[i], *b = w->p[(i + 1) % w->n];
        normal[0] += (a[1] - b[1]) * (a[2] + b[2]);
        normal[1] += (a[2] - b[2]) * (a[0] + b[0]);
        normal[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }
    VectorNormalize(normal);
    vec3_t c = { 0, 0, 0 };
    for (int i = 0; i < w->n; i++)
        VectorAdd(c, w->p[i], c);
    VectorScale(c, 1.0f / w->n, c);
    *dist = DotProduct(c, normal);
}

static byte *compress_row(const byte *in, int rowbytes, byte *out)
{
    for (int j = 0; j < rowbytes; j++) {
        *out++ = in[j];
        if (in[j])
            continue;

        int rep = 1;
        for (j++; j < rowbytes; j++) {
            if (in[j] || rep == 255)
                break;
            rep++;
        }
        *out++ = rep;
        j--;
    }
    return out;
}

static void build_vis(d3load_t *L)
{
    int numareas = L->numareas;
    int numiaps = L->iaps.count;
    int rowsize = (numareas + 7) >> 3;
    flow_t F;

    memset(&F, 0, sizeof(F));
    F.portals = Z_Mallocz(sizeof(d3portal_t) * max(numiaps * 2, 1));
    F.areafirst = Z_Mallocz(sizeof(int) * numareas);
    F.areacount = Z_Mallocz(sizeof(int) * numareas);
    F.areaportal = Z_Mallocz(sizeof(int) * max(numiaps * 2, 1));
    F.inpath = Z_Mallocz(numareas);

    // both ways through every portal, its normal pointing away from where
    // it is seen from
    for (int i = 0; i < numiaps; i++) {
        const d3iap_t *iap = &ARRAY_AT(L->iaps, d3iap_t, i);
        winding_t w;
        vec3_t normal, ca, cb;
        float dist;

        w.n = iap->numpoints;
        for (int k = 0; k < w.n; k++)
            VectorCopy(ARRAY_AT(L->iappoints, vec3_t, iap->firstpoint + k), w.p[k]);
        winding_plane(&w, normal, &dist);

        // which way the winding faces: toward the positive side's area, by
        // its middle - or the negative's away
        VectorAvg(L->areamins[iap->area[0]], L->areamaxs[iap->area[0]], ca);
        VectorAvg(L->areamins[iap->area[1]], L->areamaxs[iap->area[1]], cb);
        float da = DotProduct(ca, normal) - dist, db = DotProduct(cb, normal) - dist;
        if (da < db) {
            // the normal points to area[1]: leaving area[0] as it is
        } else {
            VectorNegate(normal, normal);
            dist = -dist;
        }

        // area[0] -> area[1]: normal toward area[1]
        d3portal_t *p = &F.portals[F.numportals++];
        p->from = iap->area[0];
        p->to = iap->area[1];
        p->w = w;
        VectorCopy(normal, p->normal);
        p->dist = dist;

        // area[1] -> area[0]
        p = &F.portals[F.numportals++];
        p->from = iap->area[1];
        p->to = iap->area[0];
        p->w = w;
        VectorNegate(normal, p->normal);
        p->dist = -dist;
    }

    for (int i = 0; i < F.numportals; i++)
        F.areacount[F.portals[i].from]++;
    for (int a = 1; a < numareas; a++)
        F.areafirst[a] = F.areafirst[a - 1] + F.areacount[a - 1];
    int *fill = Z_Mallocz(sizeof(int) * numareas);
    for (int i = 0; i < F.numportals; i++) {
        int a = F.portals[i].from;
        F.areaportal[F.areafirst[a] + fill[a]++] = i;
    }
    Z_Free(fill);

    byte *pvs = Z_Mallocz((size_t)rowsize * numareas);
    int capped = 0;

    for (int a = 0; a < numareas; a++) {
        F.row = pvs + (size_t)rowsize * a;
        Q_SetBit(F.row, a);
        F.budget = D3_FLOW_BUDGET;
        F.inpath[a] = 1;

        for (int i = 0; i < F.areacount[a]; i++) {
            const d3portal_t *p = &F.portals[F.areaportal[F.areafirst[a] + i]];
            Q_SetBit(F.row, p->to);
            flow(&F, p->to, &p->w, p->normal, p->dist, NULL, 1);
        }
        F.inpath[a] = 0;

        if (F.budget <= 0) {
            // ran out: everything reachable, so no light is left out
            capped++;
            memset(F.row, 0xff, rowsize);
        }
    }

    // a sees b <=> b sees a
    for (int a = 0; a < numareas; a++)
        for (int b = a + 1; b < numareas; b++) {
            byte *ra = pvs + (size_t)rowsize * a, *rb = pvs + (size_t)rowsize * b;
            if (Q_IsBitSet(ra, b) || Q_IsBitSet(rb, a)) {
                Q_SetBit(ra, b);
                Q_SetBit(rb, a);
            }
        }

    // the Quake II layout, with a PHS (everything visible from anything visible)
    size_t maxlen = 4 + 8 * (size_t)numareas + (size_t)numareas * 2 * (rowsize * 2 + 2);
    byte *out = Z_Malloc(maxlen);
    dvis_t *dvis = (dvis_t *)out;
    byte *cursor = out + 4 + 8 * (size_t)numareas;
    byte *phs = Z_Malloc(rowsize);
    int seen = 0;

    dvis->numclusters = numareas;
    for (int a = 0; a < numareas; a++) {
        const byte *row = pvs + (size_t)rowsize * a;
        dvis->bitofs[a][DVIS_PVS] = (uint32_t)(cursor - out);
        cursor = compress_row(row, rowsize, cursor);

        memset(phs, 0, rowsize);
        for (int b = 0; b < numareas; b++) {
            if (!Q_IsBitSet(row, b))
                continue;
            seen++;
            const byte *other = pvs + (size_t)rowsize * b;
            for (int k = 0; k < rowsize; k++)
                phs[k] |= other[k];
        }
        dvis->bitofs[a][DVIS_PHS] = (uint32_t)(cursor - out);
        cursor = compress_row(phs, rowsize, cursor);
    }

    Com_DPrintf("Doom 3 map: %d areas, %d portals, each sees %.1f areas on average%s\n",
                numareas, numiaps, (float)seen / numareas,
                capped ? va(" (%d ran out of flow and see everything)", capped) : "");

    Z_Free(phs);
    Z_Free(pvs);
    Z_Free(F.portals);
    Z_Free(F.areafirst);
    Z_Free(F.areacount);
    Z_Free(F.areaportal);
    Z_Free(F.inpath);

    L->visrowsize = rowsize;
    L->viscompressed = out;
    L->viscompressedlen = (int)(cursor - out);
}

/*
===============================================================================

WELDING

===============================================================================
*/

#if USE_REF
static inline uint32_t hash_float_bits(uint32_t h, float f)
{
    union { float f; uint32_t u; } v;
    v.f = f + 0.0f;     // -0 and +0 alike
    h ^= v.u;
    h *= 0x9E3779B1u;
    return h ^ (h >> 15);
}

// a vertex shared by every triangle with one at the same place, an edge by
// every triangle with one between the same two vertices
static void weld_geometry(d3load_t *L)
{
    int numtris = L->tris.count;
    int maxverts = numtris * 3;
    uint32_t vsize = 1;

    while (vsize < (uint32_t)maxverts * 2)
        vsize <<= 1;

    int *vhash = Z_Mallocz(sizeof(int) * vsize);
    int *ehash = Z_Mallocz(sizeof(int) * vsize);
    int *corner = Z_Malloc(sizeof(int) * max(maxverts, 1));

    L->weldverts = Z_Malloc(sizeof(vec3_t) * max(maxverts, 1));
    L->edges = Z_Malloc(sizeof(*L->edges) * max(maxverts, 1));
    L->surfedgeedge = Z_Malloc(sizeof(int) * max(maxverts, 1));
    L->surfedgevert = Z_Malloc(max(maxverts, 1));
    L->numweldverts = 0;
    L->numedges = 0;

    for (int t = 0; t < numtris; t++) {
        const d3tri_t *tri = &ARRAY_AT(L->tris, d3tri_t, t);
        for (int k = 0; k < 3; k++) {
            const float *p = tri->v[k].xyz;
            uint32_t h = hash_float_bits(hash_float_bits(hash_float_bits(2166136261u, p[0]), p[1]), p[2]);
            uint32_t slot = h & (vsize - 1);
            int found = -1;

            while (vhash[slot]) {
                int idx = vhash[slot] - 1;
                if (VectorCompare(L->weldverts[idx], p)) {
                    found = idx;
                    break;
                }
                slot = (slot + 1) & (vsize - 1);
            }
            if (found < 0) {
                found = L->numweldverts++;
                VectorCopy(p, L->weldverts[found]);
                vhash[slot] = found + 1;
            }
            corner[t * 3 + k] = found;
        }
    }

    for (int t = 0; t < numtris; t++) {
        for (int k = 0; k < 3; k++) {
            int a = corner[t * 3 + k], b = corner[t * 3 + (k + 1) % 3];
            int lo = min(a, b), hi = max(a, b);
            uint32_t h = ((uint32_t)lo * 0x9E3779B1u) ^ ((uint32_t)hi * 0x85EBCA77u);
            h ^= h >> 15;
            uint32_t slot = h & (vsize - 1);
            int found = -1;

            while (ehash[slot]) {
                int idx = ehash[slot] - 1;
                int ea = L->edges[idx][0], eb = L->edges[idx][1];
                if (min(ea, eb) == lo && max(ea, eb) == hi) {
                    found = idx;
                    break;
                }
                slot = (slot + 1) & (vsize - 1);
            }
            if (found < 0) {
                found = L->numedges++;
                L->edges[found][0] = a;
                L->edges[found][1] = b;
                ehash[slot] = found + 1;
            }

            L->surfedgeedge[t * 3 + k] = found;
            L->surfedgevert[t * 3 + k] = (L->edges[found][0] == a) ? 0 : 1;
        }
    }

    Z_Free(vhash);
    Z_Free(ehash);
    Z_Free(corner);
}

// the UV mapping through a triangle's three corners, in its own plane
static void triangle_uv_axis(const d3tri_t *tri, float axis[2][4])
{
    double e1[3], e2[3];
    for (int k = 0; k < 3; k++) {
        e1[k] = (double)tri->v[1].xyz[k] - tri->v[0].xyz[k];
        e2[k] = (double)tri->v[2].xyz[k] - tri->v[0].xyz[k];
    }
    double a11 = e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2];
    double a12 = e1[0] * e2[0] + e1[1] * e2[1] + e1[2] * e2[2];
    double a22 = e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2];
    double det = a11 * a22 - a12 * a12;
    bool ok = det > 1e-12 * a11 * a22 && det > 0;

    for (int c = 0; c < 2; c++) {
        double ax[3] = { 0, 0, 0 };
        if (ok) {
            double d1 = (double)tri->v[1].st[c] - tri->v[0].st[c];
            double d2 = (double)tri->v[2].st[c] - tri->v[0].st[c];
            double alpha = (a22 * d1 - a12 * d2) / det;
            double beta = (a11 * d2 - a12 * d1) / det;
            for (int k = 0; k < 3; k++)
                ax[k] = alpha * e1[k] + beta * e2[k];
        }
        double off = tri->v[0].st[c];
        for (int k = 0; k < 3; k++) {
            axis[c][k] = (float)ax[k];
            off -= ax[k] * tri->v[0].xyz[k];
        }
        axis[c][3] = (float)off;
    }
}

// dP/du: where the texture's u runs across a triangle
static void triangle_sdir(const d3tri_t *tri, vec3_t sdir)
{
    vec3_t dp0, dp1;
    VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, dp0);
    VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, dp1);
    float dt0[2] = { tri->v[1].st[0] - tri->v[0].st[0], tri->v[1].st[1] - tri->v[0].st[1] };
    float dt1[2] = { tri->v[2].st[0] - tri->v[0].st[0], tri->v[2].st[1] - tri->v[0].st[1] };
    float den = dt0[0] * dt1[1] - dt1[0] * dt0[1];

    if (fabsf(den) < 1e-12f) {
        VectorCopy(dp0, sdir);
        return;
    }
    float r = 1.0f / den;
    for (int k = 0; k < 3; k++)
        sdir[k] = (dt1[1] * dp0[k] - dt0[1] * dp1[k]) * r;
}

/* SMOOTH TANGENTS, as Doom 3's own (Matt 2026-11-28: "there are some weird seams
   on the pipe that aren't on doom3 it's self" - the bent ducts, textures/lab/
   vent_spiral). A corner's tangent was its own triangle's u direction, so a vertex
   the triangles share had as many tangents as triangles, and where a surface bends
   the u direction with it the normal map's frame turned at every edge between them.
   Doom 3 sums each triangle's u direction, normalised, onto the vertices it touches
   (R_DeriveTangents) and a vertex keeps the sum: one tangent, smooth across the
   edges. A vertex here is what a .proc vertex is: the same surface (or entity),
   position, texture coordinates and normal - a texture seam's two sides, or a hard
   edge's, stay apart, as Doom 3's two vertices do. Returns the sum per corner
   (tris * 3), or NULL under d3_tangent_smooth 0 (read at map load): each
   triangle's own, as before.

   AND THE SAME TEXTURE WINDING (Matt, 2026-12-09, Image #15: the snack machine
   "weirdness" - each half of its front lit from a different side, split down the
   middle, "in a lot of the skinned geometry"). A model drawn half and mirrored
   (filler/snackmachine.lwo: its two halves wear the same texels, one wound the
   other way in texture space) meets its mirror image along the seam with the
   same position, texture coordinates and normal on both sides - one vertex, by
   the rule above - so the seam's tangent was the left half's u direction plus
   the right half's: on a bent front they do not cancel, and what is left points
   into the model, through both halves' "agrees with mine" test. Flattened onto
   the surface it is any direction at all, and the big panels from the seam to
   their edge turned their normal map with it: 71 of the model's 690 corners more
   than 30 degrees off their own u. Doom 3 splits such a vertex in two
   (R_DuplicateMirroredVertexes, "so tangent space smoothing at the vertex
   doesn't degenerate"); so does this, by the triangle's winding in texture space
   (0 of 690). */
typedef struct {
    int     ent, surf;
    float   xyz[3], st[2], normal[3];
    int     polarity;       // the triangle's winding in texture space: 1, -1, 0 none
} d3vkey_t;

static void vertex_key(const d3tri_t *tri, int k, d3vkey_t *key)
{
    memset(key, 0, sizeof(*key));
    key->ent = tri->ent;
    key->surf = tri->surf;
    VectorCopy(tri->v[k].xyz, key->xyz);
    key->st[0] = tri->v[k].st[0];
    key->st[1] = tri->v[k].st[1];
    VectorCopy(tri->v[k].normal, key->normal);
    const float area = (tri->v[1].st[0] - tri->v[0].st[0]) * (tri->v[2].st[1] - tri->v[0].st[1]) -
                       (tri->v[2].st[0] - tri->v[0].st[0]) * (tri->v[1].st[1] - tri->v[0].st[1]);
    key->polarity = area > 0 ? 1 : area < 0 ? -1 : 0;
}

static uint32_t vertex_hash(const d3vkey_t *key)
{
    const byte *b = (const byte *)key;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof(*key); i++)
        h = (h ^ b[i]) * 16777619u;
    return h;
}

static vec3_t *smooth_tangents(const d3array_t *tris)
{
    const int corners = tris->count * 3;
    if (!corners || !Cvar_Get("d3_tangent_smooth", "1", 0)->integer)
        return NULL;

    int size = 1;
    while (size < corners * 2)
        size <<= 1;
    int *table = Z_Malloc(sizeof(int) * size);
    for (int i = 0; i < size; i++)
        table[i] = -1;

    // each corner's vertex: the first corner with its key
    int *vertex = Z_Malloc(sizeof(int) * corners);
    for (int c = 0; c < corners; c++) {
        d3vkey_t key, other;
        vertex_key(&ARRAY_AT(*tris, d3tri_t, c / 3), c % 3, &key);
        for (uint32_t h = vertex_hash(&key) & (size - 1);; h = (h + 1) & (size - 1)) {
            if (table[h] < 0) {
                table[h] = c;
                vertex[c] = c;
                break;
            }
            vertex_key(&ARRAY_AT(*tris, d3tri_t, table[h] / 3), table[h] % 3, &other);
            if (!memcmp(&key, &other, sizeof(key))) {
                vertex[c] = table[h];
                break;
            }
        }
    }
    Z_Free(table);

    vec3_t *sum = Z_Mallocz(sizeof(vec3_t) * corners);
    for (int i = 0; i < tris->count; i++) {
        vec3_t sdir;
        triangle_sdir(&ARRAY_AT(*tris, d3tri_t, i), sdir);
        if (VectorNormalize(sdir) < 1e-12f)
            continue;
        for (int k = 0; k < 3; k++)
            VectorAdd(sum[vertex[i * 3 + k]], sdir, sum[vertex[i * 3 + k]]);
    }

    vec3_t *out = Z_Malloc(sizeof(vec3_t) * corners);
    for (int c = 0; c < corners; c++)
        VectorCopy(sum[vertex[c]], out[c]);
    Z_Free(sum);
    Z_Free(vertex);
    return out;
}
#endif

/*
===============================================================================

ENTITIES FOR THE GAME

The Quake II game spawns from this: the world and where the player starts.
Doom 3's own entities are for Doom 3's game. And the fill lights (light_pass),
as Quake III's lights - a "light" whose reach on the client is the Doom 3
light's radius (dynamiclights.c CL_Q3LightKeys: sqrt(7500 light / 32)), no
targetname, so the game frees them and only the client sees them.

===============================================================================
*/

typedef struct {
    char    *text;
    size_t  len, alloc;
} entbuf_t;

static void ent_append(entbuf_t *b, const char *s)
{
    size_t n = strlen(s);
    if (b->len + n + 1 > b->alloc) {
        b->alloc = max(b->alloc * 2, b->len + n + 4096);
        b->text = Z_Realloc(b->text, b->alloc);
    }
    memcpy(b->text + b->len, s, n + 1);
    b->len += n;
}

static void build_entity_string(d3load_t *L, const char *game, const char *mapname)
{
    char buf[1024];
    entbuf_t b = { NULL, 0, 0 };
    vec3_t start;

    VectorCopy(L->start_origin, start);
    if (!L->have_start) {
        // no start: the middle of the first area with something in it
        for (int a = 0; a < L->numareas; a++) {
            if (!VectorCompare(L->areamins[a], L->areamaxs[a])) {
                VectorAvg(L->areamins[a], L->areamaxs[a], start);
                break;
            }
        }
    }
    // Doom 3 stands the player on the spot; Quake II's origin is mid-body
    start[2] += 32;

    Q_snprintf(buf, sizeof(buf),
               "{\n\"classname\" \"worldspawn\"\n\"message\" \"%s\"\n}\n"
               "{\n\"classname\" \"info_player_start\"\n\"origin\" \"%.0f %.0f %.0f\"\n\"angle\" \"%.0f\"\n}\n",
               mapname, start[0], start[1], start[2], L->start_angle);
    ent_append(&b, buf);

    /* the fill lights: no glowing surface stands for them, they start on, and
       they have some colour. And every light the game changes, fixture or not,
       off at the start or hidden (Matt, 2026-11-29: "Maybe keep any
       dynamic/map light that is effected by script then I can go through and
       overwrite them"): dormant as the rest, a light the editor can replace,
       which follows the game's light as the fixtures do ("_d3light", LIVE
       LIGHTS) - on, off, flicker, colour. And every light that rides
       something - a lift's lamp, the bridge's floor lights, a skull's fire -
       which client/doom3.c lit with a light of its own the editor never saw
       (Matt, 2026-11-29: "I need to be able to edit those bound lights"):
       its marker and the light standing in for it ride with it (LIGHTS THAT
       RIDE). */
    L->numfill = 0;
    for (int i = 0; i < L->ents.count && L->numfill < D3_MAX_FILL_LIGHTS; i++) {
        d3ent_t *e = &ARRAY_AT(L->ents, d3ent_t, i);
        if (!is_light_entity(e) || spectrum_light(game, e))
            continue;
        if ((e->fixture || e->start_off || e->hide) && !e->scripted && !e->bound && !e->script_carried)
            continue;
        float peak = max(e->parms[0], max(e->parms[1], e->parms[2]));
        if (peak <= 0.01f)
            continue;

        vec3_t at;
        light_point(e, at);
        // its colour at its peak; brighter than 1 makes the light reach further
        float r = max(e->light_radius[0], max(e->light_radius[1], e->light_radius[2]));
        r *= max(peak, 1.0f);
        float light = r * r * 32.0f / 7500.0f;
        float scale = 1.0f / peak;
        // its flicker and switching from the engine (LIVE LIGHTS); a style
        // only for one past the list
        int style = e->live ? 0 : find_style(L, game, light_material(e), e->parms, true, false);
        note_sound_light(L, style, e);

        Q_snprintf(buf, sizeof(buf),
                   "{\n\"classname\" \"light\"\n\"origin\" \"%.1f %.1f %.1f\"\n"
                   "\"_color\" \"%.3f %.3f %.3f\"\n\"light\" \"%.1f\"\n",
                   at[0], at[1], at[2], e->parms[0] * scale, e->parms[1] * scale, e->parms[2] * scale, light);
        ent_append(&b, buf);
        if (style) {
            Q_snprintf(buf, sizeof(buf), "\"shadowlightstyle\" \"%d\"\n", style);
            ent_append(&b, buf);
        }
        if (e->live) {
            Q_snprintf(buf, sizeof(buf), "\"_d3light\" \"%d\"\n", e->live);
            ent_append(&b, buf);
        }
        ent_append(&b, "}\n");
        L->numfill++;
    }

    L->entlen = b.len;
    L->entstring = b.text;
    Com_DPrintf("Doom 3 map: %d fill lights (dormant)\n", L->numfill);
}

/*
===============================================================================

LOAD

===============================================================================
*/

#define ALLOC(size) d3_alloc(bsp, size)
#define HUNK_SIZE(count, type) ALIGN((size_t)(count) * sizeof(type), 64)

static void *d3_alloc(bsp_t *bsp, size_t size)
{
    void *p = Hunk_Alloc(&bsp->hunk, size);
    if (!p)
        Com_Error(ERR_DROP, "%s: %s needs more memory than was reserved", __func__, bsp->name);
    memset(p, 0, size);
    return p;
}

bool BSP_IsD3Header(const byte *buf, size_t filelen)
{
    size_t n = strlen(D3_PROC_IDENT);
    return filelen > n && !memcmp(buf, D3_PROC_IDENT, n);
}

// "maps/d3/<map>.bsp" -> game "doom3", map "<map>"; "maps/d3xp/<map>.bsp" -> "d3xp"
static bool split_name(const char *name, char *game, size_t gamesize, char *map, size_t mapsize)
{
    const char *rest;

    if (!Q_strncasecmp(name, "maps/d3/", 8)) {
        Q_strlcpy(game, "doom3", gamesize);
        rest = name + 8;
    } else if (!Q_strncasecmp(name, "maps/d3xp/", 10)) {
        Q_strlcpy(game, "d3xp", gamesize);
        rest = name + 10;
    } else {
        return false;
    }
    Q_strlcpy(map, rest, mapsize);
    COM_StripExtension(map, map, mapsize);
    return map[0] != 0;
}

/* Whether this Doom 3 map, loaded now, leaves THE ARCADE MACHINE's move list
   out (arcade_sticker): mars_city1 in Doom 3's own game with a Quake game
   chosen for its cabinet. BSP_Find asks it too, so a menu change takes at the
   next load of the same map, not the cached bake. */
bool BSP_D3ArcadeQuake(const char *name)
{
    char game[16], map[MAX_QPATH];

    if (!split_name(name, game, sizeof(game), map, sizeof(map)))
        return false;
    if (!Cvar_Get("d3_game", "1", CVAR_ARCHIVE)->integer || strcmp(game, "doom3") || Q_stricmp(map, "mars_city1"))
        return false;
    if (!Cvar_VariableInteger("d3_arcade_available"))
        return false;
    const int arcade = Cvar_VariableInteger("d3_arcade");   // client/arcade.c: 1 Quake, 2 Quake II, 3 both
    return arcade == 2 || arcade == 3 || (arcade == 1 && Cvar_VariableInteger("fs_quake1_id1"));
}

/* THE MAP'S SCRIPT. Doom 3 keeps a single-player map's script in script/, not
   beside the map. Worldspawn names it by namespace ("call"
   "map_mc_underground::main" -> script/map_mc_underground.script; mars_city1's
   is map_marscity1, caverns1's map_caves2), and the game's main script
   (doom_main.script, d3xp_main.script) #includes it and its add-ons
   (map_commoutside_lift, map_erebus2_helltime); a map script can include its
   own (map_alphalabs3 -> map_alphalabs3_crane). Only multiplayer maps keep one
   beside the map (maps/game/mp/d3dm1.script), which the game compiles too.

   The loader only looked beside the map, so in the game no single-player map's
   script was read: nothing was SCRIPT-MOVED and no light SCRIPTED.
   mc_underground's liquid tube stayed baked over the first pod, and the arm
   carried the engine's tube - with no model to draw it by - to the next one
   (Matt, 2026-11-29: "the gray un colored pipe stays and there is nothing in
   the pipe at the second container"). The offline loader host had found the
   script only because its data had a copy put beside the map by hand.

   d3_map_script 0 (map load): beside the map only, as before. */
#define D3_MAX_SCRIPTS  16

typedef struct {
    char    path[D3_MAX_SCRIPTS][MAX_QPATH];
    int     count;
} d3scriptlist_t;

// the "#include" files of a script's text, at most (max)
static int script_includes(const char *p, const char *end, char (*out)[MAX_QPATH], int max)
{
    int n = 0;
    while (p < end && n < max) {
        const char *line = p;
        while (p < end && *p != '\n')
            p++;
        const char *s = line;
        while (s < p && (*s == ' ' || *s == '\t'))
            s++;
        if (p - s > 8 && !strncmp(s, "#include", 8)) {
            const char *q = memchr(s + 8, '"', p - s - 8);
            const char *qe = q ? memchr(q + 1, '"', p - q - 1) : NULL;
            if (q && qe && qe - q - 1 > 0 && qe - q - 1 < MAX_QPATH)
                Q_strlcpy(out[n++], q + 1, qe - q);
        }
        if (p < end)
            p++;
    }
    return n;
}

// (rel)'s functions and the entities they name, once; with (includes), the
// files it #includes too
static void read_script(d3load_t *L, d3scriptlist_t *done, const char *game, const char *rel, bool includes)
{
    for (int i = 0; i < done->count; i++)
        if (!Q_stricmp(done->path[i], rel))
            return;
    if (done->count == D3_MAX_SCRIPTS)
        return;
    Q_strlcpy(done->path[done->count++], rel, sizeof(done->path[0]));

    char path[MAX_OSPATH], inc[8][MAX_QPATH];
    void *buf = NULL;
    Q_concat(path, sizeof(path), game, "/", rel);
    int len = FS_LoadFile(path, &buf);
    if (!buf)
        return;
    parse_script(L, buf, (const char *)buf + len);
    int numinc = includes ? script_includes(buf, (const char *)buf + len, inc, q_countof(inc)) : 0;
    FS_FreeFile(buf);
    Com_DPrintf("Doom 3 map: script %s\n", path);
    for (int i = 0; i < numinc; i++)
        read_script(L, done, game, inc[i], false);
}

static void read_map_scripts(d3load_t *L, const char *game, const char *map)
{
    d3scriptlist_t done = { .count = 0 };
    char rel[MAX_QPATH];

    // beside the map: a multiplayer map's, or a custom one's
    Q_concat(rel, sizeof(rel), "maps/game/", map, ".script");
    read_script(L, &done, game, rel, true);
    if (!Cvar_Get("d3_map_script", "1", 0)->integer)
        return;

    // what worldspawn calls, else script/map_<map>.script
    for (int i = 0; i < L->numscriptns; i++) {
        Q_concat(rel, sizeof(rel), "script/", L->scriptns[i], ".script");
        read_script(L, &done, game, rel, true);
    }
    if (!L->numscriptns) {
        const char *base = strrchr(map, '/');
        Q_concat(rel, sizeof(rel), "script/map_", base ? base + 1 : map, ".script");
        read_script(L, &done, game, rel, true);
        return;
    }

    // and its add-ons, as the game's main script lists them: <ns>_*.script
    static const char *const mains[] = { "script/doom_main.script", "script/d3xp_main.script" };
    for (int m = 0; m < q_countof(mains); m++) {
        char path[MAX_OSPATH], inc[128][MAX_QPATH];
        void *buf = NULL;
        Q_concat(path, sizeof(path), game, "/", mains[m]);
        int len = FS_LoadFile(path, &buf);
        if (!buf)
            continue;
        int numinc = script_includes(buf, (const char *)buf + len, inc, q_countof(inc));
        FS_FreeFile(buf);
        for (int i = 0; i < numinc; i++) {
            const char *b = strrchr(inc[i], '/');
            b = b ? b + 1 : inc[i];
            for (int n = 0; n < L->numscriptns; n++) {
                const size_t nl = strlen(L->scriptns[n]);
                if (!Q_strncasecmp(b, L->scriptns[n], nl) && b[nl] == '_')
                    read_script(L, &done, game, inc[i], false);
            }
        }
    }
}

int BSP_LoadD3(bsp_t *bsp, const byte *buf, size_t filelen)
{
    d3load_t L;
    char game[16], map[MAX_QPATH];
    int ret;

    memset(&L, 0, sizeof(L));
    L.verts = (d3array_t)ARRAY(d3vert_t);
    L.indexes = (d3array_t)ARRAY(int);
    L.surfs = (d3array_t)ARRAY(d3surf_t);
    L.models = (d3array_t)ARRAY(d3model_t);
    L.iaps = (d3array_t)ARRAY(d3iap_t);
    L.iappoints = (d3array_t)ARRAY(vec3_t);
    L.nodes = (d3array_t)ARRAY(d3node_t);
    L.ents = (d3array_t)ARRAY(d3ent_t);
    L.tris = (d3array_t)ARRAY(d3tri_t);
    L.baked = (d3array_t)ARRAY(bspd3baked_t);
    L.filemodels = (d3array_t)ARRAY(char[MAX_QPATH * 2]);
    L.guis = (d3array_t)ARRAY(bspd3gui_t);
    L.soundlights = (d3array_t)ARRAY(bspd3soundlight_t);
    L.links = (d3array_t)ARRAY(d3link_t);
    L.scriptstrs = (d3array_t)ARRAY(d3scriptstr_t);
    L.scriptmoved = (d3array_t)ARRAY(uint32_t);
    L.scriptnames = (d3array_t)ARRAY(d3scriptname_t);
    L.outlights = (d3array_t)ARRAY(bspd3light_t);
    L.mathash = Z_Mallocz(sizeof(int) * MAT_HASH);

    // Doom 3's own game draws what moves (engine_draws); read at map load
    L.game_mode = Cvar_Get("d3_game", "1", CVAR_ARCHIVE)->integer != 0;

    if (!split_name(bsp->name, game, sizeof(game), map, sizeof(map))) {
        ret = Q_ERR_UNKNOWN_FORMAT;
        goto fail;
    }
    // THE ARCADE MACHINE (arcade_sticker): mars_city1's, a Quake game chosen
    L.arcade_quake = BSP_D3ArcadeQuake(bsp->name);
    bsp->d3_arcade_quake = L.arcade_quake;

    L.text = (const char *)buf;
    L.end = L.text + filelen;
    if ((ret = parse_proc(&L)) != 0) {
        Com_EPrintf("%s: not a Doom 3 .proc this loader can read\n", bsp->name);
        goto fail;
    }

    // the entities
    {
        char path[MAX_OSPATH];
        void *mapbuf = NULL;
        Q_concat(path, sizeof(path), game, "/maps/game/", map, ".map");
        int len = FS_LoadFile(path, &mapbuf);
        if (mapbuf) {
            parse_map(&L, mapbuf, len);
            FS_FreeFile(mapbuf);
        } else {
            Com_WPrintf("%s: no %s - brush entities are not drawn\n", bsp->name, path);
        }
        // its script: what each function changes (SCRIPTED LIGHTS)
        read_map_scripts(&L, game, map);
        // what it moves (SCRIPT-MOVED)
        int moved = 0;
        for (int i = 0; i < L.ents.count && (L.scriptmoved.count || L.scriptnames.count); i++) {
            d3ent_t *e = &ARRAY_AT(L.ents, d3ent_t, i);
            if (!e->name[0])
                continue;
            // the hash's low bit says whether the call moves it
            const uint32_t h = d3_name_hash("", e->name, SIZE_MAX) & ~1u;
            for (int k = 0; k < L.scriptmoved.count; k++) {
                const uint32_t v = ARRAY_AT(L.scriptmoved, uint32_t, k);
                if ((v & ~1u) != h)
                    continue;
                if (!e->script_moved)
                    moved += !Q_stricmp(e->classname, "func_static") && !e->bound && !e->hide && !e->hide_key;
                e->script_moved = true;
                e->script_carried |= (v & 1u) != 0;
            }
            for (int k = 0; k < L.scriptnames.count; k++) {
                const d3scriptname_t *n = &ARRAY_AT(L.scriptnames, d3scriptname_t, k);
                if (!script_names(n, e->name))
                    continue;
                if (!e->script_moved)
                    moved += !Q_stricmp(e->classname, "func_static") && !e->bound && !e->hide && !e->hide_key;
                e->script_moved = true;
                e->script_carried |= n->how == 2;
            }
        }
        if (moved)
            Com_DPrintf("Doom 3 map: %d func_statics its script moves are the game's\n", moved);
    }

    build_tris(&L, game);
    light_pass(&L, game);
    gui_pass(&L, game);
    if ((ret = count_leaves(&L)) != 0)
        goto fail;
    build_vis(&L);
    build_entity_string(&L, game, map);
#if USE_REF
    weld_geometry(&L);
#endif

    //
    // sizes
    //
    int numnodes = max(L.nodes.count, 1);
    int numtexinfo = max(L.nummaterials, 1);
    int numfaces = 0;
#if USE_REF
    numfaces = L.tris.count;
#endif
    int numplanes = numnodes + numfaces;

    size_t memsize = 4096 * 4;
    memsize += HUNK_SIZE(numtexinfo, mtexinfo_t);
    memsize += HUNK_SIZE(numplanes, cplane_t);
    memsize += HUNK_SIZE(1, mbrushside_t);
    memsize += HUNK_SIZE(1, mbrush_t);
    memsize += HUNK_SIZE(1, mbrush_t *);
    memsize += HUNK_SIZE(L.numoutleafs, mleaf_t);
    memsize += HUNK_SIZE(numnodes, mnode_t);
    memsize += HUNK_SIZE(1 + L.numsubs, mmodel_t);
    memsize += HUNK_SIZE(1 + L.numsubs, char[MAX_QPATH * 2]);
    memsize += HUNK_SIZE(max(L.baked.count, 1), bspd3baked_t);
    memsize += HUNK_SIZE(max(L.guis.count, 1), bspd3gui_t);
    memsize += HUNK_SIZE(2, marea_t);
    memsize += ALIGN((size_t)L.viscompressedlen, 64);
    memsize += ALIGN(L.entlen + 1, 64);
    memsize += HUNK_SIZE(max(L.numstyles, 1), bspd3style_t);
    memsize += HUNK_SIZE(max(L.soundlights.count, 1), bspd3soundlight_t);
    memsize += HUNK_SIZE(max(L.outlights.count, 1), bspd3light_t);
#if USE_REF
    memsize += HUNK_SIZE(numfaces, mface_t);
    memsize += HUNK_SIZE(L.filemodels.count ? numfaces : 0, bspd3facesrc_t);
    memsize += HUNK_SIZE(L.filemodels.count, char[MAX_QPATH * 2]);
    memsize += HUNK_SIZE(L.numweldverts, mvertex_t);
    memsize += HUNK_SIZE(L.numedges, medge_t);
    memsize += HUNK_SIZE(numfaces * 3, msurfedge_t);
    memsize += HUNK_SIZE(numfaces * 3 * 2, vec3_t);
    memsize += HUNK_SIZE(numfaces * 3, mbasis_t);
    memsize += HUNK_SIZE(1, mfogvolume_t);
#endif

    Hunk_Begin(&bsp->hunk, memsize);
    bsp->extended = true;
    bsp->d3 = true;

    //
    // texinfo: one per material
    //
    bsp->numtexinfo = numtexinfo;
    bsp->texinfo = ALLOC(sizeof(mtexinfo_t) * numtexinfo);
    for (int i = 0; i < L.nummaterials; i++) {
        mtexinfo_t *out = &bsp->texinfo[i];
        const char *name = L.materials[i];

        // "../doom3/<material>": the renderers prefix "textures/" and add
        // ".wal", and normalize the path, so this names "doom3/<material>"
        if (Q_concat(out->name, sizeof(out->name), "../", game, "/", name) >= sizeof(out->name))
            Com_WPrintf("%s: material name too long: %s\n", bsp->name, name);

        const char *tail = strrchr(name, '/');
        Q_strlcpy(out->c.name, tail ? tail + 1 : name, sizeof(out->c.name));
        out->c.flags = 0;
        out->c.value = 0;
#if USE_REF
        // what the renderers ask of the face, from its material
        // (common/d3material.c; vkpt material.c apply_d3_material does the rest)
        {
            char matname[MAX_QPATH * 2];
            Q_concat(matname, sizeof(matname), game, "/", name);
            const d3material_t *m = D3Material_Find(matname);
            // a GUI screen's own material is drawn (gui_pass)
            if (m && D3Material_GuiSlot(name) >= 0)
                ;
            else if (m && m->sky)
                out->c.flags |= SURF_SKY;
            else if (m && m->glass)
                out->c.flags |= SURF_TRANS66;   // kept GLASS (bsp_mesh.c)
            else if (m && m->no_draw)
                out->c.flags |= SURF_NODRAW;
        }
        out->radiance = 0;
        out->numframes = 1;
        out->next = NULL;
        out->alt = NULL;
#endif
    }
#if USE_REF
    // the game's brush models' faces in mode 1: the other texinfo, as Quake
    // 1's other frame set is (BRUSH MODELS IN A MODE)
    for (int i = 0; i < L.nummodealt && i < L.nummaterials; i++)
        if (L.modealt[i] > 0 && L.modealt[i] <= L.nummaterials)
            bsp->texinfo[i].alt = &bsp->texinfo[L.modealt[i] - 1];
#endif
    if (!L.nummaterials)
        Q_strlcpy(bsp->texinfo[0].name, "../doom3/_default", sizeof(bsp->texinfo[0].name));

    //
    // planes: the tree's, then one per drawn triangle
    //
    bsp->numplanes = numplanes;
    bsp->planes = ALLOC(sizeof(cplane_t) * numplanes);
    for (int i = 0; i < L.nodes.count; i++) {
        const d3node_t *in = &ARRAY_AT(L.nodes, d3node_t, i);
        cplane_t *out = &bsp->planes[i];
        VectorCopy(in->plane, out->normal);
        out->dist = -in->plane[3];
        SetPlaneType(out);
        SetPlaneSignbits(out);
    }
    if (!L.nodes.count) {
        cplane_t *out = &bsp->planes[0];
        VectorSet(out->normal, 0, 0, 1);
        out->dist = 0;
        SetPlaneType(out);
        SetPlaneSignbits(out);
    }

    //
    // no brushes: nothing collides (the viewer flies)
    //
    bsp->numbrushsides = 0;
    bsp->brushsides = ALLOC(sizeof(mbrushside_t));
    bsp->numbrushes = 0;
    bsp->brushes = ALLOC(sizeof(mbrush_t));
    bsp->numleafbrushes = 0;
    bsp->leafbrushes = ALLOC(sizeof(mbrush_t *));

    //
    // vis
    //
    bsp->numvisibility = L.viscompressedlen;
    bsp->vis = ALLOC(L.viscompressedlen);
    memcpy(bsp->vis, L.viscompressed, L.viscompressedlen);
    bsp->visrowsize = L.visrowsize;

    //
    // areas: one open area, area 0 for solid
    //
    bsp->numareas = 2;
    bsp->areas = ALLOC(sizeof(marea_t) * 2);
    bsp->numareaportals = 0;
    bsp->areaportals = NULL;
    bsp->lastareaportal = 0;

    //
    // leafs
    //
    bsp->numleafs = L.numoutleafs;
    bsp->leafs = ALLOC(sizeof(mleaf_t) * L.numoutleafs);
    for (int i = 0; i < L.numoutleafs; i++) {
        mleaf_t *out = &bsp->leafs[i];
        int area = L.leafarea[i];

        out->firstleafbrush = bsp->leafbrushes;
        out->numleafbrushes = 0;
        out->pointtest = true;      // contents from brushes: none
        out->brushcontents = 0;
        if (area < 0) {
            out->contents = CONTENTS_SOLID;
            out->cluster = -1;
            out->area = 0;
        } else {
            out->contents = 0;
            out->cluster = area;
            out->area = 1;
        }
#if USE_REF
        if (area >= 0) {
            VectorCopy(L.areamins[area], out->mins);
            VectorCopy(L.areamaxs[area], out->maxs);
        }
        out->visframe = -1;
#endif
    }

    //
    // nodes
    //
    bsp->numnodes = numnodes;
    bsp->nodes = ALLOC(sizeof(mnode_t) * numnodes);
    {
        int leaf = 1;
        for (int i = 0; i < L.nodes.count; i++) {
            const d3node_t *in = &ARRAY_AT(L.nodes, d3node_t, i);
            mnode_t *out = &bsp->nodes[i];
            out->plane = bsp->planes + i;
            for (int j = 0; j < 2; j++) {
                int c = in->children[j];
                if (c > 0)
                    out->children[j] = bsp->nodes + c;
                else
                    out->children[j] = (mnode_t *)(bsp->leafs + leaf++);
            }
#if USE_REF
            out->visframe = -1;
#endif
        }
        if (!L.nodes.count) {
            mnode_t *out = &bsp->nodes[0];
            out->plane = bsp->planes;
            out->children[0] = (mnode_t *)(bsp->leafs + 1);
            out->children[1] = (mnode_t *)(bsp->leafs + 2);
#if USE_REF
            out->visframe = -1;
#endif
        }
    }

#if USE_REF
    // node bounds: their leaves' (children always come after their node)
    for (int i = numnodes - 1; i >= 0; i--) {
        mnode_t *n = &bsp->nodes[i];
        ClearBounds(n->mins, n->maxs);
        for (int j = 0; j < 2; j++) {
            const mnode_t *c = n->children[j];
            const float *cmins = c->plane ? c->mins : ((const mleaf_t *)c)->mins;
            const float *cmaxs = c->plane ? c->maxs : ((const mleaf_t *)c)->maxs;
            if (cmins[0] > cmaxs[0] || (VectorCompare(cmins, vec3_origin) && VectorCompare(cmaxs, vec3_origin)))
                continue;
            AddPointToBounds(cmins, n->mins, n->maxs);
            AddPointToBounds(cmaxs, n->mins, n->maxs);
        }
        if (n->mins[0] > n->maxs[0]) {
            VectorClear(n->mins);
            VectorClear(n->maxs);
        }
    }

    //
    // faces: one per drawn triangle
    //
    bsp->numvertices = L.numweldverts;
    bsp->vertices = ALLOC(sizeof(mvertex_t) * max(L.numweldverts, 1));
    for (int i = 0; i < L.numweldverts; i++)
        VectorCopy(L.weldverts[i], bsp->vertices[i].point);

    bsp->numedges = L.numedges;
    bsp->edges = ALLOC(sizeof(medge_t) * max(L.numedges, 1));
    for (int i = 0; i < L.numedges; i++) {
        bsp->edges[i].v[0] = bsp->vertices + L.edges[i][0];
        bsp->edges[i].v[1] = bsp->vertices + L.edges[i][1];
    }

    bsp->numsurfedges = numfaces * 3;
    bsp->surfedges = ALLOC(sizeof(msurfedge_t) * max(numfaces * 3, 1));
    for (int i = 0; i < numfaces * 3; i++) {
        bsp->surfedges[i].edge = bsp->edges + L.surfedgeedge[i];
        bsp->surfedges[i].vert = L.surfedgevert[i];
    }

    bsp->numbasisvectors = numfaces * 3 * 2;
    bsp->basisvectors = ALLOC(sizeof(vec3_t) * max(numfaces * 3 * 2, 1));
    bsp->numbases = numfaces * 3;
    bsp->bases = ALLOC(sizeof(mbasis_t) * max(numfaces * 3, 1));
    bsp->corner_alpha = NULL;

    bsp->numfaces = numfaces;
    bsp->faces = ALLOC(sizeof(mface_t) * max(numfaces, 1));

    // each face's model file triangle, if one (SPLIT FACES on what is baked)
    bsp->numd3filemodels = 0;
    bsp->d3filemodels = NULL;
    bsp->d3facesrc = NULL;
    if (L.filemodels.count && numfaces) {
        bsp->numd3filemodels = L.filemodels.count;
        bsp->d3filemodels = ALLOC(sizeof(bsp->d3filemodels[0]) * L.filemodels.count);
        memcpy(bsp->d3filemodels, L.filemodels.data, sizeof(bsp->d3filemodels[0]) * L.filemodels.count);
        bsp->d3facesrc = ALLOC(sizeof(bspd3facesrc_t) * numfaces);
        for (int i = 0; i < numfaces; i++) {
            const d3tri_t *tri = &ARRAY_AT(L.tris, d3tri_t, i);
            if (tri->filemodel > 0 && tri->filemodel <= L.filemodels.count) {
                bsp->d3facesrc[i].model = (uint32_t)tri->filemodel;
                bsp->d3facesrc[i].tri = tri->filetri;
            }
        }
    }

    cplane_t *faceplanes = bsp->planes + numnodes;
    vec3_t *smooth = smooth_tangents(&L.tris);

    for (int i = 0; i < numfaces; i++) {
        const d3tri_t *tri = &ARRAY_AT(L.tris, d3tri_t, i);
        mface_t *out = &bsp->faces[i];
        cplane_t *plane = &faceplanes[i];
        vec3_t e1, e2, n, sdir;

        VectorSubtract(tri->v[1].xyz, tri->v[0].xyz, e1);
        VectorSubtract(tri->v[2].xyz, tri->v[0].xyz, e2);
        CrossProduct(e2, e1, n);
        VectorNormalize(n);
        VectorCopy(n, plane->normal);
        plane->dist = DotProduct(n, tri->v[0].xyz);
        SetPlaneType(plane);
        SetPlaneSignbits(plane);

        out->firstsurfedge = bsp->surfedges + i * 3;
        out->numsurfedges = 3;
        out->plane = plane;
        out->drawflags = 0;
        out->lightmap = NULL;
        for (int k = 0; k < MAX_LIGHTMAPS; k++)
            out->styles[k] = out->lmstyles[k] = 255;
        out->numstyles = 0;
        // its flicker (light_pass): a light style, as a Quake II light face's
        if (L.tristyle && L.tristyle[i]) {
            out->styles[0] = L.tristyle[i];
            out->numstyles = 1;
        }
        // the light it stands for (LIVE LIGHTS)
        out->d3light = L.trilight ? L.trilight[i] : 0;
        out->texinfo = bsp->texinfo + tri->material;
        out->uv_mapped = true;
        triangle_uv_axis(tri, out->uv_axis);
        out->firstbasis = i * 3;

        triangle_sdir(tri, sdir);

        for (int k = 0; k < 3; k++) {
            int s = i * 3 + k;
            float *vn = bsp->basisvectors[s * 2];
            float *vt = bsp->basisvectors[s * 2 + 1];

            VectorCopy(tri->v[k].normal, vn);
            if (VectorNormalize(vn) < 0.5f)
                VectorCopy(n, vn);

            // the vertex's own (smooth_tangents) - unless the triangle's u runs
            // the other way from it (a mirrored neighbour's sum), or the sum
            // cancelled out: then the triangle's own, as before
            vec3_t corner_sdir;
            VectorCopy(sdir, corner_sdir);
            if (smooth && DotProduct(smooth[s], sdir) > 0)
                VectorCopy(smooth[s], corner_sdir);

            vec3_t t;
            VectorMA(corner_sdir, -DotProduct(vn, corner_sdir), vn, t);
            if (VectorNormalize(t) < 1e-6f) {
                vec3_t up = { 0, 0, 1 };
                if (fabsf(vn[2]) > 0.9f)
                    VectorSet(up, 1, 0, 0);
                CrossProduct(up, vn, t);
                VectorNormalize(t);
            }
            VectorCopy(t, vt);

            bsp->bases[s].normal = s * 2;
            bsp->bases[s].tangent = s * 2 + 1;
            bsp->bases[s].bitangent = s * 2 + 1;
        }
    }
    if (smooth)
        Z_Free(smooth);

    // no node or leaf face lists: the path tracers walk bsp->faces
    bsp->numleaffaces = 0;
    bsp->leaffaces = NULL;

    bsp->numfogvolumes = 0;
    bsp->fogvolumes = ALLOC(sizeof(mfogvolume_t));
#endif

    //
    // the world model, then the game's brush models (engine_draws)
    //
    bsp->nummodels = 1 + L.numsubs;
    bsp->models = ALLOC(sizeof(mmodel_t) * bsp->nummodels);
    {
        mmodel_t *out = &bsp->models[0];
        vec3_t mins, maxs;
        ClearBounds(mins, maxs);
        for (int a = 0; a < L.numareas; a++) {
            AddPointToBounds(L.areamins[a], mins, maxs);
            AddPointToBounds(L.areamaxs[a], mins, maxs);
        }
        if (mins[0] > maxs[0]) {
            VectorClear(mins);
            VectorClear(maxs);
        }
        for (int k = 0; k < 3; k++) {
            out->mins[k] = mins[k] - 1;
            out->maxs[k] = maxs[k] + 1;
            out->origin[k] = 0;
        }
        out->headnode = bsp->nodes;
#if USE_REF
        out->radius = RadiusFromBounds(out->mins, out->maxs);
        out->firstface = NULL;
        out->numfaces = 0;
#endif
    }
    bsp->d3game = L.game_mode;
    bsp->d3modelnames = ALLOC(sizeof(bsp->d3modelnames[0]) * bsp->nummodels);
    bsp->d3modelnames[0][0] = 0;
    for (int s = 0; s < L.numsubs; s++) {
        mmodel_t *out = &bsp->models[1 + s];
        vec3_t mins, maxs;
        ClearBounds(mins, maxs);
        for (int t = 0; t < L.subcount[s]; t++) {
            const d3tri_t *tri = &ARRAY_AT(L.tris, d3tri_t, L.subfirst[s] + t);
            for (int k = 0; k < 3; k++)
                AddPointToBounds(tri->v[k].xyz, mins, maxs);
        }
        for (int k = 0; k < 3; k++) {
            out->mins[k] = mins[k] - 1;
            out->maxs[k] = maxs[k] + 1;
            out->origin[k] = 0;
        }
        // no tree of its own: it heads at the solid leaf 0, as a Quake II
        // model with a leaf for a head does (the world's tree is the world's
        // alone - BSP_ValidateTree)
        out->headnode = (mnode_t *)&bsp->leafs[0];
#if USE_REF
        out->radius = RadiusFromBounds(out->mins, out->maxs);
        out->firstface = bsp->faces + L.subfirst[s];
        out->numfaces = L.subcount[s];
#endif
        Q_strlcpy(bsp->d3modelnames[1 + s], L.subname[s], sizeof(bsp->d3modelnames[0]));
    }
    bsp->numd3baked = L.baked.count;
    bsp->d3baked = ALLOC(sizeof(bspd3baked_t) * max(L.baked.count, 1));
    if (L.baked.count)
        memcpy(bsp->d3baked, L.baked.data, sizeof(bspd3baked_t) * L.baked.count);
    bsp->numd3guis = L.guis.count;
    bsp->d3guis = ALLOC(sizeof(bspd3gui_t) * max(L.guis.count, 1));
    if (L.guis.count)
        memcpy(bsp->d3guis, L.guis.data, sizeof(bspd3gui_t) * L.guis.count);

    //
    // entities
    //
    bsp->numentitychars = (int)L.entlen;
    bsp->entitystring = ALLOC(L.entlen + 1);
    memcpy(bsp->entitystring, L.entstring, L.entlen + 1);

    // the flickers
    bsp->numd3styles = L.numstyles;
    bsp->d3styles = ALLOC(sizeof(bspd3style_t) * max(L.numstyles, 1));
    memcpy(bsp->d3styles, L.styles, sizeof(bspd3style_t) * L.numstyles);
    bsp->numd3soundlights = L.soundlights.count;
    bsp->d3soundlights = ALLOC(sizeof(bspd3soundlight_t) * max(L.soundlights.count, 1));
    if (L.soundlights.count)
        memcpy(bsp->d3soundlights, L.soundlights.data, sizeof(bspd3soundlight_t) * L.soundlights.count);
    bsp->numd3lights = L.outlights.count;
    bsp->d3lights = ALLOC(sizeof(bspd3light_t) * max(L.outlights.count, 1));
    if (L.outlights.count)
        memcpy(bsp->d3lights, L.outlights.data, sizeof(bspd3light_t) * L.outlights.count);

    Com_DPrintf("%s: Doom 3 map (%s), %d materials, %d areas, %d nodes, %d faces\n",
                bsp->name, game, L.nummaterials, L.numareas, L.nodes.count, numfaces);

    free_load(&L);
    return Q_ERR_SUCCESS;

fail:
    free_load(&L);
    return ret;
}
