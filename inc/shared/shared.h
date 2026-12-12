/*
Copyright (C) 1997-2001 Id Software, Inc.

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

#ifndef SHARED_H
#define SHARED_H

//
// shared.h -- included first by ALL program modules
//

#if HAVE_CONFIG_H
#include "config.h"
#endif

#include <math.h>
#include <ctype.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <inttypes.h>
#include <limits.h>
#include <time.h>


#if HAVE_ENDIAN_H
#include <endian.h>
#endif

#include "shared/platform.h"

#if __BYTE_ORDER == __LITTLE_ENDIAN
#define USE_LITTLE_ENDIAN   1
#elif __BYTE_ORDER == __BIG_ENDIAN
#define USE_BIG_ENDIAN      1
#endif

#define q_countof(a)        (sizeof(a) / sizeof(a[0]))

typedef unsigned char byte;
typedef enum { qfalse, qtrue } qboolean;    // ABI compat only, don't use
typedef int qhandle_t;

#ifndef NULL
#define NULL ((void *)0)
#endif

// angle indexes
#define PITCH               0       // up / down
#define YAW                 1       // left / right
#define ROLL                2       // fall over

#define MAX_STRING_CHARS    4096    // max length of a string passed to Cmd_TokenizeString
#define MAX_STRING_TOKENS   256     // max tokens resulting from Cmd_TokenizeString
#define MAX_TOKEN_CHARS     1024    // max length of an individual token
#define MAX_NET_STRING      2048    // max length of a string used in network protocol
#define MAX_VALUE_LENGTH    64
#define MAX_QPATH           64      // max length of a quake game pathname
#define MAX_OSPATH          256     // max length of a filesystem pathname

//
// per-level limits
//
#define MAX_CLIENTS         256     // absolute limit
#define MAX_EDICTS          8192    // must change protocol to increase more
#define MAX_LIGHTSTYLES     256
#define MAX_MODELS          1024    // model indexes (16-bit on the wire); the configstrings
                                    // of the first MAX_MODELS_BASE are at CS_MODELS, the
                                    // rest at CS_MODELS_EXT - use CS_MODEL(), never
                                    // CS_MODELS + index (GitHub #52)
#define MAX_MODELS_BASE     512
#define MODELINDEX_PLAYER   255     // "this client's player model": never a file, so its
                                    // configstring stays empty - see PF_FindIndex
#define MAX_SOUNDS          256     // so they cannot be blindly increased
#define MAX_IMAGES          256
#define MAX_ITEMS           256
#define MAX_GENERAL         (MAX_CLIENTS * 2) // general config strings

#define MAX_CLIENT_NAME     16

typedef enum {
    ERR_FATAL,          // exit the entire game with a popup window
    ERR_DROP,           // print to console and disconnect from game
    ERR_DISCONNECT,     // like drop, but not an error
    ERR_RECONNECT       // make server broadcast 'reconnect' message
} error_type_t;

typedef enum {
    PRINT_ALL,          // general messages
    PRINT_TALK,         // print in green color
    PRINT_DEVELOPER,    // only print when "developer 1"
    PRINT_WARNING,      // print in yellow color
    PRINT_ERROR,        // print in red color
    PRINT_NOTICE        // print in cyan color
} print_type_t;

void    Com_LPrintf(print_type_t type, const char *fmt, ...)
q_printf(2, 3);
void    Com_Error(error_type_t code, const char *fmt, ...)
q_noreturn q_printf(2, 3);

#define Com_Printf(...) Com_LPrintf(PRINT_ALL, __VA_ARGS__)
#define Com_WPrintf(...) Com_LPrintf(PRINT_WARNING, __VA_ARGS__)
#define Com_EPrintf(...) Com_LPrintf(PRINT_ERROR, __VA_ARGS__)

#define Q_assert(expr) \
    do { if (!(expr)) Com_Error(ERR_FATAL, "%s: assertion `%s' failed", __func__, #expr); } while (0)

// game print flags
#define PRINT_LOW           0       // pickup messages
#define PRINT_MEDIUM        1       // death messages
#define PRINT_HIGH          2       // critical messages
#define PRINT_CHAT          3       // chat messages    

// destination class for gi.multicast()
typedef enum {
    MULTICAST_ALL,
    MULTICAST_PHS,
    MULTICAST_PVS,
    MULTICAST_ALL_R,
    MULTICAST_PHS_R,
    MULTICAST_PVS_R
} multicast_t;

/*
==============================================================

MATHLIB

==============================================================
*/

typedef float vec_t;
typedef vec_t vec2_t[2];
typedef vec_t vec3_t[3];
typedef vec_t vec4_t[4];
typedef vec_t vec5_t[5];

typedef vec_t quat_t[4];

typedef float mat4_t[16];

typedef union {
    uint32_t u32;
    uint8_t u8[4];
} color_t;

typedef int fixed4_t;
typedef int fixed8_t;
typedef int fixed16_t;

#ifndef M_PI
#define M_PI        3.14159265358979323846  // matches value in gcc v2 math.h
#endif

struct cplane_s;

extern const vec3_t vec3_origin;

typedef struct vrect_s {
    int             x, y, width, height;
} vrect_t;

#define DEG2RAD(a)      ((a) * (M_PI / 180))
#define RAD2DEG(a)      ((a) * (180 / M_PI))

#define ALIGN(x, a)     (((x) + (a) - 1) & ~((a) - 1))

#define SWAP(type, a, b) \
    do { type SWAP_tmp = a; a = b; b = SWAP_tmp; } while (0)

#define DotProduct(x,y)         ((x)[0]*(y)[0]+(x)[1]*(y)[1]+(x)[2]*(y)[2])
#define CrossProduct(v1,v2,cross) \
        ((cross)[0]=(v1)[1]*(v2)[2]-(v1)[2]*(v2)[1], \
         (cross)[1]=(v1)[2]*(v2)[0]-(v1)[0]*(v2)[2], \
         (cross)[2]=(v1)[0]*(v2)[1]-(v1)[1]*(v2)[0])
#define VectorSubtract(a,b,c) \
        ((c)[0]=(a)[0]-(b)[0], \
         (c)[1]=(a)[1]-(b)[1], \
         (c)[2]=(a)[2]-(b)[2])
#define VectorAdd(a,b,c) \
        ((c)[0]=(a)[0]+(b)[0], \
         (c)[1]=(a)[1]+(b)[1], \
         (c)[2]=(a)[2]+(b)[2])
#define VectorAdd3(a,b,c,d) \
        ((d)[0]=(a)[0]+(b)[0]+(c)[0], \
         (d)[1]=(a)[1]+(b)[1]+(c)[1], \
         (d)[2]=(a)[2]+(b)[2]+(c)[2])
#define VectorCopy(a,b)     ((b)[0]=(a)[0],(b)[1]=(a)[1],(b)[2]=(a)[2])
#define VectorClear(a)      ((a)[0]=(a)[1]=(a)[2]=0)
#define VectorNegate(a,b)   ((b)[0]=-(a)[0],(b)[1]=-(a)[1],(b)[2]=-(a)[2])
#define VectorInverse(a)    ((a)[0]=-(a)[0],(a)[1]=-(a)[1],(a)[2]=-(a)[2])
#define VectorSet(v, x, y, z)   ((v)[0]=(x),(v)[1]=(y),(v)[2]=(z))
#define VectorAvg(a,b,c) \
        ((c)[0]=((a)[0]+(b)[0])*0.5f, \
         (c)[1]=((a)[1]+(b)[1])*0.5f, \
         (c)[2]=((a)[2]+(b)[2])*0.5f)
#define VectorMA(a,b,c,d) \
        ((d)[0]=(a)[0]+(b)*(c)[0], \
         (d)[1]=(a)[1]+(b)*(c)[1], \
         (d)[2]=(a)[2]+(b)*(c)[2])
#define VectorVectorMA(a,b,c,d) \
        ((d)[0]=(a)[0]+(b)[0]*(c)[0], \
         (d)[1]=(a)[1]+(b)[1]*(c)[1], \
         (d)[2]=(a)[2]+(b)[2]*(c)[2])
#define VectorEmpty(v) ((v)[0]==0&&(v)[1]==0&&(v)[2]==0)
#define VectorCompare(v1,v2)    ((v1)[0]==(v2)[0]&&(v1)[1]==(v2)[1]&&(v1)[2]==(v2)[2])
#define VectorLength(v)     (sqrtf(DotProduct((v),(v))))
#define VectorLengthSquared(v)      (DotProduct((v),(v)))
#define VectorScale(in,scale,out) \
        ((out)[0]=(in)[0]*(scale), \
         (out)[1]=(in)[1]*(scale), \
         (out)[2]=(in)[2]*(scale))
#define VectorVectorScale(in,scale,out) \
        ((out)[0]=(in)[0]*(scale)[0], \
         (out)[1]=(in)[1]*(scale)[1], \
         (out)[2]=(in)[2]*(scale)[2])
#define DistanceSquared(v1,v2) \
        (((v1)[0]-(v2)[0])*((v1)[0]-(v2)[0])+ \
        ((v1)[1]-(v2)[1])*((v1)[1]-(v2)[1])+ \
        ((v1)[2]-(v2)[2])*((v1)[2]-(v2)[2]))
#define Distance(v1,v2) (sqrtf(DistanceSquared(v1,v2)))
#define LerpAngles(a,b,c,d) \
        ((d)[0]=LerpAngle((a)[0],(b)[0],c), \
         (d)[1]=LerpAngle((a)[1],(b)[1],c), \
         (d)[2]=LerpAngle((a)[2],(b)[2],c))
#define LerpVector(a,b,c,d) \
    ((d)[0]=(a)[0]+(c)*((b)[0]-(a)[0]), \
     (d)[1]=(a)[1]+(c)*((b)[1]-(a)[1]), \
     (d)[2]=(a)[2]+(c)*((b)[2]-(a)[2]))
#define LerpVector2(a,b,c,d,e) \
    ((e)[0]=(a)[0]*(c)+(b)[0]*(d), \
     (e)[1]=(a)[1]*(c)+(b)[1]*(d), \
     (e)[2]=(a)[2]*(c)+(b)[2]*(d))
#define PlaneDiff(v,p)   (DotProduct(v,(p)->normal)-(p)->dist)

#define Vector2Subtract(a,b,c)  ((c)[0]=(a)[0]-(b)[0],(c)[1]=(a)[1]-(b)[1])
#define Vector2Add(a,b,c)       ((c)[0]=(a)[0]+(b)[0],(c)[1]=(a)[1]+(b)[1])

