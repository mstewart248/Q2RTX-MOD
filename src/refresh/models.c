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

#include "shared/shared.h"
#include "shared/list.h"
#include "common/common.h"
#include "common/files.h"
#include "system/hunk.h"
#include "format/md2.h"
#if USE_MD3
#include "format/md3.h"
#endif
#include "format/sp2.h"
#include "format/iqm.h"
#include "format/md5.h"
#include "refresh/images.h"
#include "refresh/models.h"
#include "../client/client.h"
#include "gl/gl.h"

// MAX_RMODELS (models.h): during registration it is possible to have more
// models than could actually be referenced during gameplay, because we don't
// want to free anything until we are sure we won't need it.
model_t      r_models[MAX_RMODELS];
int          r_numModels;
// bumped whenever a model's registration_3d / registration_2d changes, so the
// path tracer knows to look again at which materials only the 2D layer draws
int          r_model_layer_changes;
// R_RegisterModel2D's call into R_RegisterModel
static bool  register_2d;

cvar_t    *cl_md5_models;
cvar_t    *cl_classic_railgun;
cvar_t    *cl_md5_flash_hide;
cvar_t    *cl_testmodel;
cvar_t    *cl_testfps;
cvar_t    *cl_testalpha;
qhandle_t  cl_testmodel_handle = -1;
vec3_t     cl_testmodel_position;

static model_t *MOD_Alloc(void)
{
    model_t *model;
    int i;

    for (i = 0, model = r_models; i < r_numModels; i++, model++) {
        if (!model->type) {
            break;
        }
    }

    if (i == r_numModels) {
        if (r_numModels == MAX_RMODELS) {
            return NULL;
        }
        r_numModels++;
    }

    return model;
}

model_t *MOD_AllocProcedural(const char *name, size_t hunk_size)
{
    model_t *model = MOD_Alloc();

    if (!model)
        return NULL;

    memset(model, 0, sizeof(*model));
    Q_strlcpy(model->name, name, sizeof(model->name));
    model->registration_sequence = registration_sequence;
    model->type = MOD_ALIAS;
    Hunk_Begin(&model->hunk, hunk_size);
    return model;
}

// a Doom 3 static model the path tracers can load (MOD_LoadD3Mesh): "doom3/" or
// "d3xp/" and .lwo or .ase
static bool MOD_IsD3MeshName(const char *name)
{
    const char *ext = COM_FileExtension(name);
    if (Q_strncasecmp(name, "doom3/", 6) && Q_strncasecmp(name, "d3xp/", 5))
        return false;
    return !Q_stricmp(ext, ".lwo") || !Q_stricmp(ext, ".ase");
}

static model_t *MOD_Find(const char *name)
{
    model_t *model;
    int i;

    for (i = 0, model = r_models; i < r_numModels; i++, model++) {
        if (!model->type) {
            continue;
        }
        if (!FS_pathcmp(model->name, name)) {
            return model;
        }
    }

    return NULL;
}

static void MOD_List_f(void)
{
    static const char types[4] = "FASE";
    int     i, count;
    model_t *model;
    size_t  bytes;

    Com_Printf("------------------\n");
    bytes = count = 0;

    for (i = 0, model = r_models; i < r_numModels; i++, model++) {
        if (!model->type) {
            continue;
        }
        Com_Printf("%c %8zu : %s\n", types[model->type],
                   model->hunk.mapped, model->name);
        bytes += model->hunk.mapped;
        count++;
    }
    Com_Printf("Total models: %d (out of %d slots)\n", count, r_numModels);
    Com_Printf("Total resident: %zu\n", bytes);
}

void MOD_FreeUnused(void)
{
    model_t *model;
    int i;

    for (i = 0, model = r_models; i < r_numModels; i++, model++) {
        if (!model->type) {
            continue;
        }
        if (model->registration_sequence == registration_sequence) {
            // make sure it is paged in
            Com_PageInMemory(model->hunk.base, model->hunk.cursize);
        } else {
            // don't need this model
            if (model->light_mem)
                Z_Free(model->light_mem);
            MOD_FreeSwapLights(model);
            Hunk_Free(&model->hunk);
            memset(model, 0, sizeof(*model));
        }
    }
}

void MOD_FreeAll(void)
{
    model_t *model;
    int i;

    for (i = 0, model = r_models; i < r_numModels; i++, model++) {
        if (!model->type) {
            continue;
        }

        if (model->light_mem)
            Z_Free(model->light_mem);
        MOD_FreeSwapLights(model);
        Hunk_Free(&model->hunk);
        memset(model, 0, sizeof(*model));
    }

    r_numModels = 0;
}

// the light polys of a skin's glowing materials (vkpt models.c SKIN-SWAPPED LIGHTS)
void MOD_FreeSwapLights(model_t *model)
{
    while (model->swap_lights) {
        model_swap_lights_t *next = model->swap_lights->next;
        Z_Free(model->swap_lights);
        model->swap_lights = next;
    }
}

