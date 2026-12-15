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

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

//
// model_md5.c -- loader for the rerelease's skeletal models
//
// The output is an iqm_model_t, because the renderer already knows how to
// skin one: R_ComputeIQMTransforms() turns model->poses into bone matrices
// and instance_geometry.comp applies them.  Everything here is about getting
// MD5 data into that shape.
//
// Three format facts drive the code below, all of them measured against the
// rerelease pak rather than assumed:
//
//   * the joints in a .md5mesh are ABSOLUTE, while the joints in a .md5anim
//     frame are relative to their parent.  That is exactly the split IQM
//     wants (bindJoints absolute, poses relative), so neither side needs
//     recomposing.
//   * a vertex carries an arbitrary number of weights, each with its own
//     position in ITS joint's space.  Every one of those maps to the same
//     model-space point, so summing them bias-weighted gives the bind
//     position that the IQM skinning path expects.  The rerelease uses up to
//     7 weights per vertex and only 4 survive.
//   * the .md5anim frame count matches the .md2 frame count exactly (198 of
//     the 199 rerelease models; the odd one has no .md2 at all), so
//     entity->frame indexes the animation with no remapping.
//

#include <assert.h>
#include <float.h>
#include <shared/shared.h>
#include <common/common.h>
#include <common/files.h>
#include <common/cvar.h>
#include <common/d3material.h>
#include <format/md5.h>
#include <format/md2.h>
#include <refresh/models.h>
#include <refresh/refresh.h>

/*
=================================================================

  text parsing

  MD5 files are plain text and every brace and paren is whitespace
  separated, so COM_Parse is enough.  The parser is strict: anything
  unexpected fails the load and the caller falls back to the .md2.

=================================================================
*/

typedef struct {
    const char  *data;
    const char  *name;      // for error messages
    bool        error;
} md5_parse_t;

static const char *MD5_Token(md5_parse_t *p)
{
    const char *tok;

    if (p->error)
        return "";

    tok = COM_Parse(&p->data);
    if (!p->data && !*tok) {
        Com_DPrintf("%s: unexpected end of file\n", p->name);
        p->error = true;
    }
    return tok;
}

static bool MD5_Expect(md5_parse_t *p, const char *expect)
{
    const char *tok = MD5_Token(p);

    if (p->error)
        return false;
    if (strcmp(tok, expect)) {
        Com_DPrintf("%s: expected \"%s\", found \"%s\"\n", p->name, expect, tok);
        p->error = true;
        return false;
    }
    return true;
}

// consumes and returns true only if the next token matches
static bool MD5_Check(md5_parse_t *p, const char *expect)
{
    const char *saved = p->data;
    const char *tok;

    if (p->error)
        return false;

    tok = COM_Parse(&p->data);
    if (!strcmp(tok, expect))
        return true;

    p->data = saved;
    return false;
}

static float MD5_Float(md5_parse_t *p)
{
    return atof(MD5_Token(p));
}

static int MD5_Int(md5_parse_t *p)
{
    return atoi(MD5_Token(p));
}

// a count that has to be sane before it is used to size an allocation
static int MD5_Count(md5_parse_t *p, int limit)
{
    int val = MD5_Int(p);

    if (val < 0 || val > limit) {
        Com_DPrintf("%s: count %d out of range (limit %d)\n", p->name, val, limit);
        p->error = true;
        return 0;
    }
    return val;
}

/*
=================================================================

  math

  Kept byte-identical to model_iqm.c so that the matrices this
  produces compose correctly with R_ComputeIQMTransforms().

=================================================================
*/

static void MD5_JointToMatrix(const quat_t rot, const vec3_t trans, float *mat)
{
    float xx = 2.0f * rot[0] * rot[0];
    float yy = 2.0f * rot[1] * rot[1];
    float zz = 2.0f * rot[2] * rot[2];
    float xy = 2.0f * rot[0] * rot[1];
    float xz = 2.0f * rot[0] * rot[2];
    float yz = 2.0f * rot[1] * rot[2];
    float wx = 2.0f * rot[3] * rot[0];
    float wy = 2.0f * rot[3] * rot[1];
    float wz = 2.0f * rot[3] * rot[2];

    mat[0] = 1.0f - (yy + zz);  mat[1] = xy - wz;           mat[2] = xz + wy;           mat[3] = trans[0];
    mat[4] = xy + wz;           mat[5] = 1.0f - (xx + zz);  mat[6] = yz - wx;           mat[7] = trans[1];
    mat[8] = xz - wy;           mat[9] = yz + wx;           mat[10] = 1.0f - (xx + yy); mat[11] = trans[2];
}

static void MD5_Matrix34Invert(const float *inMat, float *outMat)
{
    float invSqrLen, *v;
    vec3_t trans;

    outMat[0] = inMat[0]; outMat[1] = inMat[4]; outMat[2] = inMat[8];
    outMat[4] = inMat[1]; outMat[5] = inMat[5]; outMat[6] = inMat[9];
    outMat[8] = inMat[2]; outMat[9] = inMat[6]; outMat[10] = inMat[10];

    v = outMat + 0; invSqrLen = 1.0f / DotProduct(v, v); VectorScale(v, invSqrLen, v);
    v = outMat + 4; invSqrLen = 1.0f / DotProduct(v, v); VectorScale(v, invSqrLen, v);
    v = outMat + 8; invSqrLen = 1.0f / DotProduct(v, v); VectorScale(v, invSqrLen, v);

    trans[0] = inMat[3];
    trans[1] = inMat[7];
    trans[2] = inMat[11];

    outMat[3] = -DotProduct(outMat + 0, trans);
    outMat[7] = -DotProduct(outMat + 4, trans);
    outMat[11] = -DotProduct(outMat + 8, trans);
}

static void MD5_Matrix34Multiply(const float *a, const float *b, float *out)
{
    for (int r = 0; r < 3; r++) {
        const float *ar = a + r * 4;
        for (int c = 0; c < 4; c++)
            out[r * 4 + c] = ar[0] * b[c] + ar[1] * b[4 + c] + ar[2] * b[8 + c] + (c == 3 ? ar[3] : 0.0f);
    }
}

static void MD5_TransformPoint(const float *mat, const vec3_t in, vec3_t out)
{
    out[0] = mat[0] * in[0] + mat[1] * in[1] + mat[2] * in[2] + mat[3];
    out[1] = mat[4] * in[0] + mat[5] * in[1] + mat[6] * in[2] + mat[7];
    out[2] = mat[8] * in[0] + mat[9] * in[1] + mat[10] * in[2] + mat[11];
}