#define Vector4Subtract(a,b,c)  ((c)[0]=(a)[0]-(b)[0],(c)[1]=(a)[1]-(b)[1],(c)[2]=(a)[2]-(b)[2],(c)[3]=(a)[3]-(b)[3])
#define Vector4Add(a,b,c)       ((c)[0]=(a)[0]+(b)[0],(c)[1]=(a)[1]+(b)[1],(c)[2]=(a)[2]+(b)[2],(c)[3]=(a)[3]+(b)[3])
#define Vector4Copy(a,b)        ((b)[0]=(a)[0],(b)[1]=(a)[1],(b)[2]=(a)[2],(b)[3]=(a)[3])
#define Vector4Clear(a)         ((a)[0]=(a)[1]=(a)[2]=(a)[3]=0)
#define Vector4Negate(a,b)      ((b)[0]=-(a)[0],(b)[1]=-(a)[1],(b)[2]=-(a)[2],(b)[3]=-(a)[3])
#define Vector4Set(v, a, b, c, d)   ((v)[0]=(a),(v)[1]=(b),(v)[2]=(c),(v)[3]=(d))
#define Vector4Compare(v1,v2)    ((v1)[0]==(v2)[0]&&(v1)[1]==(v2)[1]&&(v1)[2]==(v2)[2]&&(v1)[3]==(v2)[3])
#define Vector4MA(a,b,c,d) \
        ((d)[0]=(a)[0]+(b)*(c)[0], \
         (d)[1]=(a)[1]+(b)*(c)[1], \
         (d)[2]=(a)[2]+(b)*(c)[2], \
         (d)[3]=(a)[3]+(b)*(c)[3])

#define QuatCopy(a,b)			((b)[0]=(a)[0],(b)[1]=(a)[1],(b)[2]=(a)[2],(b)[3]=(a)[3])

void AngleVectors(const vec3_t angles, vec3_t forward, vec3_t right, vec3_t up);
vec_t VectorNormalize(vec3_t v);        // returns vector length
vec_t VectorNormalize2(const vec3_t v, vec3_t out);
void ClearBounds(vec3_t mins, vec3_t maxs);
void AddPointToBounds(const vec3_t v, vec3_t mins, vec3_t maxs);
vec_t RadiusFromBounds(const vec3_t mins, const vec3_t maxs);
void UnionBounds(const vec3_t a[2], const vec3_t b[2], vec3_t c[2]);

static inline void AnglesToAxis(const vec3_t angles, vec3_t axis[3])
{
    AngleVectors(angles, axis[0], axis[1], axis[2]);
    VectorInverse(axis[1]);
}

static inline void TransposeAxis(vec3_t axis[3])
{
    SWAP(vec_t, axis[0][1], axis[1][0]);
    SWAP(vec_t, axis[0][2], axis[2][0]);
    SWAP(vec_t, axis[1][2], axis[2][1]);
}

static inline void RotatePoint(vec3_t point, const vec3_t axis[3])
{
    vec3_t temp;

    VectorCopy(point, temp);
    point[0] = DotProduct(temp, axis[0]);
    point[1] = DotProduct(temp, axis[1]);
    point[2] = DotProduct(temp, axis[2]);
}

static inline unsigned npot32(unsigned k)
{
    if (k == 0)
        return 1;

    k--;
    k = k | (k >> 1);
    k = k | (k >> 2);
    k = k | (k >> 4);
    k = k | (k >> 8);
    k = k | (k >> 16);

    return k + 1;
}

static inline float LerpAngle(float a2, float a1, float frac)
{
    if (a1 - a2 > 180)
        a1 -= 360;
    if (a1 - a2 < -180)
        a1 += 360;
    return a2 + frac * (a1 - a2);
}

static inline float anglemod(float a)
{
    a = (360.0f / 65536) * ((int)(a * (65536 / 360.0f)) & 65535);
    return a;
}

static inline int Q_align(int value, int align)
{
    int mod = value % align;
    return mod ? value + align - mod : value;
}

static inline int Q_gcd(int a, int b)
{
    while (b != 0) {
        int t = b;
        b = a % b;
        a = t;
    }
    return a;
}

void Q_srand(uint32_t seed);
uint32_t Q_rand(void);
uint32_t Q_rand_uniform(uint32_t n);

#define clamp(a,b,c)    ((a)<(b)?(a)=(b):(a)>(c)?(a)=(c):(a))
#define cclamp(a,b,c)   ((b)>(c)?clamp(a,c,b):clamp(a,b,c))

#ifndef max
#define max(a,b) ((a)>(b)?(a):(b))
#endif

#ifndef min
#define min(a,b) ((a)<(b)?(a):(b))
#endif

#define frand()     ((int32_t)Q_rand() * 0x1p-32f + 0.5f)
#define crand()     ((int32_t)Q_rand() * 0x1p-31f)

#define Q_rint(x)   ((x) < 0 ? ((int)((x) - 0.5f)) : ((int)((x) + 0.5f)))

#define Q_IsBitSet(data, bit)   (((data)[(bit) >> 3] & (1 << ((bit) & 7))) != 0)
#define Q_SetBit(data, bit)     ((data)[(bit) >> 3] |= (1 << ((bit) & 7)))
#define Q_ClearBit(data, bit)   ((data)[(bit) >> 3] &= ~(1 << ((bit) & 7)))

//=============================================

// fast "C" macros
#define Q_isupper(c)    ((c) >= 'A' && (c) <= 'Z')
#define Q_islower(c)    ((c) >= 'a' && (c) <= 'z')
#define Q_isdigit(c)    ((c) >= '0' && (c) <= '9')
#define Q_isalpha(c)    (Q_isupper(c) || Q_islower(c))
#define Q_isalnum(c)    (Q_isalpha(c) || Q_isdigit(c))
#define Q_isprint(c)    ((c) >= 32 && (c) < 127)
#define Q_isgraph(c)    ((c) > 32 && (c) < 127)
#define Q_isspace(c)    (c == ' ' || c == '\f' || c == '\n' || \
                         c == '\r' || c == '\t' || c == '\v')

// tests if specified character is valid quake path character
#define Q_ispath(c)     (Q_isalnum(c) || (c) == '_' || (c) == '-')

// tests if specified character has special meaning to quake console
#define Q_isspecial(c)  ((c) == '\r' || (c) == '\n' || (c) == 127)

static inline int Q_tolower(int c)
{
    if (Q_isupper(c)) {
        c += ('a' - 'A');
    }
    return c;
}

static inline int Q_toupper(int c)
{
    if (Q_islower(c)) {
        c -= ('a' - 'A');
    }
    return c;
}

static inline char *Q_strlwr(char *s)
{
    char *p = s;

    while (*p) {
        *p = Q_tolower(*p);
        p++;
    }

    return s;
}

static inline char *Q_strupr(char *s)
{
    char *p = s;

    while (*p) {
        *p = Q_toupper(*p);
        p++;
    }

    return s;
}

static inline int Q_charhex(int c)
{
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    return -1;
}

// converts quake char to ASCII equivalent
static inline int Q_charascii(int c)
{
    if (Q_isspace(c)) {
        // white-space chars are output as-is
        return c;
    }
    c &= 127; // strip high bits
    if (Q_isprint(c)) {
        return c;
    }
    switch (c) {
        // handle bold brackets
        case 16: return '[';
        case 17: return ']';
    }
    return '.'; // don't output control chars, etc
}

// portable case insensitive compare
int Q_strcasecmp(const char *s1, const char *s2);
int Q_strncasecmp(const char *s1, const char *s2, size_t n);
char *Q_strcasestr(const char *s1, const char *s2);

#define Q_stricmp   Q_strcasecmp
#define Q_stricmpn  Q_strncasecmp
#define Q_stristr   Q_strcasestr

char *Q_strchrnul(const char *s, int c);
void *Q_memccpy(void *dst, const void *src, int c, size_t size);
size_t Q_strnlen(const char *s, size_t maxlen);

char *COM_SkipPath(const char *pathname);
size_t COM_StripExtension(char *out, const char *in, size_t size);
void COM_FilePath(const char *in, char *out, size_t size);
size_t COM_DefaultExtension(char *path, const char *ext, size_t size);
char *COM_FileExtension(const char *in);

#define COM_CompareExtension(in, ext) \
    Q_strcasecmp(COM_FileExtension(in), ext)

bool COM_IsFloat(const char *s);
bool COM_IsUint(const char *s);
bool COM_IsPath(const char *s);
bool COM_IsWhite(const char *s);

char *COM_Parse(const char **data_p);
// data is an in/out parm, returns a parsed out token
size_t COM_Compress(char *data);
char* GetEmptyString(size_t inputStringLength);
vec3_t* GetEmptyVector3(int size);
const char* Q_FixValue(const char* value, qboolean halfValue);
const char* Q_FixValue1(const char* value, qboolean halfValue);
const char* Q_FixValue2(const char* value);
int Q_strHas(const char* inputString, const char* searchString);

int SortStrcmp(const void *p1, const void *p2);
int SortStricmp(const void *p1, const void *p2);

size_t COM_strclr(char *s);
char *COM_StripQuotes(char *s);

// buffer safe operations
size_t Q_strlcpy(char *dst, const char *src, size_t size);
size_t Q_strlcat(char *dst, const char *src, size_t size);

#define Q_concat(dest, size, ...) \
    Q_concat_array(dest, size, (const char *[]){__VA_ARGS__, NULL})
size_t Q_concat_array(char *dest, size_t size, const char **arr);

size_t Q_vsnprintf(char *dest, size_t size, const char *fmt, va_list argptr);
size_t Q_vscnprintf(char *dest, size_t size, const char *fmt, va_list argptr);
size_t Q_snprintf(char *dest, size_t size, const char *fmt, ...) q_printf(3, 4);
size_t Q_scnprintf(char *dest, size_t size, const char *fmt, ...) q_printf(3, 4);

char    *va(const char *format, ...) q_printf(1, 2);
char    *vtos(const vec3_t v);

//=============================================

static inline uint16_t ShortSwap(uint16_t s)
{
    s = (s >> 8) | (s << 8);
    return s;
}

static inline uint32_t LongSwap(uint32_t l)
{
    l = ((l >> 8) & 0x00ff00ff) | ((l << 8) & 0xff00ff00);
    l = (l >> 16) | (l << 16);
    return l;
}

static inline float FloatSwap(float f)
{
    union {
        float f;
        uint32_t l;
    } dat1, dat2;

    dat1.f = f;
    dat2.l = LongSwap(dat1.l);
    return dat2.f;
}

#if USE_LITTLE_ENDIAN
#define BigShort    ShortSwap
#define BigLong     LongSwap
#define BigFloat    FloatSwap
#define LittleShort(x)    ((uint16_t)(x))
#define LittleLong(x)     ((uint32_t)(x))
#define LittleFloat(x)    ((float)(x))
#define MakeRawLong(b1,b2,b3,b4) (((unsigned)(b4)<<24)|((b3)<<16)|((b2)<<8)|(b1))
#define MakeRawShort(b1,b2) (((b2)<<8)|(b1))
#elif USE_BIG_ENDIAN
#define BigShort(x)     ((uint16_t)(x))
#define BigLong(x)      ((uint32_t)(x))
#define BigFloat(x)     ((float)(x))
#define LittleShort ShortSwap
#define LittleLong  LongSwap
#define LittleFloat FloatSwap
#define MakeRawLong(b1,b2,b3,b4) (((unsigned)(b1)<<24)|((b2)<<16)|((b3)<<8)|(b4))
#define MakeRawShort(b1,b2) (((b1)<<8)|(b2))
#else
#error Unknown byte order
#endif

#define MakeLittleLong(b1,b2,b3,b4) (((unsigned)(b4)<<24)|((b3)<<16)|((b2)<<8)|(b1))