int MOD_ValidateMD2(dmd2header_t *header, size_t length)
{
    size_t end;

    // check ident and version
    if (header->ident != MD2_IDENT)
        return Q_ERR_UNKNOWN_FORMAT;
    if (header->version != MD2_VERSION)
        return Q_ERR_UNKNOWN_FORMAT;

    // check triangles
    if (header->num_tris < 1)
        return Q_ERR_TOO_FEW;
    if (header->num_tris > MD2_MAX_TRIANGLES)
        return Q_ERR_TOO_MANY;

    end = header->ofs_tris + sizeof(dmd2triangle_t) * header->num_tris;
    if (header->ofs_tris < sizeof(*header) || end < header->ofs_tris || end > length)
        return Q_ERR_BAD_EXTENT;
    if (header->ofs_tris % q_alignof(dmd2triangle_t))
        return Q_ERR_BAD_ALIGN;

    // check st
    if (header->num_st < 3)
        return Q_ERR_TOO_FEW;
    if (header->num_st > MAX_ALIAS_VERTS)
        return Q_ERR_TOO_MANY;

    end = header->ofs_st + sizeof(dmd2stvert_t) * header->num_st;
    if (header->ofs_st < sizeof(*header) || end < header->ofs_st || end > length)
        return Q_ERR_BAD_EXTENT;
    if (header->ofs_st % q_alignof(dmd2stvert_t))
        return Q_ERR_BAD_ALIGN;

    // check xyz and frames
    if (header->num_xyz < 3)
        return Q_ERR_TOO_FEW;
    if (header->num_xyz > MAX_ALIAS_VERTS)
        return Q_ERR_TOO_MANY;
    if (header->num_frames < 1)
        return Q_ERR_TOO_FEW;
    if (header->num_frames > MD2_MAX_FRAMES)
        return Q_ERR_TOO_MANY;

    end = sizeof(dmd2frame_t) + (header->num_xyz - 1) * sizeof(dmd2trivertx_t);
    if (header->framesize < end || header->framesize > MD2_MAX_FRAMESIZE)
        return Q_ERR_BAD_EXTENT;

    end = header->ofs_frames + (size_t)header->framesize * header->num_frames;
    if (header->ofs_frames < sizeof(*header) || end < header->ofs_frames || end > length)
        return Q_ERR_BAD_EXTENT;
    if (header->ofs_frames % q_alignof(dmd2frame_t))
        return Q_ERR_BAD_ALIGN;

    // check skins
    if (header->num_skins) {
        if (header->num_skins > MAX_ALIAS_SKINS)
            return Q_ERR_TOO_MANY;

        end = header->ofs_skins + (size_t)MD2_MAX_SKINNAME * header->num_skins;
        if (header->ofs_skins < sizeof(*header) || end < header->ofs_skins || end > length)
            return Q_ERR_BAD_EXTENT;
    }

    if (header->skinwidth < 1 || header->skinwidth > MD2_MAX_SKINWIDTH)
        return Q_ERR_INVALID_FORMAT;
    if (header->skinheight < 1 || header->skinheight > MD2_MAX_SKINHEIGHT)
        return Q_ERR_INVALID_FORMAT;

    return Q_ERR_SUCCESS;
}

static model_class_t
get_model_class(const char *name)
{
	if (!strcmp(name, "models/objects/explode/tris.md2"))
		return MCLASS_EXPLOSION;
	else if (!strcmp(name, "models/objects/r_explode/tris.md2"))
		return MCLASS_EXPLOSION;
	// A SUFFIX, not an exact name: the rerelease muzzle flashes live at
	// models/weapons/v_<gun>/flash/tris.md2 and have to land here too.
	//
	// This class routes a model to the effects TLAS, whose hit shader
	// (pt_logic_explosion) samples base_texture and does
	//     emission.a *= alpha;  emission.rgb *= emission.a;
	// i.e. SOFT PER-TEXEL alpha - a bright core tapering out at the edges.
	// That taper is the entire look of a muzzle flash and it is why the flash
	// is here rather than on MCLASS_REGULAR. The regular path can sample
	// texture_emissive, but its only transparency is texture_mask, a hard
	// binary >= 0.5 cutout that renders a flat opaque star - tolerable across
	// a room, wrong at arm's length in front of your own gun.
	//
	// The flashes therefore carry NO emissive map on purpose. They do not need
	// one: every weapon that fires already spawns its own dynamic light.
	else if (strstr(name, "/flash/tris.md2"))
		return MCLASS_FLASH;
	else if (!strcmp(name, "models/objects/smoke/tris.md2"))
		return MCLASS_SMOKE;
	// light1 only lights where its skin glows - see wall_lamp_color in vkpt/main.c
	else if (!strcmp(name, "models/objects/minelite/light1/tris.md2") ||
	         !strcmp(name, "models/objects/minelite/light2/tris.md2"))
        return MCLASS_STATIC_LIGHT;
    else if (!strcmp(name, "models/objects/flare/tris.md2"))
        return MCLASS_FLARE;
    else if (!strcmp(name, "models/proj/beam/tris.md2"))
        return MCLASS_PLAYER_BEAM;
	else
		return MCLASS_REGULAR;
}