// MD5 stores only the vector part; w is reconstructed and is always negative
static void MD5_ParseQuat(md5_parse_t *p, quat_t out)
{
    float t;

    MD5_Expect(p, "(");
    out[0] = MD5_Float(p);
    out[1] = MD5_Float(p);
    out[2] = MD5_Float(p);
    MD5_Expect(p, ")");

    t = 1.0f - (out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    out[3] = (t > 0.0f) ? -sqrtf(t) : 0.0f;
}

static void MD5_ParseVector(md5_parse_t *p, vec3_t out)
{
    MD5_Expect(p, "(");
    out[0] = MD5_Float(p);
    out[1] = MD5_Float(p);
    out[2] = MD5_Float(p);
    MD5_Expect(p, ")");
}

/*
=================================================================

  intermediate mesh storage

  The totals are not known until every mesh header has been read, so
  the per-mesh arrays are parsed into temporary memory first and only
  the packed result goes on the model hunk.

=================================================================
*/

#define MD5_MAX_MESHES      32
#define MD5_MAX_VERTS       65536
#define MD5_MAX_TRIS        65536
#define MD5_MAX_WEIGHTS     262144
#define MD5_MAX_FRAMES      4096

typedef struct {
    int     joint;
    float   bias;
    vec3_t  pos;
} md5_weight_t;

typedef struct {
    vec2_t  st;
    int     first_weight;
    int     num_weights;
} md5_vertex_t;

typedef struct {
    char            shader[MAX_QPATH];
    int             num_verts;
    int             num_tris;
    int             num_weights;
    md5_vertex_t    *verts;
    int             *indices;       // 3 per triangle, mesh local
    md5_weight_t    *weights;
} md5_mesh_t;

static void MD5_FreeMeshes(md5_mesh_t *meshes, int count)
{
    for (int i = 0; i < count; i++) {
        Z_Free(meshes[i].verts);
        Z_Free(meshes[i].indices);
        Z_Free(meshes[i].weights);
    }
}

/*
=================================================================

  MD5_SplitMirroredVerts

  A mirrored texture - one half of a face painted, laid on both halves -
  winds the other way in (s, t) on the mirrored half, and the corners on
  the mirror line have the same (s, t) on both sides, so the .md5mesh
  stores each of them once, shared by both halves.  The tangent (vkpt
  compute_missing_model_tangents) is summed per vertex, and there the two
  halves' tangents point opposite ways and cancel: what is left after
  normalizing points anywhere, both sides share it, and the bitangent's
  sign (flipped per triangle by its UV winding, path_tracer_rgen.h) turns
  over at the line - a hard light/dark seam down the middle of the face
  (Matt, 2026-12-01: "a seam going down the center of a lot of character
  faces").  Measured on Sinclair's head (npcs/heads/h2.md5mesh,
  scihead02): 178 triangles each way, 29 corners shared by both, all on
  y = 0 from chin to crown, their summed tangent 0.31 of full length at
  the median and 0.04 at worst.

  Doom 3 split these (R_DuplicateMirroredVertexes): each corner used by
  both windings gets a copy, which the negative-winding triangles use, so
  each side sums only its own tangent.  Done here for Doom 3's models only
  - the rerelease's normal maps were remade against the tangents as they
  are (normfix).  The copies go after the mesh's own corners, which keep
  their indices (Doom 3's wounds name them, client/doom3.c); a copy shares
  its corner's weights, and gets its normal from MD5_WeldSeamNormals,
  which welds by position.  Returns the number of copies, -1 if the mesh
  would grow past MD5_MAX_VERTS.

=================================================================
*/

static int MD5_SplitMirroredVerts(md5_mesh_t *mesh)
{
    const int n = mesh->num_verts;
    byte *used = Z_Mallocz(max(n, 1));      // 1: a positive winding, 2: a negative one
    int *copy;
    int extra = 0;

    for (int t = 0; t < mesh->num_tris; t++) {
        const int *tri = mesh->indices + t * 3;
        const float *s0 = mesh->verts[tri[0]].st, *s1 = mesh->verts[tri[1]].st, *s2 = mesh->verts[tri[2]].st;
        const float area = (s1[0] - s0[0]) * (s2[1] - s0[1]) - (s1[1] - s0[1]) * (s2[0] - s0[0]);
        const byte side = area < 0.0f ? 2 : 1;     // as R_DeriveFaceTangents' negativePolarity
        for (int k = 0; k < 3; k++)
            used[tri[k]] |= side;
    }
    for (int v = 0; v < n; v++)
        extra += used[v] == 3;
    if (!extra || n + extra > MD5_MAX_VERTS) {
        Z_Free(used);
        return extra ? -1 : 0;
    }

    copy = Z_Malloc(sizeof(int) * n);
    mesh->verts = Z_Realloc(mesh->verts, sizeof(md5_vertex_t) * (n + extra));
    for (int v = 0, next = n; v < n; v++) {
        copy[v] = -1;
        if (used[v] == 3) {
            mesh->verts[next] = mesh->verts[v];
            copy[v] = next++;
        }
    }
    for (int t = 0; t < mesh->num_tris; t++) {
        int *tri = mesh->indices + t * 3;
        const float *s0 = mesh->verts[tri[0]].st, *s1 = mesh->verts[tri[1]].st, *s2 = mesh->verts[tri[2]].st;
        const float area = (s1[0] - s0[0]) * (s2[1] - s0[1]) - (s1[1] - s0[1]) * (s2[0] - s0[0]);
        if (area < 0.0f) {
            for (int k = 0; k < 3; k++) {
                if (tri[k] < n && copy[tri[k]] >= 0)
                    tri[k] = copy[tri[k]];
            }
        }
    }
    mesh->num_verts = n + extra;
    Z_Free(copy);
    Z_Free(used);
    return extra;
}

/*
=================================================================

  .md5anim

  Fills iqmData->poses with num_frames * num_joints parent-relative
  transforms.  Returns false if the file is missing or unusable, in
  which case the model still loads as a static bind pose.

=================================================================
*/

typedef struct {
    int     parent;
    int     flags;
    int     offset;
} md5_hierarchy_t;

static bool MD5_LoadAnim(model_t *model, iqm_model_t *iqmData, const char *mesh_name,
                         const char *jointNames, int num_joints, int min_joints)
{
    char            anim_name[MAX_QPATH];
    char            *rawdata = NULL;
    md5_parse_t     p;
    md5_hierarchy_t *hierarchy = NULL;
    iqm_transform_t *baseframe = NULL;
    float           *raw = NULL;
    int             num_frames = 0, anim_joints = 0, num_components = 0;
    int             len;
    bool            success = false;

    Q_strlcpy(anim_name, mesh_name, sizeof(anim_name));
    len = strlen(anim_name);
    if (len < 8 || Q_stricmp(anim_name + len - 8, ".md5mesh"))
        return false;
    memcpy(anim_name + len - 8, ".md5anim", 9);

    if (FS_LoadFile(anim_name, (void **)&rawdata) < 0 || !rawdata)
        return false;

    p.data = rawdata;
    p.name = anim_name;
    p.error = false;

    MD5_Expect(&p, "MD5Version");
    MD5_Expect(&p, "10");
    if (MD5_Check(&p, "commandline"))
        MD5_Token(&p);

    MD5_Expect(&p, "numFrames");
    num_frames = MD5_Count(&p, MD5_MAX_FRAMES);
    MD5_Expect(&p, "numJoints");
    anim_joints = MD5_Count(&p, MD5_MAX_JOINTS);
    MD5_Expect(&p, "frameRate");
    MD5_Int(&p);
    MD5_Expect(&p, "numAnimatedComponents");
    num_components = MD5_Count(&p, MD5_MAX_JOINTS * 6);

    if (p.error)
        goto done;

    /* A MESH WITH JOINTS ITS ANIMATION DOES NOT HAVE (MD5_LateRoots' ogre: 55 in
       the mesh, 39 in the animation). Where all of the extra ones come after the
       last joint a vertex hangs from (min_joints), the mesh is cut back to the
       animation's: nothing drawn moves with them, and every joint left has its
       parent before it. The names still have to line up, below. */
    if (anim_joints < num_joints && anim_joints >= min_joints) {
        Com_DPrintf("%s: has %d joints, mesh has %d: the mesh's last %d (no vertex uses them) dropped\n",
                    anim_name, anim_joints, num_joints, num_joints - anim_joints);
        num_joints = anim_joints;
        iqmData->num_joints = anim_joints;
        iqmData->num_poses = anim_joints;
    }

    if (anim_joints != num_joints) {
        Com_DPrintf("%s: has %d joints, mesh has %d\n", anim_name, anim_joints, num_joints);
        goto done;
    }
    if (num_frames < 1)
        goto done;

    hierarchy = Z_Mallocz(sizeof(*hierarchy) * num_joints);
    baseframe = Z_Mallocz(sizeof(*baseframe) * num_joints);
    raw = Z_Mallocz(sizeof(*raw) * max(num_components, 1));

    MD5_Expect(&p, "hierarchy");
    MD5_Expect(&p, "{");
    for (int i = 0; i < num_joints; i++) {
        const char *name = MD5_Token(&p);

        // the .md5anim repeats the joint names; they have to line up with the
        // mesh or the parent indices below refer to the wrong bones
        if (strncmp(name, jointNames + i * MAX_QPATH, MAX_QPATH)) {
            Com_DPrintf("%s: joint %d is \"%s\", mesh has \"%s\"\n",
                        anim_name, i, name, jointNames + i * MAX_QPATH);
            p.error = true;
            goto done;
        }
        hierarchy[i].parent = MD5_Int(&p);
        hierarchy[i].flags = MD5_Int(&p);
        hierarchy[i].offset = MD5_Int(&p);

        if (hierarchy[i].parent >= i || hierarchy[i].parent < -1) {
            Com_DPrintf("%s: joint %d has out of order parent %d\n",
                        anim_name, i, hierarchy[i].parent);
            p.error = true;
            goto done;
        }
        if (hierarchy[i].offset < 0 || hierarchy[i].offset > num_components - 1) {
            // a joint with no animated components is legal and its offset is
            // never read, so only complain when a flag would actually use it
            if (hierarchy[i].flags) {
                Com_DPrintf("%s: joint %d has bad component offset %d\n",
                            anim_name, i, hierarchy[i].offset);
                p.error = true;
                goto done;
            }
        }
    }
    MD5_Expect(&p, "}");

    // bounds are per frame. The path tracers do not use them; GL and software
    // cull by them, in iqmData->bounds as an IQM's (mins, maxs per frame)
    if (MD5_Check(&p, "bounds")) {
        float *bounds = MOD_Malloc(sizeof(float) * 6 * num_frames);

        MD5_Expect(&p, "{");
        for (int i = 0; i < num_frames; i++) {
            vec3_t mins, maxs;
            MD5_ParseVector(&p, mins);
            MD5_ParseVector(&p, maxs);
            if (bounds) {
                VectorCopy(mins, bounds + i * 6);
                VectorCopy(maxs, bounds + i * 6 + 3);
            }
        }
        MD5_Expect(&p, "}");
        iqmData->bounds = bounds;
    }

    MD5_Expect(&p, "baseframe");
    MD5_Expect(&p, "{");
    for (int i = 0; i < num_joints; i++) {
        MD5_ParseVector(&p, baseframe[i].translate);
        MD5_ParseQuat(&p, baseframe[i].rotate);
        VectorSet(baseframe[i].scale, 1.0f, 1.0f, 1.0f);
    }
    MD5_Expect(&p, "}");

    if (p.error)
        goto done;

    if (!(iqmData->poses = MOD_Malloc(sizeof(iqm_transform_t) * num_frames * num_joints)))
        goto done;
    iqmData->num_frames = num_frames;

    for (int f = 0; f < num_frames; f++) {
        iqm_transform_t *dst = iqmData->poses + f * num_joints;
        int index;

        MD5_Expect(&p, "frame");
        index = MD5_Int(&p);
        MD5_Expect(&p, "{");
        for (int i = 0; i < num_components; i++)
            raw[i] = MD5_Float(&p);
        MD5_Expect(&p, "}");

        if (p.error)
            goto done;
        if (index != f) {
            Com_DPrintf("%s: frame %d is out of order (%d)\n", anim_name, f, index);
            goto done;
        }

        for (int i = 0; i < num_joints; i++) {
            const float *r = raw + hierarchy[i].offset;
            int flags = hierarchy[i].flags;
            float t;

            VectorCopy(baseframe[i].translate, dst[i].translate);
            QuatCopy(baseframe[i].rotate, dst[i].rotate);
            VectorSet(dst[i].scale, 1.0f, 1.0f, 1.0f);

            if (flags & 1)  dst[i].translate[0] = *r++;
            if (flags & 2)  dst[i].translate[1] = *r++;
            if (flags & 4)  dst[i].translate[2] = *r++;
            if (flags & 8)  dst[i].rotate[0] = *r++;
            if (flags & 16) dst[i].rotate[1] = *r++;
            if (flags & 32) dst[i].rotate[2] = *r++;

            if (flags & 56) {
                t = 1.0f - (dst[i].rotate[0] * dst[i].rotate[0] +
                            dst[i].rotate[1] * dst[i].rotate[1] +
                            dst[i].rotate[2] * dst[i].rotate[2]);
                dst[i].rotate[3] = (t > 0.0f) ? -sqrtf(t) : 0.0f;
            }
        }
    }

    success = true;

done:
    if (!success) {
        // a partly parsed animation is worse than none: the pose array would
        // be allocated but full of garbage for every frame after the failure
        iqmData->poses = NULL;
        iqmData->bounds = NULL;
        iqmData->num_frames = 0;
    }
    Z_Free(hierarchy);
    Z_Free(baseframe);
    Z_Free(raw);
    FS_FreeFile(rawdata);
    return success;
}

/*
=================================================================

  .md5scale

  A JSON-ish sidecar that scales named joints to zero on named
  frames, which is how the rerelease hides body parts for the gib
  and decapitation frames.  It is parsed leniently: a malformed file
  costs nothing but the effect.

=================================================================
*/

static void MD5_LoadScale(iqm_model_t *iqmData, const char *mesh_name,
                          const char *jointNames, int num_joints)
{
    char        scale_name[MAX_QPATH];
    char        *rawdata = NULL;
    md5_parse_t p;
    int         len, applied = 0;

    if (!iqmData->poses || !iqmData->num_frames)
        return;

    Q_strlcpy(scale_name, mesh_name, sizeof(scale_name));
    len = strlen(scale_name);
    if (len < 8 || len + 2 > (int)sizeof(scale_name))
        return;
    memcpy(scale_name + len - 8, ".md5scale", 10);

    if (FS_LoadFile(scale_name, (void **)&rawdata) < 0 || !rawdata)
        return;

    // COM_Parse does not split on ':' or ',', so strip the punctuation and
    // let the file read as an alternating stream of names and numbers
    for (char *c = rawdata; *c; c++) {
        if (*c == ':' || *c == ',' || *c == '{' || *c == '}')
            *c = ' ';
    }

    p.data = rawdata;
    p.name = scale_name;
    p.error = false;

    while (1) {
        const char *tok = COM_Parse(&p.data);
        int joint;

        if (!p.data && !*tok)
            break;

        // a joint name, followed by "<frame> <scale>" pairs
        for (joint = 0; joint < num_joints; joint++) {
            if (!strncmp(tok, jointNames + joint * MAX_QPATH, MAX_QPATH))
                break;
        }
        if (joint == num_joints)
            continue;

        while (1) {
            const char *saved = p.data;
            const char *a = COM_Parse(&p.data);
            const char *b;
            int frame;
            float scale;

            if (!p.data && !*a)
                break;
            if (!Q_isdigit(*a)) {
                p.data = saved;
                break;
            }
            frame = atoi(a);
            b = COM_Parse(&p.data);
            scale = atof(b);

            if (frame >= 0 && frame < (int)iqmData->num_frames) {
                iqm_transform_t *t = iqmData->poses + frame * num_joints + joint;
                VectorSet(t->scale, scale, scale, scale);
                applied++;
            }
        }
    }

    if (applied)
        Com_DPrintf("%s: scaled %d joint/frame pairs\n", scale_name, applied);

    FS_FreeFile(rawdata);
}

/*
=================================================================

  MD5_WeldSeamNormals

  A .md5mesh stores one vertex per (position, texcoord) pair, so every
  point a texture seam runs through appears two or more times, each copy
  with its own vertex normal.  Accumulating face normals per vertex INDEX
  therefore gives each copy only the faces on its own side of the cut, and
  the model lights with a hard crease along every UV boundary - on the
  rerelease soldier that is 46% of the vertices, up to 81 degrees apart,
  and the worst of it is on the helmet.

  Nothing downstream can undo it: tangents are supposed to split at a seam
  and the shader interpolates whatever normals it is handed.  So weld the
  accumulated (still unnormalized) normals by bind position first.  The
  duplicates are exact copies of the same weight list, so they land on
  bit-identical positions; the quantization below only exists so that an
  exporter emitting near-duplicates still welds.

=================================================================
*/

#define MD5_WELD_GRID   1024.0f     // weld tolerance is one part in this

typedef struct {
    int32_t     key[3];
    int         vert;
} md5_weld_entry_t;

static void MD5_WeldSeamNormals(iqm_model_t *iqmData, int total_verts)
{
    md5_weld_entry_t    *table;
    int                 *head;
    uint32_t            size = 16;

    while (size < (uint32_t)total_verts * 2)
        size <<= 1;

    table = Z_Mallocz(sizeof(*table) * size);
    head = Z_Mallocz(sizeof(*head) * total_verts);

    for (uint32_t i = 0; i < size; i++)
        table[i].vert = -1;

    // first pass: find the representative vertex of each point in space and
    // fold every duplicate's normal into it
    for (int i = 0; i < total_verts; i++) {
        const float *pos = iqmData->positions + i * 3;
        int32_t key[3];
        uint32_t h = 2166136261u;

        for (int k = 0; k < 3; k++) {
            key[k] = (int32_t)floorf(pos[k] * MD5_WELD_GRID + 0.5f);
            h = (h ^ (uint32_t)key[k]) * 16777619u;
        }

        for (uint32_t probe = h & (size - 1); ; probe = (probe + 1) & (size - 1)) {
            md5_weld_entry_t *e = &table[probe];

            if (e->vert < 0) {
                e->key[0] = key[0];
                e->key[1] = key[1];
                e->key[2] = key[2];
                e->vert = i;
                head[i] = i;
                break;
            }
            if (e->key[0] == key[0] && e->key[1] == key[1] && e->key[2] == key[2]) {
                float *dst = iqmData->normals + e->vert * 3;

                head[i] = e->vert;
                VectorAdd(dst, iqmData->normals + i * 3, dst);
                break;
            }
        }
    }

    // second pass: hand the welded normal back to every duplicate.  A single
    // forward walk is enough because a representative is always the lowest
    // index of its group, so it is already normalized when a duplicate reads it
    for (int i = 0; i < total_verts; i++) {
        float *dst = iqmData->normals + i * 3;

        if (head[i] == i)
            VectorNormalize(dst);
        else
            VectorCopy(iqmData->normals + head[i] * 3, dst);
    }

    Z_Free(table);
    Z_Free(head);
}

/*
=================================================================

  MD5_TessellateHeads

  SMOOTHER HEADS (Matt, 2026-12-05: "do you think it's possible to tesselate
  the enemies and NPC characters ... I think we should try the heads. That's
  where I seem to notice it the most").  Doom 3's heads are low: the face is
  one section of 290 to 500 triangles (scihead01 344, playerhead 502), and its
  silhouette - jaw, cheek, skull - shows every edge, in the path tracer's
  shadows too.

  Each big section of a head model (d3_tess_heads_tris triangles or more, and
  not an eye, teeth, tongue, hair, glasses or goggles - small, or not skin) is
  its PN triangles (curved point-normal triangles, Vlachos 2001) sampled on a
  grid, each triangle into N x N with N = 2 ^ d3_tess_heads_levels.  A PN
  triangle's edge is a curve of its two corners' positions and normals alone,
  so an edge shared across a UV seam or a mirror split, whose corners
  MD5_WeldSeamNormals gave one normal, comes out the same on both sides (each
  edge's points are worked out from its corners in one order, by place) and
  no crack opens.  d3_tess_heads is how far toward the curve: 0 off (flat, as
  before), 1 all of it.

  THE OPENINGS STAY AS THEY WERE (Matt, 12-05, the first tessellated heads:
  "The heads look a lot better, however the eyes look a little goofy"). An
  eye socket is a hole in the face, its eyeball a section of its own behind
  it, left flat; curved, the lids' rim moved off the eyeball and showed a
  sliver of white with a pinprick pupil. The mouth (teeth, tongue) and the
  neck's cut (the body, not smoothed) likewise. So an edge of an opening - one
  triangle of the section on it, its corners taken by place, a UV seam being
  no opening - is a straight edge of its patch.

  THE HAIR FOLLOWS THE SCALP (Matt, 12-05: "maybe the hair cards are little
  strange"). head_young (h2) has its hair as a shell of 46 triangles just off
  the scalp; the scalp curved out through it and the shell, left flat, came
  and went in patches. A section named hair is split the same, flat, and each
  of its points then moved as the scalp under it moved: the nearest point of
  the smoothed sections' triangles, the patch's offset there - all of it
  within 1.5 units of the scalp, none past 6 (a lock standing off the head).

  The section's own corners keep their indices (Doom 3's wounds name them,
  client/doom3.c); every new point takes its triangle's texcoords and its
  corners' bone weights by where it is, the four strongest kept, so the
  existing skinning moves it with the face. The normals are summed and welded
  again after. How far a section moved off its flat triangles at most is
  iqm_mesh_t.bulge: the wounds are laid that much further off the skin, or the
  curve would cover them.

  Heads are the models of heads/ and of npcs/zheads/ (the zombies'). The
  humanoids' shoulders, neck and upper arms are smoothed the same way within
  their bodies (THE SHOULDERS, below), by d3_tess_shoulders.

  At model load (vid_restart or a map's first load after a change).

=================================================================
*/

#define MD5_TESS_MAX_LEVELS 3

/* A DOOM 3 EYE ("deform eyeBall") is never smoothed, whatever its name: its
   pieces are the eye's rig - the eyeball and two lone marker triangles, the
   point it turns about and the point it looks at (vkpt models.c
   d3_eyeball_texcoords). The name filters below miss most of them (leftbrown,
   rightplayer, lefthead05...), and the cinematic player's body
   (mocap/player.md5mesh, its eyes skinned to the Head joint) had its eyes cut
   up by THE SHOULDERS: 9 triangles became 24, and its irises went (Matt,
   2026-12-07, enpro's last cinematic: "white eyes with no iris"; measured in
   game, d3_eyes + d3_tess_shoulders 0 vs 1). */
static bool md5_tess_d3_eye(const char *mod_name, const char *material)
{
    const char *slash = strchr(mod_name, '/');
    char name[MAX_QPATH * 2];
    if (!slash || slash == mod_name)
        return false;
    Q_snprintf(name, sizeof(name), "%.*s/%s", (int)(slash - mod_name), mod_name, material);
    const d3material_t *d3 = D3Material_Find(name);
    return d3 && d3->eyeball;
}

static bool md5_tess_section(const char *material, uint32_t num_triangles)
{
    static const char *const skip[] = {
        "eye", "teeth", "tongue", "hair", "glass", "lens", "frame", "gog", "_fx", "lash"
    };
    const char *base = COM_SkipPath(material);
    if ((int)num_triangles < Cvar_ClampInteger(Cvar_Get("d3_tess_heads_tris", "100", 0), 1, 100000))
        return false;
    for (int i = 0; i < (int)q_countof(skip); i++) {
        if (Q_stristr(base, skip[i]))
            return false;
    }
    return true;
}

/* a section that lies on the skin and follows it (THE HAIR FOLLOWS THE SCALP) -
   and in a head, what is worn on the face (THE GOGGLES FOLLOW THE MASK): the
   zombie security's goggle lens (shelmet.md5mesh "gog", skinned to dgog, a red
   additive glow) sits 0.002 to 0.011 units off its mask (zsechead2, smoothed),
   and the mask's curve moved out up to 0.14 units past half of the lens (bind
   pose, offline): its glow showed only in the patches the curve left in front
   (Matt, 12-05: "The glowing red on the visors of these enemies stopped
   working ... I just checked and its tessalation"). Glasses' frames and lenses
   sit on the nose and cheeks the same way. Eyes, teeth, tongues and lashes sit
   in the openings, which stay as they were. */
static bool md5_tess_follows(const char *material, bool head)
{
    static const char *const worn[] = { "gog", "glass", "lens", "frame", "_fx" };
    const char *base = COM_SkipPath(material);
    if (Q_stristr(base, "hair"))
        return true;
    for (int i = 0; head && i < (int)q_countof(worn); i++) {
        if (Q_stristr(base, worn[i]))
            return true;
    }
    return false;
}

// the bone weights at a point of corners c[n] by bary[n]: summed by joint,
// the four strongest kept, summing to 255
static void md5_tess_blend(const iqm_model_t *iqm, const uint32_t *c, const float *bary, int n, byte *io, byte *wo)
{
    int joint[12];
    float weight[12];
    int count = 0;

    for (int s = 0; s < n; s++) {
        const byte *idx = iqm->blend_indices + c[s] * 4, *wgt = iqm->blend_weights + c[s] * 4;
        for (int k = 0; k < 4; k++) {
            int j;
            if (!wgt[k] || !(bary[s] > 0.0f))
                continue;
            for (j = 0; j < count && joint[j] != idx[k]; j++)
                ;
            if (j == count) {
                if (count == (int)q_countof(joint))
                    continue;
                joint[count] = idx[k];
                weight[count++] = 0.0f;
            }
            weight[j] += bary[s] * wgt[k];
        }
    }
    for (int i = 1; i < count; i++) {
        for (int j = i; j > 0 && weight[j] > weight[j - 1]; j--) {
            float tw = weight[j]; weight[j] = weight[j - 1]; weight[j - 1] = tw;
            int tj = joint[j]; joint[j] = joint[j - 1]; joint[j - 1] = tj;
        }
    }
    float total = 0.0f;
    for (int k = 0; k < 4 && k < count; k++)
        total += weight[k];
    int sum = 0;
    for (int k = 0; k < 4; k++) {
        io[k] = k < count ? (byte)joint[k] : 0;
        wo[k] = (k < count && total > 0.0f) ? (byte)(weight[k] * 255.0f / total) : 0;
        sum += wo[k];
    }
    if (count == 0 || sum == 0) {
        memcpy(io, iqm->blend_indices + c[0] * 4, 4);
        memcpy(wo, iqm->blend_weights + c[0] * 4, 4);
    } else if (sum < 255) {
        wo[0] += (byte)(255 - sum);
    }
}

// the vertex normals, summed from the triangles (the handedness the loader
// uses) and welded by position
static void md5_tess_normals(iqm_model_t *iqm)
{
    memset(iqm->normals, 0, sizeof(float) * 3 * iqm->num_vertexes);
    for (uint32_t t = 0; t < iqm->num_triangles; t++) {
        const uint32_t *tri = iqm->indices + t * 3;
        const float *p0 = iqm->positions + tri[0] * 3;
        const float *p1 = iqm->positions + tri[1] * 3;
        const float *p2 = iqm->positions + tri[2] * 3;
        vec3_t d1, d2, n;
        VectorSubtract(p1, p0, d1);
        VectorSubtract(p2, p0, d2);
        CrossProduct(d2, d1, n);
        VectorNormalize(n);
        for (int k = 0; k < 3; k++) {
            float *dst = iqm->normals + tri[k] * 3;
            VectorAdd(dst, n, dst);
        }
    }
    MD5_WeldSeamNormals(iqm, (int)iqm->num_vertexes);
}

// a PN triangle: its corners and control points (b210 b120 b021 b012 b102 b201)
typedef struct {
    vec3_t p[3];
    vec3_t b[6];
    vec3_t c;           // b111
} md5_pn_t;

// the control point near a on edge a-b, k of the way to the curve (0: a third along, straight)
static void md5_pn_ctrl(const float *a, const float *b, const float *na, float k, vec3_t out)
{
    vec3_t d;
    VectorSubtract(b, a, d);
    const float w = DotProduct(d, na) * k;
    for (int j = 0; j < 3; j++)
        out[j] = (2.0f * a[j] + b[j] - w * na[j]) * (1.0f / 3.0f);
}

static void md5_pn_make(md5_pn_t *pn, const float *p0, const float *p1, const float *p2,
                        const float *n0, const float *n1, const float *n2, const float *k)
{
    VectorCopy(p0, pn->p[0]);
    VectorCopy(p1, pn->p[1]);
    VectorCopy(p2, pn->p[2]);
    md5_pn_ctrl(p0, p1, n0, k[0], pn->b[0]);
    md5_pn_ctrl(p1, p0, n1, k[0], pn->b[1]);
    md5_pn_ctrl(p1, p2, n1, k[1], pn->b[2]);
    md5_pn_ctrl(p2, p1, n2, k[1], pn->b[3]);
    md5_pn_ctrl(p2, p0, n2, k[2], pn->b[4]);
    md5_pn_ctrl(p0, p2, n0, k[2], pn->b[5]);
    vec3_t e = { 0, 0, 0 }, v;
    for (int i = 0; i < 6; i++)
        VectorAdd(e, pn->b[i], e);
    VectorScale(e, 1.0f / 6.0f, e);
    VectorAdd(p0, p1, v);
    VectorAdd(v, p2, v);
    VectorScale(v, 1.0f / 3.0f, v);
    for (int j = 0; j < 3; j++)
        pn->c[j] = e[j] + 0.5f * (e[j] - v[j]);
}

// the patch at (u, v, w), u the weight of p[0]
static void md5_pn_eval(const md5_pn_t *pn, float u, float v, float w, vec3_t out)
{
    for (int j = 0; j < 3; j++) {
        out[j] = pn->p[0][j] * u * u * u + pn->p[1][j] * v * v * v + pn->p[2][j] * w * w * w
               + 3.0f * (pn->b[0][j] * u * u * v + pn->b[1][j] * u * v * v + pn->b[2][j] * v * v * w +
                         pn->b[3][j] * v * w * w + pn->b[4][j] * w * w * u + pn->b[5][j] * w * u * u)
               + 6.0f * pn->c[j] * u * v * w;
    }
}

// a point t of the way along a curved edge from a to b (the PN triangle's edge)
static void md5_pn_edge(const float *a, const float *b, const float *na, const float *nb, float k, float t, vec3_t out)
{
    vec3_t ba, bb;
    md5_pn_ctrl(a, b, na, k, ba);
    md5_pn_ctrl(b, a, nb, k, bb);
    const float s = 1.0f - t;
    for (int j = 0; j < 3; j++)
        out[j] = a[j] * s * s * s + 3.0f * ba[j] * s * s * t + 3.0f * bb[j] * s * t * t + b[j] * t * t * t;
}

// whether a's place comes before b's (an edge's points are worked out from
// that end, so a seam's two copies of it agree to the bit)
static bool md5_pos_before(const float *a, const float *b)
{
    for (int j = 0; j < 3; j++) {
        if (a[j] != b[j])
            return a[j] < b[j];
    }
    return false;
}

// the closest point of triangle abc to p, as weights of a, b, c
static void md5_closest_on_tri(const float *p, const float *a, const float *b, const float *c, float *bary)
{
    vec3_t ab, ac, ap, bp, cp;
    VectorSubtract(b, a, ab);
    VectorSubtract(c, a, ac);
    VectorSubtract(p, a, ap);
    const float d1 = DotProduct(ab, ap), d2 = DotProduct(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) { bary[0] = 1; bary[1] = 0; bary[2] = 0; return; }
    VectorSubtract(p, b, bp);
    const float d3 = DotProduct(ab, bp), d4 = DotProduct(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) { bary[0] = 0; bary[1] = 1; bary[2] = 0; return; }
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        const float v = d1 / max(d1 - d3, 1e-12f);
        bary[0] = 1 - v; bary[1] = v; bary[2] = 0;
        return;
    }
    VectorSubtract(p, c, cp);
    const float d5 = DotProduct(ab, cp), d6 = DotProduct(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) { bary[0] = 0; bary[1] = 0; bary[2] = 1; return; }
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        const float w = d2 / max(d2 - d6, 1e-12f);
        bary[0] = 1 - w; bary[1] = 0; bary[2] = w;
        return;
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        const float w = (d4 - d3) / max((d4 - d3) + (d5 - d6), 1e-12f);
        bary[0] = 0; bary[1] = 1 - w; bary[2] = w;
        return;
    }
    const float denom = 1.0f / max(va + vb + vc, 1e-12f);
    const float v = vb * denom, w = vc * denom;
    bary[0] = 1 - v - w; bary[1] = v; bary[2] = w;
}

