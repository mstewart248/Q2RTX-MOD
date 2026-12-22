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
// d3material.c -- reading Doom 3's materials/*.mtr (see d3material.h)
//
// Written from the file format, not from Doom 3's source.
//
// A script holds declarations: "<name> { ... }" is a material ("material
// <name> { ... }" also), "table <name> { ... }" a table of numbers that
// expressions index. A material's body has keywords - diffusemap <image>,
// bumpmap, specularmap, translucent, twoSided... - and stages in braces, each
// drawing one image some way ("blend add", "blend filter", or the GL blend
// factors). An image is a path or a program of images: heightmap(<image>, 4),
// addnormals(<image>, <image>). Numbers may be expressions of time, the
// entity's parms and tables.
//
// The scripts are indexed once per game, and a material parsed the first time
// it is asked for. "First defined wins" between scripts, in name order; a
// Resurrection of Evil script of the same path as base's replaces it
// (FS_Doom3ListFiles lists d3xp's copy).
//
#include "shared/shared.h"
#include "common/cmd.h"
#include "common/common.h"
#include "common/cvar.h"
#include "common/d3material.h"
#include "common/files.h"
#include "common/utils.h"
#include "common/zone.h"
#include "system/system.h"
#include <float.h>

#define D3M_HASH        8192
#define D3M_TABLE_HASH  256
#define D3M_PROG_HASH   1024
#define D3M_TEXT        512     // an image's text: a path or a whole program

/*
===============================================================================

STORAGE

===============================================================================
*/

typedef struct d3decl_s {
    struct d3decl_s *next;
    const char      *body, *end;    // its "{" to just past its "}"
    char            name[1];
} d3decl_t;

typedef struct d3table_s {
    struct d3table_s *next;
    float           average;
    bool            snap;           // no blending between entries
    bool            clamp;          // past the ends holds the end, rather than wrapping
    int             count;
    float           *values;        // count of them, in the same allocation
    char            name[1];
} d3table_t;

typedef struct d3cached_s {
    struct d3cached_s *next;
    d3material_t    m;
} d3cached_t;

typedef struct d3prog_s {
    struct d3prog_s *next;
    unsigned        id;
    char            text[1];        // "<game>|<program>"
} d3prog_t;

typedef struct {
    bool        loaded;
    char        **texts;
    int         numtexts;
    int         numdecls, numtables;
    d3decl_t    *decls[D3M_HASH];
    d3table_t   *tables[D3M_TABLE_HASH];
    // skins/*.skin, read when a skin is first asked for (D3Material_Skin)
    bool        skinsloaded;
    char        **skintexts;
    int         numskintexts;
} d3scripts_t;

static d3scripts_t  d3_scripts[3];          // [1] Doom 3, [2] Resurrection of Evil
static d3cached_t   *d3_cache[D3M_HASH];
static d3prog_t     *d3_progs[D3M_PROG_HASH];

static const char *game_prefix(int game)
{
    return game == 2 ? "d3xp" : "doom3";
}

// "doom3/<rest>" -> 1, "d3xp/<rest>" -> 2, else 0
static int name_game(const char *name, const char **rest)
{
    if (!Q_strncasecmp(name, "doom3/", 6)) {
        *rest = name + 6;
        return 1;
    }
    if (!Q_strncasecmp(name, "d3xp/", 5)) {
        *rest = name + 5;
        return 2;
    }
    return 0;
}

static void canonical_name(char *s)
{
    for (; *s; s++) {
        if (*s == '\\')
            *s = '/';
        else
            *s = Q_tolower(*s);
    }
}

static unsigned hash_text(const char *s)
{
    unsigned h = 2166136261u;
    for (; *s; s++) {
        h ^= (byte)*s;
        h *= 16777619u;
    }
    return h;
}

/*
===============================================================================

TEXT

Tokens: "strings"; names, which run on through / \ . : so that a path is one
(textures/base_wall/lfwall13f3_s.tga); numbers; and punctuation, the two-
character operators (<= >= == != && ||) as one token. Line and block comments.

===============================================================================
*/

enum { TK_NONE, TK_NAME, TK_NUMBER, TK_STRING, TK_PUNCT };

typedef struct {
    const char  *p, *end;
    int         type;
    bool        newline;        // a line ended before this token
    float       number;
    char        tok[D3M_TEXT];
} mlex_t;

static inline bool name_start(int c)
{
    return Q_isalpha(c) || c == '_' || c == '$';
}

static inline bool name_char(int c)
{
    return Q_isalnum(c) || c == '_' || c == '$' || c == '/' || c == '\\' || c == '.' || c == ':';
}

static void mlex_skip(mlex_t *x)
{
    x->newline = false;
    while (x->p < x->end) {
        int c = (byte)*x->p;
        if (c == '\n') {
            x->newline = true;
            x->p++;
        } else if (c <= ' ') {
            x->p++;
        } else if (c == '/' && x->p + 1 < x->end && x->p[1] == '/') {
            while (x->p < x->end && *x->p != '\n')
                x->p++;
        } else if (c == '/' && x->p + 1 < x->end && x->p[1] == '*') {
            x->p += 2;
            while (x->p + 1 < x->end && !(x->p[0] == '*' && x->p[1] == '/')) {
                if (*x->p == '\n')
                    x->newline = true;
                x->p++;
            }
            x->p = (x->p + 2 <= x->end) ? x->p + 2 : x->end;
        } else {
            break;
        }
    }
}

static void mlex_name(mlex_t *x, size_t n)
{
    while (x->p < x->end && name_char((byte)*x->p)) {
        if (x->p[0] == '/' && x->p + 1 < x->end && (x->p[1] == '/' || x->p[1] == '*'))
            break;
        if (n + 1 < sizeof(x->tok))
            x->tok[n++] = *x->p;
        x->p++;
    }
    x->tok[n] = 0;
    x->type = TK_NAME;
}

static bool mlex_next(mlex_t *x)
{
    size_t n = 0;

    mlex_skip(x);
    x->tok[0] = 0;
    x->type = TK_NONE;
    if (x->p >= x->end)
        return false;

    int c = (byte)*x->p;
    if (c == '"') {
        x->p++;
        while (x->p < x->end && *x->p != '"' && *x->p != '\n') {
            if (n + 1 < sizeof(x->tok))
                x->tok[n++] = *x->p;
            x->p++;
        }
        if (x->p < x->end && *x->p == '"')
            x->p++;
        x->tok[n] = 0;
        x->type = TK_STRING;
    } else if (Q_isdigit(c) || (c == '.' && x->p + 1 < x->end && Q_isdigit(x->p[1]))) {
        const char *start = x->p;
        while (x->p < x->end && (Q_isdigit(*x->p) || *x->p == '.'))
            x->p++;
        if (x->p < x->end && name_start((byte)*x->p)) {
            // "2d..." - a name after all
            x->p = start;
            mlex_name(x, 0);
            return true;
        }
        n = min((size_t)(x->p - start), sizeof(x->tok) - 1);
        memcpy(x->tok, start, n);
        x->tok[n] = 0;
        x->number = (float)atof(x->tok);
        x->type = TK_NUMBER;
    } else if (name_start(c)) {
        mlex_name(x, 0);
    } else {
        x->tok[n++] = (char)c;
        x->p++;
        if (x->p < x->end) {
            int d = (byte)*x->p;
            if ((d == '=' && strchr("<>=!", c)) || (c == '&' && d == '&') || (c == '|' && d == '|')) {
                x->tok[n++] = (char)d;
                x->p++;
            }
        }
        x->tok[n] = 0;
        x->type = TK_PUNCT;
    }
    return true;
}

static bool mlex_peek(const mlex_t *x, mlex_t *out)
{
    *out = *x;
    return mlex_next(out);
}

static bool mlex_is(const mlex_t *x, const char *punct)
{
    return x->type == TK_PUNCT && !strcmp(x->tok, punct);
}

// the next token, when it is (punct)
static bool mlex_accept(mlex_t *x, const char *punct)
{
    mlex_t peek;
    if (mlex_peek(x, &peek) && mlex_is(&peek, punct)) {
        *x = peek;
        return true;
    }
    return false;
}

static void mlex_skip_line(mlex_t *x)
{
    while (x->p < x->end && *x->p != '\n')
        x->p++;
}

// past the "}" closing a "{" just read
static void mlex_skip_braced(mlex_t *x)
{
    int depth = 1;
    while (depth > 0 && mlex_next(x)) {
        if (mlex_is(x, "{"))
            depth++;
        else if (mlex_is(x, "}"))
            depth--;
    }
}

// the keyword just read, lower case
static const char *mlex_word(mlex_t *x)
{
    Q_strlwr(x->tok);
    return x->tok;
}

/*
===============================================================================

EXPRESSIONS

Evaluated once, for the still picture: the entity's colour parms (0-2) and
alpha (3) are 1 and the rest 0 - a world surface's parms - time is 0, and a
table stands for its average. Whether one moved is flagged.

And LIVE (D3Material_Level), for a flicker: at a time, with an entity's
parms, the tables looked up - an index of 0..1 runs across the whole table,
blended between entries unless "snap", wrapping unless "clamp". A sound's
level is the one given (D3Material_LevelSound: the light's sound, as the
engine hears it), else a steady 0.75.

===============================================================================
*/

#define EX_DYNAMIC  1       // time, a table, a sound, a global
#define EX_PARM     2       // the entity's colour, parm0-2