static int MOD_LoadSP2(model_t *model, const void *rawdata, size_t length, const char* mod_name)
{
    dsp2header_t header;
    dsp2frame_t *src_frame;
    mspriteframe_t *dst_frame;
    char buffer[SP2_MAX_FRAMENAME];
    int i, ret;

    if (length < sizeof(header))
        return Q_ERR_FILE_TOO_SMALL;

    // byte swap the header
    LittleBlock(&header, rawdata, sizeof(header));

    if (header.ident != SP2_IDENT)
        return Q_ERR_UNKNOWN_FORMAT;
    if (header.version != SP2_VERSION)
        return Q_ERR_UNKNOWN_FORMAT;
    if (header.numframes < 1) {
        // empty models draw nothing
        model->type = MOD_EMPTY;
        return Q_ERR_SUCCESS;
    }
    if (header.numframes > SP2_MAX_FRAMES)
        return Q_ERR_TOO_MANY;
    if (sizeof(dsp2header_t) + sizeof(dsp2frame_t) * header.numframes > length)
        return Q_ERR_BAD_EXTENT;

    Hunk_Begin(&model->hunk, sizeof(mspriteframe_t) * header.numframes);
    model->type = MOD_SPRITE;

    CHECK(model->spriteframes = MOD_Malloc(sizeof(mspriteframe_t) * header.numframes));
    model->numframes = header.numframes;

    src_frame = (dsp2frame_t *)((byte *)rawdata + sizeof(dsp2header_t));
    dst_frame = model->spriteframes;
    for (i = 0; i < header.numframes; i++) {
        dst_frame->width = (int32_t)LittleLong(src_frame->width);
        dst_frame->height = (int32_t)LittleLong(src_frame->height);

        dst_frame->origin_x = (int32_t)LittleLong(src_frame->origin_x);
        dst_frame->origin_y = (int32_t)LittleLong(src_frame->origin_y);

        if (!Q_memccpy(buffer, src_frame->name, 0, sizeof(buffer))) {
            Com_WPrintf("%s has bad frame name\n", model->name);
            dst_frame->image = R_NOTEXTURE;
        } else {
            FS_NormalizePath(buffer);
            dst_frame->image = IMG_Find(buffer, IT_SPRITE, IF_SRGB);
        }

        src_frame++;
        dst_frame++;
    }

    Hunk_End(&model->hunk);

    return Q_ERR_SUCCESS;

fail:
    return ret;
}

#define TRY_MODEL_SRC_GAME      1
#define TRY_MODEL_SRC_BASE      0

/*
=================
MOD_BuildMD5Path

The rerelease keeps its improved skeletal model beside the classic one, in an
md5/ subdirectory: models/monsters/soldier/md5/tris.md5mesh next to
models/monsters/soldier/tris.md2. Turning one path into the other is all the
per-model fallback this needs - if the MD5 is not there, the MD2 still loads.

(md2_path) must already be normalized and end in ".md2".
=================
*/
static bool MOD_BuildMD5Path(const char *md2_path, char *buffer, size_t size)
{
    const char *slash = strrchr(md2_path, '/');
    size_t dirlen = slash ? (size_t)(slash - md2_path) + 1 : 0;
    size_t namelen = strlen(md2_path);

    // "md5/" goes in and ".md2" grows to ".md5mesh"
    if (namelen + 8 >= size)
        return false;

    memcpy(buffer, md2_path, dirlen);
    memcpy(buffer + dirlen, "md5/", 4);
    memcpy(buffer + dirlen + 4, md2_path + dirlen, namelen - dirlen - 4);
    memcpy(buffer + namelen, ".md5mesh", 9);
    return true;
}

/*
=================
MOD_MergedModel

Models the remaster FOLDED INTO ANOTHER MODEL, for when the one the game asks
for is not on the search path.

This fork's game code still spawns Xatrix's separate models - the ripper,
hypergun and lasergun soldiers on models/monsters/soldierh, the beta-class
gladiator on models/monsters/gladb. The remaster ships neither. It merged them:
soldierh is the stock soldier's skins 6-11 and gladb is the gladiator's skins
2-3, same meshes, same frame numbering (gladb and gladiatr are both 90 frames;
soldierh's 475 are the first 475 of the remaster soldier's 575). So a tree with
loose Xatrix copies in it draws them, and a stock install draws an invisible
gladiator and a laser soldier with no skin list at all.

The substitution only happens when the requested .md2 is NOT on the path, so a
setup that does have the classic model keeps it exactly as before. The model is
still registered under the requested name - it is a separate model_t, the game
and the renderer never see the other name - and skin_base shifts the entity's
skinnum onto the merged list.
=================
*/
static bool MOD_MergedModel(const char *name, char *source, size_t size, int *skin_base)
{
    static const struct {
        const char *from;
        const char *to;
        int         skin_base;
    } merged[] = {
        { "models/monsters/soldierh/tris.md2", "models/monsters/soldier/tris.md2",  6 },
        { "models/monsters/gladb/tris.md2",    "models/monsters/gladiatr/tris.md2", 2 },
    };

    for (int i = 0; i < q_countof(merged); i++) {
        if (FS_pathcmp(name, merged[i].from))
            continue;
        if (FS_FileExists(name) || !FS_FileExists(merged[i].to))
            return false;
        Q_strlcpy(source, merged[i].to, size);
        *skin_base = merged[i].skin_base;
        return true;
    }
    return false;
}