// per triangle of a section: how far each of its edges curves and whether it
// is split, edges taken by their corners' places (a UV seam joins, it does not
// cut). An edge is split when a chosen triangle (sel, NULL all) is on it; it
// curves (amount) only between two chosen triangles - an opening's (one
// triangle on it: THE OPENINGS STAY AS THEY WERE) and the chosen region's
// border (THE SHOULDERS) are straight.
/* THE SHADING FOLLOWS THE PATCH (d3_tess_normals 1; Matt, 2026-12-14, R. Cooper
   with d3_tess_heads 1: "it's making this character look like he has butt
   crack going down the center of his face"). A PN triangle meets its
   neighbour along their edge's curve, which only the edge's two corners
   shape: across it the surface creases, as much as the two patches bulge
   past their shared edge. Doom 3's faces are mirrored, and their middle is
   one chain of edges from chin to brow: the smoothed face sank 0.01 to 0.02
   units along it, against both sides (bind pose, zsechead3's upper lip and
   chin), and the normals summed from the small triangles, a tenth of a unit
   either side of it, turned 6 to 7 degrees in toward it from both sides (n.y
   +-0.09 to 0.13 at the upper lip) - a groove, a dark line down the face; the
   patch's normals there turn 1 to 2 degrees (scratch tess/pn.py, the engine's
   PN replayed on the bind pose). Vlachos's own PN
   triangles do not shade by their triangles: the normal is its own quadratic
   patch of the corners' normals, an edge's middle normal turned back by the
   edge's bend (n110), so it changes smoothly across every edge. Each new
   point of a smoothed triangle takes that; the corners keep their own (the
   flat model's). An edge's point is worked out from its lower end by place,
   as its position is. 0: normals summed from the small triangles, as before. */

// n110: the normal halfway along a-b, turned back by the edge's bend (k of it)
static void md5_pn_mid_normal(const float *pa, const float *pb, const float *na, const float *nb, float k,
                              vec3_t out)
{
    vec3_t d, s;
    VectorSubtract(pb, pa, d);
    VectorAdd(na, nb, s);
    const float dd = DotProduct(d, d);
    const float v = dd > 0.0f ? 2.0f * k * DotProduct(d, s) / dd : 0.0f;
    for (int j = 0; j < 3; j++)
        out[j] = s[j] - v * d[j];
    VectorNormalize(out);
}

// the normal t of the way along edge a-b
static void md5_pn_edge_normal(const float *pa, const float *pb, const float *na, const float *nb, float k, float t,
                               vec3_t out)
{
    vec3_t mid;
    md5_pn_mid_normal(pa, pb, na, nb, k, mid);
    const float s = 1.0f - t;
    for (int j = 0; j < 3; j++)
        out[j] = na[j] * s * s + nb[j] * t * t + mid[j] * s * t;
    VectorNormalize(out);
}

/* A STEP IS NO CURVE (Matt, 2026-12-14, R. Cooper on mars_city1 - npcs/heads/
   goggles.md5mesh, its face zsechead3 - with d3_tess_heads 1: "the mouth is
   kind of shapped a little bit weird"). A PN edge bends to the tangent planes
   of its two corners. Along a curve it leaves them tilted opposite ways (its
   ends' normals turned away from each other); an edge that leaves both tilted
   the SAME way is a step their normals cannot see - a low-poly fold, its
   corners' normals summed over both sides of it - and the curve made of it is
   an S. The lower lip's top (corners 89 -> 97: the lip's front straight back
   into the mouth, both normals 45 degrees up and forward, 3 degrees apart)
   rose 0.25 units into the slit and closed the mouth in the middle (measured,
   bind pose: the slit's front at x 6.98 flat, 7.23 curved). How much of a step
   an edge is: |d . (na + nb)| / 2, d its direction - 0 on any arc, 0.59 there.
   Up to 0.6 x d3_tess_step it curves fully, from d3_tess_step on not at all
   (straight, as an opening's edge): on zsechead3 at 0.5 that is 8% of its
   edges, every one a fold - the mouth's corners, the nose's base, the brow,
   the ears - and the slit stays 6.98. 0: every edge curves, as before.
   Worked out from the edge's lower end by place, as its points are, so a
   seam's two copies of it agree. */
static float md5_tess_step(const iqm_model_t *iqm, uint32_t a, uint32_t b, float hard)
{
    if (!(hard > 0.0f))
        return 1.0f;
    if (md5_pos_before(iqm->positions + b * 3, iqm->positions + a * 3)) {
        const uint32_t s = a;
        a = b;
        b = s;
    }
    const float *pa = iqm->positions + a * 3, *pb = iqm->positions + b * 3;
    vec3_t d, n;
    VectorSubtract(pb, pa, d);
    const float len = VectorLength(d);
    if (!(len > 0.0f))
        return 1.0f;
    VectorAdd(iqm->normals + a * 3, iqm->normals + b * 3, n);
    const float s = fabsf(DotProduct(d, n)) / (2.0f * len);
    const float soft = 0.6f * hard;
    return s <= soft ? 1.0f : s >= hard ? 0.0f : (hard - s) / (hard - soft);
}

static void md5_tess_edges(const iqm_model_t *iqm, const iqm_mesh_t *mesh, const byte *sel, float amount,
                           float step, float *k, byte *split)
{
    const uint32_t first = mesh->first_vertex, nv = mesh->num_vertexes, nt = mesh->num_triangles;
    uint32_t *rep = Z_Malloc(sizeof(uint32_t) * max(nv, 1));

    uint32_t psize = 16;
    while (psize < nv * 2)
        psize <<= 1;
    int32_t *pkey = Z_Malloc(sizeof(int32_t) * 3 * psize);
    uint32_t *pvert = Z_Malloc(sizeof(uint32_t) * psize);
    for (uint32_t i = 0; i < psize; i++)
        pvert[i] = UINT32_MAX;
    for (uint32_t v = 0; v < nv; v++) {
        const float *p = iqm->positions + (first + v) * 3;
        int32_t key[3];
        uint32_t h = 2166136261u;
        for (int j = 0; j < 3; j++) {
            key[j] = (int32_t)floorf(p[j] * MD5_WELD_GRID + 0.5f);
            h = (h ^ (uint32_t)key[j]) * 16777619u;
        }
        for (h &= psize - 1; ; h = (h + 1) & (psize - 1)) {
            if (pvert[h] == UINT32_MAX) {
                pvert[h] = v;
                pkey[h * 3] = key[0]; pkey[h * 3 + 1] = key[1]; pkey[h * 3 + 2] = key[2];
                rep[v] = v;
                break;
            }
            if (pkey[h * 3] == key[0] && pkey[h * 3 + 1] == key[1] && pkey[h * 3 + 2] == key[2]) {
                rep[v] = pvert[h];
                break;
            }
        }
    }
    Z_Free(pkey);
    Z_Free(pvert);

    uint32_t esize = 16;
    while (esize < nt * 6)
        esize <<= 1;
    uint32_t *ekeys = Z_Malloc(sizeof(uint32_t) * 2 * esize);
    uint32_t *eall = Z_Mallocz(sizeof(uint32_t) * esize);
    uint32_t *esel = Z_Mallocz(sizeof(uint32_t) * esize);
    for (uint32_t i = 0; i < esize; i++)
        ekeys[i * 2] = UINT32_MAX;
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t t = 0; t < nt; t++) {
            const uint32_t *tri = iqm->indices + (mesh->first_triangle + t) * 3;
            const bool chosen = !sel || sel[t];
            for (int e = 0; e < 3; e++) {
                uint32_t a = rep[tri[e] - first], b = rep[tri[(e + 1) % 3] - first];
                if (a > b) { uint32_t s = a; a = b; b = s; }
                uint32_t h = (a * 2654435761u ^ b * 40503u) & (esize - 1);
                while (ekeys[h * 2] != UINT32_MAX && (ekeys[h * 2] != a || ekeys[h * 2 + 1] != b))
                    h = (h + 1) & (esize - 1);
                if (pass == 0) {
                    ekeys[h * 2] = a;
                    ekeys[h * 2 + 1] = b;
                    eall[h]++;
                    esel[h] += chosen;
                } else {
                    split[t * 3 + e] = esel[h] > 0;
                    float kk = (eall[h] == 2 && esel[h] == 2) ? amount : 0.0f;
                    // A STEP IS NO CURVE
                    if (kk > 0.0f)
                        kk *= md5_tess_step(iqm, tri[e], tri[(e + 1) % 3], step);
                    k[t * 3 + e] = kk;
                }
            }
        }
    }
    Z_Free(ekeys);
    Z_Free(eall);
    Z_Free(esel);
    Z_Free(rep);
}

/*
THE SHOULDERS (Matt, 12-05: "I think if you do the head and shoulders of the
humanoids that's all that needs to be done"). A Doom 3 humanoid - a model of
characters/ or monsters/zombies/ with the shared skeleton (Lshldr and Rshldr)
- has its triangles moved mostly (by their corners' bone weights, half or
more) by the neck, the head, the shoulders and the upper arms smoothed as a
head is: the silhouette from ear to elbow. The rest stays as it was; a flat
triangle on the region's edge is fanned from its middle through the split
edge's new points, so the two sides share every point - with a point only on
one side, the skinning (linear in weights and place both) moved it off the
other's straight edge as the body bent, and the path tracer saw the crack.
Not a weapon, a muzzle flash, the burn's skeleton, teeth, eyes or a shield.
*/
static const char *const md5_tess_region_joints[] = {
    "Shoulders", "Lshldr", "Rshldr", "Luparm", "Ruparm", "Luparm_orbit", "Ruparm_orbit",
    "lshldrpad", "rshldrpad", "loneckcontrol", "loneckadjust", "Loneck", "neckcontrol", "neck",
    "headcontrol", "head", "jaw", "Jaw"
};

static bool md5_tess_body_section(const char *material)
{
    static const char *const skip[] = {
        "skeleton", "mflash", "flash", "teeth", "eye", "dead", "shield", "sheild", "glass", "lens",
        "gog", "_fx", "lash", "tongue"
    };
    const char *base = COM_SkipPath(material);
    if (!Q_strncasecmp(base, "w_", 2))     // a weapon it holds
        return false;
    for (int i = 0; i < (int)q_countof(skip); i++) {
        if (Q_stristr(base, skip[i]))
            return false;
    }
    return true;
}

static bool md5_tess_humanoid(const iqm_model_t *iqm, byte *region)
{
    bool l = false, r = false, any = false;
    for (uint32_t j = 0; j < iqm->num_joints; j++) {
        const char *name = iqm->jointNames + j * MAX_QPATH;
        l |= !Q_stricmp(name, "Lshldr");
        r |= !Q_stricmp(name, "Rshldr");
        region[j] = 0;
        for (int i = 0; i < (int)q_countof(md5_tess_region_joints); i++) {
            if (!Q_stricmp(name, md5_tess_region_joints[i])) {
                region[j] = 1;
                any = true;
                break;
            }
        }
    }
    return l && r && any;
}

/*
THE EYES STAY IN FRONT (Matt, 2026-12-09, his own face in photo mode with
d3_tess_heads 1: "this character's eyes are messed up. It could be head
tesselation"). A Doom 3 eye is a decal: its eyeball (deform eyeBall, the iris)
floats 0.002 to 0.03 units in front of a face that is closed under it, the
whites painted on that. Smoothed, the face rose up to 0.013 units in front of
it - 10 of 98 points of each iris of the player's head hidden, at rest
(offline, scratchpad eyes/tesscover.py: none hidden flat). The face's
triangles within MD5_TESS_EYE_KEEP of an eye's stay flat (fanned at their
border, as THE SHOULDERS' are): none hidden. Heads and bodies alike (the
shoulders region takes in a body's head).
*/
#define MD5_TESS_EYE_KEEP   0.1f

// whether triangle tri comes within MD5_TESS_EYE_KEEP of eye mesh's surface
static bool md5_tess_near_eye(const iqm_model_t *iqm, const iqm_mesh_t *eye, const uint32_t *tri)
{
    const float *a = iqm->positions + tri[0] * 3, *b = iqm->positions + tri[1] * 3, *c = iqm->positions + tri[2] * 3;
    vec3_t lo, hi;
    ClearBounds(lo, hi);
    AddPointToBounds(a, lo, hi);
    AddPointToBounds(b, lo, hi);
    AddPointToBounds(c, lo, hi);
    for (uint32_t t = 0; t < eye->num_triangles; t++) {
        const uint32_t *et = iqm->indices + (eye->first_triangle + t) * 3;
        const float *e[3] = { iqm->positions + et[0] * 3, iqm->positions + et[1] * 3, iqm->positions + et[2] * 3 };
        bool apart = false;
        for (int j = 0; j < 3 && !apart; j++) {
            const float emin = min(min(e[0][j], e[1][j]), e[2][j]), emax = max(max(e[0][j], e[1][j]), e[2][j]);
            apart = emin > hi[j] + MD5_TESS_EYE_KEEP || emax < lo[j] - MD5_TESS_EYE_KEEP;
        }
        if (apart)
            continue;
        // its points, 4 steps a side
        for (int i = 0; i <= 4; i++) {
            for (int k = 0; k <= 4 - i; k++) {
                const float u = i * 0.25f, v = k * 0.25f, w = 1.0f - u - v;
                vec3_t p, q;
                float bary[3];
                for (int j = 0; j < 3; j++)
                    p[j] = e[0][j] * w + e[1][j] * u + e[2][j] * v;
                md5_closest_on_tri(p, a, b, c, bary);
                for (int j = 0; j < 3; j++)
                    q[j] = a[j] * bary[0] + b[j] * bary[1] + c[j] * bary[2];
                if (Distance(p, q) < MD5_TESS_EYE_KEEP)
                    return true;
            }
        }
    }
    return false;
}