// THE MODE (D3_MODE) a material is being parsed in: what a still "parm7" reads
// (D3Material_Find sets it around parse_material), and whether one did
static float    parse_mode;
static bool     parse_read_mode;
// THE POWER (client/doom3.c): the game's global shader parms now; read as 1
// while a material's peak is measured (D3Material_LevelStats)
static float    globals_now[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
static bool     globals_full;
// A CROSS-FADE'S SECOND LOOK (D3_FADED): the copy being parsed takes the
// second bumpmap, diffusemap and specularmap of each (take_stage)
static bool     parse_faded;

typedef struct {
    d3scripts_t *s;
    mlex_t      *x;
    int         flags;
    bool        live;
    float       time;
    const float *parms;     // live: 12 of them, NULL = a world surface's
    float       sound;      // live: what "sound" reads
} expr_t;

static const d3table_t *find_table(const d3scripts_t *s, const char *name)
{
    unsigned h = Com_HashString(name, D3M_TABLE_HASH);
    for (const d3table_t *t = s->tables[h]; t; t = t->next)
        if (!strcmp(t->name, name))
            return t;
    return NULL;
}

static float table_average(const d3scripts_t *s, const char *name)
{
    const d3table_t *t = find_table(s, name);
    return t ? t->average : 1;
}

static float table_lookup(const d3scripts_t *s, const char *name, float index)
{
    const d3table_t *t = find_table(s, name);
    if (!t || t->count < 1)
        return 1;

    const int n = t->count;
    float pos = index * n;
    if (t->clamp) {
        pos = pos < 0 ? 0 : pos > n - 1 ? (float)(n - 1) : pos;
    } else {
        pos = fmodf(pos, (float)n);
        if (pos < 0)
            pos += n;
    }
    int i = (int)pos;
    if (i >= n)
        i = n - 1;
    if (t->snap)
        return t->values[i];
    int j = i + 1;
    if (j >= n)
        j = t->clamp ? n - 1 : 0;
    float f = pos - i;
    return t->values[i] * (1 - f) + t->values[j] * f;
}

static float expr_parse(expr_t *e, int minprec);

static float expr_term(expr_t *e)
{
    mlex_t *x = e->x;

    if (!mlex_next(x))
        return 0;

    if (x->type == TK_NUMBER)
        return x->number;

    if (x->type == TK_PUNCT) {
        if (mlex_is(x, "(")) {
            float v = expr_parse(e, 0);
            mlex_accept(x, ")");
            return v;
        }
        if (mlex_is(x, "-"))
            return -expr_term(e);
        if (mlex_is(x, "!"))
            return expr_term(e) == 0 ? 1.0f : 0.0f;
        return 0;
    }

    if (x->type == TK_NAME) {
        char name[MAX_QPATH];
        Q_strlcpy(name, x->tok, sizeof(name));
        canonical_name(name);

        // a table, indexed
        if (mlex_accept(x, "[")) {
            float index = expr_parse(e, 0);
            mlex_accept(x, "]");
            e->flags |= EX_DYNAMIC;
            return e->live ? table_lookup(e->s, name, index) : table_average(e->s, name);
        }
        if (!strcmp(name, "time")) {
            e->flags |= EX_DYNAMIC;
            return e->live ? e->time : 0;
        }
        if (!strcmp(name, "sound")) {
            e->flags |= EX_DYNAMIC;
            return e->live ? e->sound : 0;
        }
        if (!strncmp(name, "parm", 4) && Q_isdigit(name[4])) {
            int n = atoi(name + 4);
            if (n < 3)
                e->flags |= EX_PARM;
            if (n == 7) {
                // the entity's mode (D3_MODE): the one the copy being parsed
                // is drawn in
                parse_read_mode = true;
                if (!e->live)
                    return parse_mode;
            }
            if (e->live && e->parms && n < 12)
                return e->parms[n];
            return n < 4 ? 1.0f : 0.0f;
        }
        if (!strncmp(name, "global", 6) && Q_isdigit(name[6])) {
            e->flags |= EX_DYNAMIC;
            // it was 0, still and live: a lamp lit by it had no peak, so its
            // level was never asked for and it stood at full
            const int n = atoi(name + 6);
            return e->live && !globals_full && n < q_countof(globals_now) ? globals_now[n] : 1.0f;
        }
        if (!strcmp(name, "fragmentprograms"))
            return 1;
        return 0;
    }

    return 0;
}

static int binop_prec(const mlex_t *x)
{
    static const struct { const char *op; int prec; } ops[] = {
        { "||", 1 }, { "&&", 2 },
        { "==", 3 }, { "!=", 3 },
        { "<", 4 }, { ">", 4 }, { "<=", 4 }, { ">=", 4 },
        { "+", 5 }, { "-", 5 },
        { "*", 6 }, { "/", 6 }, { "%", 6 },
    };
    if (x->type != TK_PUNCT)
        return 0;
    for (int i = 0; i < q_countof(ops); i++)
        if (!strcmp(x->tok, ops[i].op))
            return ops[i].prec;
    return 0;
}

static float expr_parse(expr_t *e, int minprec)
{
    float lhs = expr_term(e);

    for (;;) {
        mlex_t peek;
        if (!mlex_peek(e->x, &peek))
            break;
        int prec = binop_prec(&peek);
        if (!prec || prec <= minprec)
            break;
        *e->x = peek;

        char op[4];
        Q_strlcpy(op, peek.tok, sizeof(op));
        float rhs = expr_parse(e, prec);

        if (!strcmp(op, "||"))      lhs = (lhs != 0 || rhs != 0);
        else if (!strcmp(op, "&&")) lhs = (lhs != 0 && rhs != 0);
        else if (!strcmp(op, "==")) lhs = (lhs == rhs);
        else if (!strcmp(op, "!=")) lhs = (lhs != rhs);
        else if (!strcmp(op, "<"))  lhs = (lhs < rhs);
        else if (!strcmp(op, ">"))  lhs = (lhs > rhs);
        else if (!strcmp(op, "<=")) lhs = (lhs <= rhs);
        else if (!strcmp(op, ">=")) lhs = (lhs >= rhs);
        else if (!strcmp(op, "+"))  lhs = lhs + rhs;
        else if (!strcmp(op, "-"))  lhs = lhs - rhs;
        else if (!strcmp(op, "*"))  lhs = lhs * rhs;
        else if (!strcmp(op, "/"))  lhs = rhs != 0 ? lhs / rhs : 0;
        else if (!strcmp(op, "%"))  lhs = rhs != 0 ? fmodf(lhs, rhs) : 0;
    }
    return lhs;
}

static float parse_expr(d3scripts_t *s, mlex_t *x, int *flags)
{
    expr_t e = { s, x, 0, false, 0, NULL, 0.75f };
    float v = expr_parse(&e, 0);
    if (flags)
        *flags |= e.flags;
    return v;
}

// parse_expr, keeping the text it read in (text) for D3Material_Level
static float parse_expr_text(d3scripts_t *s, mlex_t *x, int *flags, char *text, size_t size)
{
    const char *start = x->p;
    float v = parse_expr(s, x, flags);
    size_t len = (size_t)(x->p - start);
    if (text && size) {
        if (len >= size)
            len = size - 1;     // too long to keep: cut, and so read as far as it goes
        memcpy(text, start, len);
        text[len] = 0;
    }
    return v;
}

// (text), an expression parse_expr_text kept, at (time) with a world surface's
// parms (1 1 1 1, then 0), its tables looked up for real
static float eval_text_at(d3scripts_t *s, const char *text, float time)
{
    mlex_t x;
    memset(&x, 0, sizeof(x));
    x.p = text;
    x.end = x.p + strlen(x.p);
    expr_t e = { s, &x, 0, true, time, NULL, 0.75f };
    return expr_parse(&e, 0);
}

// how fast (text) grows a second when it grows steadily ("time * .05"); 0 for
// one that does not (a sinTable sway), which is left still
static float steady_rate(d3scripts_t *s, const char *text)
{
    const float v0 = eval_text_at(s, text, 0), v1 = eval_text_at(s, text, 1);
    const float v2 = eval_text_at(s, text, 2), v5 = eval_text_at(s, text, 5);
    const float rate = v1 - v0;

    if (fabsf((v2 - v1) - rate) > 1e-4f + 1e-3f * fabsf(rate) ||
        fabsf((v5 - v0) - 5 * rate) > 1e-4f + 5e-3f * fabsf(rate))
        return 0;
    return rate;
}

/*
===============================================================================

IMAGES

An image is read as its text - a path without its extension, or a program
"name(arg,arg)" whose arguments are images or numbers - lower case, no
spaces. image_for turns that into a name the renderer loads.

===============================================================================
*/

static bool parse_image_text(mlex_t *x, char *out, size_t size)
{
    char word[D3M_TEXT];
    mlex_t peek;

    if (!mlex_next(x) || (x->type != TK_NAME && x->type != TK_STRING))
        return false;
    Q_strlcpy(word, x->tok, sizeof(word));
    canonical_name(word);

    if (x->type == TK_NAME && mlex_peek(x, &peek) && mlex_is(&peek, "(")) {
        *x = peek;
        Q_strlcat(out, word, size);
        Q_strlcat(out, "(", size);
        for (;;) {
            if (!mlex_peek(x, &peek))
                return false;
            if (peek.type == TK_NUMBER || mlex_is(&peek, "-")) {
                bool neg = mlex_is(&peek, "-");
                *x = peek;
                if (neg && !mlex_next(x))
                    return false;
                Q_strlcat(out, va("%s%g", neg ? "-" : "", x->number), size);
            } else if (!parse_image_text(x, out, size)) {
                return false;
            }
            if (!mlex_next(x))
                return false;
            if (mlex_is(x, ")"))
                break;
            if (!mlex_is(x, ","))
                return false;
            Q_strlcat(out, ",", size);
        }
        Q_strlcat(out, ")", size);
        return true;
    }

    // a path: without its extension, as Doom 3 looks for it
    char *slash = strrchr(word, '/');
    char *dot = strrchr(slash ? slash : word, '.');
    if (dot)
        *dot = 0;
    Q_strlcat(out, word, size);
    return true;
}

static void register_program(int game, const char *text, char *out, size_t size)
{
    char full[D3M_TEXT + 16];
    Q_concat(full, sizeof(full), game_prefix(game), "|", text);

    unsigned id = hash_text(full);
    for (;;) {
        d3prog_t *p;
        for (p = d3_progs[id % D3M_PROG_HASH]; p; p = p->next)
            if (p->id == id)
                break;
        if (!p) {
            size_t len = strlen(full);
            p = Z_Malloc(sizeof(*p) + len);
            p->id = id;
            memcpy(p->text, full, len + 1);
            p->next = d3_progs[id % D3M_PROG_HASH];
            d3_progs[id % D3M_PROG_HASH] = p;
            break;
        }
        if (!strcmp(p->text, full))
            break;
        id++;   // two programs, one hash: the next number
    }
    Q_snprintf(out, size, "d3prog/%08x.tga", id);
}

// the renderer's name for an image's text: "<game>/<path>.tga", or a program's
static void image_for(int game, const char *text, char *out, size_t size)
{
    out[0] = 0;
    if (!text[0])
        return;
    if (!strchr(text, '(')) {
        // _white, _black, _flat, _default, _currentRender...: made, not read
        if (text[0] == '_' || text[0] == '$')
            return;
        if (Q_concat(out, size, game_prefix(game), "/", text, ".tga") < size)
            return;
    }
    register_program(game, text, out, size);
}

bool D3Material_ImageProgram(const char *name, char *out, size_t size)
{
    if (Q_strncasecmp(name, "d3prog/", 7))
        return false;
    unsigned id = (unsigned)strtoul(name + 7, NULL, 16);
    for (const d3prog_t *p = d3_progs[id % D3M_PROG_HASH]; p; p = p->next) {
        if (p->id == id) {
            Q_strlcpy(out, p->text, size);
            return true;
        }
    }
    return false;
}

/*
===============================================================================

MATERIALS

===============================================================================
*/

enum {
    SK_OPAQUE,          // no blend: replaces what is there
    SK_DIFFUSE,
    SK_BUMP,
    SK_SPECULAR,
    SK_ADD,             // adds light: a glow
    SK_BLEND,           // alpha-blended over
    SK_FILTER,          // multiplies: darkens
    SK_INVISIBLE,       // gl_zero, gl_one / "none": draws nothing
    SK_OTHER
};

typedef struct {
    int     kind;
    char    image[D3M_TEXT];
    bool    not_2d;         // a cube map, video, render, program: no plain image
    bool    masked;         // maskColor: writes no colour
    bool    off;            // "if" says never
    char    cond[D3M_MAX_EXPR];     // an "if" that changes: its text (d3material_t.draw_if)
    bool    dynamic;
    bool    colored;
    bool    sky;
    bool    mirror;
    bool    cube;           // cubeMap / cameraCubeMap
    bool    camera;         // cameraCubeMap: the faces are named _forward ... _down
    char    cube_image[D3M_TEXT];   // the cube map's name, "env/cloudy"
    bool    reflect;        // texgen reflect
    int     color_flags;
    vec3_t  color;
    char    expr[3][D3M_MAX_EXPR];  // red, green, blue as written ("" = 1)
    float   alpha_test;
    float   center_scale[2];        // centerScale, 1 1 = none
    bool    invert;                 // gl_zero, gl_one_minus_src_color: multiplies by 1 - the image
    float   scale[2];               // scale su, sv (still), 1 1 = none: the image as laid (d3uvscale)
    float   rotate_rate;            // rotate: turns a second, a world surface's parms; 0 = still
    float   scroll_rate[2];         // translate: picture widths a second; 0 0 = still
    // A GLOW THAT TURNS OR GROWS (d3material_t.glow_stages): its texture-matrix
    // keywords as written; moves, that one changes over time; moves_cut, that
    // one was too many or too long to keep (then it is not taken as moving)
    int     num_moves;
    d3move_t moves[D3M_MOVE_OPS];
    bool    moves_dynamic;
    bool    moves_cut;
    bool    clamp;                  // clamp / zeroClamp / alphaZeroClamp
    // THE BURN AWAY (d3material_t.burn_image): an "if" that reads parm7 (a
    // body's time of death), its alphaTest "A + B * (time - parm7)" - A, and
    // B a second
    bool    if_parm7;
    bool    burn;
    float   burn_at0, burn_rate;
} d3stage_t;

static int gl_blend_kind(const char *src, const char *dst)
{
#define IS(a, b) (!strcmp(src, a) && !strcmp(dst, b))
    if (IS("gl_one", "gl_one") || IS("gl_src_alpha", "gl_one"))
        return SK_ADD;
    if (IS("gl_zero", "gl_one"))
        return SK_INVISIBLE;
    if (IS("gl_one", "gl_zero"))
        return SK_OPAQUE;
    if (IS("gl_dst_color", "gl_zero") || IS("gl_zero", "gl_src_color") || IS("gl_dst_color", "gl_src_color") ||
        IS("gl_zero", "gl_one_minus_src_color"))
        return SK_FILTER;
    if (IS("gl_src_alpha", "gl_one_minus_src_alpha") || IS("gl_one", "gl_one_minus_src_alpha"))
        return SK_BLEND;
    return SK_OTHER;
#undef IS
}

// A GLOW THAT TURNS OR GROWS: a texture-matrix keyword of the stage, as written
static void stage_move(d3stage_t *st, int op, const char *a, const char *b, int flags)
{
    if (st->num_moves >= D3M_MOVE_OPS || strlen(a) >= D3M_MOVE_EXPR || strlen(b) >= D3M_MOVE_EXPR) {
        st->moves_cut = true;
        return;
    }
    d3move_t *mv = &st->moves[st->num_moves++];
    mv->op = op;
    Q_strlcpy(mv->a, a, sizeof(mv->a));
    Q_strlcpy(mv->b, b, sizeof(mv->b));
    if (flags & EX_DYNAMIC)
        st->moves_dynamic = true;
}

static void parse_stage(d3scripts_t *s, mlex_t *x, d3stage_t *st)
{
    char alpha_text[D3M_MAX_EXPR] = "";

    memset(st, 0, sizeof(*st));
    st->kind = SK_OPAQUE;
    VectorSet(st->color, 1, 1, 1);
    st->center_scale[0] = st->center_scale[1] = 1;
    st->scale[0] = st->scale[1] = 1;

    while (mlex_next(x)) {
        if (mlex_is(x, "}"))
            break;
        if (mlex_is(x, "{")) {
            mlex_skip_braced(x);
            continue;
        }
        if (x->type != TK_NAME)
            continue;

        const char *kw = mlex_word(x);

        if (!strcmp(kw, "blend")) {
            if (!mlex_next(x))
                break;
            char src[64];
            Q_strlcpy(src, mlex_word(x), sizeof(src));
            if (!strcmp(src, "diffusemap"))         st->kind = SK_DIFFUSE;
            else if (!strcmp(src, "bumpmap"))       st->kind = SK_BUMP;
            else if (!strcmp(src, "specularmap"))   st->kind = SK_SPECULAR;
            else if (!strcmp(src, "add"))           st->kind = SK_ADD;
            else if (!strcmp(src, "filter") || !strcmp(src, "modulate"))
                st->kind = SK_FILTER;
            else if (!strcmp(src, "blend"))         st->kind = SK_BLEND;
            else if (!strcmp(src, "none"))          st->kind = SK_INVISIBLE;
            else if (!strncmp(src, "gl_", 3)) {
                mlex_accept(x, ",");
                if (!mlex_next(x))
                    break;
                st->kind = gl_blend_kind(src, mlex_word(x));
                st->invert = !strcmp(src, "gl_zero") && !strcmp(mlex_word(x), "gl_one_minus_src_color");
            } else {
                st->kind = SK_OTHER;
            }
        } else if (!strcmp(kw, "map")) {
            st->image[0] = 0;
            parse_image_text(x, st->image, sizeof(st->image));
        } else if (!strcmp(kw, "diffusemap") || !strcmp(kw, "bumpmap") || !strcmp(kw, "specularmap")) {
            st->kind = kw[0] == 'd' ? SK_DIFFUSE : kw[0] == 'b' ? SK_BUMP : SK_SPECULAR;
            st->image[0] = 0;
            parse_image_text(x, st->image, sizeof(st->image));
        } else if (!strcmp(kw, "cubemap") || !strcmp(kw, "cameracubemap")) {
            st->camera = kw[1] == 'a';
            st->cube_image[0] = 0;
            parse_image_text(x, st->cube_image, sizeof(st->cube_image));
            st->not_2d = true;
            st->cube = true;
        } else if (!strcmp(kw, "videomap")) {
            mlex_next(x);
            if (!strcmp(mlex_word(x), "loop"))
                mlex_next(x);
            st->not_2d = true;
        } else if (!strcmp(kw, "soundmap")) {
            mlex_t peek;
            if (mlex_peek(x, &peek) && peek.type == TK_NAME && !Q_stricmp(peek.tok, "waveform"))
                *x = peek;
            st->not_2d = true;
        } else if (!strcmp(kw, "remoterendermap") || !strcmp(kw, "mirrorrendermap") ||
                   !strcmp(kw, "xrayrendermap")) {
            if (!strcmp(kw, "mirrorrendermap"))
                st->mirror = true;
            mlex_next(x);
            mlex_next(x);
            st->not_2d = true;
        } else if (!strcmp(kw, "colored")) {
            st->colored = true;
            st->color_flags |= EX_PARM;
        } else if (!strcmp(kw, "color")) {
            for (int i = 0; i < 4; i++) {
                float v = parse_expr_text(s, x, &st->color_flags, i < 3 ? st->expr[i] : NULL, i < 3 ? D3M_MAX_EXPR : 0);
                if (i < 3)
                    st->color[i] = v;
                if (i < 3 && !mlex_accept(x, ","))
                    break;
            }
        } else if (!strcmp(kw, "rgb") || !strcmp(kw, "rgba")) {
            float v = parse_expr_text(s, x, &st->color_flags, st->expr[0], D3M_MAX_EXPR);
            VectorSet(st->color, v, v, v);
            Q_strlcpy(st->expr[1], st->expr[0], D3M_MAX_EXPR);
            Q_strlcpy(st->expr[2], st->expr[0], D3M_MAX_EXPR);
        } else if (!strcmp(kw, "red") || !strcmp(kw, "green") || !strcmp(kw, "blue")) {
            int i = kw[0] == 'r' ? 0 : kw[0] == 'g' ? 1 : 2;
            st->color[i] = parse_expr_text(s, x, &st->color_flags, st->expr[i], D3M_MAX_EXPR);
        } else if (!strcmp(kw, "alpha")) {
            parse_expr(s, x, NULL);
        } else if (!strcmp(kw, "alphatest")) {
            int flags = 0;
            st->alpha_test = parse_expr_text(s, x, &flags, alpha_text, sizeof(alpha_text));
            if (st->alpha_test <= 0)
                st->alpha_test = 0.01f;
        } else if (!strcmp(kw, "if")) {
            int flags = 0;
            char text[D3M_MAX_EXPR];
            float v = parse_expr_text(s, x, &flags, text, sizeof(text));
            if (Q_stristr(text, "parm7"))
                st->if_parm7 = true;
            if (flags & EX_DYNAMIC) {
                st->dynamic = true;
                // kept whole, or not at all (cut, it would read wrong)
                if (strlen(text) < sizeof(text) - 1)
                    Q_strlcpy(st->cond, text, sizeof(st->cond));
                else
                    st->cond[0] = 0;
            } else if (v == 0) {
                st->off = true;
            }
        } else if (!strcmp(kw, "texgen")) {
            if (!mlex_next(x))
                break;
            kw = mlex_word(x);
            if (!strcmp(kw, "skybox")) {
                st->sky = true;
            } else if (!strcmp(kw, "wobblesky")) {
                st->sky = true;
                for (int i = 0; i < 3; i++)
                    parse_expr(s, x, NULL);
            } else {
                st->not_2d = true;      // reflect, normal, screen, glasswarp
                if (!strcmp(kw, "reflect"))
                    st->reflect = true;
            }
        } else if (!strcmp(kw, "program") || !strcmp(kw, "vertexprogram") || !strcmp(kw, "fragmentprogram")) {
            mlex_next(x);
            st->not_2d = true;
        } else if (!strcmp(kw, "vertexparm")) {
            mlex_next(x);
            for (int i = 0; i < 4; i++) {
                parse_expr(s, x, NULL);
                if (!mlex_accept(x, ","))
                    break;
            }
        } else if (!strcmp(kw, "fragmentmap")) {
            static const char *const options[] = {
                "cubemap", "cameracubemap", "nearest", "linear", "clamp", "noclamp", "zeroclamp",
                "alphazeroclamp", "forcehighquality", "uncompressed", "highquality", "nopicmip"
            };
            mlex_next(x);       // its unit
            for (;;) {
                mlex_t peek;
                if (!mlex_peek(x, &peek) || peek.type != TK_NAME)
                    break;
                bool option = false;
                for (int i = 0; i < q_countof(options) && !option; i++)
                    option = !Q_stricmp(peek.tok, options[i]);
                if (!option)
                    break;
                *x = peek;
            }
            char discard[D3M_TEXT] = "";
            parse_image_text(x, discard, sizeof(discard));
        } else if (!strcmp(kw, "scroll") || !strcmp(kw, "translate") || !strcmp(kw, "scale") ||
                   !strcmp(kw, "centerscale") || !strcmp(kw, "shear")) {
            int flags = 0;
            // (kw is the lexer's: the parse below moves it on)
            const bool centre = !strcmp(kw, "centerscale");
            const bool still_scale = !strcmp(kw, "scale");
            const bool slide = !strcmp(kw, "translate") || !strcmp(kw, "scroll");
            char ta[D3M_MAX_EXPR], tb[D3M_MAX_EXPR];
            float a = parse_expr_text(s, x, &flags, ta, sizeof(ta));
            mlex_accept(x, ",");
            float b = parse_expr_text(s, x, &flags, tb, sizeof(tb));
            stage_move(st, centre ? D3MOVE_CENTERSCALE : still_scale ? D3MOVE_SCALE :
                       slide ? D3MOVE_TRANSLATE : D3MOVE_SHEAR, ta, tb, flags);
            /* THE HELL FLESH CRAWLS (Matt 2026-12-02, admin's growths: "This
               fleshy material should crawl and pulsate. Look at the doom game
               code"): textures/hell/bacteria_6 & co slide their bump, colour
               and specular stages together - translate time * .01, time * .05 -
               and that is all Doom 3 does to them; the pulse is the lit bumps
               and highlights going by under still lights. A steady slide only:
               its rate (vkpt q3stages.c vkpt_q3_build_move_program slides it). */
            if (slide && (flags & EX_DYNAMIC)) {
                st->scroll_rate[0] += steady_rate(s, ta);
                st->scroll_rate[1] += steady_rate(s, tb);
            }
            if (centre && !(flags & EX_DYNAMIC)) {
                st->center_scale[0] = a;
                st->center_scale[1] = b;
            }
            // a still "scale" multiplies the stage's coordinates (vent_spiral's
            // ribs, 8,1): its image is laid that way (stage_image, d3uvscale)
            if (still_scale && !(flags & EX_DYNAMIC) && a != 0 && b != 0) {
                st->scale[0] *= a;
                st->scale[1] *= b;
            }
        } else if (!strcmp(kw, "rotate")) {
            /* A spinning picture, in turns: the fans' textures/object/fanspin,
               rotate parm4 + time * parm3, 1 turn a second on a world surface
               (Matt 2026-11-28: "These fan blades should be spinning"). Its
               rate, as a world surface's parms make it (vkpt q3stages.c
               vkpt_q3_build_move_program spins it). */
            char text[D3M_MAX_EXPR];
            int flags = 0;
            parse_expr_text(s, x, &flags, text, sizeof(text));
            if (flags & EX_DYNAMIC)
                st->rotate_rate = eval_text_at(s, text, 1) - eval_text_at(s, text, 0);
            stage_move(st, D3MOVE_ROTATE, text, "", flags);
        } else if (!strcmp(kw, "clamp") || !strcmp(kw, "zeroclamp") || !strcmp(kw, "alphazeroclamp")) {
            st->clamp = true;
        } else if (!strcmp(kw, "maskcolor")) {
            st->masked = true;
        } else if (!strcmp(kw, "privatepolygonoffset")) {
            mlex_t peek;
            if (mlex_peek(x, &peek) && peek.type == TK_NUMBER)
                *x = peek;
        }
        // anything else (vertexcolor, maskalpha, highquality...) says nothing
        // the path tracer uses
    }

    if (st->color_flags & EX_DYNAMIC)
        st->dynamic = true;

    // a burning corpse's stage (THE BURN AWAY): "if parm7", its image
    // alpha-tested at "A + B * (time - parm7)" - read here at a death at 0
    if (st->if_parm7 && st->image[0] && alpha_text[0] && Q_stristr(alpha_text, "parm7") &&
        strlen(alpha_text) < sizeof(alpha_text) - 1) {
        st->burn = true;
        st->burn_at0 = eval_text_at(s, alpha_text, 0);
        st->burn_rate = eval_text_at(s, alpha_text, 1) - st->burn_at0;
    }
}

static const struct {
    const char  *word;
    int         type;
} surface_types[] = {
    { "metal", D3SURF_METAL }, { "stone", D3SURF_STONE }, { "flesh", D3SURF_FLESH },
    { "wood", D3SURF_WOOD }, { "cardboard", D3SURF_CARDBOARD }, { "liquid", D3SURF_LIQUID },
    { "water", D3SURF_LIQUID }, { "glass", D3SURF_GLASS }, { "plastic", D3SURF_PLASTIC },
    { "ricochet", D3SURF_RICOCHET },
};

static const char *const deform_fakes[] = {
    // camera-facing cards and stand-ins Doom 3 makes up as it draws (an
    // eyeball is drawn: d3material_t.eyeball)
    "sprite", "tube", "flare", "particle", "particle2"
};

typedef struct {
    char    diffuse[D3M_TEXT];
    char    bump[D3M_TEXT];
    char    specular[D3M_TEXT];
    char    glow[D3M_TEXT];
    char    opaque[D3M_TEXT];
    char    blend[D3M_TEXT];
    char    editor[D3M_TEXT];
    char    filter[D3M_TEXT];       // the first "blend filter" stage's image
    bool    filter_invert;          // ... and it multiplies by 1 - the image (gl_zero, gl_one_minus_src_color)
    bool    has_filter;
    bool    has_env;                // a reflection cube map drawn over it, unmasked
    bool    any_env;                // a reflection cube map, masked or not
    char    coat[D3M_TEXT];         // the first maskColor stage's image: what a cube map is added through
    bool    anim_glow;              // anim_expr came from the glow stage
    int     num_stages;
    float   eye_scale[2];           // the first filter or added image's centerScale
    bool    eye_scale_set;
    // its stages that draw (d3material_t.draw_if): one with no changing "if"
    // (or the diffusemap shorthand) draws always; else the one "if" they share
    bool    drawn_always;
    int     num_cond;
    bool    mixed_cond;             // two different ones: something always shows
    char    cond[D3M_MAX_EXPR];
    // A CROSS-FADE (d3material_t.fade_expr): the colour, bump and specular
    // stages seen so far, and the first colour stage's expression
    int     num_diffuse, num_bump, num_specular;
    char    diffuse_expr[D3M_MAX_EXPR];
    // ADDED LIGHT ONLY (finish_material): its stages that draw, and whether
    // every one adds a picture (blend add of a plain image, no alphaTest)
    int     num_drawn;
    bool    not_add_only;
    bool    force_opaque;           // "forceOpaque"
    // A GLOW THAT TURNS OR GROWS (d3material_t.glow_stages): its added stages
    // so far, their images' text; glow_moves, one moves; glow_cut, one was
    // more than D3M_GLOW_STAGES or its moves were cut (then none are kept)
    int     num_glow_stages;
    d3glowstage_t glow_stages[D3M_GLOW_STAGES];
    char    glow_stage_text[D3M_GLOW_STAGES][D3M_TEXT];
    bool    glow_moves;
    bool    glow_cut;
} d3parse_t;

// an expression's text without its white space, up to a comment
static void squeeze(char *out, size_t size, const char *in)
{
    size_t n = 0;
    for (; *in && n + 1 < size; in++) {
        if (in[0] == '/' && in[1] == '/')
            break;
        if ((byte)*in > ' ')
            out[n++] = Q_tolower(*in);
    }
    out[n] = 0;
}

// b is 1 - a as written: "1-x" or "1-(x)" for an x of a
static bool complement_of(const char *a, const char *b)
{
    char A[D3M_MAX_EXPR], B[D3M_MAX_EXPR];
    squeeze(A, sizeof(A), a);
    squeeze(B, sizeof(B), b);
    if (strncmp(B, "1-", 2) || !A[0])
        return false;
    const char *rest = B + 2;
    if (!strcmp(rest, A))
        return true;
    const size_t n = strlen(rest);
    return n == strlen(A) + 2 && rest[0] == '(' && rest[n - 1] == ')' && !strncmp(rest + 1, A, n - 2);
}

// the word "sound" in an expression's text
static bool reads_sound(const char *text)
{
    for (const char *p = text; (p = Q_stristr(p, "sound")) != NULL; p += 5) {
        const bool before = p > text && (Q_isalnum(p[-1]) || p[-1] == '_');
        const bool after = Q_isalnum(p[5]) || p[5] == '_';
        if (!before && !after)
            return true;
    }
    return false;
}

static void take_anim(d3material_t *m, const d3stage_t *st)
{
    bool any = false, sound = false;
    for (int i = 0; i < 3; i++) {
        Q_strlcpy(m->anim_expr[i], st->expr[i], sizeof(m->anim_expr[i]));
        any |= st->expr[i][0] != 0;
        sound |= reads_sound(st->expr[i]);
    }
    m->anim = any;
    m->anim_sound = any && sound;
}

// a stage's image text as the material's own coordinates read it: under a
// still "scale", d3uvscale(<image>,su,sv) (images.c)
static void stage_image(const d3stage_t *st, char *out, size_t size)
{
    if ((st->scale[0] != 1 || st->scale[1] != 1) &&
        Q_snprintf(out, size, "d3uvscale(%s,%g,%g)", st->image, st->scale[0], st->scale[1]) < size)
        return;
    Q_strlcpy(out, st->image, size);
}

static void take_stage(d3material_t *m, d3parse_t *P, const d3stage_t *st)
{
    P->num_stages++;

    /* THE BURN AWAY (d3material_t.burn_image): a dead monster's skin burned
       away, stages that are off until the body's time of death (parm7) is set
       - the one that draws nothing cuts the skin out (burn_cut), the one that
       draws its picture is the fire at the edge (burn_edge). */
    if (st->burn && !st->not_2d) {
        if (!m->burn_image[0])
            image_for(m->game, st->image, m->burn_image, sizeof(m->burn_image));
        if (st->kind == SK_INVISIBLE) {
            m->burn_cut = st->burn_at0;
            m->burn_rate = st->burn_rate;
            m->burn_cuts = true;
        } else if (st->kind != SK_BUMP && st->kind != SK_SPECULAR && !st->masked) {
            m->burn_edge = st->burn_at0;
            if (!m->burn_cuts)
                m->burn_rate = st->burn_rate;
            m->burn_fire = true;
        }
    }

    if (st->off)
        return;

    // ADDED LIGHT ONLY: a stage that draws something other than an added picture
    if (st->kind != SK_INVISIBLE) {
        P->num_drawn++;
        if (st->kind != SK_ADD || !st->image[0] || st->not_2d || st->masked || st->cube || st->mirror ||
            st->sky || st->alpha_test > 0)
            P->not_add_only = true;
    }

    // what shows when (d3material_t.draw_if): a bump or specular map, or a
    // mask, draws nothing of its own
    if (st->kind != SK_INVISIBLE && st->kind != SK_BUMP && st->kind != SK_SPECULAR && !st->masked) {
        if (!st->cond[0]) {
            P->drawn_always = true;
        } else if (!P->num_cond++) {
            Q_strlcpy(P->cond, st->cond, sizeof(P->cond));
        } else if (strcmp(P->cond, st->cond)) {
            P->mixed_cond = true;
        }
    }
    if (st->sky)
        m->sky = true;
    // the first sky stage's cube map is the sky the renderer shows
    if (st->sky && st->cube && st->cube_image[0] && !m->sky_cube[0] && !strchr(st->cube_image, '(')) {
        Q_concat(m->sky_cube, sizeof(m->sky_cube), game_prefix(m->game), "/", st->cube_image);
        // Doom 3 adds "_forward.tga" to the name as written; "env/x.tga" is env/x
        char *dot = strrchr(m->sky_cube, '.');
        if (dot && !strchr(dot, '/'))
            *dot = 0;
        m->sky_camera = st->camera;
        VectorCopy(st->color, m->sky_color);
    }
    if (st->mirror)
        m->mirror = true;

    const bool plain = st->image[0] && !st->not_2d && !st->masked;

    if (plain && (st->kind == SK_FILTER || st->kind == SK_ADD) && !P->eye_scale_set) {
        P->eye_scale[0] = st->center_scale[0];
        P->eye_scale[1] = st->center_scale[1];
        P->eye_scale_set = true;
    }

    /* A reflection cube map laid over the surface - drawn as it is, added, or
       blended - is Doom 3 faking a polish the path tracer has for real. Not one
       behind a mask (gl_dst_alpha after a maskColor stage: SK_OTHER), nor one
       that darkens (a filter). */
    if (st->cube && st->reflect && !st->masked &&
        (st->kind == SK_ADD || st->kind == SK_OPAQUE || st->kind == SK_BLEND))
        P->has_env = true;
    if (st->cube && st->reflect)
        P->any_env = true;

    /* The mask a pane's reflection is added through (glass1: maskcolor,
       makealpha(textures/glass/glass1), then a gl_dst_alpha cube map): the
       image itself, its brightness being what makealpha made the alpha. */
    if (st->masked && st->image[0] && !P->coat[0]) {
        const char *in = st->image;
        while (*in == ' ')
            in++;
        if (!Q_strncasecmp(in, "makealpha(", 10)) {
            in += 10;
            while (*in == ' ')
                in++;
            Q_strlcpy(P->coat, in, sizeof(P->coat));
            char *close = strrchr(P->coat, ')');
            if (close)
                *close = 0;
            for (char *e = P->coat + strlen(P->coat); e > P->coat && e[-1] == ' '; )
                *--e = 0;
        } else {
            Q_strlcpy(P->coat, in, sizeof(P->coat));
        }
    }

    // what changes over time: the glow's colour, or the first that changes
    if (st->dynamic) {
        const bool glow = st->kind == SK_ADD && plain && !P->glow[0];
        if (glow && !P->anim_glow) {
            take_anim(m, st);
            P->anim_glow = m->anim;
        } else if (!m->anim && !P->anim_glow) {
            take_anim(m, st);
        }
    }

    switch (st->kind) {
    case SK_DIFFUSE:
        if (plain) {
            /* A CROSS-FADE (d3material_t.fade_expr): a second colour stage whose
               share is 1 minus the first's, or the first's 1 minus its - each
               drawn by its expression. Its copy D3_FADED draws the second. */
            const int k = P->num_diffuse++;
            if (k == 0)
                Q_strlcpy(P->diffuse_expr, st->expr[0], sizeof(P->diffuse_expr));
            else if (k == 1 && st->expr[0][0] && P->diffuse_expr[0] &&
                     (complement_of(st->expr[0], P->diffuse_expr) || complement_of(P->diffuse_expr, st->expr[0])))
                Q_strlcpy(m->fade_expr, st->expr[0], sizeof(m->fade_expr));
            if (!P->diffuse[0] || (parse_faded && k == 1)) {
                stage_image(st, P->diffuse, sizeof(P->diffuse));
                m->rotate_rate = st->rotate_rate;
                m->scroll_rate[0] = st->scroll_rate[0];
                m->scroll_rate[1] = st->scroll_rate[1];
                m->alpha_test = st->alpha_test;
            }
        }
        break;
    case SK_BUMP:
        if (st->image[0]) {
            const int k = P->num_bump++;
            if (!P->bump[0] || (parse_faded && k == 1))
                stage_image(st, P->bump, sizeof(P->bump));
        }
        break;
    case SK_SPECULAR:
        if (st->image[0]) {
            const int k = P->num_specular++;
            if (!P->specular[0] || (parse_faded && k == 1))
                stage_image(st, P->specular, sizeof(P->specular));
        }
        break;
    case SK_ADD:
        if (plain && !P->glow[0]) {
            stage_image(st, P->glow, sizeof(P->glow));
            VectorCopy(st->color, m->glow_color);
            m->glow_colored = st->colored || (st->color_flags & EX_PARM);
            m->glow_dynamic = st->dynamic;
        }
        // A GLOW THAT TURNS OR GROWS: every added picture, in order, and how
        // it moves (finish_material keeps them if one does)
        if (plain) {
            if (P->num_glow_stages >= D3M_GLOW_STAGES || st->moves_cut) {
                P->glow_cut = true;
            } else {
                const int k = P->num_glow_stages++;
                d3glowstage_t *g = &P->glow_stages[k];
                memset(g, 0, sizeof(*g));
                stage_image(st, P->glow_stage_text[k], sizeof(P->glow_stage_text[k]));
                VectorCopy(st->color, g->color);
                g->clamp = st->clamp;
                g->num_moves = st->num_moves;
                memcpy(g->moves, st->moves, sizeof(g->moves));
                if (st->moves_dynamic)
                    P->glow_moves = true;
            }
        }
        break;
    case SK_OPAQUE:
        if (plain && !P->opaque[0]) {
            stage_image(st, P->opaque, sizeof(P->opaque));
            if (!P->diffuse[0])
                m->alpha_test = st->alpha_test;
        }
        break;
    case SK_BLEND:
        if (plain && !P->blend[0])
            stage_image(st, P->blend, sizeof(P->blend));
        break;
    case SK_FILTER:
        if (plain) {
            P->has_filter = true;
            /* Taken as a plain filter even when it is gl_zero,
               gl_one_minus_src_color (swann/lense, on swann.md5mesh only): 1 -
               the image made his sunglasses near black over the whole lens
               polygon, margin and all (Matt, 2026-11-28: "this is way too
               much. I think you should put him back the way he was"). */
            if (!P->filter[0]) {
                Q_strlcpy(P->filter, st->image, sizeof(P->filter));
                P->filter_invert = st->invert;
            }
        }
        break;
    default:
        break;
    }
}

static void parse_material(d3material_t *m, d3scripts_t *s, d3parse_t *P, const char *body, const char *end)
{
    mlex_t x;

    memset(&x, 0, sizeof(x));
    x.p = body;
    x.end = end;
    if (!mlex_next(&x) || !mlex_is(&x, "{"))
        return;

    while (mlex_next(&x)) {
        if (mlex_is(&x, "}"))
            break;
        if (mlex_is(&x, "{")) {
            d3stage_t st;
            parse_stage(s, &x, &st);
            take_stage(m, P, &st);
            continue;
        }
        if (x.type != TK_NAME)
            continue;

        const char *kw = mlex_word(&x);

        if (!strcmp(kw, "diffusemap")) {
            P->diffuse[0] = 0;
            parse_image_text(&x, P->diffuse, sizeof(P->diffuse));
            P->drawn_always = true;
            P->not_add_only = true;
        } else if (!strcmp(kw, "bumpmap")) {
            P->bump[0] = 0;
            parse_image_text(&x, P->bump, sizeof(P->bump));
            P->not_add_only = true;
        } else if (!strcmp(kw, "specularmap")) {
            P->specular[0] = 0;
            parse_image_text(&x, P->specular, sizeof(P->specular));
            P->not_add_only = true;
        } else if (!strcmp(kw, "forceopaque")) {
            P->force_opaque = true;
        } else if (!strcmp(kw, "qer_editorimage")) {
            P->editor[0] = 0;
            parse_image_text(&x, P->editor, sizeof(P->editor));
        } else if (!strcmp(kw, "lightfalloffimage")) {
            char discard[D3M_TEXT] = "";
            parse_image_text(&x, discard, sizeof(discard));
        } else if (!strcmp(kw, "translucent")) {
            m->translucent = true;
        } else if (!strcmp(kw, "twosided")) {
            m->two_sided = true;
        } else if (!strcmp(kw, "mirror")) {
            m->mirror = true;
        } else if (!strcmp(kw, "noshadows")) {
            m->no_shadows = true;
        } else if (!strcmp(kw, "decal_macro")) {
            m->decal = true;
            m->no_shadows = true;
        } else if (!strcmp(kw, "sort")) {
            if (mlex_next(&x) && !strcmp(mlex_word(&x), "decal"))
                m->decal = true;
        } else if (!strcmp(kw, "deform")) {
            if (mlex_next(&x)) {
                kw = mlex_word(&x);
                if (!strcmp(kw, "eyeball"))
                    m->eyeball = true;
                for (int i = 0; i < q_countof(deform_fakes); i++)
                    if (!strcmp(kw, deform_fakes[i]))
                        m->deform = true;
                if (!strcmp(kw, "particle") || !strcmp(kw, "particle2"))
                    m->particle_deform = true;
                if (!strcmp(kw, "flare"))
                    m->flare = true;
            }
        } else if (!strcmp(kw, "guisurf")) {
            m->gui = true;
            // "entity", "entity2", "entity3": the GUI of the entity it is on;
            // else a .gui of its own, drawn wherever the material is
            if (mlex_next(&x))
                m->gui_global = Q_strncasecmp(mlex_word(&x), "entity", 6) != 0;
        } else if (!strcmp(kw, "unsmoothedtangents")) {
            // its normal map was baked against each corner's largest triangle
            // (vkpt models.c md5_d3_unsmoothed_frames)
            m->unsmoothed_tangents = true;
        } else if (!strcmp(kw, "renderbump") || !strcmp(kw, "decalinfo")) {
            // a model of it has Doom 3's own normals (d3model.c RENDERBUMP)
            if (kw[0] == 'r')
                m->render_bump = true;
            mlex_skip_line(&x);
        } else if (!strcmp(kw, "description")) {
            mlex_next(&x);
        } else if (!strcmp(kw, "polygonoffset") || !strcmp(kw, "spectrum")) {
            // (kw is the lexer's token: read before the number replaces it)
            const bool spectrum = kw[0] == 's';
            mlex_t peek;
            if (mlex_peek(&x, &peek) && peek.type == TK_NUMBER) {
                x = peek;
                if (spectrum)
                    m->spectrum = (int)x.number;
            }
        } else {
            for (int i = 0; i < q_countof(surface_types); i++)
                if (!strcmp(kw, surface_types[i].word))
                    m->surface_type = surface_types[i].type;
        }
    }
}

static void finish_material(d3material_t *m, d3parse_t *P, const char *rest)
{
    // no script: the image of its name, as Doom 3 draws it
    if (!m->defined)
        Q_strlcpy(P->diffuse, rest, sizeof(P->diffuse));

    // shown only while its one "if" holds (a muzzle flash): the client hides
    // it on an entity while it does not (client doom3.c d3_timed_swaps)
    if (m->defined && !P->drawn_always && P->num_cond && !P->mixed_cond)
        Q_strlcpy(m->draw_if, P->cond, sizeof(m->draw_if));

    // an opaque stage that is not the lit surface is still its colour
    if (!P->diffuse[0] && P->opaque[0])
        Q_strlcpy(P->diffuse, P->opaque, sizeof(P->diffuse));

    /* ADDED LIGHT ONLY: SEE-THROUGH WITHOUT THE WORD. Doom 3 takes a material
       that does not say "translucent" for one when it has no lit stage and its
       first stage blends with what is behind it (idMaterial's coverage, worked
       out as it parses). Here only the plainest of those: every stage that
       draws ADDS a picture (blend add, gl_one gl_one) - a card that only
       adds light. The wraith's eyes (models/monsters/wraith/weyes: one blend
       add stage under "if ( parm7 == 0 )") are a card on its head; taken as a
       solid surface it was a black card with the glow on it (Matt,
       2026-12-09). So were the maggot's, revenant's, vagary's, vulgar's and
       the commando's eyes, the muzzle flash cards, cpumonitor1-5, the hangar
       flares: ~300 of Doom 3's materials. They are now what a "translucent"
       one is (vkpt material.c: a see-through glow, q3_additive). Not the
       wider rule - filters and blends (blood splats, decals) stay as they
       were. d3_auto_translucent 0: only the word says so, as before (read as
       Doom 3 loads its materials: a game restart). */
    if (m->defined && !m->translucent && P->num_drawn > 0 && !P->not_add_only && !P->force_opaque &&
        !m->sky && !m->mirror && !m->gui && Cvar_Get("d3_auto_translucent", "1", 0)->integer)
        m->translucent = true;

    /* PAINTED LETTERING (Matt, 2026-11-29, mc_underground's "357" stencil on
       a tank: "This writing is blinking emissive, it should be neither").
       textures/decals/alphabet2/3/5, corp_logo2, ind_logo2, military_logo2,
       uacdec2_s: a decal whose one stage is a still "colored" blend add. Doom 3
       added that paint unlit, and in its lit rooms it reads as paint. Taken
       as a glow it was an emissive, and the fixture of the nearest light (the
       357: light 487, a red round_sin 72 units off, so it pulsed). Its image
       is its colour instead, lit, as the other lettering decals are (the ADD
       overlay below): no glow, no light's fixture. Not a glow that changes -
       the hell glyphs (glyphbet*, symbol*, pentagramfx) still glow.
       d3_paint_decals 0: a glow, as before (read as Doom 3 loads its
       materials: a game restart).
       A DECAL BY NAME TOO (Matt, 2026-12-02, alphalabs1's ALPHA / BLUE 16
       doors: "This UAC thing on the door should be a metal decale not
       emisisve"): textures/decals/ind_logo1a (mal.mtr) is ind_logo1's image as
       one still colored gl_one,gl_one stage with no DECAL_MACRO, so it was a
       glow - a bright white logo on every such door. Under textures/decals/
       it is paint as the rest; stenameplate (cpu, delta2a/b, monorail) is the
       only other one. Its metal is doom3.mat's. */
    const bool decal_name = strstr(m->name, "/textures/decals/") != NULL;
    if ((m->decal || decal_name) && m->translucent && !P->diffuse[0] && P->glow[0] && m->glow_colored &&
        !m->glow_dynamic && !P->anim_glow && !P->blend[0] && !P->has_filter && !P->bump[0] &&
        Cvar_Get("d3_paint_decals", "1", 0)->integer) {
        Q_strlcpy(P->diffuse, P->glow, sizeof(P->diffuse));
        P->glow[0] = 0;
        m->glow_colored = false;
        m->glow_dynamic = false;
    }

    image_for(m->game, P->diffuse, m->diffuse, sizeof(m->diffuse));
    image_for(m->game, P->bump, m->bump, sizeof(m->bump));
    image_for(m->game, P->specular, m->specular, sizeof(m->specular));
    image_for(m->game, P->glow, m->glow, sizeof(m->glow));
    image_for(m->game, P->blend, m->blend_image, sizeof(m->blend_image));
    image_for(m->game, P->editor, m->editor, sizeof(m->editor));

    // A GLOW THAT TURNS OR GROWS: its added stages, when one moves - the
    // renderer draws them only on a see-through glow with no colour of its own
    if (m->glow[0] && P->glow_moves && !P->glow_cut && P->num_glow_stages > 0) {
        m->glow_stages = Z_Mallocz(sizeof(*m->glow_stages) * P->num_glow_stages);
        for (int i = 0; i < P->num_glow_stages; i++) {
            m->glow_stages[i] = P->glow_stages[i];
            image_for(m->game, P->glow_stage_text[i], m->glow_stages[i].image, sizeof(m->glow_stages[i].image));
        }
        m->num_glow_stages = P->num_glow_stages;
    }

    /* A PARTICLE DEFORM KEEPS ITS SURFACE (Matt, 2026-12-13, RoE's
       invulnerability hunter: "I am only seeing the electric effect and not
       the demon underneith"). Doom 3's sprite, tube and flare deforms draw new
       geometry in the surface's place, but "deform particle" only adds
       particles emitted from it (renderer/tr_deform.cpp R_ParticleDeform adds
       draw surfaces of its own and leaves the source one in the list): the
       surface draws and is lit as any other, and one meant to be unseen says
       so with a nodraw map (hunter_invul/invul_1_new2). Taken as a stand-in,
       the hunter's body (pjinvul_2, pjinvul_2_metal: a full diffuse, bump and
       specular skin under deform particle inv_electro2) was not drawn, nor the
       Bloodstone's harvested bodies, the berserker hunter's enrage skins, hell
       and Erebus' lava and slime. The engine sends the particles themselves
       (d3e_scene.cpp CaptureParticles). Only a surface with a colour of its
       own: an emitter with nothing but an added stage (the lost soul's,
       the ghost skull's and the hell torches' fire) stays a stand-in, as it
       was - those are drawn by their particles and Flow. */
    if (m->particle_deform && m->diffuse[0])
        m->deform = false;

    /* SEEN ONLY IN ITS SPECTRUM'S LIGHT (d3material_t.spectrum): mc_underground's
       pentagrams and hell writing, which Doom 3 drew lit by the invasion's
       spectrum light alone - not at all before it, a flash of red as it struck.
       Drawn as a still decal they were there all along (Matt, 2026-11-29: "We
       shouldn't see any of this yet", "When they do show up they should
       glowing emissive"). Its colour becomes its glow and nothing else: a
       see-through glow (vkpt material.c q3_additive), on the spectrum's light
       style, 0 while no light of it is lit. */
    if (m->spectrum > 0 && m->diffuse[0] && !m->glow[0]) {
        Q_strlcpy(m->glow, m->diffuse, sizeof(m->glow));
        m->diffuse[0] = 0;
        m->specular[0] = 0;
        m->bump[0] = 0;
        m->translucent = true;
        m->anim = false;
        m->anim_sound = false;
        memset(m->anim_expr, 0, sizeof(m->anim_expr));
    }

    if (!m->glow[0])
        VectorSet(m->glow_color, 1, 1, 1);

    // a glow that stays still over a stage that changes: the glow is what lights
    if (m->glow[0] && !P->anim_glow) {
        m->anim = false;
        m->anim_sound = false;
        memset(m->anim_expr, 0, sizeof(m->anim_expr));
    }

    /* A VISOR (Matt, 2026-11-28: "this characters visor you shouldn't be able
       to see through. it should be reflective like it was before"): goggles'
       lens - a dark tint (zsgogs2's filter) or an added colour (male_npc/
       security/gog), a reflection cube over it, named gog - is a solid surface
       of that colour, cut out by its alpha (0 off the lens, where zsgogs2's tint
       is white), polished (vkpt material.c). Doom 3 drew it see-through, a dark
       lens and its cube reading as solid; the spectacle rule below made it
       clear glass on 11-28. */
    const bool model = strstr(m->name, "/models/") != NULL;
    m->visor = model && strstr(m->name, "gog") && P->has_env && !m->diffuse[0] && (P->filter[0] || m->glow[0]);
    if (m->visor) {
        if (P->filter[0])
            image_for(m->game, P->filter, m->diffuse, sizeof(m->diffuse));
        else
            Q_strlcpy(m->diffuse, m->glow, sizeof(m->diffuse));
        m->glow[0] = 0;
        VectorSet(m->glow_color, 1, 1, 1);
        m->glow_colored = m->glow_dynamic = false;
        m->translucent = false;
        if (m->alpha_test <= 0)
            m->alpha_test = 0.1f;
    }

    /* ZOMBIE VISORS (Matt, 2026-12-02: "I think these troops that have been
       turned into monsters should have red glowing visors/goggles"). The
       solid lens only the Z-Secs wear: security/dgog - the zombies' helmet
       skin (dsechelmet) swaps the marines' gog for it, on the machine gun and
       shield Z-Secs. id's dgog is already a red lens ADDED over the eyes:
       Doom 3 gave them a faint red glow, which the visor rule above made a
       dark lens. Not zsecurity/zsgogs2damage, the shotgun Z-Sec's broken lens
       (z5 head): Matt, same evening, "the ones with solid visors should be red
       and the other one I looked at wasn't supposed to be red" - it is the
       spectacle lens below again. The marines' own (security/gog,
       zsecurity/zsgogs2) are left as they are. Flagged here; vkpt material.c
       makes it a polished red lens that barely glows. */
    m->zombie_visor = model && strstr(m->name, "/security/dgog");

    /* A REFLECTION MAP over it (Matt, 2026-11-27: "anything with shiny
       environment maps should replace the environment maps with a low
       roughness map"). Over a colour: polished - the posters, the dropship's
       glass, wet blood. Nothing but the reflection: chrome (textures/sfx/
       chrome_mal_pipe). Not on what is see-through: that is glass, or an
       effect. */
    const bool opaque = !m->translucent && !m->sky && !m->mirror;
    m->chrome = P->has_env && opaque && !m->diffuse[0] && !m->glow[0] && !m->blend_image[0];
    m->shiny = P->has_env && opaque && !m->chrome && m->diffuse[0];

    /* SPECTACLES (Matt, 2026-11-28: "do the same thing we did for the glasses
       on John Carmack's head on q3a where we made the actually glasses glass
       and the frames metal"). A model's frame - an alpha-tested colour named
       glasses (head02/glasses2, mcneil/glasses_d...) or swann/frame - is metal.
       A model's lens - a filter that tints the eye behind it a little, or a
       lone reflection, named glass, lens or gog(gles) - is glass (below):
       glasses2_fx, swann/lense, zsgogs2, cloudglasses_glass. */
    m->metal = model && strstr(m->name, "/characters/") && m->diffuse[0] && m->alpha_test > 0 &&
        (strstr(m->name, "glasses") || strstr(m->name, "swann/frame"));
    const bool lens = model && !m->metal && !m->diffuse[0] && !m->glow[0] && (P->has_filter || m->chrome) &&
        (strstr(m->name, "glass") || strstr(m->name, "lens") || strstr(m->name, "gog"));
    if (lens)
        m->chrome = false;
    m->lens = lens;
    if (lens && P->filter[0])
        image_for(m->game, P->filter, m->tint, sizeof(m->tint));

    /* Roughness from the specular map (images.c d3rough); a polished one's from
       the low end, where no specular map at all reads as fully polished. */
    if ((m->specular[0] || m->shiny) && !m->visor) {
        char text[D3M_TEXT];
        Q_concat(text, sizeof(text), "d3rough(", P->specular[0] ? P->specular : "_white", m->shiny ? ",1)" : ")");
        register_program(m->game, text, m->roughness, sizeof(m->roughness));
    }

    /* A pane of glass. Doom 3's own (textures/glass/glass1) has no colour at
       all - a heat-haze stage, an alpha mask and a reflection cube map - so
       it is decided here, before "nothing to draw" would hide it: the path
       tracer draws glass from what is behind and around it. mc_medglass has
       its "glass" keyword commented out, hence the name too. Spectacle lenses
       (above) too: on 2026-11-27 they were taken OUT of glass for the
       scientist's "white eyes", but the white was the eyes themselves - their
       iris (deform eyeBall) was not drawn at all.
       A "sort decal" one is a pane too when it reflects and has no colour of
       its own (Matt, 2026-11-29, mc_underground: "missing glass", "I can see
       the little speaker things but not the glass around it"): outdoor_glass1
       is sorted as a decal to draw after what is behind it, and was drawn as
       its grime filter alone - nearly white, so nothing. Not the bullet holes
       and cracks named glass (no cube map), nor gridglass1's grid (a colour). */
    const bool decal_pane = m->decal && P->any_env && !m->diffuse[0] && !m->glow[0];
    m->glass = !m->metal && (lens ||
        (m->translucent && (!m->decal || decal_pane) && (m->surface_type == D3SURF_GLASS || strstr(m->name, "glass"))));
    if (m->glass)
        m->decal = false;   // not lifted off a wall as a decal is (bsp_d3.c)
    // glass is drawn white, cloned from an image of its own (vkpt material.c):
    // a lens with no editor image lends its tint's
    if (m->glass && !m->editor[0] && P->filter[0])
        image_for(m->game, P->filter, m->editor, sizeof(m->editor));
    /* its print and smudges, where Doom 3 drew its reflection (Matt,
       2026-11-28: "These areas are still missing glass", with stock's booth
       window beside it): the security booth's mc_medglass, the UAC logo and
       streaks; glass1's streaks over 65% of it (reflect_refract.rgen
       pt_glass_coat). Not a lens. */
    if (m->glass && !lens && P->coat[0])
        image_for(m->game, P->coat, m->coat, sizeof(m->coat));
    // the weapons lockers' chiglass1blue: its cube map added over all of it
    m->coat_even = m->glass && !lens && !m->coat[0] && P->has_env;

    m->filter_only = !m->diffuse[0] && !m->glow[0] && !m->blend_image[0] && P->has_filter;

    /* HAIR CARDS (Matt, 2026-11-28: "I am seeing the screen behind the
       character through this NPC's head in its hair", then "I don't think
       these hair alpha cards are working right"). Doom 3 multiplied them over
       the scalp (scientist/head02/hair: blend filter, dark strands on white),
       so they went the way of the floor's stains: the camera ray passed each
       one and darkened the albedo of what it reached (primary_rays.rgen
       skip_multiply_decals). Past the scalp's edge that was the wall or a
       monitor behind the head - a glow no albedo darkens, so the screen shone
       through, and the strands lay on the wall, while the scalp showed its
       painted hair as a hard-edged cap. A model's filter named hair is a
       cut-out card now: its strands (images.c d3hair) drawn as a surface of
       their own, alpha-tested. */
    if (model && m->filter_only && P->filter[0] && !m->eyeball && strstr(m->name, "hair")) {
        char text[D3M_TEXT];
        Q_concat(text, sizeof(text), "d3hair(", P->filter, ")");
        register_program(m->game, text, m->diffuse, sizeof(m->diffuse));
        m->alpha_test = 0.5f;
        m->translucent = false;
        m->filter_only = false;
    }

    /* DECALS, drawn over what is behind them (Matt, 2026-11-27: "decals that
       should go on top of the textures that are just being displayed by
       themselves"). The path tracer draws one as a see-through surface whose
       colour and coverage come from its image (vkpt material.c, q3stages.c
       vkpt_q3_build_overlay_program):
         - FILTER: dirt and stains, which multiply. Not the fake shadows that
           are made the same way (sopanel21_shadow, hangingwires_shadow): the
           path tracer casts the real ones.
         - BLEND: an image blended by its alpha, lit.
         - ADD: a translucent material's colour, lit and ADDED to what is
           behind it, as Doom 3 adds every light over a translucent surface -
           sentry_spot, the lettering, logos. Black adds nothing, so it covers by
           its brightest channel (images.c d3cover). Not glass, a liquid, an
           alpha-tested cut-out, or a glow's halo. */
    if (m->eyeball) {
        // its iris: multiplied over the head's white, or added (a zombie's)
        m->eye_scale[0] = P->eye_scale_set ? P->eye_scale[0] : 1;
        m->eye_scale[1] = P->eye_scale_set ? P->eye_scale[1] : 1;
        if (P->filter[0]) {
            m->overlay = D3OVERLAY_FILTER;
            image_for(m->game, P->filter, m->overlay_image, sizeof(m->overlay_image));
        } else if (m->glow[0]) {
            m->overlay = D3OVERLAY_ADD;
            Q_strlcpy(m->overlay_image, m->glow, sizeof(m->overlay_image));
        }
    } else if (m->deform || m->glass || m->sky || m->mirror) {
        m->overlay = D3OVERLAY_NONE;
    } else if (m->filter_only && P->filter[0] && !strstr(m->name, "shadow")) {
        m->overlay = D3OVERLAY_FILTER;
        /* BLOOD MULTIPLIES BY 1 - ITS IMAGE (gl_zero, gl_one_minus_src_color:
           textures/decals/dsplat*, blood pools - black outside the splat,
           cyan inside, so the floor under it keeps its red). Taken as the
           image itself, mc_underground's garage floor came out black with
           cyan-green smudges (Matt, 2026-11-29 #133: "I think it's supposed
           to be blood covered. Insteaad the floor is black with green
           smudges on it"). Swann's lens (above) stays as it was. */
        if (P->filter_invert) {
            char text[D3M_TEXT];
            Q_concat(text, sizeof(text), "invertcolor(", P->filter, ")");
            register_program(m->game, text, m->overlay_image, sizeof(m->overlay_image));
        } else {
            image_for(m->game, P->filter, m->overlay_image, sizeof(m->overlay_image));
        }
    } else if (!m->diffuse[0] && m->blend_image[0] && !m->glow[0]) {
        m->overlay = D3OVERLAY_BLEND;
        Q_strlcpy(m->overlay_image, m->blend_image, sizeof(m->overlay_image));
    } else if (m->translucent && m->diffuse[0] && m->alpha_test <= 0 &&
               m->surface_type != D3SURF_LIQUID && !m->shiny) {
        char text[D3M_TEXT];
        m->overlay = D3OVERLAY_ADD;
        /* A GHOST: with a glow too (ghostskull3: its colour lit by the fire
           in it, ghostskull3_add throbbing over it). Until 2026-11-29 a glow
           kept it off this path, and the flying skull was a solid, pale skull
           (Matt: "The flying skull should look like it's on fire"). */
        m->ghost = m->glow[0] != 0;
        Q_concat(text, sizeof(text), "d3cover(", P->diffuse, ")");
        register_program(m->game, text, m->overlay_image, sizeof(m->overlay_image));
    }
    if (!m->overlay_image[0])
        m->overlay = D3OVERLAY_NONE;

    m->no_draw = m->deform ||
        (!m->diffuse[0] && !m->glow[0] && !m->blend_image[0] && !m->mirror && !m->sky && !m->glass &&
         !m->overlay && !m->chrome);
}

/*
===============================================================================

INDEX

===============================================================================
*/

// table <name> { [snap] [clamp] { v, v, ... } }
static void add_table(d3scripts_t *s, const char *name, const char *body, const char *end)
{
    mlex_t x;
    double sum = 0;
    int count = 0;
    bool neg = false, snap = false, clamp = false;

    unsigned h = Com_HashString(name, D3M_TABLE_HASH);
    for (d3table_t *t = s->tables[h]; t; t = t->next)
        if (!strcmp(t->name, name))
            return;

    // count first, then keep them
    memset(&x, 0, sizeof(x));
    x.p = body;
    x.end = end;
    while (mlex_next(&x))
        if (x.type == TK_NUMBER)
            count++;

    size_t len = strlen(name);
    d3table_t *t = Z_Malloc(sizeof(*t) + len + sizeof(float) * max(count, 1) + sizeof(float));
    memcpy(t->name, name, len + 1);
    // after the name, aligned
    t->values = (float *)(((uintptr_t)(t->name + len + 1) + sizeof(float) - 1) & ~(uintptr_t)(sizeof(float) - 1));
    t->count = 0;

    memset(&x, 0, sizeof(x));
    x.p = body;
    x.end = end;
    while (mlex_next(&x)) {
        if (x.type == TK_NUMBER && t->count < count) {
            float v = neg ? -x.number : x.number;
            t->values[t->count++] = v;
            sum += v;
        } else if (x.type == TK_NAME) {
            if (!Q_stricmp(x.tok, "snap"))
                snap = true;
            else if (!Q_stricmp(x.tok, "clamp"))
                clamp = true;
        }
        neg = mlex_is(&x, "-");
    }

    t->snap = snap;
    t->clamp = clamp;
    t->average = t->count ? (float)(sum / t->count) : 1.0f;
    t->next = s->tables[h];
    s->tables[h] = t;
    s->numtables++;
}

static void add_decl(d3scripts_t *s, const char *name, const char *body, const char *end)
{
    unsigned h = Com_HashString(name, D3M_HASH);
    for (d3decl_t *d = s->decls[h]; d; d = d->next)
        if (!strcmp(d->name, name))
            return;     // the first one stands
    size_t len = strlen(name);
    d3decl_t *d = Z_Malloc(sizeof(*d) + len);
    memcpy(d->name, name, len + 1);
    d->body = body;
    d->end = end;
    d->next = s->decls[h];
    s->decls[h] = d;
    s->numdecls++;
}

/* Every "<name> { ... }" of a materials/*.mtr is a material (or a "table").
   (typed): a def/*.def, where a block is an entityDef, a model, a sound... and
   only one written "material <name> {" is a material - the flashlight's flare
   and beam are (def/weapon_flashlight.def), and with no material of their own
   found here they were drawn as their bare images: the two grey squares on the
   intro's ship (Matt, 2026-11-28). */
static void index_text(d3scripts_t *s, const char *text, size_t len, bool typed)
{
    mlex_t x;
    char last[MAX_QPATH * 2] = "";
    bool table = false, material = false;

    memset(&x, 0, sizeof(x));
    x.p = text;
    x.end = text + len;

    while (mlex_next(&x)) {
        if (mlex_is(&x, "{")) {
            const char *body = x.p - 1;
            mlex_skip_braced(&x);
            if (last[0]) {
                if (table)
                    add_table(s, last, body, x.p);
                else if (material || !typed)
                    add_decl(s, last, body, x.p);
            }
            last[0] = 0;
            table = material = false;
            continue;
        }
        if (x.type != TK_NAME && x.type != TK_STRING)
            continue;
        canonical_name(x.tok);
        if (!strcmp(x.tok, "table")) {
            table = true;
            continue;
        }
        if (!strcmp(x.tok, "material")) {
            material = true;
            continue;
        }
        // another type's keyword ("entitydef", "model"...): not a material
        if (typed && last[0])
            material = table = false;
        Q_strlcpy(last, x.tok, sizeof(last));
    }
}

static int name_cmp(const void *a, const void *b)
{
    return Q_stricmp(*(const char *const *)a, *(const char *const *)b);
}

static d3scripts_t *scripts_for(int game)
{
    d3scripts_t *s = &d3_scripts[game];
    int count = 0;

    if (s->loaded)
        return s;
    s->loaded = true;

    // the .mtr files first: their material stands over a .def's of one name
    int defcount = 0;
    void **list = FS_Doom3ListFiles(game, "materials", ".mtr", &count);
    void **deflist = FS_Doom3ListFiles(game, "def", ".def", &defcount);
    if (list)
        qsort(list, count, sizeof(list[0]), name_cmp);
    if (deflist)
        qsort(deflist, defcount, sizeof(deflist[0]), name_cmp);

    s->texts = Z_Mallocz(sizeof(char *) * max(count + defcount, 1));
    for (int i = 0; i < count + defcount; i++) {
        char path[MAX_OSPATH];
        void *buf = NULL;
        const bool def = i >= count;
        Q_concat(path, sizeof(path), game_prefix(game), "/", (const char *)(def ? deflist[i - count] : list[i]));
        int len = FS_LoadFile(path, &buf);
        if (!buf)
            continue;
        s->texts[s->numtexts++] = buf;
        index_text(s, buf, len, def);
    }
    if (list)
        FS_FreeList(list);
    if (deflist)
        FS_FreeList(deflist);

    Com_DPrintf("Doom 3 materials (%s): %d in %d scripts, %d tables\n",
                game_prefix(game), s->numdecls, s->numtexts, s->numtables);
    return s;
}

static const d3decl_t *find_decl(const d3scripts_t *s, const char *name)
{
    unsigned h = Com_HashString(name, D3M_HASH);
    for (const d3decl_t *d = s->decls[h]; d; d = d->next)
        if (!strcmp(d->name, name))
            return d;
    return NULL;
}

/*
SKINS: an entity's "skin" swaps materials on its model - skins/*.skin hold
"skin <name> { [model <path>] <from> <to> ... }", and a <from> of "*" swaps
every one. The first skin of a name in file-name order stands, d3xp's before
Doom 3's for Resurrection of Evil (FS_Doom3ListFiles).
*/
static void load_skins(int game, d3scripts_t *s)
{
    int count = 0;

    s->skinsloaded = true;
    void **list = FS_Doom3ListFiles(game, "skins", ".skin", &count);
    if (!list)
        return;
    qsort(list, count, sizeof(list[0]), name_cmp);
    s->skintexts = Z_Mallocz(sizeof(char *) * count);
    for (int i = 0; i < count; i++) {
        char path[MAX_OSPATH];
        void *buf = NULL;
        Q_concat(path, sizeof(path), game_prefix(game), "/", (const char *)list[i]);
        FS_LoadFile(path, &buf);    // NUL-terminated
        if (buf)
            s->skintexts[s->numskintexts++] = buf;
    }
    FS_FreeList(list);
}

int D3Material_Skin(int game, const char *name, d3swap_t *swaps, int max)
{
    char want[MAX_QPATH * 2];

    if (game < 1 || game > 2 || !name || !name[0])
        return 0;
    d3scripts_t *s = &d3_scripts[game];
    if (!s->skinsloaded)
        load_skins(game, s);

    Q_strlcpy(want, name, sizeof(want));
    canonical_name(want);

    for (int t = 0; t < s->numskintexts; t++) {
        mlex_t x;
        memset(&x, 0, sizeof(x));
        x.p = s->skintexts[t];
        x.end = x.p + strlen(x.p);
        while (mlex_next(&x)) {
            if (x.type != TK_NAME || Q_stricmp(x.tok, "skin"))
                continue;
            if (!mlex_next(&x))
                break;
            canonical_name(x.tok);
            const bool match = !strcmp(x.tok, want);
            if (!mlex_next(&x) || !mlex_is(&x, "{"))
                break;
            if (!match) {
                mlex_skip_braced(&x);
                continue;
            }

            int count = 0;
            while (mlex_next(&x)) {
                if (mlex_is(&x, "}"))
                    break;
                if (x.type == TK_NAME && !Q_stricmp(x.tok, "model")) {
                    mlex_next(&x);
                    continue;
                }
                char from[MAX_QPATH * 2];
                Q_strlcpy(from, x.tok, sizeof(from));
                if (!mlex_next(&x))
                    break;
                if (count < max) {
                    Q_strlcpy(swaps[count].from, from, sizeof(swaps[count].from));
                    Q_strlcpy(swaps[count].to, x.tok, sizeof(swaps[count].to));
                    canonical_name(swaps[count].from);
                    canonical_name(swaps[count].to);
                    count++;
                }
            }
            return count;
        }
    }
    return 0;
}

int D3Material_GuiSlot(const char *name)
{
    const char *slash = name ? strrchr(name, '/') : NULL;
    const char *slot = name ? strrchr(slash ? slash : name, D3_GUI_SLOT) : NULL;
    if (!slot || !Q_isdigit(slot[1]))
        return -1;
    return atoi(slot + 1);
}

/* The tint is a '#' and SIX hex digits. A material instance appends its own
   '#' and EIGHT ("<material>#rrggbb#hash", vkpt MAT_InstanceName), and the
   last '#' was taken: Matt's instance of a door frame's glow went from its
   light's yellow to blue - the hash's first six digits (2026-11-28). */
bool D3Material_Tint(const char *name, vec3_t out)
{
    static const char hex[] = "0123456789abcdefABCDEF";
    const char *slash = name ? strrchr(name, '/') : NULL;
    const char *tint = name ? strchr(slash ? slash : name, D3_TINT) : NULL;
    while (tint && strspn(tint + 1, hex) != 6)
        tint = strchr(tint + 1, D3_TINT);
    unsigned rgb;
    if (!tint || sscanf(tint + 1, "%6x", &rgb) != 1)
        return false;
    VectorSet(out, ((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f);
    return true;
}

bool D3Material_IsName(const char *name)
{
    const char *rest;
    return name_game(name, &rest) != 0;
}

static const d3material_t *find_material(const char *name, bool read);

const d3material_t *D3Material_Find(const char *name)
{
    return find_material(name, true);
}

const d3material_t *D3Material_Loaded(const char *name)
{
    return find_material(name, false);
}

// `read` false: only one already read, never the scripts
static const d3material_t *find_material(const char *name, bool read)
{
    char full[MAX_QPATH * 2];
    const char *rest;
    int game;

    if (!name || !(game = name_game(name, &rest)))
        return NULL;

    Q_strlcpy(full, name, sizeof(full));
    canonical_name(full);
    int mode = 0;
    bool faded = false;
    {
        char *slash = strrchr(full, '/');
        char *base = slash ? slash : full;
        char *dot = strrchr(base, '.');
        if (dot)
            *dot = 0;
        // the mode it is drawn in (D3_MODE)
        const char *modech = strrchr(base, D3_MODE);
        if (modech)
            mode = atoi(modech + 1);
        // a cross-fade's second look (D3_FADED)
        faded = strchr(base, D3_FADED) != NULL;
        // a GUI screen's own copy of the material is the material; so is a
        // fixture's in its light's colour, and one in a mode or faded but for
        // that: cut at the first of them
        static const char suffixes[] = { D3_GUI_SLOT, D3_TINT, D3_MODE, D3_FADED, 0 };
        char *cut = NULL;
        for (const char *k = suffixes; *k; k++) {
            char *at = strchr(base, *k);
            if (at && (!cut || at < cut))
                cut = at;
        }
        if (cut)
            *cut = 0;
    }
    name_game(full, &rest);

    unsigned h = Com_HashString(full, D3M_HASH);
    for (d3cached_t *c = d3_cache[h]; c; c = c->next)
        if (!strcmp(c->m.name, full) && c->m.mode == mode && c->m.faded == faded)
            return &c->m;
    if (!read)
        return NULL;

    d3scripts_t *s = scripts_for(game);
    const d3decl_t *decl = find_decl(s, rest);

    d3cached_t *c = Z_Mallocz(sizeof(*c));
    d3material_t *m = &c->m;
    d3parse_t P;

    memset(&P, 0, sizeof(P));
    Q_strlcpy(m->name, full, sizeof(m->name));
    m->game = game;
    m->defined = decl != NULL;
    m->mode = mode;
    m->faded = faded;
    VectorSet(m->glow_color, 1, 1, 1);
    const float saved_mode = parse_mode;
    const bool saved_read = parse_read_mode;
    const bool saved_faded = parse_faded;
    parse_mode = (float)mode;
    parse_read_mode = false;
    parse_faded = faded;
    if (decl)
        parse_material(m, s, &P, decl->body, decl->end);
    m->reads_mode = parse_read_mode;
    parse_mode = saved_mode;
    parse_read_mode = saved_read;
    parse_faded = saved_faded;
    finish_material(m, &P, rest);

    for (int i = 0; i < 3 && m->anim; i++)
        m->reads_global |= Q_stristr(m->anim_expr[i], "global") != NULL;

    c->next = d3_cache[h];
    d3_cache[h] = c;
    return m;
}

void D3Material_Shutdown(void)
{
    for (int g = 0; g < q_countof(d3_scripts); g++) {
        d3scripts_t *s = &d3_scripts[g];
        for (int i = 0; i < D3M_HASH; i++) {
            for (d3decl_t *d = s->decls[i], *next; d; d = next) {
                next = d->next;
                Z_Free(d);
            }
        }
        for (int i = 0; i < D3M_TABLE_HASH; i++) {
            for (d3table_t *t = s->tables[i], *next; t; t = next) {
                next = t->next;
                Z_Free(t);
            }
        }
        for (int i = 0; i < s->numtexts; i++)
            FS_FreeFile(s->texts[i]);
        Z_Free(s->texts);
        for (int i = 0; i < s->numskintexts; i++)
            FS_FreeFile(s->skintexts[i]);
        Z_Free(s->skintexts);
        memset(s, 0, sizeof(*s));
    }
    for (int i = 0; i < D3M_HASH; i++) {
        for (d3cached_t *c = d3_cache[i], *next; c; c = next) {
            next = c->next;
            Z_Free(c->m.glow_stages);
            Z_Free(c);
        }
        d3_cache[i] = NULL;
    }
    // the programs stay: images already made carry their names
}

static void D3Material_Print_f(void)
{
    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s doom3/<material> | d3xp/<material>\n", Cmd_Argv(0));
        for (int g = 1; g < 3; g++)
            if (d3_scripts[g].loaded)
                Com_Printf("%s: %d materials in %d scripts, %d tables\n", game_prefix(g),
                           d3_scripts[g].numdecls, d3_scripts[g].numtexts, d3_scripts[g].numtables);
        return;
    }

    const d3material_t *m = D3Material_Find(Cmd_Argv(1));
    if (!m) {
        Com_Printf("not a Doom 3 material name: %s\n", Cmd_Argv(1));
        return;
    }

    char prog[D3M_TEXT + 16];
    const char *images[][2] = {
        { "diffuse", m->diffuse }, { "bump", m->bump }, { "specular", m->specular },
        { "roughness", m->roughness }, { "glow", m->glow }, { "blend", m->blend_image },
        { "editor", m->editor },
    };

    Com_Printf("%s%s%s\n", m->name, m->faded ? "  (its second look, D3_FADED)" : "",
               m->defined ? "" : "  (no script: the image of its name)");
    if (m->fade_expr[0])
        Com_Printf("  cross-fade to its second look (\"%s~\") by %s\n", m->name, m->fade_expr);
    for (int i = 0; i < q_countof(images); i++) {
        if (!images[i][1][0])
            continue;
        if (D3Material_ImageProgram(images[i][1], prog, sizeof(prog)))
            Com_Printf("  %-9s %s = %s\n", images[i][0], images[i][1], prog);
        else
            Com_Printf("  %-9s %s\n", images[i][0], images[i][1]);
    }
    if (m->glow[0])
        Com_Printf("  glow colour %g %g %g%s%s\n", m->glow_color[0], m->glow_color[1], m->glow_color[2],
                   m->glow_colored ? ", the entity's" : "", m->glow_dynamic ? ", changes" : "");
    if (m->anim) {
        static const char *const ch[3] = { "red", "green", "blue" };
        for (int i = 0; i < 3; i++)
            if (m->anim_expr[i][0])
                Com_Printf("  changes  %-5s %s\n", ch[i], m->anim_expr[i]);
        Com_Printf("  level now %.3f, average %.3f\n",
                   D3Material_Level(m, Sys_Milliseconds() * 0.001f, NULL), D3Material_LevelMean(m, NULL));
    }
    if (m->overlay) {
        static const char *const kinds[] = { "", "filter (multiplies)", "blend (by its alpha, lit)", "add (lit, by its brightest channel)" };
        if (D3Material_ImageProgram(m->overlay_image, prog, sizeof(prog)))
            Com_Printf("  overlay  %s: %s = %s\n", kinds[m->overlay], m->overlay_image, prog);
        else
            Com_Printf("  overlay  %s: %s\n", kinds[m->overlay], m->overlay_image);
    }
    if (m->rotate_rate != 0 || m->scroll_rate[0] != 0 || m->scroll_rate[1] != 0)
        Com_Printf("  moves    %g turns/s, slides %g %g a second (its maps with it)\n",
                   m->rotate_rate, m->scroll_rate[0], m->scroll_rate[1]);
    // A GLOW THAT TURNS OR GROWS: each added picture and what moves it
    for (int i = 0; i < m->num_glow_stages && m->glow_stages; i++) {
        static const char *const ops[] = { "?", "translate", "scale", "centerScale", "shear", "rotate" };
        const d3glowstage_t *g = &m->glow_stages[i];
        Com_Printf("  glow %d   %s%s\n", i, g->image, g->clamp ? " (clamped)" : "");
        for (int k = 0; k < g->num_moves; k++) {
            const d3move_t *mv = &g->moves[k];
            Com_Printf("           %s %s%s%s\n", ops[mv->op >= 0 && mv->op < q_countof(ops) ? mv->op : 0],
                       mv->a, mv->b[0] ? ", " : "", mv->b);
        }
    }
    if (m->eyeball)
        Com_Printf("  eyeball: iris laid on along its two marker triangles, centerScale %g %g\n",
                   m->eye_scale[0], m->eye_scale[1]);
    if (m->sky_cube[0])
        Com_Printf("  sky      %s%s, colour %g %g %g\n", m->sky_cube,
                   m->sky_camera ? "_forward .. _down" : "_px .. _nz",
                   m->sky_color[0], m->sky_color[1], m->sky_color[2]);
    Com_Printf("  %s%s%s%s%s%s%s%s%s%s%s%s%s%s%s surface type %d, alpha test %g\n",
               m->glass ? (m->translucent ? "translucent glass " : "glass (a lens) ") : m->translucent ? "translucent " : "",
               m->metal ? "metal (a spectacle frame) " : "", m->visor ? "visor " : "",
               m->zombie_visor ? "zombie visor (glows red: pt_d3_zombie_visor) " : "", m->two_sided ? "two-sided " : "",
               m->mirror ? "mirror " : "", m->sky ? "sky " : "", m->deform ? "deform " : "",
               m->gui ? "gui " : "", m->decal ? "decal " : "", m->filter_only ? "filter-only " : "",
               m->no_shadows ? "noshadows " : "", m->no_draw ? "NOT DRAWN " : "",
               m->shiny ? "shiny (reflection map) " : "", m->chrome ? "chrome (reflection map only) " : "",
               m->surface_type, m->alpha_test);
    if (m->coat[0])
        Com_Printf("  coat     %s (its reflection's mask: the glass's metallic map)\n", m->coat);
    else if (m->coat_even)
        Com_Printf("  coat     even (a reflection map over all of the pane)\n");
    if (m->spectrum)
        Com_Printf("  spectrum %d (seen only in that spectrum's light: its glow, on its style)\n", m->spectrum);
}

/*
=================
D3Material_Level

The live value of what the material changes over time (anim_expr), for a
flicker drawn as a light style (bsp_d3.c, client effects.c).
=================
*/
float D3Material_Level(const d3material_t *m, float time, const float *parms)
{
    return D3Material_LevelSound(m, time, parms, 0.75f);
}

float D3Material_LevelSound(const d3material_t *m, float time, const float *parms, float sound)
{
    if (!m || !m->anim || m->game < 1 || m->game > 2)
        return 1;

    d3scripts_t *s = scripts_for(m->game);
    float level = 0;
    bool any = false;

    for (int i = 0; i < 3; i++) {
        if (!m->anim_expr[i][0])
            continue;
        mlex_t x;
        memset(&x, 0, sizeof(x));
        x.p = m->anim_expr[i];
        x.end = x.p + strlen(x.p);
        expr_t e = { s, &x, 0, true, time, parms, sound };
        float v = expr_parse(&e, 0);
        if (!any || v > level)
            level = v;
        any = true;
    }
    return any ? max(level, 0.0f) : 1;
}

void D3Material_SetGlobals(const float globals[8])
{
    memcpy(globals_now, globals, sizeof(globals_now));
}

float D3Material_GlobalLevel(const d3material_t *m, float time, const float *parms)
{
    float p[12] = { 1, 1, 1, 1 };
    if (!m || !m->reads_global)
        return 1;
    if (parms)
        memcpy(p + 3, parms + 3, sizeof(p) - 3 * sizeof(p[0]));
    globals_full = true;
    const float full = D3Material_Level(m, time, p);
    globals_full = false;
    return full > 0.01f ? D3Material_Level(m, time, p) / full : 1;
}

float D3Material_Fade(const d3material_t *m, float time, const float *parms)
{
    if (!m || !m->fade_expr[0] || m->game < 1 || m->game > 2)
        return 0;
    mlex_t x;
    memset(&x, 0, sizeof(x));
    x.p = m->fade_expr;
    x.end = x.p + strlen(x.p);
    expr_t e = { scripts_for(m->game), &x, 0, true, time, parms, 0.75f };
    return expr_parse(&e, 0);
}

/*
A GLOW THAT TURNS OR GROWS: a glow stage's picture now. Each keyword is a 2x3
matrix of its expressions' values - Doom 3's as its scripts mean them: a
rotate's value is turns, about the picture's middle; a centerScale shrinks
about the middle (2 = half the size), a scale about the corner; a translate
moves by picture widths - and the stage's matrix is the first written times
the next (each one after applies to the coordinates first). Rows: s' = r00 s
+ r01 t + r02, t' = r10 s + r11 t + r12.
*/
static float eval_with(const d3material_t *m, const char *text, float time, const float *parms)
{
    mlex_t x;
    memset(&x, 0, sizeof(x));
    x.p = text;
    x.end = x.p + strlen(x.p);
    expr_t e = { scripts_for(m->game), &x, 0, true, time, parms, 0.75f };
    return expr_parse(&e, 0);
}

bool D3Material_GlowMatrix(const d3material_t *m, int stage, float time, const float *parms, float n[6])
{
    double M[2][3] = { { 1, 0, 0 }, { 0, 1, 0 } };

    n[0] = 1; n[1] = 0; n[2] = 0; n[3] = 1; n[4] = 0; n[5] = 0;
    if (!m || stage < 0 || stage >= m->num_glow_stages || !m->glow_stages || m->game < 1 || m->game > 2)
        return false;

    const d3glowstage_t *g = &m->glow_stages[stage];
    for (int i = 0; i < g->num_moves; i++) {
        const d3move_t *mv = &g->moves[i];
        const double a = eval_with(m, mv->a, time, parms);
        const double b = mv->b[0] ? eval_with(m, mv->b, time, parms) : 0;
        double R[2][3] = { { 1, 0, 0 }, { 0, 1, 0 } };

        switch (mv->op) {
        case D3MOVE_TRANSLATE:
            R[0][2] = a;
            R[1][2] = b;
            break;
        case D3MOVE_SCALE:
            R[0][0] = a;
            R[1][1] = b;
            break;
        case D3MOVE_CENTERSCALE:
            R[0][0] = a;
            R[0][2] = 0.5 - 0.5 * a;
            R[1][1] = b;
            R[1][2] = 0.5 - 0.5 * b;
            break;
        case D3MOVE_SHEAR:
            R[0][1] = a;
            R[0][2] = -0.5 * a;
            R[1][0] = b;
            R[1][2] = -0.5 * b;
            break;
        case D3MOVE_ROTATE: {
            const double turn = a - floor(a);
            const double s = sin(turn * 2 * M_PI), c = cos(turn * 2 * M_PI);
            R[0][0] = c;
            R[0][1] = -s;
            R[0][2] = -0.5 * c + 0.5 * s + 0.5;
            R[1][0] = s;
            R[1][1] = c;
            R[1][2] = -0.5 * s - 0.5 * c + 0.5;
            break;
        }
        default:
            continue;
        }

        // M = M R
        double out[2][3];
        for (int r = 0; r < 2; r++) {
            out[r][0] = M[r][0] * R[0][0] + M[r][1] * R[1][0];
            out[r][1] = M[r][0] * R[0][1] + M[r][1] * R[1][1];
            out[r][2] = M[r][0] * R[0][2] + M[r][1] * R[1][2] + M[r][2];
        }
        memcpy(M, out, sizeof(M));
    }

    n[0] = (float)M[0][0];
    n[1] = (float)M[0][1];
    n[4] = (float)M[0][2];
    n[2] = (float)M[1][0];
    n[3] = (float)M[1][1];
    n[5] = (float)M[1][2];
    return true;
}

bool D3Material_DrawsNow(const d3material_t *m, float time, const float *parms)
{
    if (!m || !m->draw_if[0] || m->game < 1 || m->game > 2)
        return true;
    mlex_t x;
    memset(&x, 0, sizeof(x));
    x.p = m->draw_if;
    x.end = x.p + strlen(x.p);
    expr_t e = { scripts_for(m->game), &x, 0, true, time, parms, 0.75f };
    return expr_parse(&e, 0) != 0;
}

void D3Material_LevelStats(const d3material_t *m, const float *parms, float *mean_p, float *peak_p, float *low_p)
{
    double sum = 0;
    float peak = 1, low = 1;

    if (m && m->anim) {
        // 16 seconds at 30 Hz: past the period of anything Doom 3 flickers with
        const int n = 480;
        peak = 0;
        low = FLT_MAX;
        globals_full = true;
        for (int i = 0; i < n; i++) {
            float v = D3Material_Level(m, i * (1.0f / 30), parms);
            sum += v;
            peak = max(peak, v);
            low = min(low, v);
            // its sound anywhere from silent to full (a light's hum)
            if (m->anim_sound) {
                for (int k = 0; k < 2; k++) {
                    float w = D3Material_LevelSound(m, i * (1.0f / 30), parms, (float)k);
                    peak = max(peak, w);
                    low = min(low, w);
                }
            }
        }
        globals_full = false;
        sum /= n;
    } else {
        sum = 1;
    }
    if (mean_p)
        *mean_p = sum > 0.01 ? (float)sum : (peak > 0.01f ? peak : 1);
    if (peak_p)
        *peak_p = peak;
    if (low_p)
        *low_p = low;
}

float D3Material_LevelMean(const d3material_t *m, const float *parms)
{
    float mean;
    D3Material_LevelStats(m, parms, &mean, NULL, NULL);
    return mean;
}

static void D3Material_Reload_f(void)
{
    D3Material_Shutdown();
    Com_Printf("Doom 3 materials dropped; they are read again as they are asked for "
               "(a map reload, or 'mat reload')\n");
}

void D3Material_Init(void)
{
    Cmd_AddCommand("d3mat_print", D3Material_Print_f);
    Cmd_AddCommand("d3mat_reload", D3Material_Reload_f);
}