/*
=================
MOD_LoadQuake1Model

A Quake 1 model - the QuakeC game's "id1/<episode>/progs/ogre.mdl" - as the
file model_q1.c makes of it: the rerelease's .md5mesh when cl_md5_models is
on and one fits, else an .md2, .sp2 or .md3 built from the Quake one, which
every renderer's own loader then takes. An md5 that does not load costs the
model its skeletal version and nothing else, as for Quake II's.
(store_name) is the name the model goes in the list under; (*md5_skins) is
MOD_Q1Build's for the md5 that loaded, 0 when an md5 did not.
=================
*/
static int MOD_LoadQuake1Model(const char *name, const char *store_name, bool md5,
                               model_t **model_p, int *md5_skins)
{
    model_t *model = MOD_Alloc();
    int ret = Q_ERR_UNKNOWN_FORMAT;

    *md5_skins = 0;
    if (!model)
        return Q_ERR_OUT_OF_SLOTS;

    for (int pass = 0; pass < 2; pass++) {
        char load_name[MAX_QPATH];
        void *data = NULL;
        size_t length = 0;
        vec3_t offset;
        float scale;
        int sprite_type;
        uint32_t ident;
        mod_load_t load = NULL;

        ret = MOD_Q1Build(name, md5, &data, &length, load_name, sizeof(load_name), offset, &scale, &sprite_type,
                          md5_skins);
        if (ret == Q_ERR_TOO_MANY && !Q_stricmp(COM_FileExtension(name), ".bsp")) {
            // a whole map, precached as a model the way Quake listed its
            // world: nothing draws it, so it is nothing
            Com_DPrintf("%s: %s is a map, not a box; drawn as nothing\n", __func__, name);
            memset(model, 0, sizeof(*model));
            Q_strlcpy(model->name, store_name, sizeof(model->name));
            model->registration_sequence = registration_sequence;
            model->type = MOD_EMPTY;
            ret = Q_ERR_SUCCESS;
            break;
        }
        if (ret)
            break;

        ident = length >= 4 ? LittleLong(*(uint32_t *)data) : 0;
        switch (ident) {
        case MD2_IDENT:
            load = MOD_LoadMD2;
            break;
#if USE_MD3
        case MD3_IDENT:
            load = MOD_LoadMD3;
            break;
#endif
        case SP2_IDENT:
            load = MOD_LoadSP2;
            break;
        case MD5_IDENT:
            load = MOD_LoadMD5;
            break;
        }

        memset(model, 0, sizeof(*model));
        Q_strlcpy(model->name, store_name, sizeof(model->name));
        model->registration_sequence = registration_sequence;

        // a box's md5 is sized and moved to stand where the box did (model_q1.c)
        MD5_SetLoadOffset(ident == MD5_IDENT ? offset : NULL);
        MD5_SetLoadScale(ident == MD5_IDENT ? scale : 1.0f);
        ret = load ? load(model, data, length, load_name) : Q_ERR_UNKNOWN_FORMAT;
        MD5_SetLoadOffset(NULL);
        MD5_SetLoadScale(1.0f);
        Z_Free(data);

        if (!ret) {
            // Quake's upright sprites (types 0 and 1) turn only about the
            // vertical, like a torch's flame; the rest face the eye
            if (model->type == MOD_SPRITE && (sprite_type == 0 || sprite_type == 1))
                model->sprite_vertical = true;
            // SPR_ORIENTED (3) lies in the plane of the entity's angles: a
            // decal on the wall it was put against
            if (model->type == MOD_SPRITE && sprite_type == 3)
                model->sprite_oriented = true;
            break;
        }
        if (ident != MD5_IDENT || !md5)
            break;

        Com_WPrintf("%s: %s failed to load (%s); falling back to %s\n",
                    __func__, load_name, Q_ErrorString(ret), name);
        md5 = false;
    }

    if (ret) {
        memset(model, 0, sizeof(*model));
        *md5_skins = 0;
        return ret;
    }

    model->model_class = get_model_class(name);
    *model_p = model;
    return Q_ERR_SUCCESS;
}

/*
=================
A QUAKE III ROCKET WITHOUT ITS FLAME CARDS

Matt, 2026-12-13: "Can we remove the alpha card for the rocket fire when flow
rocket trails and fire is turned on for rockets". Quake III's rocket
(models/ammo/rocket/rocket.md3) carries its own fire: "flash", a cross of two
cards 20 units across behind the fins, and "flare", the flame off the nozzle -
both blendfunc GL_ONE GL_ONE (scripts/models.shader rockfls1/rockfls2,
rockflar), drawn here as flat orange cards in front of NVIDIA Flow's fireball
(cl_rocket_flame 1, client effects.c CL_FlowRocket).

So where Flow is (R_FlowEmit), the rocket is registered twice: as it is, and
as "<model>#noflame", the same file with those surfaces dropped before it is
loaded - a model of its own (flame_free_model), referenced with the first. The
client draws it while Flow burns at the rocket (entities.c,
CL_RocketFlowBurns); the cards come back with the particle or classic trail,
or when Flow turns a trail away for room.
=================
*/
#if USE_MD3
#define MOD_FLAME_FREE_SUFFIX   "#noflame"
#define MOD_FLAME_CARD_SURFS    2

static const struct {
    const char *model;
    const char *surfs[MOD_FLAME_CARD_SURFS];
} mod_flame_cards[] = {
    { "models/ammo/rocket/rocket.md3", { "flash", "flare" } },
};

// the flame cards of model `name`, NULL for a model without
static const char *const *MOD_FlameCards(const char *name)
{
    for (size_t i = 0; i < q_countof(mod_flame_cards); i++)
        if (!FS_pathcmp(name, mod_flame_cards[i].model))
            return mod_flame_cards[i].surfs;
    return NULL;
}

// "<model>#noflame": source cut back to the file, <model>; false for any other name
static bool MOD_FlameFreeSource(char *source)
{
    const size_t len = strlen(source), suffix = strlen(MOD_FLAME_FREE_SUFFIX);

    if (len <= suffix || Q_stricmp(source + len - suffix, MOD_FLAME_FREE_SUFFIX))
        return false;
    source[len - suffix] = 0;
    return true;
}