// the smoothed sections' triangles near an eye unchosen; how many
static uint32_t md5_tess_keep_eyes(const iqm_model_t *iqm, const char *mod_name, const int *role, byte **sel)
{
    uint32_t kept = 0;
    for (uint32_t e = 0; e < iqm->num_meshes; e++) {
        const iqm_mesh_t *eye = &iqm->meshes[e];
        if (!md5_tess_d3_eye(mod_name, eye->material))
            continue;
        for (uint32_t m = 0; m < iqm->num_meshes; m++) {
            if (role[m] != 1)
                continue;
            const iqm_mesh_t *mesh = &iqm->meshes[m];
            for (uint32_t t = 0; t < mesh->num_triangles; t++) {
                if (sel[m] && !sel[m][t])
                    continue;
                if (!md5_tess_near_eye(iqm, eye, iqm->indices + (mesh->first_triangle + t) * 3))
                    continue;
                if (!sel[m]) {
                    sel[m] = Z_Malloc(max(mesh->num_triangles, 1));
                    memset(sel[m], 1, max(mesh->num_triangles, 1));
                }
                sel[m][t] = 0;
                kept++;
            }
        }
    }
    return kept;
}

// DOOM 3'S FRAMES ON A SMOOTHED FACE (iqm_mesh_t.parents): point v (local) made
// from old corners a, b, c (local) by these shares
static void md5_tess_parent(uint32_t *par, float *parw, uint32_t v, uint32_t a, uint32_t b, uint32_t c,
                            float wa, float wb, float wc)
{
    if (!par)
        return;
    par[v * 3 + 0] = a;
    par[v * 3 + 1] = b;
    par[v * 3 + 2] = c;
    parw[v * 3 + 0] = wa;
    parw[v * 3 + 1] = wb;
    parw[v * 3 + 2] = wc;
}

static void MD5_TessellateHumans(model_t *model, iqm_model_t *iqm, const char *mod_name)
{
    if (Q_strncasecmp(mod_name, "doom3/", 6) && Q_strncasecmp(mod_name, "d3xp/", 5))
        return;
    if (iqm->num_meshes > MD5_MAX_MESHES || iqm->num_joints > 256)
        return;
    const bool head = Q_stristr(mod_name, "/heads/") || Q_stristr(mod_name, "/zheads/");
    const bool body = !head && (Q_stristr(mod_name, "/characters/") || Q_stristr(mod_name, "/zombies/"));
    if (!head && !body)
        return;
    // default off (Matt, 12-06), on the Doom 3 Effects menu; client/doom3.c
    // registers both with the same default
    float amount = Cvar_ClampValue(Cvar_Get(head ? "d3_tess_heads" : "d3_tess_shoulders", "0", CVAR_ARCHIVE), 0.0f, 2.0f);
    /* A FACE SMOOTHED, NOT FILLED OUT (d3_tess_heads_scale, at model load;
       Matt, 2026-12-14: "everything is more bulbus when it should just be less
       rigid", "little adjustments just to make the character faces look more
       smooth. not filling out there faces"). d3_tess_heads 1 bent each edge
       fully to its corners' normals - zsechead3 (the goggled guards' face,
       12.5 units tall) moved off its flat triangles by 0.04 units at the
       median, 0.19 at p90, 0.57 at most (bind pose, scratch tess). Its share
       of that: 0.35 = 0.014 / 0.065 / 0.20 - the corners rounded off, the
       face as it was. 1 = the full curve, as before. */
    if (head)
        amount *= Cvar_ClampValue(Cvar_Get("d3_tess_heads_scale", "0.35", 0), 0.0f, 1.0f);
    const int levels = Cvar_ClampInteger(Cvar_Get("d3_tess_heads_levels", "2", 0), 0, MD5_TESS_MAX_LEVELS);
    if (!(amount > 0.0f) || levels <= 0)
        return;
    // A STEP IS NO CURVE, THE SHADING FOLLOWS THE PATCH (12-14): both at model load
    const float step = Cvar_ClampValue(Cvar_Get("d3_tess_step", "0.5", 0), 0.0f, 2.0f);
    const bool patch_normals = Cvar_Get("d3_tess_normals", "1", 0)->integer != 0;
    byte region[256];
    if (body && !md5_tess_humanoid(iqm, region))
        return;
    const uint32_t N = 1u << levels;

    // 1: smoothed (sel: which triangles, NULL all), 2: follows the smoothed
    // ones (hair), 0: as it is
    int role[MD5_MAX_MESHES] = { 0 };
    byte *sel[MD5_MAX_MESHES] = { NULL };
    float *edge_k[MD5_MAX_MESHES] = { NULL };
    byte *edge_split[MD5_MAX_MESHES] = { NULL };
    uint32_t smooth_tris = 0;
    for (uint32_t m = 0; m < iqm->num_meshes; m++) {
        const iqm_mesh_t *mesh = &iqm->meshes[m];
        if (md5_tess_d3_eye(mod_name, mesh->material))
            continue;
        if (head) {
            if (md5_tess_section(mesh->material, mesh->num_triangles)) {
                role[m] = 1;
                smooth_tris += mesh->num_triangles;
            }
            continue;
        }
        if (!md5_tess_body_section(mesh->material) || md5_tess_follows(mesh->material, false))
            continue;
        // THE SHOULDERS: the triangles the region's joints move half or more
        byte *s = Z_Mallocz(max(mesh->num_triangles, 1));
        uint32_t count = 0;
        for (uint32_t t = 0; t < mesh->num_triangles; t++) {
            const uint32_t *tri = iqm->indices + (mesh->first_triangle + t) * 3;
            int w = 0;
            for (int c = 0; c < 3; c++) {
                const byte *bi = iqm->blend_indices + tri[c] * 4, *bw = iqm->blend_weights + tri[c] * 4;
                for (int q = 0; q < 4; q++)
                    w += region[bi[q]] ? bw[q] : 0;
            }
            s[t] = w * 2 >= 3 * 255;
            count += s[t];
        }
        if (!count) {
            Z_Free(s);
            continue;
        }
        role[m] = 1;
        sel[m] = s;
        smooth_tris += count;
    }
    smooth_tris -= md5_tess_keep_eyes(iqm, mod_name, role, sel);
    if (!smooth_tris) {
        for (uint32_t m = 0; m < iqm->num_meshes; m++)
            Z_Free(sel[m]);
        return;
    }
    for (uint32_t m = 0; m < iqm->num_meshes; m++) {
        if (!role[m] && md5_tess_follows(iqm->meshes[m].material, head))
            role[m] = 2;
    }

    // the smoothed triangles' patches, for themselves and for what follows them
    md5_pn_t *patches = Z_Malloc(sizeof(md5_pn_t) * smooth_tris);
    uint32_t num_patches = 0;
    for (uint32_t m = 0; m < iqm->num_meshes; m++) {
        if (role[m] != 1)
            continue;
        const iqm_mesh_t *mesh = &iqm->meshes[m];
        edge_k[m] = Z_Malloc(sizeof(float) * 3 * max(mesh->num_triangles, 1));
        edge_split[m] = Z_Malloc(3 * max(mesh->num_triangles, 1));
        md5_tess_edges(iqm, mesh, sel[m], amount, step, edge_k[m], edge_split[m]);
        for (uint32_t t = 0; t < mesh->num_triangles; t++) {
            if (sel[m] && !sel[m][t])
                continue;
            const uint32_t *tri = iqm->indices + (mesh->first_triangle + t) * 3;
            md5_pn_make(&patches[num_patches++],
                        iqm->positions + tri[0] * 3, iqm->positions + tri[1] * 3, iqm->positions + tri[2] * 3,
                        iqm->normals + tri[0] * 3, iqm->normals + tri[1] * 3, iqm->normals + tri[2] * 3,
                        edge_k[m] + t * 3);
        }
    }

    // room for it all: each triangle at most N x N (or a fan of 3N), its
    // edges', its inside's and its middle's points new
    const uint32_t per_edge = N - 1, per_inside = (N - 1) * (N - 2) / 2;
    uint32_t cap_verts = iqm->num_vertexes, cap_tris = iqm->num_triangles;
    for (uint32_t m = 0; m < iqm->num_meshes; m++) {
        if (!role[m])
            continue;
        cap_verts += iqm->meshes[m].num_triangles * (3 * per_edge + per_inside + 1);
        cap_tris += iqm->meshes[m].num_triangles * (max(N * N, 3 * N) - 1);
    }
    float *pos = MOD_Malloc(sizeof(float) * 3 * cap_verts);
    float *nrm = MOD_Malloc(sizeof(float) * 3 * cap_verts);
    float *tc = MOD_Malloc(sizeof(float) * 2 * cap_verts);
    byte *bi = MOD_Malloc(4 * cap_verts);
    byte *bw = MOD_Malloc(4 * cap_verts);
    uint32_t *idx = MOD_Malloc(sizeof(uint32_t) * 3 * cap_tris);
    uint32_t *grid = Z_Malloc(sizeof(uint32_t) * (N + 1) * (N + 1));
    uint32_t *ring = Z_Malloc(sizeof(uint32_t) * (3 * N + 3));
    // THE SHADING FOLLOWS THE PATCH: a smoothed section's points' normals, and
    // which points have one
    float *pnrm = patch_normals ? Z_Malloc(sizeof(float) * 3 * cap_verts) : NULL;
    byte *pset = patch_normals ? Z_Mallocz(cap_verts) : NULL;
    if (!pos || !nrm || !tc || !bi || !bw || !idx) {
        Z_Free(grid);
        Z_Free(ring);
        Z_Free(pnrm);
        Z_Free(pset);
        Z_Free(patches);
        for (uint32_t m = 0; m < iqm->num_meshes; m++) {
            Z_Free(sel[m]);
            Z_Free(edge_k[m]);
            Z_Free(edge_split[m]);
        }
        return;
    }
    memset(nrm, 0, sizeof(float) * 3 * cap_verts);

    const uint32_t before = iqm->num_triangles;
    uint32_t out_v = 0, out_t = 0, patch = 0;
    float bulge_all = 0.0f;

    for (uint32_t m = 0; m < iqm->num_meshes; m++) {
        iqm_mesh_t *mesh = &iqm->meshes[m];
        const uint32_t first = mesh->first_vertex, nv = mesh->num_vertexes, nt = mesh->num_triangles;
        const uint32_t base = out_v;

        // the section's own corners, where they were in it
        memcpy(pos + base * 3, iqm->positions + first * 3, sizeof(float) * 3 * nv);
        memcpy(tc + base * 2, iqm->texcoords + first * 2, sizeof(float) * 2 * nv);
        memcpy(bi + base * 4, iqm->blend_indices + first * 4, 4 * nv);
        memcpy(bw + base * 4, iqm->blend_weights + first * 4, 4 * nv);
        uint32_t local = nv;
        // THE SHADING FOLLOWS THE PATCH: a smoothed section's corners keep their own
        if (pnrm && role[m] == 1) {
            memcpy(pnrm + base * 3, iqm->normals + first * 3, sizeof(float) * 3 * nv);
            memset(pset + base, 1, nv);
        }

        // DOOM 3'S FRAMES ON A SMOOTHED FACE (vkpt models.c): its old
        // triangles, and where each of its points comes from - a corner from
        // itself
        mesh->old_vertexes = mesh->old_triangles = 0;
        mesh->old_indices = mesh->parents = NULL;
        mesh->parent_weights = NULL;
        uint32_t *par = NULL;
        float *parw = NULL;
        if (role[m]) {
            const uint32_t cap = nv + nt * (3 * per_edge + per_inside + 1);
            uint32_t *oldi = MOD_Malloc(sizeof(uint32_t) * 3 * max(nt, 1));
            par = MOD_Malloc(sizeof(uint32_t) * 3 * cap);
            parw = MOD_Malloc(sizeof(float) * 3 * cap);
            if (oldi && par && parw) {
                for (uint32_t t = 0; t < nt * 3; t++)
                    oldi[t] = iqm->indices[mesh->first_triangle * 3 + t] - first;
                for (uint32_t v = 0; v < nv; v++)
                    md5_tess_parent(par, parw, v, v, v, v, 1.0f, 0.0f, 0.0f);
                mesh->old_indices = oldi;
            } else {
                par = NULL;
                parw = NULL;
            }
        }

        if (!role[m]) {
            for (uint32_t t = 0; t < nt * 3; t++)
                idx[out_t * 3 + t] = iqm->indices[mesh->first_triangle * 3 + t] - first + base;
            mesh->first_vertex = base;
            mesh->first_triangle = out_t;
            out_v += nv;
            out_t += nt;
            continue;
        }

        // each split edge's points once (corner pair, by index), from its lower index
        uint32_t esize = 16;
        while (esize < nt * 6)
            esize <<= 1;
        uint32_t *ekeys = Z_Malloc(sizeof(uint32_t) * 2 * esize);
        uint32_t *efirst = Z_Malloc(sizeof(uint32_t) * esize);
        for (uint32_t i = 0; i < esize; i++)
            ekeys[i * 2] = UINT32_MAX;
        float bulge = 0.0f;
        const uint32_t first_tri_out = out_t;

        for (uint32_t t = 0; t < nt; t++) {
            const uint32_t *tri = iqm->indices + (mesh->first_triangle + t) * 3;
            const uint32_t c[3] = { tri[0], tri[1], tri[2] };      // the old arrays' indices
            const float zero_k[3] = { 0, 0, 0 };
            const byte all_split[3] = { 1, 1, 1 };
            const bool chosen = role[m] == 2 || !sel[m] || sel[m][t];
            const float *k = role[m] == 1 ? edge_k[m] + t * 3 : zero_k;
            const byte *split = role[m] == 1 ? edge_split[m] + t * 3 : all_split;

            if (!chosen && !split[0] && !split[1] && !split[2]) {
                for (int j = 0; j < 3; j++)
                    idx[out_t * 3 + j] = base + (c[j] - first);
                out_t++;
                continue;
            }

            md5_pn_t own;
            const md5_pn_t *pn = &own;
            if (role[m] == 1 && chosen)
                pn = &patches[patch++];
            else
                md5_pn_make(&own, iqm->positions + c[0] * 3, iqm->positions + c[1] * 3, iqm->positions + c[2] * 3,
                            iqm->normals + c[0] * 3, iqm->normals + c[1] * 3, iqm->normals + c[2] * 3, zero_k);

            // the corners
            grid[0] = base + (c[0] - first);
            grid[N * (N + 1)] = base + (c[1] - first);
            grid[N] = base + (c[2] - first);

            // the split edges: c0-c1 (b = s, c = 0), c1-c2 (b = N - s, c = s), c2-c0 (b = 0, c = N - s)
            for (int e = 0; e < 3; e++) {
                if (!split[e])
                    continue;
                const uint32_t x = c[e], y = c[(e + 1) % 3];
                const uint32_t lo = min(x, y), hi = max(x, y);
                uint32_t h = (lo * 2654435761u ^ hi * 40503u) & (esize - 1);
                while (ekeys[h * 2] != UINT32_MAX && (ekeys[h * 2] != lo || ekeys[h * 2 + 1] != hi))
                    h = (h + 1) & (esize - 1);
                if (ekeys[h * 2] == UINT32_MAX) {
                    ekeys[h * 2] = lo;
                    ekeys[h * 2 + 1] = hi;
                    efirst[h] = base + local;
                    const float *plo = iqm->positions + lo * 3, *phi = iqm->positions + hi * 3;
                    const float *nlo = iqm->normals + lo * 3, *nhi = iqm->normals + hi * 3;
                    const bool lo_first = !md5_pos_before(phi, plo);
                    for (uint32_t s = 1; s < N; s++) {
                        const float t_lo = (float)s / (float)N;
                        float *o = pos + (base + local) * 3;
                        if (lo_first)
                            md5_pn_edge(plo, phi, nlo, nhi, k[e], t_lo, o);
                        else
                            md5_pn_edge(phi, plo, nhi, nlo, k[e], 1.0f - t_lo, o);
                        if (pnrm && role[m] == 1) {
                            float *no = pnrm + (base + local) * 3;
                            if (lo_first)
                                md5_pn_edge_normal(plo, phi, nlo, nhi, k[e], t_lo, no);
                            else
                                md5_pn_edge_normal(phi, plo, nhi, nlo, k[e], 1.0f - t_lo, no);
                            pset[base + local] = 1;
                        }
                        vec3_t lin, d;
                        for (int j = 0; j < 3; j++)
                            lin[j] = plo[j] + (phi[j] - plo[j]) * t_lo;
                        VectorSubtract(o, lin, d);
                        bulge = max(bulge, VectorLength(d));
                        const float *tlo = iqm->texcoords + lo * 2, *thi = iqm->texcoords + hi * 2;
                        tc[(base + local) * 2 + 0] = tlo[0] + (thi[0] - tlo[0]) * t_lo;
                        tc[(base + local) * 2 + 1] = tlo[1] + (thi[1] - tlo[1]) * t_lo;
                        const uint32_t cc[2] = { lo, hi };
                        const float bb[2] = { 1.0f - t_lo, t_lo };
                        md5_tess_blend(iqm, cc, bb, 2, bi + (base + local) * 4, bw + (base + local) * 4);
                        md5_tess_parent(par, parw, local, lo - first, hi - first, lo - first, 1.0f - t_lo, t_lo, 0.0f);
                        local++;
                    }
                }
                // the edge's point s steps from x
                for (uint32_t s = 1; s < N; s++) {
                    const uint32_t v = efirst[h] + (x == lo ? s - 1 : N - 1 - s);
                    if (e == 0)
                        grid[s * (N + 1)] = v;
                    else if (e == 1)
                        grid[(N - s) * (N + 1) + s] = v;
                    else
                        grid[N - s] = v;
                }
            }

            if (!chosen) {
                // THE SHOULDERS' border: fanned from its middle through every
                // point round it, its split edges' too
                const uint32_t mid = base + local;
                {
                    float *o = pos + mid * 3;
                    for (int j = 0; j < 3; j++)
                        o[j] = (iqm->positions[c[0] * 3 + j] + iqm->positions[c[1] * 3 + j] + iqm->positions[c[2] * 3 + j]) *
                               (1.0f / 3.0f);
                    for (int j = 0; j < 2; j++)
                        tc[mid * 2 + j] = (iqm->texcoords[c[0] * 2 + j] + iqm->texcoords[c[1] * 2 + j] +
                                           iqm->texcoords[c[2] * 2 + j]) * (1.0f / 3.0f);
                    const float bary[3] = { 1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f };
                    md5_tess_blend(iqm, c, bary, 3, bi + mid * 4, bw + mid * 4);
                    md5_tess_parent(par, parw, mid - base, c[0] - first, c[1] - first, c[2] - first,
                                    bary[0], bary[1], bary[2]);
                    // flat: its corners' normals blended, as the flat model shaded it
                    if (pnrm) {
                        float *no = pnrm + mid * 3;
                        for (int j = 0; j < 3; j++)
                            no[j] = iqm->normals[c[0] * 3 + j] + iqm->normals[c[1] * 3 + j] + iqm->normals[c[2] * 3 + j];
                        VectorNormalize(no);
                        pset[mid] = 1;
                    }
                    local++;
                }
                uint32_t n = 0;
                ring[n++] = grid[0];
                if (split[0])
                    for (uint32_t s = 1; s < N; s++)
                        ring[n++] = grid[s * (N + 1)];
                ring[n++] = grid[N * (N + 1)];
                if (split[1])
                    for (uint32_t s = 1; s < N; s++)
                        ring[n++] = grid[(N - s) * (N + 1) + s];
                ring[n++] = grid[N];
                if (split[2])
                    for (uint32_t s = 1; s < N; s++)
                        ring[n++] = grid[N - s];
                for (uint32_t i = 0; i < n; i++) {
                    uint32_t *o = idx + out_t * 3;
                    o[0] = mid;
                    o[1] = ring[i];
                    o[2] = ring[(i + 1) % n];
                    out_t++;
                }
                continue;
            }

            // THE SHADING FOLLOWS THE PATCH: the corners' normals and the edges'
            // middle ones (n110, n011, n101), for the points inside
            const bool shade = pnrm && role[m] == 1;
            vec3_t cn[3] = { { 0 } }, mn[3] = { { 0 } };
            if (shade) {
                for (int e = 0; e < 3; e++) {
                    VectorCopy(iqm->normals + c[e] * 3, cn[e]);
                    md5_pn_mid_normal(iqm->positions + c[e] * 3, iqm->positions + c[(e + 1) % 3] * 3,
                                      iqm->normals + c[e] * 3, iqm->normals + c[(e + 1) % 3] * 3, k[e], mn[e]);
                }
            }

            // inside
            for (uint32_t b = 1; b < N; b++) {
                for (uint32_t cc = 1; b + cc < N; cc++) {
                    const float v = (float)b / (float)N, w = (float)cc / (float)N, u = 1.0f - v - w;
                    float *o = pos + (base + local) * 3;
                    md5_pn_eval(pn, u, v, w, o);
                    if (shade) {
                        float *no = pnrm + (base + local) * 3;
                        for (int j = 0; j < 3; j++)
                            no[j] = cn[0][j] * u * u + cn[1][j] * v * v + cn[2][j] * w * w +
                                    mn[0][j] * u * v + mn[1][j] * v * w + mn[2][j] * w * u;
                        VectorNormalize(no);
                        pset[base + local] = 1;
                    }
                    vec3_t lin, d;
                    for (int j = 0; j < 3; j++)
                        lin[j] = pn->p[0][j] * u + pn->p[1][j] * v + pn->p[2][j] * w;
                    VectorSubtract(o, lin, d);
                    bulge = max(bulge, VectorLength(d));
                    for (int j = 0; j < 2; j++)
                        tc[(base + local) * 2 + j] = iqm->texcoords[c[0] * 2 + j] * u +
                                                     iqm->texcoords[c[1] * 2 + j] * v +
                                                     iqm->texcoords[c[2] * 2 + j] * w;
                    const float bary[3] = { u, v, w };
                    md5_tess_blend(iqm, c, bary, 3, bi + (base + local) * 4, bw + (base + local) * 4);
                    md5_tess_parent(par, parw, local, c[0] - first, c[1] - first, c[2] - first, u, v, w);
                    grid[b * (N + 1) + cc] = base + local;
                    local++;
                }
            }

            // its N x N, wound as it was
            for (uint32_t b = 0; b < N; b++) {
                for (uint32_t cc = 0; b + cc < N; cc++) {
                    uint32_t *o = idx + out_t * 3;
                    o[0] = grid[b * (N + 1) + cc];
                    o[1] = grid[(b + 1) * (N + 1) + cc];
                    o[2] = grid[b * (N + 1) + cc + 1];
                    out_t++;
                    if (b + cc + 2 <= N) {
                        o = idx + out_t * 3;
                        o[0] = grid[(b + 1) * (N + 1) + cc];
                        o[1] = grid[(b + 1) * (N + 1) + cc + 1];
                        o[2] = grid[b * (N + 1) + cc + 1];
                        out_t++;
                    }
                }
            }
        }
        Z_Free(ekeys);
        Z_Free(efirst);

        // THE HAIR FOLLOWS THE SCALP: each point as the nearest smoothed
        // triangle moved under it
        if (role[m] == 2) {
            bulge = 0.0f;
            for (uint32_t v = base; v < base + local; v++) {
                float *p = pos + v * 3;
                float best = FLT_MAX, best_bary[3] = { 1, 0, 0 };
                uint32_t best_patch = 0;
                for (uint32_t q = 0; q < num_patches; q++) {
                    const md5_pn_t *pq = &patches[q];
                    float bary[3];
                    vec3_t at, d;
                    md5_closest_on_tri(p, pq->p[0], pq->p[1], pq->p[2], bary);
                    for (int j = 0; j < 3; j++)
                        at[j] = pq->p[0][j] * bary[0] + pq->p[1][j] * bary[1] + pq->p[2][j] * bary[2];
                    VectorSubtract(p, at, d);
                    const float dist = DotProduct(d, d);
                    if (dist < best) {
                        best = dist;
                        best_patch = q;
                        VectorCopy(bary, best_bary);
                    }
                }
                if (best == FLT_MAX)
                    continue;
                const md5_pn_t *pq = &patches[best_patch];
                vec3_t curved, flat, off;
                md5_pn_eval(pq, best_bary[0], best_bary[1], best_bary[2], curved);
                for (int j = 0; j < 3; j++)
                    flat[j] = pq->p[0][j] * best_bary[0] + pq->p[1][j] * best_bary[1] + pq->p[2][j] * best_bary[2];
                VectorSubtract(curved, flat, off);
                const float dist = sqrtf(best), near = 1.5f, far = 6.0f;
                const float f = dist <= near ? 1.0f : dist >= far ? 0.0f : 1.0f - (dist - near) / (far - near);
                VectorMA(p, f, off, p);
                bulge = max(bulge, f * VectorLength(off));
            }
        }

        mesh->first_vertex = base;
        mesh->first_triangle = first_tri_out;
        mesh->num_triangles = out_t - first_tri_out;
        mesh->num_vertexes = local;
        mesh->bulge = bulge;
        mesh->tessellated = true;
        if (par) {
            mesh->old_vertexes = nv;
            mesh->old_triangles = nt;
            mesh->parents = par;
            mesh->parent_weights = parw;
        }
        bulge_all = max(bulge_all, bulge);
        out_v += local;
    }

    Z_Free(grid);
    Z_Free(ring);
    Z_Free(patches);
    for (uint32_t m = 0; m < iqm->num_meshes; m++) {
        Z_Free(sel[m]);
        Z_Free(edge_k[m]);
        Z_Free(edge_split[m]);
    }

    // the old arrays stay in the hunk, unused - a few KB a model
    iqm->positions = pos;
    iqm->normals = nrm;
    iqm->texcoords = tc;
    iqm->blend_indices = bi;
    iqm->blend_weights = bw;
    iqm->indices = idx;
    iqm->num_vertexes = out_v;
    iqm->num_triangles = out_t;
    md5_tess_normals(iqm);
    // THE SHADING FOLLOWS THE PATCH: the smoothed sections' points take theirs, and
    // a point where another section's lies shares one with it again
    if (pnrm) {
        for (uint32_t v = 0; v < out_v; v++) {
            if (!pset[v])
                continue;
            float *dst = iqm->normals + v * 3;
            VectorCopy(pnrm + v * 3, dst);
            if (VectorNormalize(dst) == 0.0f)
                VectorSet(dst, 0, 0, 1);
        }
        MD5_WeldSeamNormals(iqm, (int)out_v);
        Z_Free(pnrm);
        Z_Free(pset);
    }

    Com_DPrintf("%s: %s tessellated, %u -> %u triangles (N %u, amount %.2f, bulge %.2f)\n",
                mod_name, head ? "head" : "shoulders", before, out_t, N, amount, bulge_all);
}