#define LittleVector(a,b) \
    ((b)[0]=LittleFloat((a)[0]),\
     (b)[1]=LittleFloat((a)[1]),\
     (b)[2]=LittleFloat((a)[2]))

static inline void LittleBlock(void *out, const void *in, size_t size)
{
    memcpy(out, in, size);
#if USE_BIG_ENDIAN
    for (int i = 0; i < size / 4; i++)
        ((uint32_t *)out)[i] = LittleLong(((uint32_t *)out)[i]);
#endif
}

#if USE_BGRA
#define MakeColor(r, g, b, a)   MakeRawLong(b, g, r, a)
#else
#define MakeColor(r, g, b, a)   MakeRawLong(r, g, b, a)
#endif

//=============================================

//
// key / value info strings
//
#define MAX_INFO_KEY        64
#define MAX_INFO_VALUE      64
#define MAX_INFO_STRING     512

char    *Info_ValueForKey(const char *s, const char *key);
void    Info_RemoveKey(char *s, const char *key);
bool    Info_SetValueForKey(char *s, const char *key, const char *value);
bool    Info_Validate(const char *s);
size_t  Info_SubValidate(const char *s);
void    Info_NextPair(const char **string, char *key, char *value);
void    Info_Print(const char *infostring);

/*
==========================================================

CVARS (console variables)

==========================================================
*/

#ifndef CVAR
#define CVAR

#define CVAR_ARCHIVE    1   // set to cause it to be saved to vars.rc
#define CVAR_USERINFO   2   // added to userinfo  when changed
#define CVAR_SERVERINFO 4   // added to serverinfo when changed
#define CVAR_NOSET      8   // don't allow change from console at all,
                            // but can be set from the command line
#define CVAR_LATCH      16  // save changes until server restart

struct cvar_s;
struct genctx_s;

typedef void (*xchanged_t)(struct cvar_s *);
typedef void (*xgenerator_t)(struct genctx_s *);

// nothing outside the cvar.*() functions should modify these fields!
typedef struct cvar_s {
    char        *name;
    char        *string;
    char        *latched_string;    // for CVAR_LATCH vars
    int         flags;
    qboolean    modified;   // set each time the cvar is changed
    float       value;
    struct cvar_s *next;

// ------ new stuff ------
    int         integer;
    char        *default_string;
    xchanged_t      changed;
    xgenerator_t    generator;
    struct cvar_s   *hashNext;
} cvar_t;

#endif      // CVAR

/*
==============================================================

COLLISION DETECTION

==============================================================
*/

// lower bits are stronger, and will eat weaker brushes completely
#define CONTENTS_SOLID          1       // an eye is never valid in a solid
#define CONTENTS_WINDOW         2       // translucent, but not watery
#define CONTENTS_AUX            4
#define CONTENTS_LAVA           8
#define CONTENTS_SLIME          16
#define CONTENTS_WATER          32
#define CONTENTS_MIST           64
#define LAST_VISIBLE_CONTENTS   64

// remaining contents are non-visible, and don't eat brushes

// A Quake III map's trigger brushes (bsp_q3.c). Nothing traces for it, and a
// trigger is not in the solid list anyway, except for g_q3.c's exact test of
// whether a player is in a jump pad (q3_trigger_contact).
#define CONTENTS_TRIGGER        0x1000

#define CONTENTS_AREAPORTAL     0x8000

#define CONTENTS_PLAYERCLIP     0x10000
#define CONTENTS_MONSTERCLIP    0x20000

// currents can be added to any other contents, and may be mixed
#define CONTENTS_CURRENT_0      0x40000
#define CONTENTS_CURRENT_90     0x80000
#define CONTENTS_CURRENT_180    0x100000
#define CONTENTS_CURRENT_270    0x200000
#define CONTENTS_CURRENT_UP     0x400000
#define CONTENTS_CURRENT_DOWN   0x800000

#define CONTENTS_ORIGIN         0x1000000   // removed before bsping an entity

#define CONTENTS_MONSTER        0x2000000   // should never be on a brush, only in game
#define CONTENTS_DEADMONSTER    0x4000000
#define CONTENTS_DETAIL         0x8000000   // brushes to be added after vis leafs
#define CONTENTS_TRANSLUCENT    0x10000000  // auto set if any surface has trans
#define CONTENTS_LADDER         0x20000000



#define SURF_LIGHT      0x1     // value will hold the light strength

#define SURF_SLICK      0x2     // effects game physics

#define SURF_SKY        0x4     // don't draw, but add to skybox
#define SURF_WARP       0x8     // turbulent water warp
#define SURF_TRANS33    0x10
#define SURF_TRANS66    0x20
#define SURF_FLOWING    0x40    // scroll towards angle
#define SURF_NODRAW     0x80    // don't bother referencing the texture

#define SURF_ALPHATEST  0x02000000  // used by kmquake2

// [Sam-KEX] Surface flags added by the Quake II rerelease (game.h surfflags_t).
// These are per-face, not per-material: the same texture can be static on one
// face and scrolling on another (see tomf/tf_blood01 in mgu1m1/2/3/5).
#define SURF_N64_UV             0x10000000  // stretches texture UVs (x0.5 on both axes)
#define SURF_N64_SCROLL_X       0x20000000  // texture scroll along the S axis
#define SURF_N64_SCROLL_Y       0x40000000  // texture scroll along the T axis
#define SURF_N64_SCROLL_FLIP    0x80000000  // flip the scroll direction

#define SURF_N64_SCROLL_MASK    (SURF_N64_SCROLL_X | SURF_N64_SCROLL_Y | SURF_N64_SCROLL_FLIP)



// content masks
#define MASK_ALL                (-1)
#define MASK_SOLID              (CONTENTS_SOLID|CONTENTS_WINDOW)
#define MASK_PLAYERSOLID        (CONTENTS_SOLID|CONTENTS_PLAYERCLIP|CONTENTS_WINDOW|CONTENTS_MONSTER)
#define MASK_DEADSOLID          (CONTENTS_SOLID|CONTENTS_PLAYERCLIP|CONTENTS_WINDOW)
#define MASK_MONSTERSOLID       (CONTENTS_SOLID|CONTENTS_MONSTERCLIP|CONTENTS_WINDOW|CONTENTS_MONSTER)
#define MASK_WATER              (CONTENTS_WATER|CONTENTS_LAVA|CONTENTS_SLIME)
#define MASK_OPAQUE             (CONTENTS_SOLID|CONTENTS_SLIME|CONTENTS_LAVA)
#define MASK_SHOT               (CONTENTS_SOLID|CONTENTS_MONSTER|CONTENTS_WINDOW|CONTENTS_DEADMONSTER)
#define MASK_CURRENT            (CONTENTS_CURRENT_0|CONTENTS_CURRENT_90|CONTENTS_CURRENT_180|CONTENTS_CURRENT_270|CONTENTS_CURRENT_UP|CONTENTS_CURRENT_DOWN)


// gi.BoxEdicts() can return a list of either solid or trigger entities
// FIXME: eliminate AREA_ distinction?
#define AREA_SOLID      1
#define AREA_TRIGGERS   2


// plane_t structure
typedef struct cplane_s {
    vec3_t  normal;
    float   dist;
    byte    type;           // for fast side tests
    byte    signbits;       // signx + (signy<<1) + (signz<<1)
    byte    pad[2];
} cplane_t;

// 0-2 are axial planes
#define PLANE_X         0
#define PLANE_Y         1
#define PLANE_Z         2

// 3-5 are non-axial planes snapped to the nearest
#define PLANE_ANYX      3
#define PLANE_ANYY      4
#define PLANE_ANYZ      5

// planes (x&~1) and (x&~1)+1 are always opposites

#define PLANE_NON_AXIAL 6

typedef struct csurface_s {
    char        name[16];
    int         flags;
    int         value;
} csurface_t;

// a trace is returned when a box is swept through the world
typedef struct {
    qboolean    allsolid;   // if true, plane is not valid
    qboolean    startsolid; // if true, the initial point was in a solid area
    float       fraction;   // time completed, 1.0 = didn't hit anything
    vec3_t      endpos;     // final position
    cplane_t    plane;      // surface normal at impact
    csurface_t  *surface;   // surface hit
    int         contents;   // contents on other side of surface hit
    struct edict_s  *ent;       // not set by CM_*() functions
} trace_t;

// pmove_state_t is the information necessary for client side movement
// prediction
typedef enum {
    // can accelerate and turn
    PM_NORMAL,
    PM_SPECTATOR,
    // no acceleration or turning
    PM_DEAD,
    PM_GIB,     // different bounding box
    PM_FREEZE
} pmtype_t;

// pmove->pm_flags
#define PMF_DUCKED          1
#define PMF_JUMP_HELD       2
#define PMF_ON_GROUND       4
#define PMF_TIME_WATERJUMP  8   // pm_time is waterjump
#define PMF_TIME_LAND       16  // pm_time is time before rejump
#define PMF_TIME_TELEPORT   32  // pm_time is non-moving time
#define PMF_NO_PREDICTION   64  // temporarily disables prediction (used for grappling hook)
#define PMF_TELEPORT_BIT    128 // used by q2pro

// this structure needs to be communicated bit-accurate
// from the server to the client to guarantee that
// prediction stays in sync, so no floats are used.
// if any part of the game code modifies this struct, it
// will result in a prediction error of some degree.
typedef struct {
    pmtype_t    pm_type;

    int         origin[3];      // 12.3 - an int, not stock's short: maps past +-4096
                                // (Team Arena's mpterra1-3) wrapped. The wire stays
                                // 16-bit on every other map (msg.c, MSG_SetWideCoords)
    short       velocity[3];    // 12.3
    byte        pm_flags;       // ducked, jump_held, etc
    byte        pm_time;        // each unit = 8 ms
    short       gravity;
    short       delta_angles[3];    // add to command angles to get view direction
                                    // changed by spawns, rotating objects, and teleporters
} pmove_state_t;


//
// button bits
//
#define BUTTON_ATTACK       1
#define BUTTON_USE          2
#define BUTTON_ANY          128         // any key whatsoever


// usercmd_t is sent to the server each client frame
typedef struct usercmd_s {
    byte    msec;
    byte    buttons;
    short   angles[3];
    short   forwardmove, sidemove, upmove;
    byte    impulse;        // remove?
    byte    lightlevel;     // light level the player is standing on
} usercmd_t;


#define MAXTOUCH    32
typedef struct {
    // state (in / out)
    pmove_state_t   s;

    // command (in)
    usercmd_t       cmd;
    qboolean        snapinitial;    // if s has been changed outside pmove

    // results (out)
    int         numtouch;
    struct edict_s  *touchents[MAXTOUCH];

    vec3_t      viewangles;         // clamped
    float       viewheight;

    vec3_t      mins, maxs;         // bounding box size

    struct edict_s  *groundentity;
    int         watertype;
    int         waterlevel;

    // callbacks to test the world
    trace_t     (* q_gameabi trace)(const vec3_t start, const vec3_t mins, const vec3_t maxs, const vec3_t end);
    int         (*pointcontents)(const vec3_t point);
} pmove_t;