// the md3 in *data less the surfaces named in surfs: a copy in its place (as
// Q3P_PatchMD3's). Quake III writes the frames and tags first and the meshes
// last, and the loader walks the meshes by their own sizes, so they can go
// without anything else moving. One that is not laid out so stays as it is.
static void MOD_DropMD3Surfaces(const char *path, const char *const *surfs, byte **data, int *len)
{
    const byte      *src = *data;
    const size_t    srclen = *len;
    dmd3header_t    h;
    byte            *out;
    size_t          off, dst;
    uint32_t        num, ofs_meshes, kept = 0, dropped = 0;

    if (srclen < sizeof(h))
        return;
    memcpy(&h, src, sizeof(h));
    if (LittleLong(h.ident) != MD3_IDENT)
        return;
    num = LittleLong(h.num_meshes);
    ofs_meshes = LittleLong(h.ofs_meshes);
    if (ofs_meshes > srclen || LittleLong(h.ofs_frames) > ofs_meshes || LittleLong(h.ofs_tags) > ofs_meshes)
        return;

    out = Z_Malloc(srclen);
    memcpy(out, src, ofs_meshes);
    off = dst = ofs_meshes;
    for (uint32_t i = 0; i < num; i++) {
        dmd3mesh_t  mh;
        char        name[MD3_MAX_PATH + 1];
        uint32_t    size;
        bool        drop = false;

        if (off + sizeof(mh) > srclen)
            goto bad;
        memcpy(&mh, src + off, sizeof(mh));
        size = LittleLong(mh.meshsize);
        if (size < sizeof(mh) || off + size > srclen)
            goto bad;
        memcpy(name, mh.name, MD3_MAX_PATH);
        name[MD3_MAX_PATH] = 0;
        for (int k = 0; k < MOD_FLAME_CARD_SURFS && surfs[k]; k++)
            if (!Q_stricmp(name, surfs[k]))
                drop = true;
        if (drop) {
            dropped++;
        } else {
            memcpy(out + dst, src + off, size);
            dst += size;
            kept++;
        }
        off += size;
    }
    if (!dropped || !kept) {
        Z_Free(out);
        return;
    }

    h.num_meshes = LittleLong(kept);
    h.ofs_end = LittleLong((uint32_t)dst);
    memcpy(out, &h, sizeof(h));
    FS_FreeFile(*data);
    *data = out;
    *len = (int)dst;
    Com_DPrintf("%s: %u flame card surfaces left off\n", path, dropped);
    return;

bad:
    Com_WPrintf("%s: bad mesh, its flame cards left on\n", path);
    Z_Free(out);
}

// the rocket's model without its flame cards, registered with it
static qhandle_t MOD_RegisterFlameFree(const char *name)
{
    char alt[MAX_QPATH];

    if (Q_concat(alt, sizeof(alt), name, MOD_FLAME_FREE_SUFFIX) >= sizeof(alt))
        return 0;
    return R_RegisterModel(alt);
}
#endif

// the name of the .mdl that draws an md5's missing skins (MOD_LoadQuake1):
// no configstring asks for it, MOD_Q1IsModel does not take it
#define Q1_SKIN_MODEL_SUFFIX    "#mdl"

static int MOD_LoadQuake1(const char *name, size_t namelen, model_t **model_p)
{
    char alt_name[MAX_QPATH];
    model_t *alt = NULL;
    int md5_skins = 0, alt_skins = 0;
    int ret;

    (void)namelen;
    ret = MOD_LoadQuake1Model(name, name, MOD_LoadMD5 && cl_md5_models->integer, model_p, &md5_skins);
    if (ret || md5_skins <= 0)
        return ret;

    /* id1's md5 standing in for an add-on's .mdl that is id1's with skins
       added (model_q1.c q1_mdl_id1_skins): an entity in one of the added
       skins is drawn from the .mdl, a second model the client swaps in by
       skinnum (entities.c). Referenced with this one (R_RegisterModel). */
    if (Q_concat(alt_name, sizeof(alt_name), name, Q1_SKIN_MODEL_SUFFIX) < sizeof(alt_name)
        && !MOD_LoadQuake1Model(name, alt_name, false, &alt, &alt_skins)) {
        (*model_p)->q1_md5_skins = md5_skins;
        (*model_p)->q1_skin_model = (qhandle_t)(alt - r_models) + 1;
    } else {
        Com_WPrintf("%s: %s's own skins from %d up did not load as its .mdl; the md5 draws them\n",
                    __func__, name, md5_skins);
    }
    return Q_ERR_SUCCESS;
}

