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

#ifndef D3MODEL_H
#define D3MODEL_H

//
// d3model.c -- Doom 3's static models: LightWave .lwo (LWO2), 3ds Max .ase, and
// an .md5mesh in its bind pose
//
// Written from the file formats, not from Doom 3's source. A model is read
// into triangles in Doom 3's space (z up), each with a UV and a normal per
// corner and the name of its Doom 3 material, wound as the .proc's are: the
// face's normal is (v2 - v0) x (v1 - v0).
//

typedef struct {
    vec3_t  xyz;
    vec2_t  st;
    vec3_t  normal;
} d3mvert_t;

typedef struct {
    d3mvert_t   v[3];
    int         material;           // index into materials
} d3mtri_t;

typedef struct {
    int         numtris;
    d3mtri_t    *tris;
    int         nummaterials;
    char        **materials;        // lower case: "models/mapobjects/doors/mcitydoor"
    vec3_t      mins, maxs;
} d3mesh_t;

// (path) as the filesystem names it: "doom3/models/.../x.lwo". False if it is
// missing or not a format read here.
bool D3Model_Load(const char *path, d3mesh_t *out);
void D3Model_Free(d3mesh_t *mesh);
void D3Model_Init(void);            // d3model_normals

#endif // D3MODEL_H