// entity_state_t->effects
// Effects are things handled on the client side (lights, particles, frame animations)
// that happen constantly on the given entity.
// An entity that has effects will be sent to the client
// even if it has a zero index model.
#define EF_ROTATE           0x00000001      // rotate (bonus items)
#define EF_GIB              0x00000002      // leave a trail
#define EF_GIBSCALE         0x00000003
// rerelease - a misc_explobox burning down its fuse. This was the last free bit
// in the 32-bit effects field (EF_GIBSCALE is the ROTATE|GIB combination, not a
// bit of its own). The rerelease has it at bit 35 of a 64-bit field; there is no
// room for that here, so do not add another EF_ without widening the protocol.
#define EF_BARREL_EXPLODING 0x00000004
#define EF_BLASTER          0x00000008      // redlight + trail
#define EF_ROCKET           0x00000010      // redlight + trail
#define EF_GRENADE          0x00000020
#define EF_HYPERBLASTER     0x00000040
#define EF_BFG              0x00000080
#define EF_COLOR_SHELL      0x00000100
#define EF_POWERSCREEN      0x00000200
#define EF_ANIM01           0x00000400      // automatically cycle between frames 0 and 1 at 2 hz
#define EF_ANIM23           0x00000800      // automatically cycle between frames 2 and 3 at 2 hz
#define EF_ANIM_ALL         0x00001000      // automatically cycle through all frames at 2hz
#define EF_ANIM_ALLFAST     0x00002000      // automatically cycle through all frames at 10hz
#define EF_FLIES            0x00004000
#define EF_QUAD             0x00008000
#define EF_PENT             0x00010000
#define EF_TELEPORTER       0x00020000      // particle fountain
#define EF_FLAG1            0x00040000
#define EF_FLAG2            0x00080000
// RAFAEL
#define EF_IONRIPPER        0x00100000
#define EF_GREENGIB         0x00200000
#define EF_BLUEHYPERBLASTER 0x00400000
#define EF_SPINNINGLIGHTS   0x00800000
#define EF_PLASMA           0x01000000
#define EF_TRAP             0x02000000

//ROGUE
#define EF_TRACKER          0x04000000
#define EF_DOUBLE           0x08000000
#define EF_SPHERETRANS      0x10000000
#define EF_TAGTRAIL         0x20000000
#define EF_HALF_DAMAGE      0x40000000
#define EF_TRACKERTRAIL     0x80000000
//ROGUE

// entity_state_t->renderfx flags
#define RF_MINLIGHT         1       // allways have some light (viewmodel)
#define RF_VIEWERMODEL      2       // don't draw through eyes, only mirrors
#define RF_WEAPONMODEL      4       // only draw through eyes
#define RF_FULLBRIGHT       8       // allways draw full intensity
#define RF_DEPTHHACK        16      // for view weapon Z crunching
#define RF_TRANSLUCENT      32
#define RF_FRAMELERP        64
#define RF_BEAM             128
#define RF_CUSTOMSKIN       256     // skin is an index in image_precache
#define RF_GLOW             512     // pulse lighting for bonus items
#define RF_SHELL_RED        1024
#define RF_SHELL_GREEN      2048
#define RF_SHELL_BLUE       4096
#define RF_NOSHADOW         8192    // used by YQ2

//ROGUE
#define RF_IR_VISIBLE       0x00008000      // 32768
#define RF_SHELL_DOUBLE     0x00010000      // 65536
#define RF_SHELL_HALF_DAM   0x00020000
#define RF_USE_DISGUISE     0x00040000
//ROGUE

// rerelease. Bits 20 and 21 were the first free ones; the full 32 bits of
// renderfx already go over the wire (U_RENDERFX8|U_RENDERFX16 in msg.c).
// [Q2RTX] Which VIEW an effect belongs to. Both are for entities that render
// through the EFFECTS path (explosions, muzzle flashes) - those are sorted by
// model_class, so the RF_WEAPONMODEL / RF_VIEWERMODEL trick the beam uses is
// unavailable to them: vkpt's entity sort tests those two BEFORE MCLASS_FLASH
// and would route the flash into the regular model pass, where it renders as a
// flat opaque slab instead of a soft additive flash. See entities.c.
//
// Instead these mark the primitive's material, and the effects ray skips the
// ones that do not belong to the view being drawn.
#define RF_FIRST_PERSON_FX  0x00080000      // primary rays only - not in mirrors
#define RF_REFLECTION_FX    0x00400000      // mirrors only - not in primary rays

#define RF_CUSTOM_LIGHT     0x00100000      // target_light: s.frame is the radius, s.skinnum the packed RGBA
#define RF_FLARE            0x00200000      // misc_flare: see SP_misc_flare for the rest of the state

// [Q2RTX] An RF_BEAM placed by the MAP (target_laser, target_mal_laser), set by
// the game. The RTX renderers light the fog from a map's beams on the froxel
// grid's long history with the other fixtures, and from beams a monster fires
// (the lasergun soldier, the brain's eyes, the guardian, the fixbot) or the
// player's weapons on the short one (pt_fog_froxel_map_beams). Bit 27: the
// rerelease's renderfx stop at bit 26, so neither a KEX server nor a KEX demo
// can set it by accident. Without it a beam is treated as fire, as before.
#define RF_BEAM_FIXTURE     0x08000000

// [Q2RTX] The bot match's Quake III weapons (g_q3_weapons, baseq2 g_q3weap.c),
// bit 30: past the client-only RF_Q3_QUAD and RF_CLOAK (refresh.h), and the
// client takes it off before the renderer sees the entity (entities.c).
// RF_Q3_ITEM, on an entity with a model: a gun pickup carrying both games'
// guns - modelindex is Quake II's and modelindex2 Quake III's; each client
// draws the one its own player takes (Quake III's half as big again).
// RF_Q3_SPRITE, the same bit on one with no model: a Quake III missile drawn
// as a sprite, s.frame says which (client q3weapons.c).
#define RF_Q3_ITEM          0x40000000
#define RF_Q3_SPRITE        RF_Q3_ITEM
#define Q3_SPRITE_PLASMA    0

// ps.gunframe while a Quake III gun is in hand: its state in the top two bits
// and the shots fired below, which the view weapon's flash and recoil key on
#define Q3_GUNFRAME_READY       0x00
#define Q3_GUNFRAME_RAISING     0x40
#define Q3_GUNFRAME_DROPPING    0x80
#define Q3_GUNFRAME_FIRING      0xC0
#define Q3_GUNFRAME_STATE       0xC0
#define Q3_GUNFRAME_SHOTS       0x3F

// the rerelease aliases these two as well - a flare is never a viewmodel, so
// RF_MINLIGHT is free to mean "do not turn to face the camera".
#define RF_FLARE_LOCK_ANGLE RF_MINLIGHT

// misc_flare has to reach the client through modelindex2/3/4, which are
// bytes. Size covers 0.3 to 4.2, fade distances cover 8 to 512.
#define FLARE_SCALE_UNIT    0.02f
#define FLARE_FADE_UNIT     4.0f

// world-space half size of a flare quad at "radius" 1
#define FLARE_BASE_SIZE     16.0f

// player_state_t->refdef flags
#define RDF_UNDERWATER      1       // warp the screen as apropriate
#define RDF_NOWORLDMODEL    2       // used for player configuration screen

//ROGUE
#define RDF_IRGOGGLES       4
#define RDF_UVGOGGLES       8
//ROGUE

//
// muzzle flashes / player effects
//
enum {
    MZ_BLASTER,
    MZ_MACHINEGUN,
    MZ_SHOTGUN,
    MZ_CHAINGUN1,
    MZ_CHAINGUN2,
    MZ_CHAINGUN3,
    MZ_RAILGUN,
    MZ_ROCKET,
    MZ_GRENADE,
    MZ_LOGIN,
    MZ_LOGOUT,
    MZ_RESPAWN,
    MZ_BFG,
    MZ_SSHOTGUN,
    MZ_HYPERBLASTER,
    MZ_ITEMRESPAWN,

// RAFAEL
    MZ_IONRIPPER,
    MZ_BLUEHYPERBLASTER,
    MZ_PHALANX,

//ROGUE
    MZ_ETF_RIFLE = 30,
    MZ_PROX,            // 31 - was MZ_UNUSED; this is the slot rogue gives it
    MZ_SHOTGUN2,
    MZ_HEATBEAM,
    MZ_BLASTER2,
    MZ_TRACKER,
    MZ_NUKE1,
    MZ_NUKE2,
    MZ_NUKE4,
    MZ_NUKE8,
//ROGUE
// Q2RTX
#define MZ_FLARE            40
// A plain coloured dlight with no particles, sound or muzzle offset. The game
// uses it to light spaces that have no emissive material for the path tracer -
// the MGU drop pods are lit by a `light` entity, which Q2RTX does not render.
// Appended, never inserted: these numbers go over the wire.
#define MZ_PODLIGHT         41
// Quake III's weapons (bot match, g_q3_weapons): the muzzle light only, in
// the gun's own colour - their sounds come from the game, and their flash
// model is the client's view weapon. Gauntlet first, BFG10K last.
#define MZ_Q3_GAUNTLET      42
#define MZ_Q3_MACHINEGUN    43
#define MZ_Q3_SHOTGUN       44
#define MZ_Q3_GRENADE       45
#define MZ_Q3_ROCKET        46
#define MZ_Q3_LIGHTNING     47
#define MZ_Q3_RAILGUN       48
#define MZ_Q3_PLASMAGUN     49
#define MZ_Q3_BFG           50
// Quake III's grappling hook (g_q3weap.c, g_q3_grapple): appended
#define MZ_Q3_GRAPPLE       51
// Team Arena's guns (g_q3weap.c, on its maps): appended
#define MZ_Q3_NAILGUN       52
#define MZ_Q3_PROX          53
#define MZ_Q3_CHAINGUN      54
// Q2RTX

    MZ_SILENCED = 128,  // bit flag ORed with one of the above numbers
};