qhandle_t R_RegisterModel(const char *name)
{
    char normalized[MAX_QPATH];
    char source[MAX_QPATH];     // the file actually read; see MOD_MergedModel
    char md5_path[MAX_QPATH];
    const char *load_name = name;
    size_t srclen;
    int skin_base = 0;
    qhandle_t index;
    size_t namelen;
    int filelen = 0;
    model_t *model;
    byte *rawdata = NULL;
    uint32_t ident;
    mod_load_t load;
    bool loaded_substitute = false;
    bool flame_free = false;    // "<model>#noflame" (A QUAKE III ROCKET WITHOUT ITS FLAME CARDS)
    int ret;

    // empty names are legal, silently ignore them
    if (!*name)
        return 0;

    if (*name == '*') {
        // inline bsp model
        index = atoi(name + 1);
        return ~index;
    }

    // normalize the path
    namelen = FS_NormalizePathBuffer(normalized, name, MAX_QPATH);

    // this should never happen
    if (namelen >= MAX_QPATH)
        Com_Error(ERR_DROP, "%s: oversize name", __func__);

    // normalized to empty name?
    if (namelen == 0) {
        Com_DPrintf("%s: empty name\n", __func__);
        return 0;
    }

    // see if it's already loaded
    model = MOD_Find(normalized);
    if (model) {
        MOD_Reference(model);
        // and the .mdl drawing the skins its md5 lacks (MOD_LoadQuake1)
        if (model->q1_skin_model) {
            model_t *alt = MOD_ForHandle(model->q1_skin_model);
            if (alt)
                MOD_Reference(alt);
        }
#if USE_MD3
        // and the rocket without its flame cards, registered again with it
        // (registered, not only referenced: this map's layer too)
        if (model->flame_free_model)
            model->flame_free_model = MOD_RegisterFlameFree(normalized);
#endif
        goto done;
    }

    // Quake 1's .mdl, .spr and box .bsp (model_q1.c)
    if (MOD_Q1IsModel(normalized)) {
        ret = MOD_LoadQuake1(normalized, namelen, &model);
        if (ret)
            goto fail1;
        goto done;
    }

    memcpy(source, normalized, namelen + 1);
    if (MOD_MergedModel(normalized, source, sizeof(source), &skin_base))
        load_name = source;
#if USE_MD3
    // "<model>#noflame": <model>'s file, its flame cards dropped below
    if (MOD_FlameFreeSource(source)) {
        flame_free = true;
        load_name = source;
    }
#endif
    srclen = strlen(source);

    // Always prefer models from the game dir, even if format might be 'inferior'
    for (int try_location = Q_stricmp(fs_game->string, BASEGAME) ? TRY_MODEL_SRC_GAME : TRY_MODEL_SRC_BASE;
         try_location >= TRY_MODEL_SRC_BASE;
         try_location--)
    {
        int fs_flags = 0;
        if (try_location > 0)
            fs_flags = try_location == TRY_MODEL_SRC_GAME ? FS_PATH_GAME : FS_PATH_BASE;

        char* extension = source + srclen - 4;
        bool is_md2 = srclen > 4 && strcmp(extension, ".md2") == 0;

        bool try_md3 = CL_PathTraced() || (cls.ref_type == REF_TYPE_GL && gl_use_hd_assets->integer);

        // Q2RTX's railgun is a redesign rather than a remaster - a different
        // gun, not a higher-poly one - so it gets its own switch. Declining it
        // just means not taking the .md3, and the classic shape then comes from
        // the MD5 or the MD2 according to cl_md5_models.
        if (try_md3 && cl_classic_railgun->integer
            && (strstr(source, "weapons/g_rail") || strstr(source, "weapons/v_rail")))
            try_md3 = false;

        // every renderer has a skeletal path now - GL and software skin on the
        // CPU - but MOD_LoadMD5 is still NULL wherever one does not
        bool try_md5 = is_md2 && MOD_LoadMD5 && cl_md5_models->integer;

        if (is_md2 && try_md3)
        {
            memcpy(extension, ".md3", 4);

            filelen = FS_LoadFileFlags(source, (void **)&rawdata, fs_flags);

            memcpy(extension, ".md2", 4);

            if (rawdata)
                loaded_substitute = true;
        }

        if (!rawdata && try_md5
            && MOD_BuildMD5Path(source, md5_path, sizeof(md5_path)))
        {
            filelen = FS_LoadFileFlags(md5_path, (void **)&rawdata, fs_flags);

            if (rawdata) {
                load_name = md5_path;
                loaded_substitute = true;
            }
        }
        if (!rawdata)
        {
            filelen = FS_LoadFileFlags(source, (void **)&rawdata, fs_flags);
        }
        if (rawdata)
            break;
    }

	if (!rawdata)
	{
		filelen = FS_LoadFile(source, (void **)&rawdata);
		if (!rawdata) {
			if (filelen == Q_ERR(ENOENT)) {
				/* A MODEL THAT IS NOT ON THE SEARCH PATH IS THE MOST INVISIBLE
				   KIND OF INVISIBLE THERE IS.

				   Returning 0 is right - handle 0 draws nothing and every
				   caller copes - but doing it in complete silence is what
				   makes "the gladiator is missing" unanswerable. The usual
				   cause is a mission-pack model (models/monsters/gladb,
				   models/monsters/soldierh: Xatrix, not baseq2) on a search
				   path that does not include the pak holding it, and the
				   engine knew that the whole time and said nothing.

				   The comment this replaces was right that a per-miss warning
				   would spam: the client probes for per-player weapon models
				   that legitimately do not exist. Hence once per NAME, capped
				   - a bounded handful of lines at map load, which is what a
				   bug report needs and a play session will never notice. */
				static const char *missing[32];
				static int         num_missing;
				int i;

				for (i = 0; i < num_missing; i++)
					if (!FS_pathcmp(missing[i], normalized))
						break;

				if (i == num_missing && num_missing < q_countof(missing)) {
					missing[num_missing] = Z_CopyString(normalized);
					num_missing++;
					// players/<model>/w_*.md2 are probed for every weapon on every
					// player model and most do not exist; the client falls back to
					// the model's default weapon (CL_AddPacketEntities), so those
					// are expected rather than a fault - developer only
					if (!Q_stricmpn(normalized, "players/", 8))
						Com_DPrintf("%s: optional '%s' not present\n", __func__, normalized);
					else
						Com_WPrintf("%s: '%s' is not on the search path; anything using "
									"it will be invisible.\n", __func__, normalized);
				}
				return 0;
			}

			ret = filelen;
			goto fail1;
		}
	}

    if (filelen < 4) {
        ret = Q_ERR_FILE_TOO_SMALL;
        goto fail2;
    }

    // check ident
    ident = LittleLong(*(uint32_t *)rawdata);
    switch (ident) {
    case MD2_IDENT:
        load = MOD_LoadMD2;
        break;
#if USE_MD3
    case MD3_IDENT:
        load = MOD_LoadMD3;
        break;
#endif
    case SP2_IDENT:
        load = MOD_LoadSP2;
        break;
    case IQM_IDENT:
        load = MOD_LoadIQM;
        break;
    case MD5_IDENT:
        load = MOD_LoadMD5;
        break;
    default:
        // Doom 3's .lwo and .ase (common/d3model.c), known by their names: an
        // .lwo starts with an IFF "FORM", an .ase is text
        if (MOD_LoadD3Mesh && MOD_IsD3MeshName(normalized)) {
            load = MOD_LoadD3Mesh;
            break;
        }
        ret = Q_ERR_UNKNOWN_FORMAT;
        goto fail2;
    }

    if (!load)
    {
        ret = Q_ERR_UNKNOWN_FORMAT;
        goto fail2;
    }

#if USE_MD3
    // a Quake III player part (models/players/<model>/lower.md3 etc.) gets
    // every skin of its model on each mesh, from the .skin files, so a skin
    // is just a skinnum - see Q3P_PatchMD3 in client/q3player.c
    if (ident == MD3_IDENT)
        Q3P_PatchMD3(source, &rawdata, &filelen);
    // the rocket without its flame cards (A QUAKE III ROCKET WITHOUT ITS FLAME CARDS)
    if (ident == MD3_IDENT && flame_free && MOD_FlameCards(source))
        MOD_DropMD3Surfaces(source, MOD_FlameCards(source), &rawdata, &filelen);
#endif

    model = MOD_Alloc();
    if (!model) {
        ret = Q_ERR_OUT_OF_SLOTS;
        goto fail2;
    }

    memcpy(model->name, normalized, namelen + 1);
    model->registration_sequence = registration_sequence;

    ret = load(model, rawdata, filelen, load_name);

    FS_FreeFile(rawdata);
    rawdata = NULL;

    /*
       A .md5mesh (or .md3) THAT DOES NOT LOAD MUST NOT COST US THE MODEL.

       Everything above is a substitution: the caller asked for a .md2 and we
       quietly handed the loader a higher-detail stand-in sitting beside it.
       The MD5 parser is deliberately strict - model_md5.c says so, and says
       the caller "falls back to the .md2" when it refuses a file - but nothing
       here actually did. A single unexpected token in one .md5mesh therefore
       returned handle 0, and handle 0 is not a broken model, it is NO model:
       the monster is silently, completely invisible, and the only trace is one
       Com_EPrintf that a player is never going to be looking at.

       That is a strictly worse outcome than the format we were substituting
       FOR, which is still sitting right there on the search path. So take it.
       The fallback is per model, so one bad file costs that one model its
       skeletal version and nothing else.

       Note this runs only for a substitute. A .md2 that fails to load has
       nothing left to fall back to and still reports the error as before.
    */
    if (ret && loaded_substitute) {
        // WARN, not DPrintf: this is the one line that tells a user why a
        // model looks like the 1997 one, and the bug reports it answers are
        // written by people who are not running with developer 1. At most one
        // line per model per registration.
        Com_WPrintf("%s: %s failed to load (%s); falling back to %s\n",
                    __func__, load_name, Q_ErrorString(ret), source);

        memset(model, 0, sizeof(*model));

        filelen = FS_LoadFile(source, (void **)&rawdata);
        if (rawdata) {
            if (filelen >= 4 && LittleLong(*(uint32_t *)rawdata) == MD2_IDENT && MOD_LoadMD2) {
                memcpy(model->name, normalized, namelen + 1);
                model->registration_sequence = registration_sequence;
                ret = MOD_LoadMD2(model, rawdata, filelen, source);
            }
            FS_FreeFile(rawdata);
            rawdata = NULL;
        }
    }

    if (ret) {
        memset(model, 0, sizeof(*model));
        goto fail1;
    }

	model->model_class = get_model_class(model->name);
	model->skin_base = skin_base;
	if (skin_base)
		Com_DPrintf("%s: %s drawn from %s, skins +%d\n", __func__, normalized, source, skin_base);

#if USE_MD3
	// where NVIDIA Flow burns (R_FlowEmit: the path tracers), Quake III's rocket
	// without its flame cards as well (A QUAKE III ROCKET WITHOUT ITS FLAME
	// CARDS). model stays put: r_models does not move.
	if (!flame_free && R_FlowEmit && MOD_FlameCards(normalized))
		model->flame_free_model = MOD_RegisterFlameFree(normalized);
#endif

done:
    // which layer it was registered for, this map (registration_3d, models.h)
    if (register_2d) {
        if (model->registration_2d != registration_sequence) {
            model->registration_2d = registration_sequence;
            r_model_layer_changes++;
        }
    } else if (model->registration_3d != registration_sequence) {
        model->registration_3d = registration_sequence;
        r_model_layer_changes++;
    }
    index = (model - r_models) + 1;
    return index;

fail2:
    FS_FreeFile(rawdata);
fail1:
    Com_EPrintf("Couldn't load %s: %s\n", normalized, Q_ErrorString(ret));
    return 0;
}