/*
=================================================================

  MOD_LoadMD5_Base

  Fills model->iqmData.  The caller owns the hunk and is responsible
  for turning iqmData into renderer meshes, exactly as it does for
  IQM.

=================================================================
*/

static vec3_t   md5_load_offset;
static bool     md5_load_offset_set;
static float    md5_load_scale = 1.0f;

void MD5_SetLoadOffset(const vec_t *offset)
{
    md5_load_offset_set = offset && (offset[0] || offset[1] || offset[2]);
    if (md5_load_offset_set)
        VectorCopy(offset, md5_load_offset);
    else
        VectorClear(md5_load_offset);
}

void MD5_SetLoadScale(float scale)
{
    md5_load_scale = scale > 0.0f ? scale : 1.0f;
}

/*
Scales a loaded model by (s) about its origin: the bind positions, and every
joint's translation in the bind and in each frame. Skinning is (pose x inverse
bind) x position, and a uniform scale commutes with the rotations, so the
whole model - at rest or animated - comes out (s) times as big. Normals keep.
Quake 1's rerelease box meshes are 2/3 of the boxes they stand in for (KEX
draws them 1.5 times up: shellssmall is 15 units across, b_shell0 22).
*/
static void MD5_ApplyScale(iqm_model_t *iqmData, int num_joints, float s)
{
    for (int j = 0; j < num_joints; j++) {
        float *m = iqmData->bindJoints + j * 12;
        m[3] *= s;
        m[7] *= s;
        m[11] *= s;
        MD5_Matrix34Invert(m, iqmData->invBindJoints + j * 12);
    }

    for (uint32_t v = 0; v < iqmData->num_vertexes * 3; v++)
        iqmData->positions[v] *= s;

    if (iqmData->poses) {
        for (uint32_t f = 0; f < iqmData->num_frames; f++)
            for (int j = 0; j < num_joints; j++)
                VectorScale(iqmData->poses[f * num_joints + j].translate, s,
                            iqmData->poses[f * num_joints + j].translate);
    }

    iqmData->bounds = NULL;
}

/*
Moves a loaded model by (o): the bind positions, the bind joints and the root
joints of every frame. Moving the vertices alone is not enough - skinning
puts each through its joint's (pose x inverse bind), and a frame that turns
the root would turn the offset with it. Moved together, pose and bind cancel
as before and the whole model is (o) away. The .md5anim's bounds were not
moved and, for the boxes this is for, are wrong anyway (a few units across);
GL and software cull by the bind pose instead (MD5_FrameBounds).
*/
static void MD5_ApplyOffset(iqm_model_t *iqmData, int num_joints, const vec3_t o)
{
    for (int j = 0; j < num_joints; j++) {
        float *m = iqmData->bindJoints + j * 12;
        m[3] += o[0];
        m[7] += o[1];
        m[11] += o[2];
        MD5_Matrix34Invert(m, iqmData->invBindJoints + j * 12);
    }

    for (uint32_t v = 0; v < iqmData->num_vertexes; v++)
        VectorAdd(iqmData->positions + v * 3, o, iqmData->positions + v * 3);

    if (iqmData->poses) {
        for (uint32_t f = 0; f < iqmData->num_frames; f++) {
            for (int j = 0; j < num_joints; j++) {
                if (iqmData->jointParents[j] < 0)
                    VectorAdd(iqmData->poses[f * num_joints + j].translate, o,
                              iqmData->poses[f * num_joints + j].translate);
            }
        }
    }

    iqmData->bounds = NULL;
}

/* A MUZZLE FLASH JOINT. The Quake rerelease's md5s carry the flash on a joint of
   its own - "flame" (v_nail2, v_shot, v_rock, soldier, enforcer), "flame_1".."_3"
   (v_nail, v_rock2), "small_flame"/"big_flame" (player) - that JUMPS: parked
   behind or inside the gun on frames with no flash, at one barrel or another on
   those with one. Blended, v_nail2's slid between its barrels and up out of the
   gun's body (Matt, 2026-11-21: "it should be right barrel left barrel and it's
   moving the muzzle flashes in between"). Such a joint takes the nearer frame's
   pose whole (R_ComputeIQMTransforms) - what Quake, which never blended, drew.

   v_light's arcs are the same kind of joint: "bolt_1".."bolt_4", one pair of
   arcs (electrode to barrel to electrode) each, parked 20-37 units behind the
   gun and out at the muzzle on firing frame 1..4 in turn (v_light.mdl did it
   with 16 vertices hidden inside the gun on its idle frame). Blended, the one
   going out and the one coming in both slid through the inside of the gun for
   most of each 10 Hz frame - firing showed the bolt and no arcs (Matt,
   2026-11-23: "there should be two small archs between the electrodes on the
   gun when firing"). No other id1/add-on md5 has a "bolt_" joint. */
static bool md5_snap_joint(const char *name)
{
    const size_t len = strlen(name);
    if (!Q_stricmp(name, "flame") || !Q_stricmpn(name, "flame_", 6))
        return true;
    if (!Q_stricmpn(name, "bolt_", 5))
        return true;
    return len > 6 && !Q_stricmp(name + len - 6, "_flame");
}

/* A MUZZLE FLASH RIDES ITS BARREL. Snapping a flash joint to the nearer frame
   keeps it off the blend between where it is parked and the muzzle, but the
   barrels it sits on still blend: v_nail2's four turn 45 degrees a frame and its
   one "flame" joint (parented to the root, not to a barrel) is put on a barrel
   of each frame, so snapped it sat up to 22.5 degrees round from that barrel -
   between two of them (Matt, 2026-11-21: "the muzzle flash on the chain gun seem
   to have the same problem as the nail gun"). v_nail's recoiling barrels left
   their flashes off the muzzles the same way.

   So for each frame a flash joint is tied to the joint it sits on there, and
   R_ComputeIQMTransforms places it by that joint's BLENDED pose at this frame's
   offset from it. "Sits on" = nearest ACROSS the model's +x, the way a Quake
   model faces, the whole distance only a tie-break: v_nail2's aligned barrel is
   0.2 across (the body 3.6, the next barrel 4.8); v_nail's right barrel 0.4
   where the nearer "middlestick" is 4.1. A flash with joints below it only
   snaps, as before.

   A PARKED FLASH. On the frames with no flash the joint is put away BEHIND the
   gun - behind the eye or under the gun, out of the view: v_nail2 24 units
   back, v_rock 35 back, v_nail's three flames 10 back. A rasterizer never
   sees it there; the path tracer does - an emissive mesh lit the gun from
   behind whenever it was not firing (Matt, 2026-11-23: nailgun, super
   nailgun, grenade launcher), and showed up in mirrors and water. So a frame
   where the flash sits more than MD5_FLASH_PARKED_BEHIND units behind its
   rider along +x is marked parked. Measured on every rerelease md5 with a flash
   joint: parked 8..44 units behind, at the muzzle 11..52 in front (v_light's
   arcs: 22..40 behind the "weapon" joint, 24 in front). The player,
   soldier and enforcer keep theirs inside the torso (within 2 units of
   Spine1 / chest along x), so they never count as parked. */
#define MD5_FLASH_PARKED_BEHIND 4.0f

static void MD5_SnapRiders(model_t *model, iqm_model_t *iqmData, int num_joints)
{
    if (!iqmData->jointSnap || !iqmData->poses || !iqmData->num_frames)
        return;

    const int num_frames = (int)iqmData->num_frames;
    short *rider = MOD_Malloc(sizeof(short) * num_frames * num_joints);
    float *offset = MOD_Malloc(sizeof(float) * 12 * num_frames * num_joints);
    byte *parked = MOD_Malloc((size_t)num_frames * num_joints);
    float *abs_m = Z_Malloc(sizeof(float) * 12 * num_joints);
    if (!rider || !offset || !parked) {
        Z_Free(abs_m);
        return;
    }
    memset(parked, 0, (size_t)num_frames * num_joints);
    bool any_parked = false;

    for (int f = 0; f < num_frames; f++) {
        const iqm_transform_t *pose = iqmData->poses + f * num_joints;

        // this frame's absolute joints, as R_ComputeIQMTransforms composes them
        for (int j = 0; j < num_joints; j++) {
            float local[12];
            MD5_JointToMatrix(pose[j].rotate, pose[j].translate, local);
            if (iqmData->jointParents[j] >= 0)
                MD5_Matrix34Multiply(abs_m + iqmData->jointParents[j] * 12, local, abs_m + j * 12);
            else
                memcpy(abs_m + j * 12, local, sizeof(local));
        }

        for (int s = 0; s < num_joints; s++) {
            short *out = rider + f * num_joints + s;
            *out = -1;
            if (!iqmData->jointSnap[s])
                continue;

            bool has_children = false;
            for (int c = 0; c < num_joints; c++)
                if (iqmData->jointParents[c] == s)
                    has_children = true;
            if (has_children)
                continue;

            const float *ps = abs_m + s * 12;
            float best = 1e30f;
            for (int r = 0; r < num_joints; r++) {
                if (iqmData->jointSnap[r])
                    continue;
                const float *pr = abs_m + r * 12;
                const float dx = ps[3] - pr[3], dy = ps[7] - pr[7], dz = ps[11] - pr[11];
                const float across = sqrtf(dy * dy + dz * dz);
                const float score = across + 0.1f * sqrtf(dx * dx + dy * dy + dz * dz);
                if (score < best) {
                    best = score;
                    *out = (short)r;
                }
            }
            if (*out < 0)
                continue;

            float inv_rider[12];
            MD5_Matrix34Invert(abs_m + *out * 12, inv_rider);
            MD5_Matrix34Multiply(inv_rider, ps, offset + ((size_t)f * num_joints + s) * 12);

            if (ps[3] - abs_m[*out * 12 + 3] < -MD5_FLASH_PARKED_BEHIND) {
                parked[(size_t)f * num_joints + s] = 1;
                any_parked = true;
            }
        }
    }

    Z_Free(abs_m);
    iqmData->jointSnapRider = rider;
    iqmData->jointSnapOffset = offset;
    iqmData->jointSnapParked = any_parked ? parked : NULL;
}