//
// monster muzzle flashes
//
enum {
    MZ2_TANK_BLASTER_1 = 1, MZ2_TANK_BLASTER_2, MZ2_TANK_BLASTER_3,
    MZ2_TANK_MACHINEGUN_1, MZ2_TANK_MACHINEGUN_2, MZ2_TANK_MACHINEGUN_3,
    MZ2_TANK_MACHINEGUN_4, MZ2_TANK_MACHINEGUN_5, MZ2_TANK_MACHINEGUN_6,
    MZ2_TANK_MACHINEGUN_7, MZ2_TANK_MACHINEGUN_8, MZ2_TANK_MACHINEGUN_9,
    MZ2_TANK_MACHINEGUN_10, MZ2_TANK_MACHINEGUN_11, MZ2_TANK_MACHINEGUN_12,
    MZ2_TANK_MACHINEGUN_13, MZ2_TANK_MACHINEGUN_14, MZ2_TANK_MACHINEGUN_15,
    MZ2_TANK_MACHINEGUN_16, MZ2_TANK_MACHINEGUN_17, MZ2_TANK_MACHINEGUN_18,
    MZ2_TANK_MACHINEGUN_19, MZ2_TANK_ROCKET_1, MZ2_TANK_ROCKET_2,
    MZ2_TANK_ROCKET_3, MZ2_INFANTRY_MACHINEGUN_1, MZ2_INFANTRY_MACHINEGUN_2,
    MZ2_INFANTRY_MACHINEGUN_3, MZ2_INFANTRY_MACHINEGUN_4,
    MZ2_INFANTRY_MACHINEGUN_5, MZ2_INFANTRY_MACHINEGUN_6,
    MZ2_INFANTRY_MACHINEGUN_7, MZ2_INFANTRY_MACHINEGUN_8,
    MZ2_INFANTRY_MACHINEGUN_9, MZ2_INFANTRY_MACHINEGUN_10,
    MZ2_INFANTRY_MACHINEGUN_11, MZ2_INFANTRY_MACHINEGUN_12,
    MZ2_INFANTRY_MACHINEGUN_13, MZ2_SOLDIER_BLASTER_1, MZ2_SOLDIER_BLASTER_2,
    MZ2_SOLDIER_SHOTGUN_1, MZ2_SOLDIER_SHOTGUN_2, MZ2_SOLDIER_MACHINEGUN_1,
    MZ2_SOLDIER_MACHINEGUN_2, MZ2_GUNNER_MACHINEGUN_1, MZ2_GUNNER_MACHINEGUN_2,
    MZ2_GUNNER_MACHINEGUN_3, MZ2_GUNNER_MACHINEGUN_4, MZ2_GUNNER_MACHINEGUN_5,
    MZ2_GUNNER_MACHINEGUN_6, MZ2_GUNNER_MACHINEGUN_7, MZ2_GUNNER_MACHINEGUN_8,
    MZ2_GUNNER_GRENADE_1, MZ2_GUNNER_GRENADE_2, MZ2_GUNNER_GRENADE_3,
    MZ2_GUNNER_GRENADE_4, MZ2_CHICK_ROCKET_1, MZ2_FLYER_BLASTER_1,
    MZ2_FLYER_BLASTER_2, MZ2_MEDIC_BLASTER_1, MZ2_GLADIATOR_RAILGUN_1,
    MZ2_HOVER_BLASTER_1, MZ2_ACTOR_MACHINEGUN_1, MZ2_SUPERTANK_MACHINEGUN_1,
    MZ2_SUPERTANK_MACHINEGUN_2, MZ2_SUPERTANK_MACHINEGUN_3,
    MZ2_SUPERTANK_MACHINEGUN_4, MZ2_SUPERTANK_MACHINEGUN_5,
    MZ2_SUPERTANK_MACHINEGUN_6, MZ2_SUPERTANK_ROCKET_1, MZ2_SUPERTANK_ROCKET_2,
    MZ2_SUPERTANK_ROCKET_3, MZ2_BOSS2_MACHINEGUN_L1, MZ2_BOSS2_MACHINEGUN_L2,
    MZ2_BOSS2_MACHINEGUN_L3, MZ2_BOSS2_MACHINEGUN_L4, MZ2_BOSS2_MACHINEGUN_L5,
    MZ2_BOSS2_ROCKET_1, MZ2_BOSS2_ROCKET_2, MZ2_BOSS2_ROCKET_3,
    MZ2_BOSS2_ROCKET_4, MZ2_FLOAT_BLASTER_1, MZ2_SOLDIER_BLASTER_3,
    MZ2_SOLDIER_SHOTGUN_3, MZ2_SOLDIER_MACHINEGUN_3, MZ2_SOLDIER_BLASTER_4,
    MZ2_SOLDIER_SHOTGUN_4, MZ2_SOLDIER_MACHINEGUN_4, MZ2_SOLDIER_BLASTER_5,
    MZ2_SOLDIER_SHOTGUN_5, MZ2_SOLDIER_MACHINEGUN_5, MZ2_SOLDIER_BLASTER_6,
    MZ2_SOLDIER_SHOTGUN_6, MZ2_SOLDIER_MACHINEGUN_6, MZ2_SOLDIER_BLASTER_7,
    MZ2_SOLDIER_SHOTGUN_7, MZ2_SOLDIER_MACHINEGUN_7, MZ2_SOLDIER_BLASTER_8,
    MZ2_SOLDIER_SHOTGUN_8, MZ2_SOLDIER_MACHINEGUN_8,

// --- Xian shit below ---
    MZ2_MAKRON_BFG, MZ2_MAKRON_BLASTER_1, MZ2_MAKRON_BLASTER_2,
    MZ2_MAKRON_BLASTER_3, MZ2_MAKRON_BLASTER_4, MZ2_MAKRON_BLASTER_5,
    MZ2_MAKRON_BLASTER_6, MZ2_MAKRON_BLASTER_7, MZ2_MAKRON_BLASTER_8,
    MZ2_MAKRON_BLASTER_9, MZ2_MAKRON_BLASTER_10, MZ2_MAKRON_BLASTER_11,
    MZ2_MAKRON_BLASTER_12, MZ2_MAKRON_BLASTER_13, MZ2_MAKRON_BLASTER_14,
    MZ2_MAKRON_BLASTER_15, MZ2_MAKRON_BLASTER_16, MZ2_MAKRON_BLASTER_17,
    MZ2_MAKRON_RAILGUN_1, MZ2_JORG_MACHINEGUN_L1, MZ2_JORG_MACHINEGUN_L2,
    MZ2_JORG_MACHINEGUN_L3, MZ2_JORG_MACHINEGUN_L4, MZ2_JORG_MACHINEGUN_L5,
    MZ2_JORG_MACHINEGUN_L6, MZ2_JORG_MACHINEGUN_R1, MZ2_JORG_MACHINEGUN_R2,
    MZ2_JORG_MACHINEGUN_R3, MZ2_JORG_MACHINEGUN_R4, MZ2_JORG_MACHINEGUN_R5,
    MZ2_JORG_MACHINEGUN_R6, MZ2_JORG_BFG_1, MZ2_BOSS2_MACHINEGUN_R1,
    MZ2_BOSS2_MACHINEGUN_R2, MZ2_BOSS2_MACHINEGUN_R3, MZ2_BOSS2_MACHINEGUN_R4,
    MZ2_BOSS2_MACHINEGUN_R5,

//ROGUE
    MZ2_CARRIER_MACHINEGUN_L1, MZ2_CARRIER_MACHINEGUN_R1, MZ2_CARRIER_GRENADE,
    MZ2_TURRET_MACHINEGUN, MZ2_TURRET_ROCKET, MZ2_TURRET_BLASTER,
    MZ2_STALKER_BLASTER, MZ2_DAEDALUS_BLASTER, MZ2_MEDIC_BLASTER_2,
    MZ2_CARRIER_RAILGUN, MZ2_WIDOW_DISRUPTOR, MZ2_WIDOW_BLASTER,
    MZ2_WIDOW_RAIL, MZ2_WIDOW_PLASMABEAM, MZ2_CARRIER_MACHINEGUN_L2,
    MZ2_CARRIER_MACHINEGUN_R2, MZ2_WIDOW_RAIL_LEFT, MZ2_WIDOW_RAIL_RIGHT,
    MZ2_WIDOW_BLASTER_SWEEP1, MZ2_WIDOW_BLASTER_SWEEP2,
    MZ2_WIDOW_BLASTER_SWEEP3, MZ2_WIDOW_BLASTER_SWEEP4,
    MZ2_WIDOW_BLASTER_SWEEP5, MZ2_WIDOW_BLASTER_SWEEP6,
    MZ2_WIDOW_BLASTER_SWEEP7, MZ2_WIDOW_BLASTER_SWEEP8,
    MZ2_WIDOW_BLASTER_SWEEP9, MZ2_WIDOW_BLASTER_100, MZ2_WIDOW_BLASTER_90,
    MZ2_WIDOW_BLASTER_80, MZ2_WIDOW_BLASTER_70, MZ2_WIDOW_BLASTER_60,
    MZ2_WIDOW_BLASTER_50, MZ2_WIDOW_BLASTER_40, MZ2_WIDOW_BLASTER_30,
    MZ2_WIDOW_BLASTER_20, MZ2_WIDOW_BLASTER_10, MZ2_WIDOW_BLASTER_0,
    MZ2_WIDOW_BLASTER_10L, MZ2_WIDOW_BLASTER_20L, MZ2_WIDOW_BLASTER_30L,
    MZ2_WIDOW_BLASTER_40L, MZ2_WIDOW_BLASTER_50L, MZ2_WIDOW_BLASTER_60L,
    MZ2_WIDOW_BLASTER_70L, MZ2_WIDOW_RUN_1, MZ2_WIDOW_RUN_2, MZ2_WIDOW_RUN_3,
    MZ2_WIDOW_RUN_4, MZ2_WIDOW_RUN_5, MZ2_WIDOW_RUN_6, MZ2_WIDOW_RUN_7,
    MZ2_WIDOW_RUN_8, MZ2_CARRIER_ROCKET_1, MZ2_CARRIER_ROCKET_2,
    MZ2_CARRIER_ROCKET_3, MZ2_CARRIER_ROCKET_4, MZ2_WIDOW2_BEAMER_1,
    MZ2_WIDOW2_BEAMER_2, MZ2_WIDOW2_BEAMER_3, MZ2_WIDOW2_BEAMER_4,
    MZ2_WIDOW2_BEAMER_5, MZ2_WIDOW2_BEAM_SWEEP_1, MZ2_WIDOW2_BEAM_SWEEP_2,
    MZ2_WIDOW2_BEAM_SWEEP_3, MZ2_WIDOW2_BEAM_SWEEP_4, MZ2_WIDOW2_BEAM_SWEEP_5,
    MZ2_WIDOW2_BEAM_SWEEP_6, MZ2_WIDOW2_BEAM_SWEEP_7, MZ2_WIDOW2_BEAM_SWEEP_8,
    MZ2_WIDOW2_BEAM_SWEEP_9, MZ2_WIDOW2_BEAM_SWEEP_10,
    MZ2_WIDOW2_BEAM_SWEEP_11,
//ROGUE

    // Rerelease: the soldier's PRONE muzzle flashes (soldier_move_attack5).
    // Appended at the end on purpose - these indices go over the wire and are
    // used to index monster_flash_offset[], so nothing may be inserted mid-list.
    MZ2_SOLDIER_BLASTER_9, MZ2_SOLDIER_SHOTGUN_9, MZ2_SOLDIER_MACHINEGUN_9,

    // Rerelease: the infantry's run-and-gun flashes.  14-21 are one per frame of
    // run201-208 (infantry_move_attack4); 22 is the attak416 shot.
    MZ2_INFANTRY_MACHINEGUN_14, MZ2_INFANTRY_MACHINEGUN_15,
    MZ2_INFANTRY_MACHINEGUN_16, MZ2_INFANTRY_MACHINEGUN_17,
    MZ2_INFANTRY_MACHINEGUN_18, MZ2_INFANTRY_MACHINEGUN_19,
    MZ2_INFANTRY_MACHINEGUN_20, MZ2_INFANTRY_MACHINEGUN_21,
    MZ2_INFANTRY_MACHINEGUN_22,

    // Rerelease: the gunner's second, front-on grenade throw
    // (gunner_move_attack_grenade2, on the appended attak305-324 frames).
    MZ2_GUNNER_GRENADE2_1, MZ2_GUNNER_GRENADE2_2,
    MZ2_GUNNER_GRENADE2_3, MZ2_GUNNER_GRENADE2_4,