/* A MODEL FOR THE 2D LAYER ONLY. The Quake III HUD's 3D icons (hud_q3.c: the ammo
   boxes, the armor, Team Arena's flags and orbs) are drawn by R_DrawModel2D,
   transformed and sorted on the CPU into the 2D queue - never path traced. Their
   skins are Quake III shader programs (the ammo boxes' rotating env layer, the
   armor's scrolling energy), and every registered material with a program turned
   the Quake III code on in the path tracer's heavy passes (main.c update_q3_shaders):
   since 11-22 every Quake II map ran with it - primary rays at 168 registers
   instead of 128 (Matt, 2026-12-03: base1 75-80 fps, 83 with pt_q3_shaders 0).
   Registered through here, a model's materials count only if a 3D registration
   shares them (vkpt vertex_buffer.c LAYER2D_ONLY). */
qhandle_t R_RegisterModel2D(const char *name)
{
    register_2d = true;
    qhandle_t handle = R_RegisterModel(name);
    register_2d = false;
    return handle;
}

/*
=================
MOD_ForHandle_

Call it through the MOD_ForHandle macro, which fills in the call site.

AN INLINE BSP MODEL HANDLE IS NOT AN ERROR.  R_RegisterModel returns ~N for a
"*N" configstring, so every brush entity on the map - every door, lift, plat and
train - carries a negative handle, and ~62 is the -63 that used to kill the
client on the way into mgu5m2.  There is no model_t behind one: the geometry is
part of the world, and the renderer dispatches it on `model & 0x80000000` long
before it would want a mesh.  NULL is therefore the correct answer and not a
papered-over failure - it is the same answer a slot with no loaded model gives,
and every caller already handles it, because every caller already has to.

What made this fatal was that the test was written as "is this a valid index
into r_models", which a legitimate handle of a second kind cannot pass.  The
callers that are correct are the ones that check the top bit first; the ones
that are not simply asked a question with no answer.

The ONE-TIME WARNING is deliberately not silent. A caller reaching here is
usually doing something it did not mean to - looking up the mesh of a door -
and the whole point of the file:line is that the old message could not say who.
Once per call site, so a per-frame path cannot flood the log.
=================
*/
model_t *MOD_ForHandle_(qhandle_t h, const char *file, int line)
{
    model_t *model;

    if (!h) {
        return NULL;
    }

    if (h & 0x80000000) {
        // inline bsp model ("*N") - world geometry, no model_t. Warn once per site.
        static const char *seen_file[8];
        static int         seen_line[8];
        static int         seen_num;
        int i;

        for (i = 0; i < seen_num; i++)
            if (seen_line[i] == line && seen_file[i] == file)
                break;

        if (i == seen_num) {
            Com_WPrintf("%s: inline bsp model handle %d (*%d) asked for at %s:%d; "
                        "that brush has no model_t, returning NULL\n",
                        __func__, h, ~h, file, line);
            if (seen_num < q_countof(seen_file)) {
                seen_file[seen_num] = file;
                seen_line[seen_num] = line;
                seen_num++;
            }
        }

        return NULL;
    }

    /* Say WHICH handle, what the valid range was, AND WHO ASKED. The bare
       Q_assert printed only the expression, which is the one thing you already
       know when you are staring at the log - it left no way to tell a stale
       handle from a previous map (small h, plausible) from an out-of-bounds
       array read somewhere in the caller (huge h, which is what an unclamped
       model index off the wire produces). The call site is the rest of it: this
       error names the model system and the fault is always in the caller. */
    if (!(h > 0 && h <= r_numModels))
        Com_Error(ERR_FATAL, "%s: bad model handle %d (r_numModels = %d), from %s:%d",
                  __func__, h, r_numModels, file, line);

    model = &r_models[h - 1];
    if (!model->type) {
        return NULL;
    }

    return model;
}