/*
=================
MD5_LateRoots

A JOINT UNDER ONE LISTED AFTER IT (Matt, 2026-12-11, mg3/map7: "ogre_rocket.md5mesh
failed to load (Invalid file format); falling back to ... ogre_rocket.mdl" - the
rocket ogre drew as the wobbling .mdl). mg3's progs/ogre_rocket.md5mesh came out of
its exporter with the armature itself as a 55th joint, listed last, and the
skeleton's "Root" (joint 0) under it - plus 15 foot helpers no vertex uses. Every
other md5 lists a parent before its child, and the poses are built in that order.
A joint under a later ROOT is made a root itself: an md5mesh's joints are absolute,
so its bind pose does not change, and the .md5anim ("Root" -1) already animates it
as one. Under a later joint that is not a root the order really is broken: refused,
as before. The helpers go when the animation is read (MD5_LoadAnim's min_joints).
=================
*/
static bool MD5_LateRoots(iqm_model_t *iqmData, int num_joints, const char *mod_name)
{
    for (int i = 0; i < num_joints; i++) {
        const int parent = iqmData->jointParents[i];
        if (parent < i)
            continue;
        if (iqmData->jointParents[parent] != -1) {
            Com_DPrintf("%s: joint %d has out of order parent %d\n", mod_name, i, parent);
            return false;
        }
        Com_DPrintf("%s: joint %d (%s) is under root %d (%s), listed after it: made a root\n", mod_name,
                    i, iqmData->jointNames + i * MAX_QPATH, parent, iqmData->jointNames + parent * MAX_QPATH);
        iqmData->jointParents[i] = -1;
    }
    return true;
}

/*
=================
MD5_RebindFromAnim

A BIND POSE ITS OWN WEIGHTS DO NOT FIT (GitHub #52, 2026-12-12, mg3/map4 "Of
Shattered Minds": the rocket ogre drawn as spikes from its body to the ceiling).
A weight is an offset in its joint's space, and in an md5 every weight of a
vertex lands, under the mesh's joints, on the same point - the bind position.
The renderers skin by pose x inverse bind x that point, which is only right
while they agree. mg3's progs/ogre_rocket.md5mesh came out of its exporter (see
MD5_LateRoots) with joints in another space from its weights: under them one
vertex's weights land up to 1700 units apart, so 402 of its 982 vertices were
drawn up to 440 units off. Its .md5anim is fine - under frame 0 the weights
agree to 1.25 units. So where the mesh's joints do not fit its weights and the
animation's first frame does, frame 0 is the bind pose: drawn within 1.3 units
of true md5 skinning in every frame. Every other id1 and mg3 md5 fits its own
joints to within a unit and never gets past the first test.
Composed with the mesh's parents (after MD5_LateRoots), as R_ComputeIQMTransforms
composes the animation.
=================
*/
#define MD5_BIND_SLACK  16.0f   // units; a healthy md5's weights agree to ~1

// at worst, how far from a vertex's first weight another of its weights lands
static float MD5_WeightSpread(const float *bind, const md5_mesh_t *meshes, int num_meshes)
{
    float worst = 0.0f;

    for (int m = 0; m < num_meshes; m++) {
        const md5_mesh_t *mesh = &meshes[m];

        for (int i = 0; i < mesh->num_verts; i++) {
            const md5_vertex_t *v = &mesh->verts[i];
            const md5_weight_t *w0;
            vec3_t first, p;

            if (v->num_weights < 2 || v->first_weight < 0 ||
                v->first_weight + v->num_weights > mesh->num_weights)
                continue;
            w0 = &mesh->weights[v->first_weight];
            MD5_TransformPoint(bind + w0->joint * 12, w0->pos, first);
            for (int w = 1; w < v->num_weights; w++) {
                const md5_weight_t *weight = w0 + w;
                MD5_TransformPoint(bind + weight->joint * 12, weight->pos, p);
                worst = max(worst, Distance(first, p));
            }
        }
    }
    return worst;
}