    // Rerelease: monster_guncmdr. APPENDED, never inserted - these values go
    // over the wire as a single byte and index monster_flash_offset[256], so
    // inserting mid-list would silently repoint every flash after it.
    MZ2_GUNCMDR_CHAINGUN_1, MZ2_GUNCMDR_CHAINGUN_2,
    MZ2_GUNCMDR_GRENADE_MORTAR_1, MZ2_GUNCMDR_GRENADE_MORTAR_2,
    MZ2_GUNCMDR_GRENADE_MORTAR_3,
    MZ2_GUNCMDR_GRENADE_FRONT_1, MZ2_GUNCMDR_GRENADE_FRONT_2,
    MZ2_GUNCMDR_GRENADE_FRONT_3,
    MZ2_GUNCMDR_GRENADE_CROUCH_1, MZ2_GUNCMDR_GRENADE_CROUCH_2,
    MZ2_GUNCMDR_GRENADE_CROUCH_3,

    // Rerelease: monster_arachnid's railgun, level and angled up. APPENDED.
    MZ2_ARACHNID_RAIL1, MZ2_ARACHNID_RAIL2,
    MZ2_ARACHNID_RAIL_UP1, MZ2_ARACHNID_RAIL_UP2,

    // Rerelease: the medic's HYPERBLASTER, which is a different muzzle from its
    // blaster - the arm is in a different pose for the burst, about 9 units
    // further back.  12 of the medic's 14 shots come out of here, so using the
    // blaster offset for them puts the flash out in front of the model.
    //
    // id gives this twelve offsets that sweep around the spinning barrel, and
    // its MEDIC_HYPERBLASTER1 and MEDIC_HYPERBLASTER2 tables are byte
    // identical.  We take the mean of the twelve as a single id instead: the
    // sweep spans about 4 units, and MZ2 ids are nearly exhausted (241 of 256,
    // one wire byte, never insertable mid-list).  APPENDED.
    MZ2_MEDIC_HYPERBLASTER,

    // Rerelease: the supertank's GRENADE launcher, its third attack (attak4).
    // The 1997 code never used the attak4_* frames even though the md2 has
    // them, so this needed no new animation - only the two muzzles.  APPENDED.
    MZ2_SUPERTANK_GRENADE_1,
    MZ2_SUPERTANK_GRENADE_2,

    // Rerelease: monster_guardian's hyperblaster arm.  Its two damage beams
    // are monster_dabeam() entities and carry no MZ2 id of their own, so the
    // guardian needs exactly this one.  APPENDED.
    MZ2_GUARDIAN_BLASTER,
};

// Size of monster_flash_offset[], and the ceiling on MZ2_ ids.  svc_muzzleflash2
// sent the id as one byte, which is why this is 256; svc_muzzleflash3 sends a
// short, so this can be raised if the MZ2_ list ever needs it.
#define MAX_MUZZLEFLASHES   256

extern const vec3_t monster_flash_offset[MAX_MUZZLEFLASHES];

// The medic's hyperblaster muzzle SWEEPS as the barrel spins, so one static
// offset cannot follow it - the flash sits still while the gun moves.  id gives
// the twelve shots twelve MZ2 ids; we carry one id and index this table by the
// firing frame instead, because MZ2 ids are a single wire byte and nearly gone.
//
// Indexed by (s.frame - MEDIC_FRAME_ATTACK19), 0..11.  Both the game (shot
// origin) and the client (flash + dlight) index it, which is why it lives here.
#define MEDIC_FRAME_ATTACK19    195
#define MEDIC_HYPERBLASTER_SHOTS 12
extern const vec3_t medic_hyperblaster_offset[MEDIC_HYPERBLASTER_SHOTS];


// temp entity events
//
// Temp entity events are for things that happen
// at a location seperate from any existing entity.
// Temporary entity messages are explicitly constructed
// and broadcast.
typedef enum {
    TE_GUNSHOT,
    TE_BLOOD,
    TE_BLASTER,
    TE_RAILTRAIL,
    TE_SHOTGUN,
    TE_EXPLOSION1,
    TE_EXPLOSION2,
    TE_ROCKET_EXPLOSION,
    TE_GRENADE_EXPLOSION,
    TE_SPARKS,
    TE_SPLASH,
    TE_BUBBLETRAIL,
    TE_SCREEN_SPARKS,
    TE_SHIELD_SPARKS,
    TE_BULLET_SPARKS,
    TE_LASER_SPARKS,
    TE_PARASITE_ATTACK,
    TE_ROCKET_EXPLOSION_WATER,
    TE_GRENADE_EXPLOSION_WATER,
    TE_MEDIC_CABLE_ATTACK,
    TE_BFG_EXPLOSION,
    TE_BFG_BIGEXPLOSION,
    TE_BOSSTPORT,           // used as '22' in a map, so DON'T RENUMBER!!!
    TE_BFG_LASER,
    TE_GRAPPLE_CABLE,
    TE_WELDING_SPARKS,
    TE_GREENBLOOD,
    TE_BLUEHYPERBLASTER,
    TE_PLASMA_EXPLOSION,
    TE_TUNNEL_SPARKS,
//ROGUE
    TE_BLASTER2,
    TE_RAILTRAIL2,
    TE_FLAME,
    TE_LIGHTNING,
    TE_DEBUGTRAIL,
    TE_PLAIN_EXPLOSION,
    TE_FLASHLIGHT,
    TE_FORCEWALL,
    TE_HEATBEAM,
    TE_MONSTER_HEATBEAM,
    TE_STEAM,
    TE_BUBBLETRAIL2,
    TE_MOREBLOOD,
    TE_HEATBEAM_SPARKS,
    TE_HEATBEAM_STEAM,
    TE_CHAINFIST_SMOKE,
    TE_ELECTRIC_SPARKS,
    TE_TRACKER_EXPLOSION,
    TE_TELEPORT_EFFECT,
    TE_DBALL_GOAL,
    TE_WIDOWBEAMOUT,
    TE_NUKEBLAST,
    TE_WIDOWSPLASH,
    TE_EXPLOSION1_BIG,
    TE_EXPLOSION1_NP,
    TE_FLECHETTE,
//ROGUE
// Q2RTX
	TE_FLARE,
// Q2RTX
	// Fork-local addition, not part of the stock protocol. It MUST stay at the
	// end of this enum: maps bake raw temp-entity numbers into the "style" key
	// of target_temp_entity, so every value below this one has to keep its
	// standard numbering. DON'T RENUMBER!!!
	TE_HYPERBLASTER,
	// Rerelease: the berserk's leaping ground slam. Also fork-local, so it too
	// must stay at the end - append below this, never above.
	TE_BERSERK_SLAM,
	// Rerelease: the shambler's charge-up arc. TE_LIGHTNING draws the same
	// model but fires cl_sfx_lightning every time it is parsed, and this one is
	// re-sent every frame of the wind-up - so it needs a silent twin. Same
	// packet shape as TE_PARASITE_ATTACK. Fork-local: append below, never above.
	TE_LIGHTNING_BEAM,
	// Rerelease: the compass objective marker (item_compass -> target_poi).
	// UNICAST to the player who used the compass rather than multicast, which
	// is why it carries no entity number. Fork-local: append below, never
	// above. Packet is [position][short image][short lifetime in tenths].
	TE_POI,
	// Rerelease: the compass breadcrumb trail, one packet carrying the whole
	// path. The rerelease dribbles these out one marker every 200 ms over its
	// own svc_help_path; a single unicast is simpler and there is no gameplay
	// reason for the drip. Packet is [byte count][count * position].
	// Fork-local: append below, never above.
	TE_POI_PATH,
	// Rerelease: directional damage indicators (the rerelease's svc_damage),
	// UNICAST to the player who was hit. Packet is [byte count] then count *
	// ([byte DI_* bits | damage / 3 clamped to 1..31][dir from the source to
	// the player]). Fork-local: append below, never above.
	TE_DAMAGE_INDICATOR,
	// Quake III's weapons in the bot match (g_q3weap.c), fork-local: append
	// below, never above. Packets take the shapes of their Quake II twins:
	// BULLET and PLASMA_EXPLOSION are TE_GUNSHOT's [pos][dir]; the three
	// explosions are TE_ROCKET_EXPLOSION's [pos]; RAILTRAIL is TE_RAILTRAIL's
	// [start][end]; LIGHTNING is TE_LIGHTNING's [shooter][hit 0/1][start][end].
	// Sounds are Quake III's; rockets, grenades, the rail and the BFG use
	// the Flow effects Quake II's do.
	TE_Q3_BULLET,
	TE_Q3_PLASMA_EXPLOSION,
	TE_Q3_ROCKET_EXPLOSION,
	TE_Q3_GRENADE_EXPLOSION,
	TE_Q3_BFG_EXPLOSION,
	TE_Q3_RAILTRAIL,
	TE_Q3_LIGHTNING,
	TE_Q3_SHOTGUN,      // a shotgun pellet on a wall: TE_Q3_BULLET without the ricochet
	// a player gibbed the Quake III way (g_q3.c Q3_GibEntity): [pos], the
	// body's origin. The client throws the pieces itself (q3weapons.c), as
	// Quake III's EV_GIB_PLAYER did.
	TE_Q3_GIBS,
	// Quake 1's temp entities, from its own game code (g_q1vm*.c, CS_Q1VM).
	// Fork-local: append below, never above. [byte Q1 kind] then Quake 1's own
	// payload in Quake II's encodings, so the client handles them as Quake 1's
	// cl_tent.c did, with Quake 1's sounds:
	//   TE_Q1_SPIKE .. TE_Q1_TELEPORT (0-4, 7, 8, 10, 11): [pos]
	//   TE_Q1_LIGHTNING1/2/3, TE_Q1_BEAM (5, 6, 9, 13): [short entity][start][end]
	//   TE_Q1_EXPLOSION2 (12): [pos][byte colour start][byte colour length]
	//   TE_Q1_PARTICLE (64): the particle() builtin, [pos][char dir * 16 x3]
	//                        [byte count][byte palette colour]
	//   TE_Q1_MUZZLEFLASH (65): an EF_MUZZLEFLASH, [short entity]
	//   TE_Q1_CLUSTER (66): a TE_Q1_EXPLOSION2 that a cluster grenade sent
	//                       (rogue's multi-grenade bomblets), its payload
	TE_Q1,
	// A Quake III plasma ball that hit something before any frame carried it
	// (g_q3weap.c: within its 100-unit prestep and first 100 ms, up to 300
	// units off) - TE_Q3_PLASMA_EXPLOSION's [pos][dir], then [short shooter]
	// [start], the server's muzzle. The client flies a ball there from the
	// shooter's gun and goes off on arrival (q3weapons.c). Fork-local: append
	// below, never above.
	TE_Q3_PLASMA_UNSEEN,
	// Quake III's grappling hook out (g_ctf.c, a hook fired from g_q3weap.c):
	// [short owner][short hook][hook pos], once a server frame from the throw
	// until it lets go. The client draws Quake III's line, the lightning
	// bolt from the owner's chest to the hook, and the hook's light
	// (q3weapons.c). Fork-local: append below, never above.
	TE_Q3_GRAPPLE,
	// Team Arena (g_ta.c, g_q3weap.c), fork-local: append below, never above.
	// KAMIKAZE is the blast's [pos], its sphere and shockwaves drawn by the
	// client over two seconds; NAIL a nail into a wall, TE_GUNSHOT's
	// [pos][dir]; PROX_EXPLOSION a prox mine going off, [pos] (the grenade's
	// look with its own sound); JUICED the invulnerability sphere a prox mine
	// burst, [pos]. CHAINGUN is a chaingun bullet on a wall, [pos][dir]:
	// TE_Q3_BULLET with the chaingun's own hit sounds.
	TE_TA_KAMIKAZE,
	TE_TA_NAIL,
	TE_TA_PROX_EXPLOSION,
	TE_TA_JUICED,
	TE_TA_CHAINGUN,
	// GAMEPAD RUMBLE (client input.c, GitHub #45), fork-local: append below,
	// never above. UNICAST to a client whose userinfo has in_rumble (no
	// other client knows it): [byte low motor][byte high motor][short msec].
	// The game's for what the client cannot see for itself, an earthquake.
	TE_RUMBLE,

    TE_NUM_ENTITIES
} temp_event_t;