static void MOD_PutTest_f(void)
{
    VectorCopy(cl.refdef.vieworg, cl_testmodel_position);
    cl_testmodel_position[2] -= 46.12f; // player eye-level
}

void MOD_Init(void)
{
    Q_assert(!r_numModels);
    Cmd_AddCommand("modellist", MOD_List_f);
    Cmd_AddCommand("puttest", MOD_PutTest_f);

    // Use the rerelease's skeletal (MD5) models instead of the classic MD2s,
    // wherever one exists. Falls back to the .md2 per model. CVAR_FILES
    // re-registers everything on change, so it can be flipped in the menu
    // without reloading the map.
    cl_md5_models = Cvar_Get("cl_md5_models", "1", CVAR_ARCHIVE | CVAR_FILES);

    // Keep the classic railgun rather than Q2RTX's redesigned one. The shape
    // then comes from the MD5 or the MD2 depending on cl_md5_models.
    cl_classic_railgun = Cvar_Get("cl_classic_railgun", "0", CVAR_ARCHIVE | CVAR_FILES);

    // The Quake rerelease's md5 view weapons park the muzzle flash behind the
    // gun on frames that have none (model_md5.c MD5_SnapRiders). 1 = shrink it
    // to a point there, so its glow does not light the gun or show in
    // reflections; 0 = draw it where the model puts it. Takes effect live.
    cl_md5_flash_hide = Cvar_Get("cl_md5_flash_hide", "1", 0);

    // Path to the test model - can be an .md2, .md3 or .iqm file
    cl_testmodel = Cvar_Get("cl_testmodel", "", 0);

    // Test model animation frames per second, can be adjusted at runtime
    cl_testfps = Cvar_Get("cl_testfps", "10", 0);

    // Test model alpha, 0-1
    cl_testalpha = Cvar_Get("cl_testalpha", "1", 0);
}

void MOD_Shutdown(void)
{
    MOD_FreeAll();
    Cmd_RemoveCommand("modellist");
    Cmd_RemoveCommand("puttest");
}