static void MD5_RebindFromAnim(iqm_model_t *iqmData, const char *mesh_name,
                               const md5_mesh_t *meshes, int num_meshes,
                               int num_joints, int max_weight_joint)
{
    char            anim_name[MAX_QPATH];
    char            *rawdata = NULL;
    md5_parse_t     p;
    md5_hierarchy_t *hierarchy = NULL;
    iqm_transform_t *baseframe = NULL;
    float           *raw = NULL, *bind = NULL;
    int             num_frames, anim_joints, num_components, len;
    float           before, after;

    before = MD5_WeightSpread(iqmData->bindJoints, meshes, num_meshes);
    if (before <= MD5_BIND_SLACK)
        return;

    Q_strlcpy(anim_name, mesh_name, sizeof(anim_name));
    len = strlen(anim_name);
    if (len < 8 || Q_stricmp(anim_name + len - 8, ".md5mesh"))
        return;
    memcpy(anim_name + len - 8, ".md5anim", 9);
    if (FS_LoadFile(anim_name, (void **)&rawdata) < 0 || !rawdata) {
        Com_DPrintf("%s: its weights land up to %.0f units apart, and there is no .md5anim to rebuild its bind pose from\n",
                    mesh_name, before);
        return;
    }

    p.data = rawdata;
    p.name = anim_name;
    p.error = false;

    MD5_Expect(&p, "MD5Version");
    MD5_Expect(&p, "10");
    if (MD5_Check(&p, "commandline"))
        MD5_Token(&p);
    MD5_Expect(&p, "numFrames");
    num_frames = MD5_Count(&p, MD5_MAX_FRAMES);
    MD5_Expect(&p, "numJoints");
    anim_joints = MD5_Count(&p, MD5_MAX_JOINTS);
    MD5_Expect(&p, "frameRate");
    MD5_Int(&p);
    MD5_Expect(&p, "numAnimatedComponents");
    num_components = MD5_Count(&p, MD5_MAX_JOINTS * 6);

    // the joints a vertex hangs from all have to be in the animation
    if (p.error || num_frames < 1 || anim_joints < 1 || anim_joints > num_joints ||
        anim_joints <= max_weight_joint)
        goto done;

    hierarchy = Z_Mallocz(sizeof(*hierarchy) * anim_joints);
    baseframe = Z_Mallocz(sizeof(*baseframe) * anim_joints);
    raw = Z_Mallocz(sizeof(*raw) * max(num_components, 1));
    bind = Z_Malloc(sizeof(float) * 12 * num_joints);
    memcpy(bind, iqmData->bindJoints, sizeof(float) * 12 * num_joints);

    MD5_Expect(&p, "hierarchy");
    MD5_Expect(&p, "{");
    for (int i = 0; i < anim_joints && !p.error; i++) {
        int bits = 0;

        if (strncmp(MD5_Token(&p), iqmData->jointNames + i * MAX_QPATH, MAX_QPATH))
            goto done;
        hierarchy[i].parent = MD5_Int(&p);
        hierarchy[i].flags = MD5_Int(&p) & 63;
        hierarchy[i].offset = MD5_Int(&p);
        for (int b = 0; b < 6; b++)
            bits += (hierarchy[i].flags >> b) & 1;
        if (bits && (hierarchy[i].offset < 0 || hierarchy[i].offset + bits > num_components))
            goto done;
    }
    MD5_Expect(&p, "}");

    if (MD5_Check(&p, "bounds")) {
        MD5_Expect(&p, "{");
        for (int i = 0; i < num_frames && !p.error; i++) {
            vec3_t mins, maxs;
            MD5_ParseVector(&p, mins);
            MD5_ParseVector(&p, maxs);
        }
        MD5_Expect(&p, "}");
    }

    MD5_Expect(&p, "baseframe");
    MD5_Expect(&p, "{");
    for (int i = 0; i < anim_joints; i++) {
        MD5_ParseVector(&p, baseframe[i].translate);
        MD5_ParseQuat(&p, baseframe[i].rotate);
    }
    MD5_Expect(&p, "}");

    MD5_Expect(&p, "frame");
    MD5_Int(&p);
    MD5_Expect(&p, "{");
    for (int i = 0; i < num_components; i++)
        raw[i] = MD5_Float(&p);
    MD5_Expect(&p, "}");
    if (p.error)
        goto done;

    // frame 0, absolute: under the same parents the renderers will use
    for (int i = 0; i < anim_joints; i++) {
        const float *r = raw + hierarchy[i].offset;
        const int flags = hierarchy[i].flags;
        const int parent = iqmData->jointParents[i];
        vec3_t t;
        quat_t q;
        float local[12];

        VectorCopy(baseframe[i].translate, t);
        QuatCopy(baseframe[i].rotate, q);
        if (flags & 1)  t[0] = *r++;
        if (flags & 2)  t[1] = *r++;
        if (flags & 4)  t[2] = *r++;
        if (flags & 8)  q[0] = *r++;
        if (flags & 16) q[1] = *r++;
        if (flags & 32) q[2] = *r++;
        if (flags & 56) {
            const float w = 1.0f - (q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
            q[3] = (w > 0.0f) ? -sqrtf(w) : 0.0f;
        }
        MD5_JointToMatrix(q, t, local);
        if (parent >= i)
            goto done;
        if (parent >= 0)
            MD5_Matrix34Multiply(bind + parent * 12, local, bind + i * 12);
        else
            memcpy(bind + i * 12, local, sizeof(local));
    }

    after = MD5_WeightSpread(bind, meshes, num_meshes);
    if (after > MD5_BIND_SLACK || after * 10.0f > before) {
        Com_DPrintf("%s: its weights land up to %.0f units apart; %s frame 0 is no better (%.1f)\n",
                    mesh_name, before, anim_name, after);
        goto done;
    }

    for (int i = 0; i < anim_joints; i++) {
        memcpy(iqmData->bindJoints + i * 12, bind + i * 12, sizeof(float) * 12);
        MD5_Matrix34Invert(iqmData->bindJoints + i * 12, iqmData->invBindJoints + i * 12);
    }
    Com_DPrintf("%s: its weights land up to %.0f units apart under its own joints, %.2f under %s frame 0: that is its bind pose\n",
                mesh_name, before, after, anim_name);

done:
    Z_Free(hierarchy);
    Z_Free(baseframe);
    Z_Free(raw);
    Z_Free(bind);
    FS_FreeFile(rawdata);
}

int MOD_LoadMD5_Base(model_t *model, const void *rawdata, size_t length, const char *mod_name)
{
    md5_parse_t     p;
    iqm_model_t     *iqmData = NULL;
    md5_mesh_t      meshes[MD5_MAX_MESHES];
    float           *bindJoints = NULL;
    int             num_joints = 0, num_meshes = 0;
    int             max_weight_joint = -1;   // the last joint a vertex hangs from
    int             total_verts = 0, total_tris = 0;
    int             parsed_meshes = 0;
    int             ret = Q_ERR_INVALID_FORMAT;

    memset(meshes, 0, sizeof(meshes));

    (void)length;   // FS_LoadFile NUL terminates, and the parser stops there

    p.data = (const char *)rawdata;
    p.name = mod_name;
    p.error = false;

    MD5_Expect(&p, "MD5Version");
    MD5_Expect(&p, "10");
    if (MD5_Check(&p, "commandline"))
        MD5_Token(&p);

    MD5_Expect(&p, "numJoints");
    num_joints = MD5_Count(&p, MD5_MAX_JOINTS);
    MD5_Expect(&p, "numMeshes");
    num_meshes = MD5_Count(&p, MD5_MAX_MESHES);

    if (p.error)
        goto fail;
    if (num_joints < 1 || num_meshes < 1) {
        Com_DPrintf("%s: %d joints, %d meshes\n", mod_name, num_joints, num_meshes);
        goto fail;
    }

    if (!(iqmData = MOD_Malloc(sizeof(iqm_model_t)))) {
        ret = Q_ERR(ENOMEM);
        goto fail;
    }
    memset(iqmData, 0, sizeof(*iqmData));

    iqmData->num_joints = num_joints;
    iqmData->num_poses = num_joints;

    if (!(iqmData->jointNames = MOD_Malloc(num_joints * MAX_QPATH)) ||
        !(iqmData->jointParents = MOD_Malloc(num_joints * sizeof(int))) ||
        !(iqmData->bindJoints = MOD_Malloc(num_joints * 12 * sizeof(float))) ||
        !(iqmData->invBindJoints = MOD_Malloc(num_joints * 12 * sizeof(float)))) {
        ret = Q_ERR(ENOMEM);
        goto fail;
    }
    memset(iqmData->jointNames, 0, num_joints * MAX_QPATH);
    bindJoints = iqmData->bindJoints;

    // joints. these are already absolute, so the bind matrix is direct
    MD5_Expect(&p, "joints");
    MD5_Expect(&p, "{");
    for (int i = 0; i < num_joints; i++) {
        vec3_t pos;
        quat_t rot;
        int parent;

        Q_strlcpy(iqmData->jointNames + i * MAX_QPATH, MD5_Token(&p), MAX_QPATH);
        parent = MD5_Int(&p);
        MD5_ParseVector(&p, pos);
        MD5_ParseQuat(&p, rot);

        if (p.error)
            goto fail;
        // a parent listed LATER is settled after the loop (MD5_LateRoots);
        // any other out of range one is not a skeleton
        if (parent >= num_joints || parent < -1 || parent == i) {
            Com_DPrintf("%s: joint %d has out of order parent %d\n", mod_name, i, parent);
            goto fail;
        }
        iqmData->jointParents[i] = parent;

        MD5_JointToMatrix(rot, pos, bindJoints + i * 12);
        MD5_Matrix34Invert(bindJoints + i * 12, iqmData->invBindJoints + i * 12);

        if (md5_snap_joint(iqmData->jointNames + i * MAX_QPATH)) {
            if (!iqmData->jointSnap) {
                if (!(iqmData->jointSnap = MOD_Malloc(num_joints))) {
                    ret = Q_ERR(ENOMEM);
                    goto fail;
                }
                memset(iqmData->jointSnap, 0, num_joints);
            }
            iqmData->jointSnap[i] = 1;
        }
    }
    MD5_Expect(&p, "}");

    if (p.error)
        goto fail;
    if (!MD5_LateRoots(iqmData, num_joints, mod_name))
        goto fail;

    // meshes
    for (int m = 0; m < num_meshes; m++) {
        md5_mesh_t *mesh = &meshes[m];

        MD5_Expect(&p, "mesh");
        MD5_Expect(&p, "{");
        if (p.error)
            goto fail;

        if (MD5_Check(&p, "shader"))
            Q_strlcpy(mesh->shader, MD5_Token(&p), sizeof(mesh->shader));

        MD5_Expect(&p, "numverts");
        mesh->num_verts = MD5_Count(&p, MD5_MAX_VERTS);
        if (p.error)
            goto fail;
        mesh->verts = Z_Mallocz(sizeof(md5_vertex_t) * max(mesh->num_verts, 1));
        parsed_meshes = m + 1;

        for (int i = 0; i < mesh->num_verts; i++) {
            int index;

            MD5_Expect(&p, "vert");
            index = MD5_Int(&p);
            if (index < 0 || index >= mesh->num_verts) {
                Com_DPrintf("%s: vertex index %d out of range\n", mod_name, index);
                goto fail;
            }
            MD5_Expect(&p, "(");
            mesh->verts[index].st[0] = MD5_Float(&p);
            // t is already in image space, origin at the top - do NOT flip it.
            // Verified against the rerelease's own _glow maps: with t as-is the
            // 17 emissive blobs on the soldier land on Chest, both arms and
            // L_Hand, each with a single clean owner; flipped, they scatter
            // onto feet and shins.
            mesh->verts[index].st[1] = MD5_Float(&p);
            MD5_Expect(&p, ")");
            mesh->verts[index].first_weight = MD5_Int(&p);
            mesh->verts[index].num_weights = MD5_Int(&p);
            if (p.error)
                goto fail;
        }

        MD5_Expect(&p, "numtris");
        mesh->num_tris = MD5_Count(&p, MD5_MAX_TRIS);
        if (p.error)
            goto fail;
        mesh->indices = Z_Mallocz(sizeof(int) * 3 * max(mesh->num_tris, 1));

        for (int i = 0; i < mesh->num_tris; i++) {
            int index;

            MD5_Expect(&p, "tri");
            index = MD5_Int(&p);
            if (index < 0 || index >= mesh->num_tris) {
                Com_DPrintf("%s: triangle index %d out of range\n", mod_name, index);
                goto fail;
            }
            for (int j = 0; j < 3; j++) {
                int v = MD5_Int(&p);
                if (v < 0 || v >= mesh->num_verts) {
                    Com_DPrintf("%s: triangle %d references vertex %d\n", mod_name, index, v);
                    goto fail;
                }
                mesh->indices[index * 3 + j] = v;
            }
            if (p.error)
                goto fail;
        }

        MD5_Expect(&p, "numweights");
        mesh->num_weights = MD5_Count(&p, MD5_MAX_WEIGHTS);
        if (p.error)
            goto fail;
        mesh->weights = Z_Mallocz(sizeof(md5_weight_t) * max(mesh->num_weights, 1));

        for (int i = 0; i < mesh->num_weights; i++) {
            int index;

            MD5_Expect(&p, "weight");
            index = MD5_Int(&p);
            if (index < 0 || index >= mesh->num_weights) {
                Com_DPrintf("%s: weight index %d out of range\n", mod_name, index);
                goto fail;
            }
            mesh->weights[index].joint = MD5_Int(&p);
            mesh->weights[index].bias = MD5_Float(&p);
            MD5_ParseVector(&p, mesh->weights[index].pos);

            if (mesh->weights[index].joint < 0 || mesh->weights[index].joint >= num_joints) {
                Com_DPrintf("%s: weight %d references joint %d\n",
                            mod_name, index, mesh->weights[index].joint);
                goto fail;
            }
            if (mesh->weights[index].joint > max_weight_joint)
                max_weight_joint = mesh->weights[index].joint;
            if (p.error)
                goto fail;
        }

        MD5_Expect(&p, "}");
        if (p.error)
            goto fail;

        // Doom 3's own models: a corner both halves of a mirrored texture
        // share becomes two (MD5_SplitMirroredVerts)
        if (!Q_strncasecmp(mod_name, "doom3/", 6) || !Q_strncasecmp(mod_name, "d3xp/", 5)) {
            const int copies = MD5_SplitMirroredVerts(mesh);
            if (copies < 0)
                Com_DPrintf("%s: mesh %d (%s) too big to split its mirror line\n", mod_name, m, mesh->shader);
            else if (copies > 0)
                Com_DPrintf("%s: mesh %d (%s): %d corners on a mirror line split\n", mod_name, m, mesh->shader, copies);
        }

        total_verts += mesh->num_verts;
        total_tris += mesh->num_tris;
    }

    if (total_verts < 3 || total_tris < 1) {
        Com_DPrintf("%s: %d verts, %d tris\n", mod_name, total_verts, total_tris);
        ret = Q_ERR_TOO_FEW;
        goto fail;
    }

    // before anything is built from the bind pose: one its weights do not fit
    // is taken from the animation instead (mg3's rocket ogre)
    MD5_RebindFromAnim(iqmData, mod_name, meshes, num_meshes, num_joints, max_weight_joint);

    // pack into the iqm arrays
    iqmData->num_vertexes = total_verts;
    iqmData->num_triangles = total_tris;
    iqmData->num_meshes = num_meshes;
    iqmData->num_frames = 0;

    if (!(iqmData->meshes = MOD_Malloc(sizeof(iqm_mesh_t) * num_meshes)) ||
        !(iqmData->indices = MOD_Malloc(sizeof(uint32_t) * 3 * total_tris)) ||
        !(iqmData->positions = MOD_Malloc(sizeof(float) * 3 * total_verts)) ||
        !(iqmData->normals = MOD_Malloc(sizeof(float) * 3 * total_verts)) ||
        !(iqmData->texcoords = MOD_Malloc(sizeof(float) * 2 * total_verts)) ||
        !(iqmData->blend_indices = MOD_Malloc(4 * total_verts)) ||
        !(iqmData->blend_weights = MOD_Malloc(4 * total_verts))) {
        ret = Q_ERR(ENOMEM);
        goto fail;
    }
    memset(iqmData->normals, 0, sizeof(float) * 3 * total_verts);
    memset(iqmData->blend_indices, 0, 4 * total_verts);
    memset(iqmData->blend_weights, 0, 4 * total_verts);

    {
        int first_vertex = 0, first_triangle = 0;

        for (int m = 0; m < num_meshes; m++) {
            md5_mesh_t *mesh = &meshes[m];
            iqm_mesh_t *dst = &iqmData->meshes[m];

            memset(dst, 0, sizeof(*dst));
            Q_strlcpy(dst->name, mesh->shader, sizeof(dst->name));
            Q_strlcpy(dst->material, mesh->shader, sizeof(dst->material));
            dst->data = iqmData;
            dst->first_vertex = first_vertex;
            dst->num_vertexes = mesh->num_verts;
            dst->first_triangle = first_triangle;
            dst->num_triangles = mesh->num_tris;

            for (int i = 0; i < mesh->num_verts; i++) {
                const md5_vertex_t *v = &mesh->verts[i];
                float *pos = iqmData->positions + (first_vertex + i) * 3;
                float *tc = iqmData->texcoords + (first_vertex + i) * 2;
                byte *idx = iqmData->blend_indices + (first_vertex + i) * 4;
                byte *wgt = iqmData->blend_weights + (first_vertex + i) * 4;
                float best[MD5_MAX_INFLUENCES] = { 0 };
                int total, sum, largest;

                tc[0] = v->st[0];
                tc[1] = v->st[1];

                VectorClear(pos);

                if (v->first_weight < 0 || v->num_weights < 0 ||
                    v->first_weight + v->num_weights > mesh->num_weights) {
                    Com_DPrintf("%s: vertex %d has weights %d..%d of %d\n", mod_name, i,
                                v->first_weight, v->first_weight + v->num_weights,
                                mesh->num_weights);
                    goto fail;
                }

                for (int w = 0; w < v->num_weights; w++) {
                    const md5_weight_t *weight = &mesh->weights[v->first_weight + w];
                    vec3_t p;

                    // every weight of a vertex maps to the same model space
                    // point, so this sums to the bind position
                    MD5_TransformPoint(bindJoints + weight->joint * 12, weight->pos, p);
                    VectorMA(pos, weight->bias, p, pos);

                    // keep the MD5_MAX_INFLUENCES strongest
                    if (w < MD5_MAX_INFLUENCES) {
                        best[w] = weight->bias;
                        idx[w] = weight->joint;
                    } else {
                        int lowest = 0;
                        for (int k = 1; k < MD5_MAX_INFLUENCES; k++) {
                            if (best[k] < best[lowest])
                                lowest = k;
                        }
                        if (best[lowest] < weight->bias) {
                            best[lowest] = weight->bias;
                            idx[lowest] = weight->joint;
                        }
                    }
                }

                // quantize to bytes, renormalizing for any weights dropped
                // above, and give the rounding error to the largest one so
                // that the shader's weight_sum stays exactly 255
                total = 0;
                for (int k = 0; k < MD5_MAX_INFLUENCES; k++)
                    total += (int)(best[k] * 1024.0f);

                sum = 0;
                largest = 0;
                for (int k = 0; k < MD5_MAX_INFLUENCES; k++) {
                    int q = total > 0 ? (int)(best[k] * 1024.0f) * 255 / total : 0;
                    wgt[k] = (byte)q;
                    sum += q;
                    if (best[k] > best[largest])
                        largest = k;
                }
                if (sum == 0) {
                    // a vertex with no usable weights follows its first joint
                    wgt[0] = 255;
                } else if (sum < 255) {
                    wgt[largest] += (byte)(255 - sum);
                }
            }

            for (int i = 0; i < mesh->num_tris * 3; i++)
                iqmData->indices[first_triangle * 3 + i] = first_vertex + mesh->indices[i];

            // MD5 has no normals. Derive them from the bind pose with the same
            // handedness MOD_LoadMD2_RTX uses, so that the winding fix the
            // renderer applies afterwards leaves them facing outward.
            for (int t = 0; t < mesh->num_tris; t++) {
                const int *tri = mesh->indices + t * 3;
                const float *p0 = iqmData->positions + (first_vertex + tri[0]) * 3;
                const float *p1 = iqmData->positions + (first_vertex + tri[1]) * 3;
                const float *p2 = iqmData->positions + (first_vertex + tri[2]) * 3;
                vec3_t d1, d2, n;

                VectorSubtract(p1, p0, d1);
                VectorSubtract(p2, p0, d2);
                CrossProduct(d2, d1, n);
                VectorNormalize(n);

                for (int k = 0; k < 3; k++) {
                    float *dstn = iqmData->normals + (first_vertex + tri[k]) * 3;
                    VectorAdd(dstn, n, dstn);
                }
            }

            first_vertex += mesh->num_verts;
            first_triangle += mesh->num_tris;
        }

        // the accumulation above is per vertex INDEX, and a texture seam
        // splits one point into several of those, so this is where the
        // smoothing actually happens
        MD5_WeldSeamNormals(iqmData, total_verts);
    }

    // Doom 3's heads and shoulders, smoother (MD5_TessellateHeads): in the bind pose, before
    // the animation's bounds and the load scale and offset
    MD5_TessellateHumans(model, iqmData, mod_name);

    model->iqmData = iqmData;

    // animation is optional: without it the model still draws its bind pose
    if (MD5_LoadAnim(model, iqmData, mod_name, iqmData->jointNames, num_joints, max_weight_joint + 1))
        MD5_LoadScale(iqmData, mod_name, iqmData->jointNames, iqmData->num_joints);
    else
        Com_DPrintf("%s: no usable .md5anim, using bind pose\n", mod_name);
    // the animation may have cut the mesh's unused last joints (MD5_LoadAnim)
    num_joints = iqmData->num_joints;

    if (md5_load_scale != 1.0f)
        MD5_ApplyScale(iqmData, num_joints, md5_load_scale);
    if (md5_load_offset_set)
        MD5_ApplyOffset(iqmData, num_joints, md5_load_offset);

    // after the scale and offset, which move the poses
    MD5_SnapRiders(model, iqmData, num_joints);

    MD5_FreeMeshes(meshes, parsed_meshes);
    return Q_ERR_SUCCESS;

fail:
    MD5_FreeMeshes(meshes, parsed_meshes);
    model->iqmData = NULL;
    return ret;
}

/*
=================================================================

  skins

  Which image each skinnum of a .md5mesh draws. This used to live in
  the path tracer's loader (vkpt/models.c); it is here so that the GL
  and software renderers draw the same artwork from the same rules.
  Every renderer gets the same list of names: the RTX ones hand each
  to MAT_Find and inherit the classic material's tuning from
  md5_skin_t.inherit, GL and software hand it to IMG_Find.

=================================================================
*/

/*
=================
MD5_SkinPath

The rerelease re-unwrapped its skeletal meshes and ships new artwork for them
in an md5/ directory, so a skin cannot be taken from the .md2 path as written.
What the .md2 still owns is the skin LIST - its order is what entity->skinnum
indexes - so each entry is redirected into the md5/ directory beside it.

Which md5/ directory, though, is not always the model's own. A monster names a
skin in its own folder, so the two coincide. The player's third-person weapons
do not: players/male/md5/w_railgun.md5mesh takes its list from
players/male/w_railgun.md2, whose skin is models/weapons/g_rail/skin.pcx - and
that mesh is vertex-for-vertex the world railgun, so the artwork it wants is
the world model's, in models/weapons/g_rail/md5/. Redirecting into the MODEL's
directory instead looked for players/male/md5/skin.png, which does not exist,
and every held weapon rendered white.

So: try the skin's own md5/ directory first and fall back to the model's. The
stem is carried across either way - g_blast's skin is base.pcx, not skin.pcx.
=================
*/
static bool MD5_SkinExists(const char *path)
{
    char probe[MAX_QPATH];
    static const char *const exts[] = { "png", "tga", "jpg", "pcx" };

    for (int i = 0; i < q_countof(exts); i++) {
        Q_snprintf(probe, sizeof(probe), "%s.%s", path, exts[i]);
        if (FS_FileExists(probe))
            return true;
    }
    return false;
}

/*
=================
MD5_HeldWeaponSkin

The last few player-held weapons cannot be resolved by path at all. Some ship
no .md2 to take a skin list from (the rogue/xatrix guns were never in the 1997
game); the shotgun and the default weapon do have one, but it names
players/male/weapon.pcx - the low-detail texture the MD2 shared with the player
body, which has no md5-era equivalent.

Each of these meshes is vertex-for-vertex identical to a world weapon model
(verified by comparing vertex counts, triangle counts and UVs), so the artwork
they want is that model's. There is no rule that derives these names -
w_disrupt's counterpart is g_dist, w_grapple's is g_flareg - so the mapping is
written out. Keyed on basename, which is what makes it serve male, female and
cyborg alike.
=================
*/
static bool MD5_HeldWeaponSkin(const char *mod_name, char *buffer, size_t size)
{
    static const struct {
        const char *model;
        const char *skin;
    } held[] = {
        { "weapon",      "models/weapons/g_shotg/md5/skin"      },
        { "w_shotgun",   "models/weapons/g_shotg/md5/skin"      },
        { "w_chainfist", "models/weapons/g_chainf/md5/skin"     },
        { "w_disrupt",   "models/weapons/g_dist/md5/skin"       },
        { "w_etfrifle",  "models/weapons/g_etf_rifle/md5/skin"  },
        { "w_grapple",   "models/weapons/g_flareg/md5/base"     },
        { "w_plasma",    "models/weapons/g_beamer/md5/skin"     },
        { "w_plauncher", "models/weapons/g_plaunch/md5/proxskin" },
    };
    const char *slash;
    char name[MAX_QPATH];
    char *dot;

    // only ever applies to a model under players/<model>/md5/
    if (strncmp(mod_name, "players/", 8) || !strstr(mod_name, "/md5/"))
        return false;

    slash = strrchr(mod_name, '/');
    Q_strlcpy(name, slash ? slash + 1 : mod_name, sizeof(name));
    dot = strrchr(name, '.');
    if (dot)
        *dot = 0;

    for (int i = 0; i < q_countof(held); i++) {
        if (Q_stricmp(name, held[i].model))
            continue;
        if (!MD5_SkinExists(held[i].skin))
            break;
        Q_snprintf(buffer, size, "%s.png", held[i].skin);
        return true;
    }
    return false;
}

static void MD5_SkinPath(const char *base_path, const char *skin,
                         const char *mod_name, char *buffer, size_t size)
{
    const char *slash = strrchr(skin, '/');
    const char *stem = slash ? slash + 1 : skin;
    char name[MAX_QPATH];
    char candidate[MAX_QPATH];
    char *dot;

    Q_strlcpy(name, stem, sizeof(name));
    dot = strrchr(name, '.');
    if (dot)
        *dot = 0;

    // the md5/ directory belonging to the SKIN, which for a monster is the
    // same one the model lives in and for a held weapon is not
    if (slash) {
        size_t dirlen = (size_t)(slash - skin);

        if (dirlen < sizeof(candidate)) {
            memcpy(candidate, skin, dirlen);
            Q_snprintf(candidate + dirlen, sizeof(candidate) - dirlen,
                       "/md5/%s", name);

            if (MD5_SkinExists(candidate)) {
                Q_snprintf(buffer, size, "%s.png", candidate);
                return;
            }
        }
    }

    // a held weapon whose .md2 skin name points at nothing usable
    if (MD5_HeldWeaponSkin(mod_name, buffer, size))
        return;

    /* THE REMASTER MERGED THIS MODEL INTO ANOTHER ONE, so its artwork is
       filed under the other model's name.

       models/monsters/soldierh is the case, and it is the mirror image of
       MD5_AppendMergedSkins below. Xatrix shipped its three soldier variants
       as a separate model; the remaster folded them into the stock soldier and
       ships sold01..sold03_p in models/monsters/soldier/md5/ ONLY. This fork
       keeps the two models apart (see SP_monster_soldier_h), so it still asks
       for models/monsters/soldierh - and every probe above then looks under a
       soldierh/md5/ that the remaster does not ship, which is how the ripper,
       hypergun and LASERGUN soldiers render solid white for anyone whose
       rerelease artwork comes out of the pak rather than a hand-built tree.

       The stems are identical across the merge, so only the directory moves. */
    if (slash) {
        static const struct {
            const char *from;   // the model directory this fork asks for
            const char *to;     // where the remaster actually files the skins
        } merged_dirs[] = {
            { "models/monsters/soldierh", "models/monsters/soldier" },
        };
        size_t dirlen = (size_t)(slash - skin);

        for (int i = 0; i < q_countof(merged_dirs); i++) {
            if (dirlen != strlen(merged_dirs[i].from)
                || Q_stricmpn(skin, merged_dirs[i].from, dirlen))
                continue;

            Q_snprintf(candidate, sizeof(candidate), "%s/md5/%s",
                       merged_dirs[i].to, name);
            if (MD5_SkinExists(candidate)) {
                Q_snprintf(buffer, size, "%s.png", candidate);
                return;
            }
            break;
        }
    }

    // the MODEL's own md5/ directory, for a model whose .md2 names its skin
    // somewhere else entirely
    Q_snprintf(candidate, sizeof(candidate), "%s/%s", base_path, name);
    if (MD5_SkinExists(candidate)) {
        // MAT_Find truncates the extension anyway; the material system is what
        // decides which image file actually backs this name
        Q_snprintf(buffer, size, "%s.png", candidate);
        return;
    }

    /* NO md5-ERA OVERRIDE EXISTS FOR THIS SKIN, so fall back to the name the
       .md2 actually wrote - which is where the classic artwork is, normally
       inside pak0.pak.

       Every step above hunts for a re-unwrapped rerelease texture, and where
       the rerelease ships one it is unambiguously the right answer. Where it
       does not - the user mounted the geometry but not the artwork, or this
       model's md5/ directory simply holds no image under this stem - the old
       code still handed MAT_Find the md5/ path it had just failed to find, and
       a material with no base image renders PURE WHITE. That is the "white
       monsters" of the bug reports, and it is a regression against the .md2
       the MD5 replaced: the classic skin was on the search path the whole time.

       The UVs disagree, so a classic texture is not a perfect fit on a
       re-unwrapped mesh. It is still enormously better than white, it is what
       the model looked like before MD5 support existed, and it costs nothing
       when the rerelease artwork is present because this line is not reached.
       MAT_InheritScalars in the caller then inherits from this same name, which
       is a no-op rather than a conflict. */
    {
        char classic[MAX_QPATH];
        char *cdot;

        Q_strlcpy(classic, skin, sizeof(classic));
        cdot = strrchr(classic, '.');
        if (cdot && !strchr(cdot, '/'))
            *cdot = 0;

        if (MD5_SkinExists(classic)) {
            Q_strlcpy(buffer, skin, size);
            return;
        }
    }

    // nothing exists anywhere; name the md5/ path, so the material warning
    // points at the directory the artwork is supposed to live in
    Q_snprintf(buffer, size, "%s/%s.png", base_path, name);
}

/*
=================
MD5_LoneSkinInDir

Last resort when no .md2 skin list is readable and neither the model's own
stem nor the "skin" convention names an existing image.

monster_fixbot is why this exists. Its md5 dir holds exactly one skin and it
is called droid.png - the name comes from the .md2's skin list, and the retail
pak the .md2 lives in is not mounted here, so that list is unavailable. The
model then fell back to md5/skin.png, which does not exist, and rendered pure
white. Every other monster happens to call its lone skin "skin", which is why
only this one showed the fault.

A directory with exactly ONE candidate image has no ambiguity to resolve, so
take it. Sidecars (_n / _rough / _metallic / _glow) are not candidates. If
there is more than one, do nothing and let the caller fall through to the
convention - guessing between skins would be worse than the old behaviour.
=================
*/
static bool MD5_LoneSkinInDir(const char *base_path, char *buffer, size_t size)
{
    static const char *const sidecars[] = { "_n", "_rough", "_metallic", "_glow" };
    void **list;
    int  num_files = 0;
    int  found = 0;
    char stem[MAX_QPATH];

    list = FS_ListFiles(base_path, ".png;.tga;.jpg;.pcx", 0, &num_files);
    if (!list)
        return false;

    for (int i = 0; i < num_files; i++) {
        const char *file_name = list[i];
        char name[MAX_QPATH];
        char *dot;
        bool is_sidecar = false;

        Q_strlcpy(name, file_name, sizeof(name));
        dot = strrchr(name, '.');
        if (dot)
            *dot = 0;

        for (int s = 0; s < q_countof(sidecars); s++) {
            size_t nlen = strlen(name), slen = strlen(sidecars[s]);
            if (nlen > slen && !Q_stricmp(name + nlen - slen, sidecars[s])) {
                is_sidecar = true;
                break;
            }
        }
        if (is_sidecar)
            continue;

        found++;
        if (found > 1)
            break;

        Q_strlcpy(stem, name, sizeof(stem));
    }

    FS_FreeList(list);

    if (found != 1)
        return false;

    Q_snprintf(buffer, size, "%s/%s.png", base_path, stem);
    return true;
}

/*
=================
MD5_AppendMergedSkins

Skins the rerelease added to a model's list that the classic .md2 cannot name,
because the classic .md2 is the only one we can read.

models/monsters/soldier is the case, and it is a real defect rather than a
cosmetic one. Xatrix shipped its three soldier variants as a SEPARATE model,
models/monsters/soldierh - a pure reskin of the stock soldier, same 434
triangles - and the remaster MERGED them: its soldier/tris.md2 lists TWELVE
skins (the classic six, then sold01, sold01_p, sold02, sold02_p, sold03,
sold03_p) and its game code spawns the ripper, hypergun and lasergun soldiers
as skinnum 6, 8 and 10 on the one model.

This fork's game code goes the other way and keeps the two models apart - see
SP_monster_soldier_h in m_soldier.c - which is fine while WE are the server.
A rerelease DEMO is not: it replays the remaster's own entity states, so it
sends modelindex = soldier with skinnum 8. Nothing has six-to-eleven, so
get_mesh_material (main.c) fell back to materials[0], and every Xatrix soldier
in every shipped demo played back wearing skin_lt - the LIGHT soldier's
artwork, blue blaster and all.

The artwork is not missing. The remaster ships sold01..sold03_p right there in
the model's own md5/ directory. Only the LIST is short, because the only
models/monsters/soldier/tris.md2 on the search path is the 1997 one out of
baseq2/pak0.pak - the remaster ships no loose copy of its own twelve-skin file
for us to read.

So the extra names are written out, in the remaster's order, exactly as
MD5_HeldWeaponSkin above writes out the held-weapon skins: there is no rule
that derives them. (classic_skins) is what the 1997 list is expected to hold,
and a list of any other length is left alone - so if a twelve-skin .md2 ever
does turn up on the path, it wins and nothing is appended twice.
=================
*/
static int MD5_AppendMergedSkins(const char *base_path, md5_skin_t *skins, int numskins)
{
    static const struct {
        const char *md5_dir;        // the model's own md5/ directory
        int         classic_skins;  // how many names the 1997 .md2 carries
        const char *inherit_dir;    // where these skins' classic materials live
        const char *stems[6];
        // classic material to take tuning from, when it is not stems[j] itself
        const char *inherit_stems[6];
    } merged[] = {
        { "models/monsters/soldier/md5", 6, "models/monsters/soldierh",
          { "sold01", "sold01_p", "sold02", "sold02_p", "sold03", "sold03_p" } },
        // monster_gladb: the remaster's gladiatr.md2 lists skin2/pain2 after
        // the classic pair; the 1997 one in baseq2/pak0.pak stops at two
        { "models/monsters/gladiatr/md5", 2, "models/monsters/gladiatr",
          { "skin2", "pain2" } },
        // monster_guncmdr: skinnum 2 (cskin), 3 when hurt (cpain). The 1997
        // gunner.md2 stops at skin/pain, so the commander drew the plain
        // gunner skin. No classic cskin material exists; take the gunner's.
        { "models/monsters/gunner/md5", 2, "models/monsters/gunner",
          { "cskin", "cpain" }, { "skin", "pain" } },
    };

    for (int i = 0; i < q_countof(merged); i++) {
        if (Q_stricmp(base_path, merged[i].md5_dir))
            continue;
        if (numskins != merged[i].classic_skins)
            break;

        for (int j = 0; j < q_countof(merged[i].stems); j++) {
            char probe[MAX_QPATH];
            md5_skin_t *skin;

            if (!merged[i].stems[j] || numskins >= MAX_ALIAS_SKINS)
                break;

            Q_snprintf(probe, sizeof(probe), "%s/%s", base_path, merged[i].stems[j]);
            if (!MD5_SkinExists(probe))
                break;      // an incomplete set is not worth guessing through

            skin = &skins[numskins];
            Q_snprintf(skin->path, sizeof(skin->path), "%s.png", probe);

            // Same reason as the .md2's own skins below: take the classic
            // material's tuning, which lives under the soldierh path these
            // skins came from.
            Q_snprintf(skin->inherit, sizeof(skin->inherit), "%s/%s.pcx", merged[i].inherit_dir,
                       merged[i].inherit_stems[j] ? merged[i].inherit_stems[j] : merged[i].stems[j]);

            numskins++;
        }
        break;
    }

    return numskins;
}

/*
=================
MD5_LoadSkinsFromMD2

Reads the classic model's skin list so that skinnum keeps selecting the same
skin it always did. Returns 0 when the .md2 is unreadable, in which case the
caller uses a single default skin.
=================
*/
static int MD5_LoadSkinsFromMD2(const char *mod_name, const char *base_path, md5_skin_t *skins)
{
    char md2_path[MAX_QPATH];
    char skinname[MAX_QPATH];
    byte *rawdata = NULL;
    dmd2header_t header;
    const char *src_skin;
    const char *slash;
    size_t dirlen, namelen;
    int filelen, numskins = 0;

    // "<dir>/md5/tris.md5mesh" -> "<dir>/tris.md2"
    namelen = strlen(mod_name);
    if (namelen < 13 || Q_stricmp(mod_name + namelen - 8, ".md5mesh"))
        return 0;

    slash = strrchr(mod_name, '/');
    if (!slash || slash - mod_name < 4 || strncmp(slash - 4, "/md5", 4))
        return 0;

    dirlen = (size_t)(slash - mod_name) - 4 + 1;    // keep the '/' before "md5"
    if (dirlen + (namelen - 8 - (size_t)(slash + 1 - mod_name)) + 5 >= sizeof(md2_path))
        return 0;

    memcpy(md2_path, mod_name, dirlen);
    memcpy(md2_path + dirlen, slash + 1, namelen - 8 - (size_t)(slash + 1 - mod_name));
    strcpy(md2_path + dirlen + namelen - 8 - (size_t)(slash + 1 - mod_name), ".md2");

    filelen = FS_LoadFile(md2_path, (void **)&rawdata);
    if (!rawdata)
        return 0;

    if (filelen < (int)sizeof(header))
        goto done;

    LittleBlock(&header, rawdata, sizeof(header));

    if (MOD_ValidateMD2(&header, filelen))
        goto done;

    src_skin = (const char *)rawdata + header.ofs_skins;
    for (int i = 0; i < header.num_skins && i < MAX_ALIAS_SKINS; i++, src_skin += MD2_MAX_SKINNAME) {
        if (!Q_memccpy(skinname, src_skin, 0, sizeof(skinname)))
            break;

        FS_NormalizePath(skinname);
        MD5_SkinPath(base_path, skinname, mod_name, skins[numskins].path, sizeof(skins[numskins].path));

        // The re-unwrapped MD5 skins cannot use Q2RTX's hand-authored normal
        // and emissive maps, but the classic material's tuning is not tied to
        // a UV layout - without this the model renders at base_factor 1.0
        // against the 1.5-2.5 the classic skin asks for, i.e. darker than the
        // .md2 it replaces.
        Q_strlcpy(skins[numskins].inherit, skinname, sizeof(skins[numskins].inherit));

        numskins++;
    }

    // ...and the ones the remaster added to this model that the 1997 list
    // cannot name. Only reached when the .md2 above actually read.
    numskins = MD5_AppendMergedSkins(base_path, skins, numskins);

done:
    FS_FreeFile(rawdata);
    return numskins;
}

/*
=================
MD5_ResolveSkins

The skin list of the .md5mesh (mod_name): (skins) must hold MAX_ALIAS_SKINS.
Always at least one entry - a model with no readable .md2 to take the list
from gets a single default skin.
=================
*/
int MD5_ResolveSkins(const char *mod_name, md5_skin_t *skins)
{
    char base_path[MAX_QPATH];
    char default_skin[MAX_QPATH];
    int numskins;

    memset(skins, 0, sizeof(*skins) * MAX_ALIAS_SKINS);

    /* QUAKE 1's rerelease md5s sit beside the .mdl, in progs/, with no .md2
       to take a skin list from: skin N is <model>_<NN>_00.lmp, the first
       frame of the .mdl's skin N (model_q1.c chose the md5 knowing it has as
       many as the .mdl). The name keeps the game's "id1/<episode>/", so an
       add-on's own skin wins on its maps; images.c reads the .lmp. */
    if (!strstr(mod_name, "/md5/")
        && (!Q_strncasecmp(mod_name, "id1/", 4) || !Q_strncasecmp(mod_name, "progs/", 6))) {
        char stem[MAX_QPATH];

        COM_StripExtension(stem, mod_name, sizeof(stem));
        for (numskins = 0; numskins < MAX_ALIAS_SKINS; numskins++) {
            if (Q_snprintf(skins[numskins].path, sizeof(skins[numskins].path), "%s_%02d_00.lmp",
                           stem, numskins) >= sizeof(skins[numskins].path))
                break;
            if (!FS_FileExists(skins[numskins].path))
                break;
        }
        if (numskins < MAX_ALIAS_SKINS)
            skins[numskins].path[0] = 0;
        if (!numskins) {
            Q_snprintf(skins[0].path, sizeof(skins[0].path), "%s_00_00.lmp", stem);
            numskins = 1;
        }
        return numskins;
    }

    COM_FilePath(mod_name, base_path, sizeof(base_path));

    numskins = MD5_LoadSkinsFromMD2(mod_name, base_path, skins);
    if (numskins)
        return numskins;

    // No readable .md2 to take the list from. The rerelease usually names
    // the lone skin of such a model "skin", but not always - the carried
    // CTF flags are players/male/md5/flag1.md5mesh + flag1.png - so try
    // the model's own name before falling back to that convention.
    const char *slash = strrchr(mod_name, '/');
    const char *stem = slash ? slash + 1 : mod_name;
    char name[MAX_QPATH], probe_path[MAX_QPATH];
    char *dot;

    Q_strlcpy(name, stem, sizeof(name));
    dot = strrchr(name, '.');
    if (dot)
        *dot = 0;

    Q_snprintf(probe_path, sizeof(probe_path), "%s/%s", base_path, name);

    /* (base_path) is "<dir>/md5"; (classic_path) is the "<dir>" beside it,
       which is where a .pcx out of pak0.pak lives. Same rule as
       MD5_SkinPath: an md5-era override wins, and when there is none the
       classic artwork is used rather than a name that resolves to nothing
       and renders white. */
    char classic_path[MAX_QPATH];
    char *md5_slash;

    Q_strlcpy(classic_path, base_path, sizeof(classic_path));
    md5_slash = strrchr(classic_path, '/');
    if (md5_slash && !Q_stricmp(md5_slash, "/md5"))
        *md5_slash = 0;
    else
        classic_path[0] = 0;

    if (MD5_SkinExists(probe_path))
        Q_snprintf(default_skin, sizeof(default_skin), "%s.png", probe_path);
    else if (!MD5_HeldWeaponSkin(mod_name, default_skin, sizeof(default_skin))
             && !MD5_LoneSkinInDir(base_path, default_skin, sizeof(default_skin)))
    {
        char classic_probe[MAX_QPATH];

        // the classic model's own stem, then the "skin" convention, then
        // a directory that holds exactly one image - all beside the .md2
        if (classic_path[0]
            && (Q_snprintf(classic_probe, sizeof(classic_probe), "%s/%s", classic_path, name),
                MD5_SkinExists(classic_probe)))
            Q_snprintf(default_skin, sizeof(default_skin), "%s.pcx", classic_probe);
        else if (classic_path[0]
                 && (Q_snprintf(classic_probe, sizeof(classic_probe), "%s/skin", classic_path),
                     MD5_SkinExists(classic_probe)))
            Q_snprintf(default_skin, sizeof(default_skin), "%s.pcx", classic_probe);
        else if (!classic_path[0]
                 || !MD5_LoneSkinInDir(classic_path, default_skin, sizeof(default_skin)))
            Q_snprintf(default_skin, sizeof(default_skin), "%s/skin.png", base_path);
    }

    Q_strlcpy(skins[0].path, default_skin, sizeof(skins[0].path));
    return 1;
}

/*
=================
MD5_FrameBounds

From the .md5anim's own per-frame bounds. Without them, the bind pose padded
by half its size on every side, which a walk or a death fall stays inside.
=================
*/
void MD5_FrameBounds(const iqm_model_t *model, int frame, vec3_t mins, vec3_t maxs)
{
    if (model->bounds && frame >= 0 && frame < (int)model->num_frames) {
        VectorCopy(model->bounds + frame * 6, mins);
        VectorCopy(model->bounds + frame * 6 + 3, maxs);
        return;
    }

    ClearBounds(mins, maxs);
    for (uint32_t v = 0; v < model->num_vertexes; v++)
        AddPointToBounds(model->positions + v * 3, mins, maxs);

    for (int i = 0; i < 3; i++) {
        float pad = (maxs[i] - mins[i]) * 0.5f;
        mins[i] -= pad;
        maxs[i] += pad;
    }
}

/*
=================
MD5_SkinVertices

CPU skinning, for the renderers with no skinning shader (GL and software): the
same blend instance_geometry.comp does, from the bone matrices
R_ComputeIQMTransforms makes (3x4, row major). A model with no animation, or
a vertex with no weights, keeps its bind pose.
=================
*/
void MD5_SkinVertices(const iqm_model_t *model, const float *pose_matrices,
                      uint32_t first_vertex, uint32_t num_vertexes,
                      float *positions, float *normals)
{
    const float *src_pos = model->positions + first_vertex * 3;
    const float *src_nrm = model->normals + first_vertex * 3;
    const byte  *src_idx = model->blend_indices + first_vertex * 4;
    const byte  *src_wgt = model->blend_weights + first_vertex * 4;

    for (uint32_t v = 0; v < num_vertexes; v++) {
        const float *p = src_pos + v * 3;
        const float *n = src_nrm + v * 3;
        float *out_p = positions + v * 3;
        float m[12] = { 0 };
        float sum = 0;

        if (pose_matrices) {
            for (int k = 0; k < 4; k++) {
                const byte *idx = src_idx + v * 4;
                const byte *wgt = src_wgt + v * 4;
                const float *bone;
                float w;

                if (!wgt[k] || idx[k] >= model->num_poses)
                    continue;
                w = wgt[k];
                bone = pose_matrices + idx[k] * 12;
                for (int j = 0; j < 12; j++)
                    m[j] += bone[j] * w;
                sum += w;
            }
        }

        if (sum <= 0) {
            VectorCopy(p, out_p);
            if (normals)
                VectorCopy(n, normals + v * 3);
            continue;
        }

        sum = 1.0f / sum;
        for (int r = 0; r < 3; r++)
            out_p[r] = (m[r * 4 + 0] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3]) * sum;

        if (normals) {
            float *out_n = normals + v * 3;

            for (int r = 0; r < 3; r++)
                out_n[r] = m[r * 4 + 0] * n[0] + m[r * 4 + 1] * n[1] + m[r * 4 + 2] * n[2];
            // a joint scaled to nothing (.md5scale) leaves no direction at all
            if (!VectorNormalize(out_n))
                VectorCopy(n, out_n);
        }
    }
}