// TE_Q1's kinds: Quake 1's TE_ numbers, then the fork's own
#define TE_Q1_SPIKE         0
#define TE_Q1_SUPERSPIKE    1
#define TE_Q1_GUNSHOT       2
#define TE_Q1_EXPLOSION     3
#define TE_Q1_TAREXPLOSION  4
#define TE_Q1_LIGHTNING1    5
#define TE_Q1_LIGHTNING2    6
#define TE_Q1_WIZSPIKE      7
#define TE_Q1_KNIGHTSPIKE   8
#define TE_Q1_LIGHTNING3    9
#define TE_Q1_LAVASPLASH    10
#define TE_Q1_TELEPORT      11
#define TE_Q1_EXPLOSION2    12
#define TE_Q1_BEAM          13
#define TE_Q1_PARTICLE      64
#define TE_Q1_MUZZLEFLASH   65
#define TE_Q1_CLUSTER       66

// TE_DAMAGE_INDICATOR: at most this many sources per packet, and the bits of
// each source's first byte
#define MAX_DAMAGE_INDICATORS   4
#define DI_DAMAGE_MASK          0x1F
#define DI_HEALTH               0x20
#define DI_ARMOR                0x40
#define DI_POWER_ARMOR          0x80

#define SPLASH_UNKNOWN      0
#define SPLASH_SPARKS       1
#define SPLASH_BLUE_WATER   2
#define SPLASH_BROWN_WATER  3
#define SPLASH_SLIME        4
#define SPLASH_LAVA         5
#define SPLASH_BLOOD        6


// sound channels
// channel 0 never willingly overrides
// other channels (1-7) allways override a playing sound on that channel
#define CHAN_AUTO               0
#define CHAN_WEAPON             1
#define CHAN_VOICE              2
#define CHAN_ITEM               3
#define CHAN_BODY               4
// modifier flags
#define CHAN_NO_PHS_ADD         8   // send to all clients, not just ones in PHS (ATTN 0 will also do this)
#define CHAN_RELIABLE           16  // send by reliable message, not datagram


// sound attenuation values
#define ATTN_NONE               0   // full volume the entire level
#define ATTN_NORM               1
#define ATTN_IDLE               2
#define ATTN_STATIC             3   // diminish very rapidly with distance


// player_state->stats[] indexes
#define STAT_HEALTH_ICON        0
#define STAT_HEALTH             1
#define STAT_AMMO_ICON          2
#define STAT_AMMO               3
#define STAT_ARMOR_ICON         4
#define STAT_ARMOR              5
#define STAT_SELECTED_ICON      6
#define STAT_PICKUP_ICON        7
#define STAT_PICKUP_STRING      8
#define STAT_TIMER_ICON         9
#define STAT_TIMER              10
#define STAT_HELPICON           11
#define STAT_SELECTED_ITEM      12
#define STAT_LAYOUTS            13
#define STAT_FRAGS              14
#define STAT_FLASHES            15      // cleared each frame, 1 = health, 2 = armor
#define STAT_CHASE              16
#define STAT_SPECTATOR          17

// Reserved for a rerelease target_poi HUD, if one is ever wanted. The game
// already tracks the objective in level.current_poi; nothing sends it to the
// client, because the rerelease draws no floating marker in these maps and an
// invented one did not match. 24..31 are unused.
#define STAT_FLASHLIGHT         18      // rerelease trigger_flashlight, see V_AddEntities

// The "on" value the game writes into STAT_FLASHLIGHT, and the only one the
// client honors. Slot 18 is STAT_CTF_TEAM1_PIC in CTF and the rerelease, and
// mods use it freely, so a plain nonzero test lit the flashlight for good in
// their multiplayer demos. An image index can never be this large.
#define STAT_FLASHLIGHT_ON      0x7F4C

// [rerelease] target_healthbar. Two bars packed into one short, a byte each:
// bit 7 = the bar is active, bits 0-6 = health remaining out of 127. The name
// beside it comes from CS_HEALTH_BAR_NAME.
#define STAT_HEALTH_BARS        19
#define MAX_HEALTH_BARS         2

// [rerelease] the "rerelease hud" extras (cl_rerelease_hud, which the game
// reads back out of the userinfo). STAT_HIT_MARKER is the damage this player
// dealt in the frame just sent, 0 when they hit nothing; the client flashes the
// hit marker and plays its sound on each frame it is nonzero. STAT_KEY_A..C are
// image indices of up to three held keys, which the single player status bar
// draws beside the selected item.
#define STAT_HIT_MARKER         20
#define STAT_KEY_A              21
#define STAT_KEY_B              22
#define STAT_KEY_C              23

// #define STAT_POI_ICON        18
// #define STAT_POI_X           19
// #define STAT_POI_Y           20
// #define STAT_POI_Z           21

// Under CS_Q1VM, what Quake 1's status bar reads (screen.c draws it as sbar.c
// did) besides STAT_HEALTH, STAT_AMMO, STAT_ARMOR, STAT_LAYOUTS and STAT_FRAGS.
// Slots the client leaves alone (6-11) and CTF's (24-31), which no Quake 1 game
// uses. ITEMS and WEAPON are 32 bits, split in halves.
#define STAT_Q1_MONSTERS        6       // killed
#define STAT_Q1_TOTALMONSTERS   7
#define STAT_Q1_SECRETS         8       // found
#define STAT_Q1_TOTALSECRETS    9
#define STAT_Q1_TIME            10      // the level's seconds, stopped at its end
#define STAT_Q1_INTERMISSION    11      // 1 intermission, 2 finale, 3 cutscene; | STAT_Q1_SHOWSCORES
#define STAT_Q1_SHOWSCORES      0x100   // (in STAT_Q1_INTERMISSION) Quake's +showscores, Tab's "inven" here
#define STAT_Q1_HIT             0x200   // (in STAT_Q1_INTERMISSION) a count of the hits taken, mod 64: Quake's svc_damage
#define STAT_Q1_HITS            0x7e00  // ... its bits; the state is what is left (STAT_Q1_STATE)
#define STAT_Q1_STATE           0xff
#define STAT_Q1_ITEMS_LO        24      // items | items2 << 23, or serverflags << 28
#define STAT_Q1_ITEMS_HI        25
#define STAT_Q1_WEAPON_LO       26      // the weapon: one bit of items
#define STAT_Q1_WEAPON_HI       27
#define STAT_Q1_SHELLS          28
#define STAT_Q1_NAILS           29
#define STAT_Q1_ROCKETS         30
#define STAT_Q1_CELLS           31

// Quake III's HUD (client hud_q3.c), in a free-for-all deathmatch: the score
// boxes at the lower right are the leader's and the second place's, yours in
// whichever it is (cg_draw.c CG_DrawScores). Your own is STAT_FRAGS; the game
// adds the best of everyone else's. CTF's slots, which a free-for-all leaves
// free: STAT_Q3_SCORES carries STAT_Q3_SCORES_TAG so a CTF picture index
// (< MAX_IMAGES) there is never taken for it.
#define STAT_Q3_SCORES          29      // STAT_Q3_SCORES_TAG, | STAT_Q3_SCORES_OTHER if anyone else plays
#define STAT_Q3_OTHER_SCORE     30      // the best score of anyone else
#define STAT_Q3_FRAGLIMIT       31      // 0 = none
#define STAT_Q3_SCORES_TAG      0x5100
#define STAT_Q3_SCORES_OTHER    1

#define MAX_STATS               32


// dmflags->value flags
#define DF_NO_HEALTH        0x00000001  // 1
#define DF_NO_ITEMS         0x00000002  // 2
#define DF_WEAPONS_STAY     0x00000004  // 4
#define DF_NO_FALLING       0x00000008  // 8
#define DF_INSTANT_ITEMS    0x00000010  // 16
#define DF_SAME_LEVEL       0x00000020  // 32
#define DF_SKINTEAMS        0x00000040  // 64
#define DF_MODELTEAMS       0x00000080  // 128
#define DF_NO_FRIENDLY_FIRE 0x00000100  // 256
#define DF_SPAWN_FARTHEST   0x00000200  // 512
#define DF_FORCE_RESPAWN    0x00000400  // 1024
#define DF_NO_ARMOR         0x00000800  // 2048
#define DF_ALLOW_EXIT       0x00001000  // 4096
#define DF_INFINITE_AMMO    0x00002000  // 8192
#define DF_QUAD_DROP        0x00004000  // 16384
#define DF_FIXED_FOV        0x00008000  // 32768

// RAFAEL
#define DF_QUADFIRE_DROP    0x00010000  // 65536

//ROGUE
#define DF_NO_MINES         0x00020000
#define DF_NO_STACK_DOUBLE  0x00040000
#define DF_NO_NUKES         0x00080000
#define DF_NO_SPHERES       0x00100000
//ROGUE


#define UF_AUTOSCREENSHOT   1
#define UF_AUTORECORD       2
#define UF_LOCALFOV         4
#define UF_MUTE_PLAYERS     8
#define UF_MUTE_OBSERVERS   16
#define UF_MUTE_MISC        32
#define UF_PLAYERFOV        64

/*
==========================================================

  ELEMENTS COMMUNICATED ACROSS THE NET

==========================================================
*/

// default server FPS
#define BASE_FRAMERATE          10
#define BASE_FRAMETIME          100
#define BASE_1_FRAMETIME        0.01f   // 1/BASE_FRAMETIME
#define BASE_FRAMETIME_1000     0.1f    // BASE_FRAMETIME/1000

// maximum variable FPS factor
#define MAX_FRAMEDIV    6

#define ANGLE2SHORT(x)  ((int)((x)*65536/360) & 65535)
#define SHORT2ANGLE(x)  ((x)*(360.0f/65536))

#define COORD2SHORT(x)  ((int)((x)*8.0f))
#define SHORT2COORD(x)  ((x)*(1.0f/8))


//
// config strings are a general means of communication from
// the server to all connected clients.
// Each config string can be at most MAX_QPATH characters.
//
#define CS_NAME             0
#define CS_CDTRACK          1
#define CS_SKY              2
#define CS_SKYAXIS          3       // %f %f %f format
#define CS_SKYROTATE        4
#define CS_STATUSBAR        5       // display program string

#define CS_AIRACCEL         29      // air acceleration control
#define CS_MAXCLIENTS       30
#define CS_MAPCHECKSUM      31      // for catching cheater maps

#define CS_MODELS           32
#define CS_SOUNDS           (CS_MODELS+MAX_MODELS_BASE)
#define CS_IMAGES           (CS_SOUNDS+MAX_SOUNDS)
#define CS_LIGHTS           (CS_IMAGES+MAX_IMAGES)
#define CS_ITEMS            (CS_LIGHTS+MAX_LIGHTSTYLES)
#define CS_PLAYERSKINS      (CS_ITEMS+MAX_ITEMS)
#define CS_GENERAL          (CS_PLAYERSKINS+MAX_CLIENTS)
#define MAX_CONFIGSTRINGS   (CS_GENERAL+MAX_GENERAL)

/* MODEL INDEXES PAST 511 (GitHub #52, 12-12). Quake 1's mg3/secret2 has 524
   brush models, one model index each, and is the only way to Dawn of the
   Machine's last boss. The layout above is what saves, demos, MVD and protocol
   3600 peers have always carried, and MAX_CONFIGSTRINGS (2336) is the end
   marker of every configstring list they hold, so neither moves: the model
   indexes from MAX_MODELS_BASE up have their configstrings AFTER it, from
   CS_MODELS_EXT. Configstring tables are MAX_CONFIGSTRINGS_ALL long; their slot
   MAX_CONFIGSTRINGS is never used, and every list still ends with it. A map
   with 512 models or fewer writes exactly what it always did; one with more
   needs a build that knows this block (older ones stop with "bad index"). */
#define CS_MODELS_EXT           (MAX_CONFIGSTRINGS + 1)
#define MAX_CONFIGSTRINGS_ALL   (CS_MODELS_EXT + MAX_MODELS - MAX_MODELS_BASE)

// the configstring of model index i (0 <= i < MAX_MODELS)
#define CS_MODEL(i) \
    ((i) < MAX_MODELS_BASE ? CS_MODELS + (i) : CS_MODELS_EXT + ((i) - MAX_MODELS_BASE))

// the model index configstring cs holds, or -1 when it is not a model's
#define CS_MODEL_INDEX(cs) \
    ((cs) >= CS_MODELS && (cs) < CS_MODELS + MAX_MODELS_BASE ? (cs) - CS_MODELS : \
     (cs) >= CS_MODELS_EXT && (cs) < MAX_CONFIGSTRINGS_ALL ? \
        (cs) - CS_MODELS_EXT + MAX_MODELS_BASE : -1)

// a configstring index a table can hold (the end marker is not one)
#define CS_VALID(cs) \
    ((cs) >= 0 && (cs) < MAX_CONFIGSTRINGS_ALL && (cs) != MAX_CONFIGSTRINGS)

// [rerelease] which switchable dynamic_lights are currently lit, as a hex
// bitmask. The lights themselves are built on the CLIENT from the BSP entity
// lump (src/client/dynamiclights.c) because they are static; only their on/off
// state has to come from the game. Bit N is the Nth dynamic_light in the entity
// lump carrying a "targetname" - both sides count them the same way, in lump
// order. No map in scope has more than 4, so one word is ample.
#define CS_DYNAMICLIGHTS        (CS_GENERAL + 0)
#define MAX_SWITCHABLE_DLIGHTS  32

// [rerelease] the display name of whatever target_healthbar is currently
// showing, already run through the localization table by the game.
#define CS_HEALTH_BAR_NAME      (CS_GENERAL + 1)

// Set by this tree's baseq2 game at worldspawn so the client can tell it from
// every other game DLL. STAT_FLASHLIGHT and STAT_HEALTH_BARS sit in slots CTF,
// the rerelease and mods fill with their own data, so the client reads them
// only when this says the game is ours - see CL_GameOwnsExtraStats.
#define CS_GAME_ID              (CS_GENERAL + 2)
#define GAME_ID_STRING          "q2rtx"

// [rerelease] the trigger_fog that last changed the fog / the height fog, as
// "<brush model number> <blend 0..1 from its _off to its on values> <ms>".
// Empty means the map's own worldspawn fog. The values themselves are read by
// the client from the BSP entity lump (src/client/mapfog.c); the engine saves
// configstrings with the level, so a loaded game keeps the fog it was saved in.
#define CS_TRIGGER_FOG          (CS_GENERAL + 3)
#define CS_TRIGGER_HEIGHTFOG    (CS_GENERAL + 4)

// Set by this tree's baseq2 game at every map start: the bot match's weapon set
// and player physics, as digits "<weapons><physics>[<q1 by model>]". Weapons: 0
// Quake II, 1 Quake III, 2 by player model (Quake III bodies Quake III guns),
// 3 Quake's for everyone; physics: 0 Quake II, 1 Quake III; the third, with
// weapons 2, 1 when Quake's Ranger gets Quake's guns too. The physics digit is
// pmoveParams_t.q3move on both the server (PF_configstring / SV_SpawnServer)
// and the client (CL_ParseConfigstring), so prediction and the server move the
// player alike. Empty = "00".
#define CS_Q3RULES              (CS_GENERAL + 5)
#define Q3RULES_WEAPONS(s)      (((s)[0] >= '0' && (s)[0] <= '2') ? (s)[0] - '0' : 0)
#define Q3RULES_Q1WEAPONS(s)    ((s)[0] == '3')     // Quake's guns (baseq2 g_q1weap.c)
#define Q3RULES_PHYSICS(s)      ((s)[0] && (s)[1] == '1')
#define Q3RULES_Q1BYMODEL(s)    ((s)[0] && (s)[1] && (s)[2] == '1')    // ... for the Ranger

// Set by this tree's baseq2 game while Quake 1's own game code (its progs.dat,
// g_q1vm*.c) runs the level: the episode's name, "id1", "hipnotic"... - whose
// copies of the effects' models and sounds the clients load
// ("id1/<episode>/..."). Its entities then mean Quake 1 things:
// modelindex 255 is an ordinary model (Quake 1 maps can have that many), not
// "the player's model and skin"; modelindex4 carries Quake 1's light effects
// (Q1_EF_* in entity_state_t below) instead of a model; and TE_Q1 temp
// entities follow. Empty on every other map.
#define CS_Q1VM                 (CS_GENERAL + 6)

// Set by this tree's baseq2 game on Team Arena's maps (g_ta.c), for the
// client's Team Arena HUD (hud_q3.c): "<gametype> <limit> <red score> <blue
// score> <red flag> <blue flag> <white flag>" - Quake III's gametype numbers,
// a team flag 0 at its stand, 1 carried, 2 dropped; the white flag 0 at its
// stand, 2 red has it, 3 blue has it, 4 dropped. Empty on every other map.
// CS_TA_LOCATIONS + n: the map's target_location names (Quake III's
// CS_LOCATIONS), which its "ta_tinfo" lines give as n + 1.
#define CS_TA_HUD               (CS_GENERAL + 7)
#define CS_TA_LOCATIONS         (CS_GENERAL + 16)
#define MAX_TA_LOCATIONS        64

// what an entity's modelindex4 means under CS_Q1VM: Quake 1's lights, which
// Quake II's effects have no room for (its trails take EF_ bits as usual)
#define Q1_LIGHT_BRIGHTFIELD    1
#define Q1_LIGHT_BRIGHT         4       // a 400 unit light
#define Q1_LIGHT_DIM            8       // a 200 unit light
#define Q1_LIGHT_QUAD           16      // the rerelease's blue quad glow
#define Q1_LIGHT_PENTA          32      // the rerelease's red pentagram glow
#define Q1_LIGHT_CANDLE         64      // the rerelease's small candle light

// Some mods actually exploit CS_STATUSBAR to take space up to CS_AIRACCEL
#define CS_SIZE(cs) \
    ((cs) >= CS_STATUSBAR && (cs) < CS_AIRACCEL ? \
      MAX_QPATH * (CS_AIRACCEL - (cs)) : MAX_QPATH)


//==============================================


// entity_state_t->event values
// ertity events are for effects that take place reletive
// to an existing entities origin.  Very network efficient.
// All muzzle flashes really should be converted to events...
typedef enum {
    EV_NONE,
    EV_ITEM_RESPAWN,
    EV_FOOTSTEP,
    EV_FALLSHORT,
    EV_FALL,
    EV_FALLFAR,
    EV_PLAYER_TELEPORT,
    EV_OTHER_TELEPORT
} entity_event_t;


// entity_state_t is the information conveyed from the server
// in an update message about entities that the client will
// need to render in some way
typedef struct entity_state_s {
    int     number;         // edict index

    vec3_t  origin;
    vec3_t  angles;
    vec3_t  old_origin;     // for lerping
    int     modelindex;
    int     modelindex2, modelindex3, modelindex4;  // weapons, CTF flags, etc
    int     frame;
    int     skinnum;
    unsigned int        effects;        // PGM - we're filling it, so it needs to be unsigned
	unsigned int oldEffects;
    int     renderfx;
    int     solid;          // for client side prediction, 8*(bits 0-4) is x/y radius
                            // 8*(bits 5-9) is z down distance, 8(bits10-15) is z up
                            // gi.linkentity sets this properly
    int     sound;          // for looping sounds, to guarantee shutoff
    int     event;          // impulse events -- muzzle flashes, footsteps, etc
                            // events only go out for a single frame, they
                            // are automatically cleared each frame

    // [rerelease] uniform model scale. 0 means "unset", i.e. 1.0 - keeping the
    // default at zero means a memset baseline still compares equal, which the
    // delta compressor relies on. Quantized to 1/16 on the wire (U_SCALE), so
    // the usable range is 0 .. 15.9375; mgu6m3's Modir is 5.5.
    float   scale;

    // [rerelease] per-entity alpha scalar, same 0-means-unset convention as
    // scale above (0 renders fully opaque, not fully invisible). Quantized to
    // 1/255 on the wire (U_ALPHA). The client turns anything in 0 < a < 1 into
    // RF_TRANSLUCENT + entity_t.alpha, which both back ends already honour for
    // brush models as well as meshes.
    float   alpha;
} entity_state_t;

//==============================================


// player_state_t is the information needed in addition to pmove_state_t
// to rendered a view.  There will only be 10 player_state_t sent each second,
// but the number of pmove_state_t changes will be reletive to client
// frame rates
typedef struct {
    pmove_state_t   pmove;      // for prediction

    // these fields do not need to be communicated bit-precise

    vec3_t      viewangles;     // for fixed views
    vec3_t      viewoffset;     // add to pmovestate->origin
    vec3_t      kick_angles;    // add to view direction to get render angles
                                // set by weapon kicks, pain effects, etc

    vec3_t      gunangles;
    vec3_t      gunoffset;
    int         gunindex;
    int         gunframe;

    float       blend[4];       // rgba full screen effect

    float       fov;            // horizontal field of view

    int         rdflags;        // refdef flags

    short       stats[MAX_STATS];       // fast status bar updates
} player_state_t;

#endif // SHARED_H
