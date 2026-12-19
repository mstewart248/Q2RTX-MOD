/*
Copyright (C) 1997-2001 Id Software, Inc.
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
#include "common/cvar.h"
#include "common/error.h"
#include "common/files.h"
#include "common/prompt.h"
#include "common/intreadwrite.h"
#include "system/system.h"
#include "client/client.h"
#include "format/pak.h"
#include "common/cpuprof.h"

#include <fcntl.h>

#include <sys/types.h>
#include <sys/stat.h>
#ifndef _WIN32
    #include <unistd.h>
#else
    #define stat _stat
#endif

#if USE_ZLIB
#include <zlib.h>
#endif

/*
=============================================================================

QUAKE FILESYSTEM

- transparently merged from several sources
- relative to the single virtual root
- case insensitive at pakfiles level,
  but may be case sensitive at host OS level
- uses / as path separators internally

=============================================================================
*/

#define MAX_FILE_HANDLES    1024

#if USE_ZLIB
#define ZIP_BUFSIZE     (1 << 16)   // inflate in blocks of 64k
#define ZIP_MAXFILES    (1 << 20)   // 1 million files

#define ZIP_SIZELOCALHEADER         30
#define ZIP_SIZECENTRALHEADER       22
#define ZIP_SIZECENTRALDIRITEM      46
#define ZIP_SIZECENTRALLOCATOR64    20
#define ZIP_SIZECENTRALHEADER64     56

#define ZIP_LOCALHEADERMAGIC    0x04034b50
#define ZIP_CENTRALHEADERMAGIC  0x02014b50
#define ZIP_ENDHEADERMAGIC      0x06054b50
#define ZIP_ENDHEADER64MAGIC    0x06064b50
#define ZIP_LOCATOR64MAGIC      0x07064b50
#endif

#if USE_DEBUG
#define FS_DPrintf(...) \
    if (fs_debug && fs_debug->integer) \
        Com_LPrintf(PRINT_DEVELOPER, __VA_ARGS__)
#else
#define FS_DPrintf(...)
#endif

#define FS_ERR_READ(fp) \
    (ferror(fp) ? Q_ERR_FAILURE : Q_ERR_UNEXPECTED_EOF)

#define PATH_NOT_CHECKED    -1

#define FOR_EACH_SYMLINK(link, list) \
    LIST_FOR_EACH(symlink_t, link, list, entry)

#define FOR_EACH_SYMLINK_SAFE(link, next, list) \
    LIST_FOR_EACH_SAFE(symlink_t, link, next, list, entry)

#define IS_UNIQUE(file) \
    q_unlikely(!((file)->mode & FS_FLAG_LOADFILE))

//
// in memory
//

typedef enum {
    FS_FREE,
    FS_REAL,
    FS_PAK,
#if USE_ZLIB
    FS_ZIP,
    FS_GZ,
#endif
    FS_BAD
} filetype_t;

#if USE_ZLIB
typedef struct {
    z_stream    stream;
    int64_t     rest_in;
    byte        buffer[ZIP_BUFSIZE];
} zipstream_t;
#endif

typedef struct packfile_s {
    int64_t     filepos;
    int64_t     filelen;
#if USE_ZLIB
    int64_t     complen;
    uint16_t    compmtd;    // compression method, 0 (stored) or Z_DEFLATED
    bool        coherent;   // true if local file header has been checked
#endif
    uint8_t     namelen;
    uint32_t    nameofs;
    struct packfile_s *hash_next;
} packfile_t;

typedef struct {
    filetype_t  type;       // FS_PAK or FS_ZIP
    unsigned    refcount;   // for tracking pack users
    FILE        *fp;
    unsigned    num_files;
    unsigned    hash_size;
    packfile_t  *files;
    packfile_t  **file_hash;
    char        *names;
    char        filename[1];
} pack_t;

// searchpath_t mode bit, kept clear of FS_PATH_MASK: this path holds Quake III
// Arena data (add_quake3_paths). A name starting "baseq3/" is looked up in
// these paths only, with the prefix removed - how Quake III's own copy of a
// file Quake II also has (sound/items/protect.wav, sound/world/electro.wav...)
// is asked for, since the Quake II one wins an ordinary lookup.
#define FS_SEARCH_QUAKE3    0x00010000

// 1 when <basedir>/baseq3 had Quake III data (add_quake3_paths); a write to
// "baseq3/<path>" then goes there (open_file_write)
static cvar_t *fs_quake3;

// Quake III Team Arena (<basedir>/baseq3/missionpack/*.pk3, add_quake3_paths):
// its paks carry FS_SEARCH_QUAKE3 too, underneath Quake III's own, and this
// bit as well. "missionpack/<path>" is looked up in them only - Team Arena's
// own copy of a file Quake III also has (scripts/models.shader and twelve
// other scripts, scripts/bots.txt). fs_quake3_ta = 1 when any were found.
#define FS_SEARCH_TEAMARENA 0x00040000
static cvar_t *fs_quake3_ta;

// The same for Quake 1 (add_quake1_paths): a name starting "id1/" is looked up
// in the Quake 1 paths only, and written under <basedir>/id1.
#define FS_SEARCH_QUAKE1    0x00020000

// A pak downloaded from a Quake III server (<basedir>/baseq3/downloads,
// client/q3live.c; Matt, 2026-12-08): its maps, textures, models and sounds
// are found, below everything else - never a script that runs (a .cfg, a
// .menu: fs_runnable_name), which any server could otherwise slip in
#define FS_SEARCH_DOWNLOADED 0x00080000
static bool fs_runnable_name(const char *name);

// Which Quake 1 episode a pak belongs to: its index in q1_episodes + 1, in
// these searchpath_t mode bits. 0 is the loose <basedir>/id1 directory.
//
// "id1/<episode>/<path>" asks for that episode's copy of <path>, the way the
// add-on itself sees it (quake -hipnotic): <basedir>/id1/<episode>/<path> as a
// loose file, then the episode's own paks, then id1's paks and the loose
// <basedir>/id1/<path>. Plain "id1/<path>" takes the first Quake 1 copy, which
// is id1's. The QuakeC game (g_q1vm*.c) names every model, sound and progs.dat
// this way, so Scourge of Armagon's progs.dat and its own sounds win over
// id1's on its maps and nowhere else.
#define FS_Q1_EPISODE_SHIFT 20
#define FS_Q1_EPISODE_MASK  0x00f00000

static const char *const q1_episodes[] = {
    // lowest priority first
    "ctf", "mg3", "mg1", "dopa", "rogue", "hipnotic", "id1"
};

#define FS_Q1_ID1_CODE      7   // "id1"'s index in q1_episodes + 1

// how many Quake 1 episodes <basedir>/id1 had, and their directory names
static cvar_t *fs_quake1;
static cvar_t *fs_quake1_games;

// DOOM 3 (add_doom3_paths): <basedir>/base and <basedir>/d3xp. Its pk4s name
// files up to 169 characters (the dds/ copies are named by image program, the
// md5anim paths run deep), so they keep names up to this long - one byte of
// packfile_t.namelen. fs_doom3 / fs_doom3_xp: 1 when that game's paks are there.
#define D3_MAX_NAME         256
static cvar_t *fs_doom3;
static cvar_t *fs_doom3_xp;
static void free_doom3_paths(void);

typedef struct searchpath_s {
    struct searchpath_s *next;
    pack_t      *pack;        // only one of filename / pack will be used
    unsigned    mode;
    char        filename[1];
} searchpath_t;

typedef struct {
    filetype_t  type;
    unsigned    mode;
    FILE        *fp;
#if USE_ZLIB
    void        *zfp;       // gzFile for FS_GZ or zipstream_t for FS_ZIP
#endif
    packfile_t  *entry;     // pack entry this handle is tied to
    pack_t      *pack;      // points to the pack entry is from
    int         error;      // stream error indicator from read/write operation
    int64_t     position;   // reading position for FS_PAK/FS_ZIP
    int64_t     length;     // total cached file length
} file_t;

typedef struct {
    list_t      entry;
    unsigned    targlen;
    unsigned    namelen;
    char        *target;
    char        name[1];
} symlink_t;

// these point to user home directory
char                fs_gamedir[MAX_OSPATH];
//static char       fs_basedir[MAX_OSPATH];

static searchpath_t *fs_searchpaths;
static searchpath_t *fs_base_searchpaths;

static list_t       fs_hard_links;
static list_t       fs_soft_links;

static file_t       fs_files[MAX_FILE_HANDLES];
static int          fs_num_files;

static bool         fs_non_uniq_open;

#if USE_DEBUG
static int          fs_count_read;
static int          fs_count_open;
static int          fs_count_strcmp;
static int          fs_count_strlwr;
#define FS_COUNT_READ       fs_count_read++
#define FS_COUNT_OPEN       fs_count_open++
#define FS_COUNT_STRCMP     fs_count_strcmp++
#define FS_COUNT_STRLWR     fs_count_strlwr++
#else
#define FS_COUNT_READ       (void)0
#define FS_COUNT_OPEN       (void)0
#define FS_COUNT_STRCMP     (void)0
#define FS_COUNT_STRLWR     (void)0
#endif

#if USE_DEBUG
static cvar_t       *fs_debug;
#endif

cvar_t              *fs_game;

cvar_t              *fs_shareware;

// the game directory the rerelease content is installed in
#define REREL_GAME  "rerelease"

// 1 when the active game directory is the rerelease. The menu script keys the
// campaign chooser off this - see the 'singleplayer' menu in q2rtx.menu.
cvar_t              *fs_rerelease;

// 1 when the rerelease's data is in <basedir>/rerelease, whichever game
// directory is running (rerelease_installed). A launch without +game then
// starts in the rerelease (FS_Init), and the GAME menu's Quake II page lists
// the original game and the rerelease together (q2rtx.menu 'quake2').
cvar_t              *fs_rerelease_installed;

/* THE ORIGINAL GAME PLAYS ON THE RERELEASE'S SETTINGS (Matt, 2026-12-18: "I
   want to keep my rerelease config settings"). The two are separate game
   directories, each with its own q2config.cfg, and a switch from one to the
   other (the Quake II page's "quake ii original", client/main.c ui_newgame,
   or a server's gamedir) brought up the other's - on Matt's machine a stale
   baseq2 set: Vulkan instead of D3D12, another window, 207 settings apart.
   So a session keeps the q2config.cfg of the directory it started in: in the
   other of the two, reading or writing "q2config.cfg" opens that one
   (config_home_path). A launch without +game starts in the rerelease when it
   is installed, so its config is the one both play on, and baseq2's is left
   alone. A mod's directory keeps its own config, as before. Empty: the
   session did not start in either. */
static char         fs_config_home[MAX_OSPATH];

#if USE_ZLIB
// local stream used for all file loads
static zipstream_t  fs_zipstream;

static void open_zip_file(file_t *file);
static void close_zip_file(file_t *file);
static int read_zip_file(file_t *file, void *buf, size_t len);
static int seek_zip_file(file_t *file, int64_t offset, int whence);
#endif

// for tracking users of pack_t instance
// allows FS to be restarted while reading something from pack
static pack_t *pack_get(pack_t *pack);
static void pack_put(pack_t *pack);

/*

All of Quake's data access is through a hierchal file system,
but the contents of the file system can be transparently merged from several sources.

The "base directory" is the path to the directory holding all game directories.
The base directory is only used during filesystem initialization.

The "game directory" is the first tree on the search path and directory that
all generated files (savegames, screenshots, demos, config files) will be saved to.

*/

#ifdef _WIN32
char *FS_ReplaceSeparators(char *s, int separator)
{
    char *p;

    p = s;
    while (*p) {
        if (*p == '/' || *p == '\\') {
            *p = separator;
        }
        p++;
    }

    return s;
}
#endif

static inline bool validate_char(int c)
{
    if (!Q_isprint(c))
        return false;

#ifdef _WIN32
    if (strchr("<>:\"|?*", c))
        return false;
#endif

    return true;
}

/*
================
FS_ValidatePath

Checks for bad (OS specific) and mixed case characters in path.
================
*/
int FS_ValidatePath(const char *s)
{
    int res = PATH_VALID;

    for (; *s; s++) {
        if (!validate_char(*s))
            return PATH_INVALID;

        if (Q_isupper(*s))
            res = PATH_MIXED_CASE;
    }

    return res;
}

void FS_CleanupPath(char *s)
{
    for (; *s; s++) {
        if (!validate_char(*s))
            *s = '_';
    }
}

/*
================
FS_SanitizeFilenameVariable

Checks that console variable is a valid single filename (not a path), otherwise
resets it to default value, printing a warning.
================
*/
void FS_SanitizeFilenameVariable(cvar_t *var)
{
    if (!FS_ValidatePath(var->string)) {
        Com_Printf("'%s' contains invalid characters for a filename.\n", var->name);
        goto reset;
    }

    if (strchr(var->string, '/') || strchr(var->string, '\\')) {
        Com_Printf("'%s' should be a single filename, not a path.\n", var->name);
        goto reset;
    }

    return;

reset:
    Com_Printf("...falling back to %s\n", var->default_string);
    Cvar_Reset(var);
}

/*
================
FS_NormalizePathBuffer

Simplifies the path, converting backslashes to slashes and removing ./ and ../
components, as well as duplicated slashes. Any leading slashes are also skipped.
Return value == size signifies overflow.

May operate in place if in == out.

    ///foo       -> foo
    foo\bar      -> foo/bar
    foo/..       -> <empty>
    foo/../bar   -> bar
    foo/./bar    -> foo/bar
    foo//bar     -> foo/bar
    ./foo        -> foo
================
*/
size_t FS_NormalizePathBuffer(char *out, const char *in, size_t size)
{
    char *start = out;
    uint32_t pre = '/';

    if (!size)
        return 0;

    while (1) {
        int c = *in++;

        if (c == '/' || c == '\\' || c == 0) {
            if ((pre & 0xffffff) == (('/' << 16) | ('.' << 8) | '.')) {
                if (out < start + 4) {
                    // can't go past root
                    out = start;
                    if (c == 0)
                        break;
                } else {
                    out -= 4;
                    while (out > start && *out != '/')
                        out--;
                    if (c == 0)
                        break;
                    if (out > start)
                        // save the slash
                        out++;
                }
                pre = '/';
                continue;
            }

            if ((pre & 0xffff) == (('/' << 8) | '.')) {
                // eat the dot
                out--;
                if (c == 0) {
                    if (out > start)
                        // eat the slash
                        out--;
                    break;
                }
                pre = '/';
                continue;
            }

            if ((pre & 0xff) == '/') {
                if (c == 0)
                    break;
                continue;
            }

            if (c == 0)
                break;
            c = '/';
        }

        if (out - start == size - 1) {
            *out = 0;
            return size;
        }

        pre = (pre << 8) | c;
        *out++ = c;
    }

    *out = 0;
    return out - start;
}

// =============================================================================

static file_t *alloc_handle(qhandle_t *f)
{
    file_t *file;
    int i;

    for (i = 0, file = fs_files; i < fs_num_files; i++, file++)
        if (file->type == FS_FREE)
            break;

    if (i == fs_num_files) {
        if (fs_num_files == MAX_FILE_HANDLES)
            return NULL;
        fs_num_files++;
    }

    *f = i + 1;
    return file;
}

static file_t *file_for_handle(qhandle_t f)
{
    file_t *file;

    if (f < 1 || f > fs_num_files)
        return NULL;

    file = &fs_files[f - 1];
    if (file->type == FS_FREE)
        return NULL;

    return file;
}

// expects a buffer of at least MAX_OSPATH bytes!
static symlink_t *expand_links(list_t *list, char *buffer, size_t *len_p)
{
    symlink_t   *link;
    size_t      namelen = *len_p;

    FOR_EACH_SYMLINK(link, list) {
        if (link->namelen > namelen) {
            continue;
        }
        if (!FS_pathcmpn(buffer, link->name, link->namelen)) {
            size_t newlen = namelen - link->namelen + link->targlen;

            if (newlen < MAX_OSPATH) {
                memmove(buffer + link->targlen, buffer + link->namelen,
                        namelen - link->namelen + 1);
                memcpy(buffer, link->target, link->targlen);
            }

            *len_p = newlen;
            return link;
        }
    }

    return NULL;
}

/*
================
FS_Length
================
*/
int64_t FS_Length(qhandle_t f)
{
    file_t *file = file_for_handle(f);

    if (!file)
        return Q_ERR(EBADF);

    if ((file->mode & FS_MODE_MASK) != FS_MODE_READ)
        return Q_ERR(EBADF);

    return file->length;
}

/*
============
FS_Tell
============
*/
int64_t FS_Tell(qhandle_t f)
{
    file_t *file = file_for_handle(f);
    int64_t ret;

    if (!file)
        return Q_ERR(EBADF);

    switch (file->type) {
    case FS_REAL:
        ret = os_ftell(file->fp);
        if (ret == -1) {
            return Q_ERRNO;
        }
        return ret;
    case FS_PAK:
        return file->position;
#if USE_ZLIB
    case FS_ZIP:
        return file->position;
    case FS_GZ:
        ret = gztell(file->zfp);
        if (ret == -1) {
            return Q_ERR_LIBRARY_ERROR;
        }
        return ret;
#endif
    default:
        Q_assert(!"bad file type");
        return 0;
    }
}

static int64_t get_seek_offset(file_t *file, int64_t offset, int whence)
{
    switch (whence) {
    case SEEK_SET:
        if (offset < 0)
            return Q_ERR(EINVAL);
        return min(offset, file->length);
    case SEEK_CUR:
        if (offset < -file->position)
            return Q_ERR(EINVAL);
        return file->position + min(offset, file->length - file->position);
    case SEEK_END:
        return file->length;
    }

    return Q_ERR(EINVAL);
}

static int seek_pak_file(file_t *file, int64_t offset, int whence)
{
    packfile_t *entry = file->entry;

    offset = get_seek_offset(file, offset, whence);
    if (offset < 0)
        return offset;

    if (entry->filepos > INT64_MAX - offset)
        return Q_ERR(EOVERFLOW);

    if (os_fseek(file->fp, entry->filepos + offset, SEEK_SET))
        return Q_ERRNO;

    file->position = offset;
    return Q_ERR_SUCCESS;
}

/*
============
FS_Seek

Seeks to an absolute position within the file.
============
*/
int FS_Seek(qhandle_t f, int64_t offset, int whence)
{
    file_t *file = file_for_handle(f);

    if (!file)
        return Q_ERR(EBADF);

    switch (file->type) {
    case FS_REAL:
        if (os_fseek(file->fp, offset, whence)) {
            return Q_ERRNO;
        }
        return Q_ERR_SUCCESS;
    case FS_PAK:
        return seek_pak_file(file, offset, whence);
#if USE_ZLIB
    case FS_ZIP:
        return seek_zip_file(file, offset, whence);
    case FS_GZ:
        if (gzseek(file->zfp, offset, whence) == -1) {
            return Q_ERR_LIBRARY_ERROR;
        }
        return Q_ERR_SUCCESS;
#endif
    default:
        Q_assert(!"bad file type");
        return 0;
    }
}

/*
============
FS_CreatePath

Creates any directories needed to store the given filename.
Expects a fully qualified, normalized system path (i.e. with / separators).
============
*/
int FS_CreatePath(char *path)
{
    char *ofs;
    int ret;

    ofs = path;

#ifdef _WIN32
    // check for UNC path and skip "//computer/share/" part
    if (*path == '/' && path[1] == '/') {
        char *p;

        p = strchr(path + 2, '/');
        if (p) {
            p = strchr(p + 1, '/');
            if (p) {
                ofs = p + 1;
            }
        }
    }
#endif

    // skip leading slash(es)
    for (; *ofs == '/'; ofs++)
        ;

    for (; *ofs; ofs++) {
        if (*ofs == '/') {
            // create the directory
            *ofs = 0;
            ret = os_mkdir(path);
            *ofs = '/';
            if (ret == -1) {
                int err = Q_ERRNO;
                if (err != Q_ERR(EEXIST))
                    return err;
            }
        }
    }

    return Q_ERR_SUCCESS;
}

/*
==============
FS_CloseFile
==============
*/
int FS_CloseFile(qhandle_t f)
{
    file_t *file = file_for_handle(f);
    int ret;

    if (!file)
        return Q_ERR(EBADF);

    ret = file->error;
    switch (file->type) {
    case FS_REAL:
        if (fclose(file->fp))
            ret = Q_ERRNO;
        break;
    case FS_PAK:
        if (IS_UNIQUE(file)) {
            fclose(file->fp);
            pack_put(file->pack);
        } else {
            fs_non_uniq_open = false;
        }
        break;
#if USE_ZLIB
    case FS_GZ:
        if (gzclose(file->zfp))
            ret = Q_ERR_LIBRARY_ERROR;
        break;
    case FS_ZIP:
        if (IS_UNIQUE(file)) {
            close_zip_file(file);
            pack_put(file->pack);
        } else {
            fs_non_uniq_open = false;
        }
        break;
#endif
    default:
        Q_assert(!"bad file type");
    }

    memset(file, 0, sizeof(*file));
    return ret;
}

static int get_path_info(const char *path, file_info_t *info)
{
    Q_STATBUF st;

    if (os_stat(path, &st) == -1)
        return Q_ERRNO;

    if (Q_ISDIR(st.st_mode))
        return Q_ERR(EISDIR);

    if (!Q_ISREG(st.st_mode))
        return Q_ERR_FILE_NOT_REGULAR;

    if (info) {
        info->size = st.st_size;
        info->ctime = st.st_ctime;
        info->mtime = st.st_mtime;
    }

    return Q_ERR_SUCCESS;
}

static int get_fp_info(FILE *fp, file_info_t *info)
{
    Q_STATBUF st;
    int fd;

    fd = os_fileno(fp);
    if (fd == -1)
        return Q_ERRNO;

    if (os_fstat(fd, &st) == -1)
        return Q_ERRNO;

    if (Q_ISDIR(st.st_mode))
        return Q_ERR(EISDIR);

    if (!Q_ISREG(st.st_mode))
        return Q_ERR_FILE_NOT_REGULAR;

    if (info) {
        info->size = st.st_size;
        info->ctime = st.st_ctime;
        info->mtime = st.st_mtime;
    }

    return Q_ERR_SUCCESS;
}

FILE *Q_fopen(const char *path, const char *mode)
{
#ifdef _WIN32
    if (mode[0] == 'w' && mode[1] == 'x') {
        int flags = _O_WRONLY | _O_CREAT | _O_EXCL | _S_IREAD | _S_IWRITE;
        int fd;
        FILE *fp;

        if (mode[2] == 'b')
            flags |= _O_BINARY;

        fd = _open(path, flags);
        if (fd == -1)
            return NULL;

        fp = _fdopen(fd, (flags & _O_BINARY) ? "wb" : "w");
        if (fp == NULL)
            _close(fd);

        return fp;
    }
#endif

    return fopen(path, mode);
}

static int64_t open_file_write_real(file_t *file, const char *fullpath, const char *mode_str)
{
    FILE *fp;
    int64_t pos = 0;
    int ret;

    fp = Q_fopen(fullpath, mode_str);
    if (!fp)
        return Q_ERRNO;

#ifndef _WIN32
    // check if this is a regular file
    ret = get_fp_info(fp, NULL);
    if (ret) {
        goto fail;
    }
#endif

    switch (file->mode & FS_BUF_MASK) {
    case FS_BUF_NONE:
        // make it unbuffered
        setvbuf(fp, NULL, _IONBF, BUFSIZ);
        break;
    case FS_BUF_LINE:
        // make it line buffered
        setvbuf(fp, NULL, _IOLBF, BUFSIZ);
        break;
    case FS_BUF_FULL:
        // make it fully buffered
        setvbuf(fp, NULL, _IOFBF, BUFSIZ);
        break;
    default:
        // use default mode (normally fully buffered)
        break;
    }

    switch (file->mode & FS_MODE_MASK) {
    case FS_MODE_RDWR:
        // seek to the end of file for appending
        if (os_fseek(fp, 0, SEEK_END)) {
            ret = Q_ERRNO;
            goto fail;
        }
        // fall through
    case FS_MODE_APPEND:
        // get current position
        pos = os_ftell(fp);
        if (pos == -1) {
            ret = Q_ERRNO;
            goto fail;
        }
    }

    file->type = FS_REAL;
    file->fp = fp;
    file->error = Q_ERR_SUCCESS;
    return pos;

fail:
    fclose(fp);
    return ret;
}

static int64_t open_file_write_gzip(file_t *file, const char *fullpath, const char *mode_str)
{
#if USE_ZLIB
    void *zfp = gzopen(fullpath, mode_str);
    if (!zfp)
        return Q_ERR_LIBRARY_ERROR;

    file->type = FS_GZ;
    file->zfp = zfp;
    file->error = Q_ERR_SUCCESS;
    return 0;
#else
    return Q_ERR(ENOSYS);
#endif
}

// "q2config.cfg" in the original game or the rerelease, when the session
// started in the other one: that one's file (fs_config_home). Explicitly
// baseq2's (FS_PATH_BASE alone) is still baseq2's.
static bool config_home_path(const file_t *file, const char *normalized, char *fullpath, size_t size)
{
    if (!fs_config_home[0] || Q_stricmp(normalized, COM_CONFIG_CFG))
        return false;
    if ((file->mode & FS_PATH_MASK) == FS_PATH_BASE)
        return false;
    if ((file->mode & FS_TYPE_MASK) == FS_TYPE_PAK)
        return false;
    // the two Quake II games only; a mod's directory has its own. By the
    // directory mounted, not the "game" cvar: leaving a game, the config is
    // written with the cvar already naming the next one (CL_RestartFilesystem).
    const char *dir = strrchr(fs_gamedir, '/');
    dir = dir ? dir + 1 : fs_gamedir;
    if (Q_stricmp(dir, BASEGAME) && Q_stricmp(dir, REREL_GAME))
        return false;
    // at home: the usual path
    if (!Q_stricmp(fs_config_home, fs_gamedir))
        return false;
    return Q_concat(fullpath, size, fs_config_home, "/" COM_CONFIG_CFG) < size;
}

static int64_t open_file_write(file_t *file, const char *name)
{
    char normalized[MAX_OSPATH], fullpath[MAX_OSPATH];
    char mode_str[8];
    size_t len;
    int64_t pos;
    int ret;

    // normalize the path
    if (FS_NormalizePathBuffer(normalized, name, sizeof(normalized)) >= sizeof(normalized)) {
        return Q_ERR(ENAMETOOLONG);
    }

    // reject empty paths
    if (normalized[0] == 0) {
        return Q_ERR_NAMETOOSHORT;
    }

    // check for bad characters
    if (!FS_ValidatePath(normalized)) {
        ret = Q_ERR_INVALID_PATH;
        goto fail;
    }

    // expand the path
    if (config_home_path(file, normalized, fullpath, sizeof(fullpath))) {
        len = strlen(fullpath);
    } else if (!Q_strncasecmp(normalized, "baseq3/", 7) && fs_quake3 && fs_quake3->integer) {
        // Quake III Arena's own directory, as "baseq3/" reads from it (see
        // open_file_read): the light editor and the material tools save a
        // Quake III map's files beside its data, not in the game directory
        len = Q_concat(fullpath, sizeof(fullpath), sys_basedir->string, "/", normalized);
    } else if (!Q_strncasecmp(normalized, "id1/", 4) && fs_quake1 && fs_quake1->integer) {
        // Quake 1's directory likewise ("id1/maps/lights/q1/e1m1.cfg")
        len = Q_concat(fullpath, sizeof(fullpath), sys_basedir->string, "/", normalized);
    } else if ((file->mode & FS_PATH_MASK) == FS_PATH_BASE) {
        if (sys_homedir->string[0]) {
            len = Q_concat(fullpath, sizeof(fullpath),
                           sys_homedir->string, "/" BASEGAME "/", normalized);
        } else {
            len = Q_concat(fullpath, sizeof(fullpath),
                           sys_basedir->string, "/" BASEGAME "/", normalized);
        }
    } else {
        len = Q_concat(fullpath, sizeof(fullpath), fs_gamedir, "/", normalized);
    }
    if (len >= sizeof(fullpath)) {
        ret = Q_ERR(ENAMETOOLONG);
        goto fail;
    }

    ret = FS_CreatePath(fullpath);
    if (ret) {
        goto fail;
    }

    switch (file->mode & FS_MODE_MASK) {
    case FS_MODE_APPEND:
        strcpy(mode_str, "a");
        break;
    case FS_MODE_WRITE:
        strcpy(mode_str, "w");
        if (file->mode & FS_FLAG_EXCL)
            strcat(mode_str, "x");
        break;
    case FS_MODE_RDWR:
        // this mode is only used by client downloading code
        // similar to FS_MODE_APPEND, but does not create
        // the file if it does not exist
        strcpy(mode_str, "r+");
        break;
    default:
        Q_assert(!"bad mode");
    }

    // open in binary mode by default
    if (!(file->mode & FS_FLAG_TEXT))
        strcat(mode_str, "b");

    if (file->mode & FS_FLAG_GZIP)
        pos = open_file_write_gzip(file, fullpath, mode_str);
    else
        pos = open_file_write_real(file, fullpath, mode_str);

    if (pos < 0) {
        ret = pos;
        goto fail;
    }

    FS_DPrintf("%s: %s: %"PRId64" bytes\n", __func__, fullpath, pos);
    return pos;

fail:
    FS_DPrintf("%s: %s: %s\n", __func__, normalized, Q_ErrorString(ret));
    return ret;
}

#if USE_ZLIB

static int check_header_coherency(FILE *fp, packfile_t *entry)
{
    unsigned ofs, flags, comp_mtd, comp_len, file_len, name_size, xtra_size;
    byte header[ZIP_SIZELOCALHEADER];

    if (entry->coherent)
        return Q_ERR_SUCCESS;

    if (entry->filelen < 0 || entry->complen < 0 || entry->filepos < 0)
        return Q_ERR_NOT_COHERENT;
    if (entry->compmtd == 0 && entry->filelen != entry->complen)
        return Q_ERR_NOT_COHERENT;
    if (entry->compmtd != 0 && entry->compmtd != Z_DEFLATED)
        return Q_ERR_BAD_COMPRESSION;

    if (os_fseek(fp, entry->filepos, SEEK_SET))
        return Q_ERRNO;
    if (!fread(header, sizeof(header), 1, fp))
        return FS_ERR_READ(fp);

    // check the magic
    if (RL32(&header[0]) != ZIP_LOCALHEADERMAGIC)
        return Q_ERR_NOT_COHERENT;

    flags     = RL16(&header[ 6]);
    comp_mtd  = RL16(&header[ 8]);
    comp_len  = RL32(&header[18]);
    file_len  = RL32(&header[22]);
    name_size = RL16(&header[26]);
    xtra_size = RL16(&header[28]);

    if (comp_mtd != entry->compmtd)
        return Q_ERR_NOT_COHERENT;

    // bit 3 tells that file lengths were not known
    // at the time local header was written, so don't check them
    if (!(flags & 8)) {
        if (comp_len != UINT32_MAX && comp_len != entry->complen)
            return Q_ERR_NOT_COHERENT;
        if (file_len != UINT32_MAX && file_len != entry->filelen)
            return Q_ERR_NOT_COHERENT;
    }

    ofs = ZIP_SIZELOCALHEADER + name_size + xtra_size;
    if (entry->filepos > INT64_MAX - ofs)
        return Q_ERR(EOVERFLOW);

    entry->filepos += ofs;
    entry->coherent = true;
    return Q_ERR_SUCCESS;
}

static voidpf FS_zalloc(voidpf opaque, uInt items, uInt size)
{
    return FS_Malloc(items * size);
}

static void FS_zfree(voidpf opaque, voidpf address)
{
    Z_Free(address);
}

static void open_zip_file(file_t *file)
{
    zipstream_t *s;
    z_streamp z;

    if (IS_UNIQUE(file)) {
        s = FS_Malloc(sizeof(*s));
        memset(&s->stream, 0, sizeof(s->stream));
    } else {
        s = &fs_zipstream;
    }

    z = &s->stream;
    if (z->state) {
        // already initialized, just reset
        inflateReset(z);
    } else {
        z->zalloc = FS_zalloc;
        z->zfree = FS_zfree;
        Q_assert(inflateInit2(z, -MAX_WBITS) == Z_OK);
    }

    z->avail_in = z->avail_out = 0;
    z->next_in = z->next_out = NULL;

    s->rest_in = file->entry->complen;
    file->zfp = s;
}

// only called for unique handles
static void close_zip_file(file_t *file)
{
    zipstream_t *s = file->zfp;

    inflateEnd(&s->stream);
    Z_Free(s);

    fclose(file->fp);
}

static int read_zip_file(file_t *file, void *buf, size_t len)
{
    zipstream_t *s = file->zfp;
    z_streamp z = &s->stream;
    size_t block, result;
    int ret;

    len = min(len, file->length - file->position);
    if (!len) {
        return 0;
    }

    z->next_out = buf;
    z->avail_out = (uInt)len;

    do {
        if (!z->avail_in) {
            if (!s->rest_in) {
                break;
            }

            // fill in the temp buffer
            block = min(s->rest_in, ZIP_BUFSIZE);
            result = fread(s->buffer, 1, block, file->fp);
            if (result != block) {
                file->error = FS_ERR_READ(file->fp);
                if (!result) {
                    break;
                }
            }

            s->rest_in -= result;
            z->next_in = s->buffer;
            z->avail_in = result;
        }

        ret = inflate(z, Z_SYNC_FLUSH);
        if (ret == Z_STREAM_END) {
            break;
        }
        if (ret != Z_OK) {
            file->error = Q_ERR_INFLATE_FAILED;
            break;
        }
        if (file->error) {
            break;
        }
    } while (z->avail_out);

    len -= z->avail_out;
    file->position += len;

    if (file->error && len == 0) {
        return file->error;
    }

    return len;
}

static int seek_zip_file(file_t *file, int64_t offset, int whence)
{
    packfile_t *entry = file->entry;
    zipstream_t *s = file->zfp;
    z_streamp z = &s->stream;

    offset = get_seek_offset(file, offset, whence);
    if (offset < 0)
        return offset;

    if (offset < file->position) {
        if (os_fseek(file->fp, entry->filepos, SEEK_SET))
            return Q_ERRNO;

        inflateReset(z);

        z->avail_in = z->avail_out = 0;
        z->next_in = z->next_out = NULL;

        s->rest_in = entry->complen;
        file->position = 0;
    }

    while (file->position < offset) {
        byte buf[ZIP_BUFSIZE];

        int len = min(offset - file->position, sizeof(buf));
        int ret = read_zip_file(file, buf, len);
        if (ret < 0)
            return ret;
        if (ret == 0)
            break;  // hit Z_STREAM_END early?
    }

    return Q_ERR_SUCCESS;
}

#define entry_compmtd(entry)  ((entry)->compmtd)
#else
#define entry_compmtd(entry)  0
#endif

// open a new file on the pakfile
static int64_t open_from_pack(file_t *file, pack_t *pack, packfile_t *entry)
{
    FILE *fp;
    int ret;

    if (IS_UNIQUE(file)) {
        fp = fopen(pack->filename, "rb");
        if (!fp) {
            ret = Q_ERRNO;
            goto fail1;
        }
    } else {
        if (fs_non_uniq_open) {
            ret = Q_ERR(EBUSY);
            goto fail1;
        }
        fp = pack->fp;
        clearerr(fp);
    }

#if USE_ZLIB
    if (pack->type == FS_ZIP) {
        ret = check_header_coherency(fp, entry);
        if (ret) {
            goto fail2;
        }
    }
#endif

    if ((file->mode & FS_FLAG_DEFLATE) && !entry_compmtd(entry)) {
        ret = Q_ERR_BAD_COMPRESSION;
        goto fail2;
    }

    if (os_fseek(fp, entry->filepos, SEEK_SET)) {
        ret = Q_ERRNO;
        goto fail2;
    }

    file->type = pack->type;
    file->fp = fp;
    file->entry = entry;
    file->pack = pack;
    file->error = Q_ERR_SUCCESS;
    file->position = 0;
    file->length = entry->filelen;

#if USE_ZLIB
    if (pack->type == FS_ZIP) {
        if (file->mode & FS_FLAG_DEFLATE) {
            // server wants raw deflated data for downloads
            file->type = FS_PAK;
            file->length = entry->complen;
        } else if (entry->compmtd) {
            open_zip_file(file);
        } else {
            // stored, just pretend it's a packfile
            file->type = FS_PAK;
        }
    }
#endif

    if (IS_UNIQUE(file)) {
        // reference source pak
        pack_get(pack);
    } else {
        fs_non_uniq_open = true;
    }

    FS_DPrintf("%s: %s/%s: %"PRId64" bytes\n",
               __func__, pack->filename, pack->names + entry->nameofs, file->length);

    return file->length;

fail2:
    if (IS_UNIQUE(file)) {
        fclose(fp);
    }
fail1:
    FS_DPrintf("%s: %s/%s: %s\n", __func__, pack->filename, pack->names + entry->nameofs, Q_ErrorString(ret));
    return ret;
}

#if USE_ZLIB
static int check_for_gzip(file_t *file, const char *fullpath)
{
    uint32_t magic, length;
    void *zfp;

    // should have at least 10 bytes of header and 8 bytes of trailer
    if (file->length < 18) {
        return 0;
    }

    // read magic
    if (!fread(&magic, sizeof(magic), 1, file->fp)) {
        return FS_ERR_READ(file->fp);
    }

    // check for gzip header
    if ((LittleLong(magic) & 0xe0ffffff) != 0x00088b1f) {
        // rewind back to beginning
        if (os_fseek(file->fp, 0, SEEK_SET)) {
            return Q_ERRNO;
        }
        return 0;
    }

    // seek to the trailer
    if (os_fseek(file->fp, -4, SEEK_END)) {
        return Q_ERRNO;
    }

    // read uncompressed length
    if (!fread(&length, sizeof(length), 1, file->fp)) {
        return FS_ERR_READ(file->fp);
    }

    zfp = gzopen(fullpath, "rb");
    if (!zfp) {
        return Q_ERR_LIBRARY_ERROR;
    }

    file->type = FS_GZ;
    file->fp = NULL;
    file->zfp = zfp;
    file->length = LittleLong(length);
    return 1;
}
#endif

static int64_t open_from_disk(file_t *file, const char *fullpath)
{
    FILE *fp;
    file_info_t info;
    int ret;

    FS_COUNT_OPEN;

    fp = fopen(fullpath, "rb");
    if (!fp) {
        ret = Q_ERRNO;
        goto fail;
    }

    ret = get_fp_info(fp, &info);
    if (ret) {
        fclose(fp);
        goto fail;
    }

    if (file->mode & FS_FLAG_DEFLATE) {
        fclose(fp);
        ret = Q_ERR_BAD_COMPRESSION;
        goto fail;
    }

    file->type = FS_REAL;
    file->fp = fp;
    file->error = Q_ERR_SUCCESS;
    file->length = info.size;

#if USE_ZLIB
    if (file->mode & FS_FLAG_GZIP) {
        ret = check_for_gzip(file, fullpath);
        if (ret) {
            fclose(fp);
            if (ret < 0) {
                memset(file, 0, sizeof(*file));
                goto fail;
            }
        }
    }
#endif

    FS_DPrintf("%s: %s: %"PRId64" bytes\n", __func__, fullpath, file->length);
    return file->length;

fail:
    if (ret != Q_ERR(ENOENT))
        FS_DPrintf("%s: %s: %s\n", __func__, fullpath, Q_ErrorString(ret));
    return ret;
}

int FS_LastModified(char const * file, uint64_t * last_modified)
{
#ifndef NO_TEXTURE_RELOADS
    char          fullpath[MAX_OSPATH];
    searchpath_t  *search;
    int           valid;
    size_t        len;

    valid = PATH_NOT_CHECKED;

    for (search = fs_searchpaths; search; search = search->next) {

        // skip paks
        if (search->pack)
            continue;

        // don't error out immediately if the path is found to be invalid,
        // just stop looking for it in directory tree but continue to search
        // for it in packs, to give broken maps or mods a chance to work
        if (valid == PATH_NOT_CHECKED) {
            valid = FS_ValidatePath(file);
        }
        if (valid == PATH_INVALID) {
            continue;
        }

        // check a file in the directory tree
        len = Q_concat(fullpath, sizeof(fullpath), search->filename, "/", file);
        if (len >= sizeof(fullpath)) {
            return Q_ERR(ENAMETOOLONG);
        }

        struct stat lstat;
        if (stat(fullpath, &lstat) == 0) {
            if (last_modified)
                *last_modified = lstat.st_mtime;
            return Q_ERR_SUCCESS;
        }
    }
#else
    if (last_modified)
        *last_modified = 0;
#endif
    return Q_ERR_INVALID_PATH;
}

/*
================
FS_RealPath

The file a read of (path) would open, found without opening it: the first
match along the search path, in the order open_file_read takes. (flags)'s
FS_PATH_* bits narrow the search as they do for a read, and a "baseq3/"
prefix searches Quake III's paths only, as there.

FS_REALPATH_DISK: (out) is the file's full OS path.
FS_REALPATH_PACK: the first match is inside a pack - (out) names the pack -
                  so there is no file on disk to write back to.
FS_REALPATH_NONE: nothing has it.

For a tool that edits a file in place, where it was read from ('mat save'
with no file name). The write paths cannot say: they always write to the
game directory, or to baseq2/ or baseq3/ when asked, whichever file a read
would have found.
================
*/
int FS_RealPath(const char *path, unsigned flags, char *out, size_t size)
{
    char            normalized[MAX_OSPATH], fullpath[MAX_OSPATH];
    const char      *name = normalized;
    searchpath_t    *search;
    size_t          namelen;
    unsigned        hash;
    bool            quake3_only = false;
    bool            quake1_only = false;
    bool            teamarena_only = false;
    int             valid = PATH_NOT_CHECKED;

    if (out && size)
        out[0] = 0;

    namelen = FS_NormalizePathBuffer(normalized, path, sizeof(normalized));
    if (namelen == 0 || namelen >= sizeof(normalized))
        return FS_REALPATH_NONE;

    if (namelen > 7 && !Q_strncasecmp(name, "baseq3/", 7)) {
        name += 7;
        namelen -= 7;
        quake3_only = true;
    } else if (namelen > 12 && !Q_strncasecmp(name, "missionpack/", 12)) {
        name += 12;
        namelen -= 12;
        teamarena_only = true;
    } else if (namelen > 4 && !Q_strncasecmp(name, "id1/", 4)) {
        name += 4;
        namelen -= 4;
        quake1_only = true;
    }

    hash = FS_HashPath(name, 0);

    for (search = fs_searchpaths; search; search = search->next) {
        if ((flags & FS_PATH_MASK) && !(flags & search->mode & FS_PATH_MASK))
            continue;
        if ((search->mode & FS_SEARCH_DOWNLOADED) && fs_runnable_name(name))
            continue;
        if (quake3_only && !(search->mode & FS_SEARCH_QUAKE3))
            continue;
        if (teamarena_only && !(search->mode & FS_SEARCH_TEAMARENA))
            continue;
        if (quake1_only && !(search->mode & FS_SEARCH_QUAKE1))
            continue;

        if (search->pack) {
            pack_t *pak = search->pack;
            packfile_t *entry;

            // FS_TYPE_REAL: loose files only, as for a read (the texture
            // reload: the file FS_LastModified looked at)
            if ((flags & FS_TYPE_MASK) == FS_TYPE_REAL)
                continue;
            if (namelen >= MAX_QPATH)
                continue;
            for (entry = pak->file_hash[hash & (pak->hash_size - 1)]; entry; entry = entry->hash_next) {
                if (entry->namelen == namelen && !FS_pathcmp(pak->names + entry->nameofs, name)) {
                    if (out && size)
                        Q_strlcpy(out, pak->filename, size);
                    return FS_REALPATH_PACK;
                }
            }
        } else {
            if (valid == PATH_NOT_CHECKED)
                valid = FS_ValidatePath(name);
            if (valid == PATH_INVALID)
                continue;
            if (Q_concat(fullpath, sizeof(fullpath), search->filename, "/", name) >= sizeof(fullpath))
                continue;
            if (Sys_IsFile(fullpath)) {
                if (out && size)
                    Q_strlcpy(out, fullpath, size);
                return FS_REALPATH_DISK;
            }
        }
    }

    return FS_REALPATH_NONE;
}

// "id1/<episode>/...": the episode's code (FS_Q1_EPISODE_SHIFT) and in (*skip)
// the length of that prefix, or 0
static int q1_episode_prefix(const char *name, size_t namelen, size_t *skip)
{
    if (namelen <= 4 || Q_strncasecmp(name, "id1/", 4))
        return 0;

    for (int i = 0; i < q_countof(q1_episodes); i++) {
        size_t len = strlen(q1_episodes[i]);
        if (namelen > 4 + len + 1 && !Q_strncasecmp(name + 4, q1_episodes[i], len) && name[4 + len] == '/') {
            *skip = 4 + len + 1;
            return i + 1;
        }
    }
    return 0;
}

// Finds the file in the search path.
// Fills file_t and returns file length.
// Used for streaming data out of either a pak file or a seperate file.
//
// (q1_codes) non-zero: (normalized) has no prefix, and only Quake 1 paths whose
// episode code (FS_Q1_EPISODE_SHIFT) has its bit set are searched.
static int64_t open_file_read_in(file_t *file, const char *normalized, size_t namelen, unsigned q1_codes)
{
    char            fullpath[MAX_OSPATH];
    searchpath_t    *search;
    pack_t          *pak;
    unsigned        hash;
    packfile_t      *entry;
    int64_t         ret;
    int             valid;
    bool            quake3_only = false;
    bool            teamarena_only = false;
    bool            quake1_only = q1_codes != 0;

    FS_COUNT_READ;

    if (q1_codes) {
        // the caller took the prefix off
    // "baseq3/<path>": Quake III's own copy of <path> (FS_SEARCH_QUAKE3)
    } else if (namelen > 7 && !Q_strncasecmp(normalized, "baseq3/", 7)) {
        normalized += 7;
        namelen -= 7;
        quake3_only = true;
    // "missionpack/<path>": Team Arena's own (FS_SEARCH_TEAMARENA)
    } else if (namelen > 12 && !Q_strncasecmp(normalized, "missionpack/", 12)) {
        normalized += 12;
        namelen -= 12;
        teamarena_only = true;
    // "id1/<path>": Quake 1's (FS_SEARCH_QUAKE1)
    } else if (namelen > 4 && !Q_strncasecmp(normalized, "id1/", 4)) {
        normalized += 4;
        namelen -= 4;
        quake1_only = true;
    }

    hash = FS_HashPath(normalized, 0);

    valid = PATH_NOT_CHECKED;

// search through the path, one element at a time
    for (search = fs_searchpaths; search; search = search->next) {
        if (file->mode & FS_PATH_MASK) {
            if ((file->mode & search->mode & FS_PATH_MASK) == 0) {
                continue;
            }
        }
        if (quake3_only && !(search->mode & FS_SEARCH_QUAKE3)) {
            continue;
        }
        if ((search->mode & FS_SEARCH_DOWNLOADED) && fs_runnable_name(normalized)) {
            continue;   // a downloaded pak's script: never (FS_SEARCH_DOWNLOADED)
        }
        if (teamarena_only && !(search->mode & FS_SEARCH_TEAMARENA)) {
            continue;
        }
        if (quake1_only && !(search->mode & FS_SEARCH_QUAKE1)) {
            continue;
        }
        if (q1_codes &&!(q1_codes & (1u << ((search->mode & FS_Q1_EPISODE_MASK) >> FS_Q1_EPISODE_SHIFT)))) {
            continue;
        }

        // is the element a pak file?
        if (search->pack) {
            if ((file->mode & FS_TYPE_MASK) == FS_TYPE_REAL) {
                continue;
            }
            // don't bother searching in paks if length exceedes MAX_QPATH
            if (namelen >= MAX_QPATH) {
                continue;
            }
            pak = search->pack;
            // look through all the pak file elements
            entry = pak->file_hash[hash & (pak->hash_size - 1)];
            for (; entry; entry = entry->hash_next) {
                if (entry->namelen != namelen) {
                    continue;
                }
                FS_COUNT_STRCMP;
                if (!FS_pathcmp(pak->names + entry->nameofs, normalized)) {
                    // found it!
                    return open_from_pack(file, pak, entry);
                }
            }
        } else {
            if ((file->mode & FS_TYPE_MASK) == FS_TYPE_PAK) {
                continue;
            }
            // don't error out immediately if the path is found to be invalid,
            // just stop looking for it in directory tree but continue to search
            // for it in packs, to give broken maps or mods a chance to work
            if (valid == PATH_NOT_CHECKED) {
                valid = FS_ValidatePath(normalized);
            }
            if (valid == PATH_INVALID) {
                continue;
            }
            // check a file in the directory tree
            if (Q_concat(fullpath, sizeof(fullpath), search->filename,
                         "/", normalized) >= sizeof(fullpath)) {
                ret = Q_ERR(ENAMETOOLONG);
                goto fail;
            }

            ret = open_from_disk(file, fullpath);
            if (ret != Q_ERR(ENOENT))
                return ret;

#ifndef _WIN32
            if (valid == PATH_MIXED_CASE) {
                // convert to lower case and retry
                FS_COUNT_STRLWR;
                Q_strlwr(fullpath + strlen(search->filename) + 1);
                ret = open_from_disk(file, fullpath);
                if (ret != Q_ERR(ENOENT))
                    return ret;
            }
#endif
        }
    }

    // return error if path was checked and found to be invalid
    ret = valid ? Q_ERR(ENOENT) : Q_ERR_INVALID_PATH;

fail:
    FS_DPrintf("%s: %s: %s\n", __func__, normalized, Q_ErrorString(ret));
    return ret;
}

/*
DOOM 3 LOOKUPS. Doom 3's files are not on the search path at all: its
textures/, models/, sound/, materials/ and maps/ would answer for names the
other games use (Quake III has a textures/base_wall/ too), and Doom 3 plays by
itself (Matt, 2026-11-27: "There doesn't have to be any mixing with any of the
three other games"). Its paths sit in two lists of their own, reached only by
prefix:

  "doom3/<path>"  Doom 3's copy: <basedir>/base loose, then its pk4s
  "d3xp/<path>"   Resurrection of Evil's: <basedir>/d3xp loose and pk4s,
                  then Doom 3's, which the expansion is built on

and one alias, so the server, client and levelshots load a Doom 3 map the way
they load any other: "maps/d3/<map>.bsp" is base's maps/game/<map>.proc,
"maps/d3xp/<map>.bsp" Resurrection of Evil's (common/bsp_d3.c reads it).
*/
static searchpath_t *fs_doom3_paths;    // base, highest priority first
static searchpath_t *fs_d3xp_paths;     // d3xp alone; base is searched after it

static int64_t doom3_open_in(file_t *file, const searchpath_t *list, const char *name, size_t namelen)
{
    char        fullpath[MAX_OSPATH];
    unsigned    hash = FS_HashPath(name, 0);
    int         valid = PATH_NOT_CHECKED;
    int64_t     ret;

    for (const searchpath_t *search = list; search; search = search->next) {
        if (search->pack) {
            pack_t *pak = search->pack;

            if ((file->mode & FS_TYPE_MASK) == FS_TYPE_REAL)
                continue;
            if (namelen >= D3_MAX_NAME)
                continue;
            for (packfile_t *entry = pak->file_hash[hash & (pak->hash_size - 1)]; entry; entry = entry->hash_next) {
                if (entry->namelen == namelen && !FS_pathcmp(pak->names + entry->nameofs, name))
                    return open_from_pack(file, pak, entry);
            }
        } else {
            if ((file->mode & FS_TYPE_MASK) == FS_TYPE_PAK)
                continue;
            if (valid == PATH_NOT_CHECKED)
                valid = FS_ValidatePath(name);
            if (valid == PATH_INVALID)
                continue;
            if (Q_concat(fullpath, sizeof(fullpath), search->filename, "/", name) >= sizeof(fullpath))
                return Q_ERR(ENAMETOOLONG);
            ret = open_from_disk(file, fullpath);
            if (ret != Q_ERR(ENOENT))
                return ret;
        }
    }
    return valid == PATH_INVALID ? Q_ERR_INVALID_PATH : Q_ERR(ENOENT);
}

// which Doom 3 list a name asks for: 1 = "doom3/", 2 = "d3xp/", 0 = neither;
// (*rest) is the name without it
static int doom3_prefix(const char *name, size_t namelen, const char **rest)
{
    if (namelen > 6 && !Q_strncasecmp(name, "doom3/", 6)) {
        *rest = name + 6;
        return 1;
    }
    if (namelen > 5 && !Q_strncasecmp(name, "d3xp/", 5)) {
        *rest = name + 5;
        return 2;
    }
    return 0;
}

/*
Doom 3's paths run past MAX_QPATH, the longest name a model or image may have
("doom3/models/md5/monsters/zombies/zsec_machinegun/zsecmachinegun.md5mesh" is
72). FS_Doom3ShortName gives such a name a short one, "<game>/~<hash>.<ext>",
kept here so opening the short name opens the long one (doom3_open_file_read).
The extension stays, for the loaders that go by it.
*/
typedef struct {
    unsigned    hash;
    char        *name;      // after its "doom3/" or "d3xp/"
} doom3_alias_t;

static doom3_alias_t *doom3_aliases;
static int doom3_numaliases, doom3_allocaliases;

static unsigned doom3_alias_hash(const char *s)
{
    unsigned h = 2166136261u;
    for (; *s; s++) {
        int c = Q_tolower(*s == '\\' ? '/' : *s);
        h = (h ^ (unsigned)c) * 16777619u;
    }
    return h;
}

size_t FS_Doom3ShortName(const char *name, char *out, size_t size)
{
    size_t len = strlen(name);
    const char *rest, *ext;
    char prefix[8];

    if (len < MAX_QPATH || !doom3_prefix(name, len, &rest))
        return Q_strlcpy(out, name, size);

    size_t plen = min((size_t)(rest - name), sizeof(prefix) - 1);
    memcpy(prefix, name, plen);
    prefix[plen] = 0;
    ext = COM_FileExtension(rest);
    if (strlen(ext) > 16)
        ext = "";
    unsigned h = doom3_alias_hash(rest);

    int i;
    for (i = 0; i < doom3_numaliases; i++)
        if (doom3_aliases[i].hash == h && !Q_stricmp(doom3_aliases[i].name, rest))
            break;
    if (i == doom3_numaliases) {
        if (doom3_numaliases == doom3_allocaliases) {
            doom3_allocaliases = max(64, doom3_allocaliases * 2);
            doom3_aliases = Z_Realloc(doom3_aliases, sizeof(doom3_alias_t) * doom3_allocaliases);
        }
        doom3_aliases[i].hash = h;
        doom3_aliases[i].name = Z_CopyString(rest);
        doom3_numaliases++;
    }
    return Q_snprintf(out, size, "%s~%08x%s", prefix, h, ext);
}

// a short name's long one (after the prefix), or NULL
static const char *doom3_alias_find(const char *rest)
{
    unsigned h;
    if (rest[0] != '~' || sscanf(rest + 1, "%8x", &h) != 1)
        return NULL;
    for (int i = 0; i < doom3_numaliases; i++)
        if (doom3_aliases[i].hash == h) {
            // the extension must agree: "~<hash>.md5anim" is not the mesh
            if (Q_stricmp(COM_FileExtension(rest), COM_FileExtension(doom3_aliases[i].name)))
                return NULL;
            return doom3_aliases[i].name;
        }
    return NULL;
}

// a Doom 3 name (or the map alias): true, the result in (*ret)
static bool doom3_open_file_read(file_t *file, const char *normalized, size_t namelen, int64_t *ret)
{
    char        alias[MAX_OSPATH];
    const char  *rest;
    int         game;

    // "maps/d3/<map>.bsp" -> "doom3/maps/game/<map>.proc", "maps/d3xp/..." -> "d3xp/..."
    if (namelen > 12 && !Q_strncasecmp(normalized, "maps/d3", 7) &&
        !Q_stricmp(normalized + namelen - 4, ".bsp")) {
        const char *map = NULL, *prefix = NULL;
        if (!Q_strncasecmp(normalized + 7, "/", 1)) {
            map = normalized + 8;
            prefix = "doom3";
        } else if (!Q_strncasecmp(normalized + 7, "xp/", 3)) {
            map = normalized + 10;
            prefix = "d3xp";
        }
        if (map && !strchr(map, '/')) {
            size_t len = Q_concat(alias, sizeof(alias), prefix, "/maps/game/", map);
            if (len >= sizeof(alias) || len < 4)
                return false;
            memcpy(alias + len - 4, ".proc", 6);
            normalized = alias;
            namelen = len + 1;
        }
    }

    game = doom3_prefix(normalized, namelen, &rest);
    if (!game)
        return false;

    namelen -= rest - normalized;
    const char *longname = doom3_alias_find(rest);
    if (longname) {
        rest = longname;
        namelen = strlen(longname);
    }
    if (game == 2) {
        *ret = doom3_open_in(file, fs_d3xp_paths, rest, namelen);
        if (*ret != Q_ERR(ENOENT) && *ret != Q_ERR_INVALID_PATH)
            return true;
    }
    *ret = doom3_open_in(file, fs_doom3_paths, rest, namelen);
    return true;
}

static int64_t open_file_read(file_t *file, const char *normalized, size_t namelen)
{
    char    fullpath[MAX_OSPATH];
    size_t  skip;
    int     code;
    int64_t ret;

    if (config_home_path(file, normalized, fullpath, sizeof(fullpath)))
        return open_from_disk(file, fullpath);

    if (doom3_open_file_read(file, normalized, namelen, &ret))
        return ret;

    code = q1_episode_prefix(normalized, namelen, &skip);
    if (!code)
        return open_file_read_in(file, normalized, namelen, 0);

    // "id1/<episode>/<path>" (FS_Q1_EPISODE_SHIFT): the loose
    // <basedir>/id1/<episode>/<path> first, as it always was...
    ret = open_file_read_in(file, normalized, namelen, 0);
    if (ret != Q_ERR(ENOENT) && ret != Q_ERR_INVALID_PATH)
        return ret;

    // ...then the episode's own paks...
    ret = open_file_read_in(file, normalized + skip, namelen - skip, 1u << code);
    if (ret != Q_ERR(ENOENT) && ret != Q_ERR_INVALID_PATH)
        return ret;

    // ...then the game it is an add-on to: id1's paks and <basedir>/id1/<path>
    ret = open_file_read_in(file, normalized + skip, namelen - skip,
                            (code == FS_Q1_ID1_CODE ? 0 : 1u << FS_Q1_ID1_CODE) | 1u);
    if (ret != Q_ERR(ENOENT) && ret != Q_ERR_INVALID_PATH)
        return ret;

    /* ...and a pak's maps/ under the name it was given as the pak loaded
       (rename_quake1_maps): maps/q1/<x> for id1's, maps/q1/<episode>/<x> for an
       add-on's. Quake keeps models there too - the boxes and the explosive
       barrels are .bsp files (maps/b_explob.bsp) - and the progs precache them
       by the old name, so "id1/id1/maps/b_explob.bsp" was not found and the
       barrels were missing (Matt, 2026-11-21: "Couldn't load
       id1/id1/maps/b_explob.bsp"). The health and ammo boxes hid it: they draw
       the rerelease's md5s and never read their .bsp. The episode's own first,
       then id1's. */
    if (namelen - skip > 5 && !Q_strncasecmp(normalized + skip, "maps/", 5)) {
        const char *rest = normalized + skip + 5;
        char renamed[MAX_OSPATH];
        size_t len;

        if (code != FS_Q1_ID1_CODE) {
            len = Q_concat(renamed, sizeof(renamed), "maps/q1/", q1_episodes[code - 1], "/", rest);
            if (len < sizeof(renamed)) {
                ret = open_file_read_in(file, renamed, len, 1u << code);
                if (ret != Q_ERR(ENOENT) && ret != Q_ERR_INVALID_PATH)
                    return ret;
            }
        }
        len = Q_concat(renamed, sizeof(renamed), "maps/q1/", rest);
        if (len < sizeof(renamed))
            ret = open_file_read_in(file, renamed, len, 1u << FS_Q1_ID1_CODE);
    }
    return ret;
}

// Normalizes quake path, expands symlinks
static int64_t expand_open_file_read(file_t *file, const char *name)
{
    char        normalized[MAX_OSPATH];
    int64_t     ret;
    size_t      namelen;

// normalize path
    namelen = FS_NormalizePathBuffer(normalized, name, MAX_OSPATH);
    if (namelen >= MAX_OSPATH) {
        return Q_ERR(ENAMETOOLONG);
    }

// expand hard symlinks
    if (expand_links(&fs_hard_links, normalized, &namelen) && namelen >= MAX_OSPATH) {
        return Q_ERR(ENAMETOOLONG);
    }

// reject empty paths
    if (namelen == 0) {
        return Q_ERR_NAMETOOSHORT;
    }

    ret = open_file_read(file, normalized, namelen);
    if (ret == Q_ERR(ENOENT)) {
// expand soft symlinks
        if (expand_links(&fs_soft_links, normalized, &namelen)) {
            if (namelen >= MAX_OSPATH) {
                return Q_ERR(ENAMETOOLONG);
            }
            ret = open_file_read(file, normalized, namelen);
        }
    }

    return ret;
}

static int read_pak_file(file_t *file, void *buf, size_t len)
{
    size_t result;

    len = min(len, file->length - file->position);
    if (!len) {
        return 0;
    }

    result = fread(buf, 1, len, file->fp);
    if (result != len) {
        file->error = FS_ERR_READ(file->fp);
        if (!result) {
            return file->error;
        }
    }

    file->position += result;
    return result;
}

static int read_phys_file(file_t *file, void *buf, size_t len)
{
    size_t result;

    result = fread(buf, 1, len, file->fp);
    if (result != len && ferror(file->fp)) {
        file->error = Q_ERR_FAILURE;
        if (!result) {
            return file->error;
        }
    }

    return result;
}

/*
=================
FS_Read
=================
*/
int FS_Read(void *buf, size_t len, qhandle_t f)
{
    file_t *file = file_for_handle(f);
#if USE_ZLIB
    int ret;
#endif

    if (!file)
        return Q_ERR(EBADF);

    if ((file->mode & FS_MODE_MASK) != FS_MODE_READ)
        return Q_ERR(EBADF);

    // can't continue after error
    if (file->error)
        return file->error;

    if (len > INT_MAX)
        return Q_ERR(EINVAL);

    if (len == 0)
        return 0;

    switch (file->type) {
    case FS_REAL:
        return read_phys_file(file, buf, len);
    case FS_PAK:
        return read_pak_file(file, buf, len);
#if USE_ZLIB
    case FS_GZ:
        ret = gzread(file->zfp, buf, len);
        if (ret < 0) {
            return Q_ERR_LIBRARY_ERROR;
        }
        return ret;
    case FS_ZIP:
        return read_zip_file(file, buf, len);
#endif
    default:
        Q_assert(!"bad file type");
        return 0;
    }
}

int FS_ReadLine(qhandle_t f, char *buffer, size_t size)
{
    file_t *file = file_for_handle(f);
    char *s;

    if (!file)
        return Q_ERR(EBADF);

    if ((file->mode & FS_MODE_MASK) != FS_MODE_READ)
        return Q_ERR(EBADF);

    if (size < 1 || size > INT_MAX)
        return Q_ERR(EINVAL);

    *buffer = 0;

    switch (file->type) {
    case FS_REAL:
        s = fgets(buffer, size, file->fp);
        if (!s)
            return ferror(file->fp) ? Q_ERR_FAILURE : 0;
        break;
#if USE_ZLIB
    case FS_GZ:
        s = gzgets(file->zfp, buffer, size);
        if (!s)
            return 0;
        break;
#endif
    default:
        return Q_ERR(ENOSYS);
    }

    return strlen(s);
}

int FS_Flush(qhandle_t f)
{
    file_t *file = file_for_handle(f);
    int ret = Q_ERR_SUCCESS;

    if (!file)
        return Q_ERR(EBADF);

    if ((file->mode & FS_MODE_MASK) == FS_MODE_READ)
        return Q_ERR(EBADF);

    switch (file->type) {
    case FS_REAL:
        if (fflush(file->fp))
            ret = Q_ERRNO;
        break;
#if USE_ZLIB
    case FS_GZ:
        if (gzflush(file->zfp, Z_SYNC_FLUSH))
            ret = Q_ERR_LIBRARY_ERROR;
        break;
#endif
    default:
        Q_assert(!"bad file type");
    }

    return ret;
}

/*
=================
FS_Write
=================
*/
int FS_Write(const void *buf, size_t len, qhandle_t f)
{
    file_t  *file = file_for_handle(f);

    if (!file)
        return Q_ERR(EBADF);

    if ((file->mode & FS_MODE_MASK) == FS_MODE_READ)
        return Q_ERR(EBADF);

    // can't continue after error
    if (file->error)
        return file->error;

    if (len > INT_MAX)
        return Q_ERR(EINVAL);

    if (len == 0)
        return 0;

    switch (file->type) {
    case FS_REAL:
        if (fwrite(buf, 1, len, file->fp) != len) {
            file->error = Q_ERR_FAILURE;
            return file->error;
        }
        break;
#if USE_ZLIB
    case FS_GZ:
        if (gzwrite(file->zfp, buf, len) != len) {
            file->error = Q_ERR_LIBRARY_ERROR;
            return file->error;
        }
        break;
#endif
    default:
        Q_assert(!"bad file type");
    }

    return len;
}

/*
============
FS_OpenFile
============
*/
int64_t FS_OpenFile(const char *name, qhandle_t *f, unsigned mode)
{
    file_t *file;
    qhandle_t handle;
    int64_t ret;

    Q_assert(name);
    Q_assert(f);

    *f = 0;

    if (!fs_searchpaths) {
        return Q_ERR(EAGAIN); // not yet initialized
    }

    // allocate new file handle
    file = alloc_handle(&handle);
    if (!file) {
        return Q_ERR(EMFILE);
    }

    file->mode = mode;

    if ((mode & FS_MODE_MASK) == FS_MODE_READ) {
        const uint64_t t0 = Sys_Microseconds();
        ret = expand_open_file_read(file, name);
        if (ret >= 0)
            cpuprof_note_file(name, ret, Sys_Microseconds() - t0);   // cpuprof.h's FILES READ
    } else {
        ret = open_file_write(file, name);
    }

    if (ret >= 0) {
        *f = handle;
    }

    return ret;
}

// reading from outside of source directory is allowed, extension is optional
static qhandle_t easy_open_read(char *buf, size_t size, unsigned mode,
                                const char *dir, const char *name, const char *ext)
{
    int64_t ret = Q_ERR(ENAMETOOLONG);
    qhandle_t f;

    if (*name == '/') {
        // full path is given, ignore directory and extension
        if (Q_strlcpy(buf, name + 1, size) >= size) {
            goto fail;
        }
    } else {
        // first try without extension
        if (Q_concat(buf, size, dir, name) >= size) {
            goto fail;
        }

        // print normalized path in case of error
        FS_NormalizePath(buf);

        ret = FS_OpenFile(buf, &f, mode);
        if (f) {
            return f; // succeeded
        }
        if (ret != Q_ERR(ENOENT)) {
            goto fail; // fatal error
        }
        if (!COM_CompareExtension(buf, ext)) {
            goto fail; // name already has the extension
        }

        // now try to append extension
        if (Q_strlcat(buf, ext, size) >= size) {
            ret = Q_ERR(ENAMETOOLONG);
            goto fail;
        }
    }

    ret = FS_OpenFile(buf, &f, mode);
    if (f) {
        return f;
    }

fail:
    Com_Printf("Couldn't open %s: %s\n", buf, Q_ErrorString(ret));
    return 0;
}

// writing to outside of destination directory is disallowed, extension is forced
static qhandle_t easy_open_write(char *buf, size_t size, unsigned mode,
                                 const char *dir, const char *name, const char *ext)
{
    char normalized[MAX_OSPATH];
    int64_t ret = Q_ERR(ENAMETOOLONG);
    qhandle_t f;

    // make it impossible to escape the destination directory when writing files
    if (FS_NormalizePathBuffer(normalized, name, sizeof(normalized)) >= sizeof(normalized)) {
        goto fail;
    }

    // reject empty filenames
    if (normalized[0] == 0) {
        ret = Q_ERR_NAMETOOSHORT;
        goto fail;
    }

    // in case of error, print full path from this point
    name = buf;

    // replace any bad characters with underscores to make automatic commands happy
    FS_CleanupPath(normalized);

    if (Q_concat(buf, size, dir, normalized) >= size) {
        goto fail;
    }

    // append the extension unless name already has it
    if (COM_CompareExtension(normalized, ext) && Q_strlcat(buf, ext, size) >= size) {
        goto fail;
    }

    if ((mode & FS_FLAG_GZIP) && Q_strlcat(buf, ".gz", size) >= size) {
        goto fail;
    }

    ret = FS_OpenFile(buf, &f, mode);
    if (f) {
        return f;
    }

fail:
    Com_EPrintf("Couldn't open %s: %s\n", name, Q_ErrorString(ret));
    return 0;
}

/*
============
FS_EasyOpenFile

Helper function for various console commands. Concatenates
the arguments, checks for path buffer overflow, and attempts
to open the file, printing an error message in case of failure.
============
*/
qhandle_t FS_EasyOpenFile(char *buf, size_t size, unsigned mode,
                          const char *dir, const char *name, const char *ext)
{
    if ((mode & FS_MODE_MASK) == FS_MODE_READ) {
        return easy_open_read(buf, size, mode, dir, name, ext);
    }

    return easy_open_write(buf, size, mode, dir, name, ext);
}

/*
============
FS_LoadFile

opens non-unique file handle as an optimization
a NULL buffer will just return the file length without loading
============
*/
int FS_LoadFileEx(const char *path, void **buffer, unsigned flags, memtag_t tag)
{
    file_t *file;
    qhandle_t f;
    byte *buf;
    int64_t len;
    int read;
    const uint64_t t0 = Sys_Microseconds();     // cpuprof.h's FILES READ

    Q_assert(path);

    if (buffer) {
        *buffer = NULL;
    }

    if (!fs_searchpaths) {
        return Q_ERR(EAGAIN); // not yet initialized
    }

    // allocate new file handle
    file = alloc_handle(&f);
    if (!file) {
        return Q_ERR(EMFILE);
    }

    file->mode = (flags & ~FS_MODE_MASK) | FS_MODE_READ | FS_FLAG_LOADFILE;

    // look for it in the filesystem or pack files
    len = expand_open_file_read(file, path);
    if (len < 0) {
        return len;
    }

    // sanity check file size
    if (len > MAX_LOADFILE) {
        len = Q_ERR(EFBIG);
        goto done;
    }

    // NULL buffer just checks for file existence
    if (!buffer) {
        goto done;
    }

    // allocate chunk of memory, +1 for NUL
    buf = Z_TagMalloc(len + 1, tag);

    // read entire file
    read = FS_Read(buf, len, f);
    if (read != len) {
        len = read < 0 ? read : Q_ERR_UNEXPECTED_EOF;
        Z_Free(buf);
        goto done;
    }

    *buffer = buf;
    buf[len] = 0;
    cpuprof_note_file(path, len, Sys_Microseconds() - t0);

done:
    FS_CloseFile(f);
    return len;
}

static int write_and_close(const void *data, size_t len, qhandle_t f)
{
    int ret1 = FS_Write(data, len, f);
    int ret2 = FS_CloseFile(f);
    return ret1 < 0 ? ret1 : ret2;
}

/*
================
FS_WriteFile
================
*/
int FS_WriteFile(const char *path, const void *data, size_t len)
{
    qhandle_t f;
    int ret;

    // TODO: write to temp file perhaps?
    ret = FS_OpenFile(path, &f, FS_MODE_WRITE);
    if (f) {
        ret = write_and_close(data, len, f);
    }
    return ret;
}

/*
============
FS_EasyWriteFile

Helper function for various console commands. Concatenates
the arguments, checks for path buffer overflow, and attempts
to write the file, printing an error message in case of failure.
============
*/
bool FS_EasyWriteFile(char *buf, size_t size, unsigned mode,
                      const char *dir, const char *name, const char *ext,
                      const void *data, size_t len)
{
    qhandle_t f;
    int ret;

    // TODO: write to temp file perhaps?
    f = easy_open_write(buf, size, mode, dir, name, ext);
    if (!f) {
        return false;
    }

    ret = write_and_close(data, len, f);
    if (ret < 0) {
        Com_EPrintf("Couldn't write %s: %s\n", buf, Q_ErrorString(ret));
        return false;
    }

    return true;
}

#if USE_CLIENT

static int build_absolute_path(char *buffer, const char *path)
{
    char normalized[MAX_OSPATH];

    if (FS_NormalizePathBuffer(normalized, path, MAX_OSPATH) >= MAX_OSPATH)
        return Q_ERR(ENAMETOOLONG);

    if (normalized[0] == 0)
        return Q_ERR_NAMETOOSHORT;

    if (!FS_ValidatePath(normalized))
        return Q_ERR_INVALID_PATH;

    if (Q_concat(buffer, MAX_OSPATH, fs_gamedir, "/", normalized) >= MAX_OSPATH)
        return Q_ERR(ENAMETOOLONG);

    return Q_ERR_SUCCESS;
}

/*
================
FS_RenameFile
================
*/
int FS_RenameFile(const char *from, const char *to)
{
    char frompath[MAX_OSPATH];
    char topath[MAX_OSPATH];
    int ret;

    if ((ret = build_absolute_path(frompath, from)))
        return ret;
    if ((ret = build_absolute_path(topath, to)))
        return ret;
    if (rename(frompath, topath))
        return Q_ERRNO;

    return Q_ERR_SUCCESS;
}

#endif // USE_CLIENT

/*
================
FS_FPrintf
================
*/
int FS_FPrintf(qhandle_t f, const char *format, ...)
{
    va_list argptr;
    char string[MAXPRINTMSG];
    size_t len;

    va_start(argptr, format);
    len = Q_vsnprintf(string, sizeof(string), format, argptr);
    va_end(argptr);

    if (len >= sizeof(string)) {
        return Q_ERR_STRING_TRUNCATED;
    }

    return FS_Write(string, len, f);
}

static void pack_free(pack_t *pack)
{
    fclose(pack->fp);
    Z_Free(pack->names);
    Z_Free(pack->file_hash);
    Z_Free(pack->files);
    Z_Free(pack);
}

// references pack_t instance
static pack_t *pack_get(pack_t *pack)
{
    pack->refcount++;
    return pack;
}

// dereferences pack_t instance
static void pack_put(pack_t *pack)
{
    if (!pack) {
        return;
    }
    Q_assert(pack->refcount > 0);
    if (!--pack->refcount) {
        FS_DPrintf("Freeing packfile %s\n", pack->filename);
        pack_free(pack);
    }
}

// allocates pack_t instance along with filenames
static pack_t *pack_alloc(FILE *fp, filetype_t type, const char *name,
                          unsigned num_files, size_t names_len)
{
    pack_t *pack;

    pack = FS_Malloc(sizeof(*pack) + strlen(name));
    pack->type = type;
    pack->refcount = 0;
    pack->fp = fp;
    pack->num_files = num_files;
    pack->files = FS_Malloc(num_files * sizeof(pack->files[0]));
    pack->hash_size = 0;
    pack->file_hash = NULL;
    pack->names = FS_Malloc(names_len);
    strcpy(pack->filename, name);

    return pack;
}

// allocates hash table and inserts all filenames into it
static void pack_calc_hashes(pack_t *pack)
{
    packfile_t *file;
    int i;

    pack->hash_size = npot32(pack->num_files / 3);
    pack->file_hash = FS_Mallocz(pack->hash_size * sizeof(pack->file_hash[0]));

    for (i = 0, file = pack->files; i < pack->num_files; i++, file++) {
        unsigned hash = FS_HashPath(pack->names + file->nameofs, pack->hash_size);
        file->hash_next = pack->file_hash[hash];
        pack->file_hash[hash] = file;
    }
}

// Loads the header and directory, adding the files at the beginning
// of the list so they override previous pack files.
static pack_t *load_pak_file(const char *packfile)
{
    dpackheader_t   header;
    packfile_t      *file;
    dpackfile_t     *dfile;
    unsigned        i, num_files;
    char            *name;
    size_t          len, names_len;
    pack_t          *pack;
    FILE            *fp;
    dpackfile_t*    info = NULL;

    fp = fopen(packfile, "rb");
    if (!fp) {
        Com_SetLastError(strerror(errno));
        return NULL;
    }

    if (!fread(&header, sizeof(header), 1, fp)) {
        Com_SetLastError("reading header failed");
        goto fail;
    }

    if (LittleLong(header.ident) != IDPAKHEADER) {
        Com_SetLastError("bad header ident");
        goto fail;
    }

    header.dirlen = LittleLong(header.dirlen);
    if (header.dirlen > INT_MAX || header.dirlen % sizeof(dpackfile_t)) {
        Com_SetLastError("bad directory length");
        goto fail;
    }

    num_files = header.dirlen / sizeof(dpackfile_t);
    if (num_files < 1) {
        Com_SetLastError("no files");
        goto fail;
    }

    header.dirofs = LittleLong(header.dirofs);
    if (header.dirofs > INT_MAX) {
        Com_SetLastError("bad directory offset");
        goto fail;
    }
    if (os_fseek(fp, header.dirofs, SEEK_SET)) {
        Com_SetLastError("seeking to directory failed");
        goto fail;
    }
    info = FS_Malloc(header.dirlen);
    if (!fread(info, header.dirlen, 1, fp)) {
        Com_SetLastError("reading directory failed");
        goto fail;
    }

    names_len = 0;
    for (i = 0, dfile = info; i < num_files; i++, dfile++) {
        dfile->filepos = LittleLong(dfile->filepos);
        dfile->filelen = LittleLong(dfile->filelen);
        if (dfile->filelen > INT_MAX || dfile->filepos > INT_MAX - dfile->filelen) {
            Com_SetLastError("file length or position too big");
            goto fail;
        }
        names_len += Q_strnlen(dfile->name, sizeof(dfile->name)) + 1;
    }

// allocate the pack
    pack = pack_alloc(fp, FS_PAK, packfile, num_files, names_len);

// parse the directory
    file = pack->files;
    name = pack->names;
    for (i = 0, dfile = info; i < num_files; i++, dfile++) {
        len = Q_strnlen(dfile->name, sizeof(dfile->name));
        memcpy(name, dfile->name, len);
        name[len] = 0;

        file->namelen = FS_NormalizePath(name);
        file->nameofs = name - pack->names;
        name += file->namelen + 1;

        file->filepos = dfile->filepos;
        file->filelen = dfile->filelen;
#if USE_ZLIB
        file->complen = file->filelen;
        file->compmtd = 0;
        file->coherent = true;
#endif
        file++;
    }

    pack_calc_hashes(pack);

    FS_DPrintf("%s: %u files, %u hash\n",
               packfile, pack->num_files, pack->hash_size);

    Z_Free(info);

    return pack;

fail:
    fclose(fp);
    Z_Free(info);
    return NULL;
}

#if USE_ZLIB

static int64_t search_central_header(FILE *fp)
{
    byte buf[0xffff];
    uint32_t magic;
    int64_t ret, read_pos;
    int read_size;

    // fast case (no global comment)
    if (os_fseek(fp, -ZIP_SIZECENTRALHEADER, SEEK_END))
        return 0;
    ret = os_ftell(fp);
    if (ret < 0)
        return 0;
    if (!fread(&magic, sizeof(magic), 1, fp))
        return 0;
    if (LittleLong(magic) == ZIP_ENDHEADERMAGIC)
        return ret;

    // slow generic case (global comment of unknown length)
    read_size = min(ret, sizeof(buf));
    read_pos = ret - read_size;

    if (os_fseek(fp, read_pos, SEEK_SET))
        return 0;
    if (!fread(buf, read_size, 1, fp))
        return 0;

    for (int i = read_size - 1; i >= 0; i--) {
        magic = (magic << 8) | buf[i];
        if (magic == ZIP_ENDHEADERMAGIC)
            return read_pos + i;
    }

    return 0;
}

static int64_t search_central_header64(FILE *fp, int64_t header_pos)
{
    byte header[ZIP_SIZECENTRALLOCATOR64];
    uint32_t magic;
    int64_t pos;

    if (header_pos < sizeof(header))
        return 0;
    if (os_fseek(fp, header_pos - sizeof(header), SEEK_SET))
        return 0;
    if (!fread(header, sizeof(header), 1, fp))
        return 0;
    if (RL32(&header[0]) != ZIP_LOCATOR64MAGIC)
        return 0;
    if (RL32(&header[4]) != 0)
        return 0;
    if (RL32(&header[16]) != 1)
        return 0;
    // FIXME: this won't work if there is prepended data
    pos = RL64(&header[8]);
    if (os_fseek(fp, pos, SEEK_SET))
        return 0;
    if (!fread(&magic, sizeof(magic), 1, fp))
        return 0;
    if (LittleLong(magic) != ZIP_ENDHEADER64MAGIC)
        return 0;
    return pos;
}

static bool parse_zip64_extra_data(packfile_t *file, const byte *buf, int size)
{
    int need =
        (file->filelen == UINT32_MAX) +
        (file->complen == UINT32_MAX) +
        (file->filepos == UINT32_MAX);

    if (size < need * 8)
        return false;

    if (file->filelen == UINT32_MAX)
        file->filelen = RL64(buf), buf += 8;

    if (file->complen == UINT32_MAX)
        file->complen = RL64(buf), buf += 8;

    if (file->filepos == UINT32_MAX)
        file->filepos = RL64(buf), buf += 8;

    return true;
}

static bool parse_extra_data(pack_t *pack, packfile_t *file, int xtra_size)
{
    byte buf[0xffff];
    int pos = 0;

    if (!fread(buf, xtra_size, 1, pack->fp))
        return false;

    while (pos + 4 < xtra_size) {
        int id   = RL16(&buf[pos+0]);
        int size = RL16(&buf[pos+2]);
        if (pos + 4 + size > xtra_size)
            break;
        if (id == 0x0001)
            return parse_zip64_extra_data(file, &buf[pos+4], size);
        pos += 4 + size;
    }

    return false;
}

// The longest entry name a zip keeps, plus its terminator. MAX_QPATH for every
// game's paks; Doom 3's pk4s load with D3_MAX_NAME instead (add_doom3_packs).
static size_t zip_max_name = MAX_QPATH;

static bool get_file_info(pack_t *pack, packfile_t *file, char *name, size_t *len, bool zip64)
{
    unsigned comp_mtd, comp_len, file_len, name_size, xtra_size, comm_size, file_pos;
    byte header[ZIP_SIZECENTRALDIRITEM]; // we can't use a struct here because of packing

    *len = 0;

    if (!fread(header, sizeof(header), 1, pack->fp)) {
        Com_SetLastError("reading central directory failed");
        return false;
    }

    // check the magic
    if (RL32(&header[0]) != ZIP_CENTRALHEADERMAGIC) {
        Com_SetLastError("bad central directory magic");
        return false;
    }

    comp_mtd  = RL16(&header[10]);
    comp_len  = RL32(&header[20]);
    file_len  = RL32(&header[24]);
    name_size = RL16(&header[28]);
    xtra_size = RL16(&header[30]);
    comm_size = RL16(&header[32]);
    file_pos  = RL32(&header[42]);

    if (!file_len || !comp_len || !name_size || name_size >= zip_max_name) {
        goto skip; // skip directories and empty files
    }

    // fill in the info
    file->compmtd = comp_mtd;
    file->complen = comp_len;
    file->filelen = file_len;
    file->filepos = file_pos;
    if (!fread(name, name_size, 1, pack->fp)) {
        Com_SetLastError("reading central directory failed");
        return false;
    }
    name[name_size] = 0;
    name_size = 0;

    if (file_pos == UINT32_MAX || file_len == UINT32_MAX || comp_len == UINT32_MAX) {
        if (!zip64) {
            Com_SetLastError("file length or position too big");
            return false;
        }
        if (!parse_extra_data(pack, file, xtra_size)) {
            Com_SetLastError("parsing zip64 extra data failed");
            return false;
        }
        xtra_size = 0;
    }

    file->namelen = FS_NormalizePath(name);
    *len = file->namelen + 1;

skip:
    if (os_fseek(pack->fp, name_size + xtra_size + comm_size, SEEK_CUR)) {
        Com_SetLastError("seeking to central directory failed");
        return false;
    }

    return true;
}

static pack_t *load_zip_file(const char *packfile)
{
    packfile_t      *file;
    char            *name;
    size_t          len, names_len;
    uint32_t        num_disk, num_disk_cd;
    uint64_t        num_files, num_files_cd, central_ofs, central_size, central_end;
    int64_t         header_pos, extra_bytes, zip64;
    pack_t          *pack;
    FILE            *fp;
    byte            header[ZIP_SIZECENTRALHEADER64];
    int             i, header_size;

    fp = fopen(packfile, "rb");
    if (!fp) {
        Com_SetLastError(strerror(errno));
        return NULL;
    }

    header_pos = search_central_header(fp);
    if (!header_pos) {
        Com_SetLastError("no central header found");
        goto fail2;
    }

    zip64 = search_central_header64(fp, header_pos);
    if (zip64) {
        header_pos = zip64;
        header_size = ZIP_SIZECENTRALHEADER64;
    } else {
        header_size = ZIP_SIZECENTRALHEADER;
    }

    if (os_fseek(fp, header_pos, SEEK_SET)) {
        Com_SetLastError("seeking to central header failed");
        goto fail2;
    }
    if (!fread(header, header_size, 1, fp)) {
        Com_SetLastError("reading central header failed");
        goto fail2;
    }

    if (zip64) {
        num_disk     = RL32(&header[16]);
        num_disk_cd  = RL32(&header[20]);
        num_files    = RL64(&header[24]);
        num_files_cd = RL64(&header[32]);
        central_size = RL64(&header[40]);
        central_ofs  = RL64(&header[48]);
    } else {
        num_disk     = RL16(&header[ 4]);
        num_disk_cd  = RL16(&header[ 6]);
        num_files    = RL16(&header[ 8]);
        num_files_cd = RL16(&header[10]);
        central_size = RL32(&header[12]);
        central_ofs  = RL32(&header[16]);
    }

    if (num_files_cd != num_files || num_disk_cd != 0 || num_disk != 0) {
        Com_SetLastError("unsupported multi-part archive");
        goto fail2;
    }
    if (num_files_cd < 1) {
        Com_SetLastError("no files");
        goto fail2;
    }
    if (num_files_cd > ZIP_MAXFILES) {
        Com_SetLastError("too many files");
        goto fail2;
    }

    central_end = central_ofs + central_size;
    if (central_end > header_pos || central_end < central_ofs) {
        Com_SetLastError("bad central directory offset");
        goto fail2;
    }

// non-zero for sfx?
    extra_bytes = header_pos - central_end;
    if (extra_bytes) {
        Com_WPrintf("%s has %"PRId64" extra bytes at the beginning\n", packfile, extra_bytes);
    }

    if (os_fseek(fp, central_ofs + extra_bytes, SEEK_SET)) {
        Com_SetLastError("seeking to central directory failed");
        goto fail2;
    }

// allocate the pack
    pack = pack_alloc(fp, FS_ZIP, packfile, num_files_cd, num_files_cd * zip_max_name);

// parse the directory
    file = pack->files;
    name = pack->names;
    for (i = 0; i < num_files_cd; i++) {
        if (!get_file_info(pack, file, name, &len, zip64)) {
            goto fail1;
        }
        if (len) {
            // fix absolute position
            if (file->filepos > INT64_MAX - extra_bytes) {
                Com_SetLastError("bad file position");
                goto fail1;
            }
            file->filepos += extra_bytes;
            file->coherent = false;
            file->nameofs = name - pack->names;

            // advance pointers
            file++;
            name += len;
        }
    }

    num_files = file - pack->files;
    names_len = name - pack->names;

    if (!num_files) {
        Com_SetLastError("no valid files");
        goto fail1;
    }

    pack->num_files = num_files;
    pack->files = Z_Realloc(pack->files, sizeof(pack->files[0]) * num_files);
    pack->names = Z_Realloc(pack->names, names_len);

    pack_calc_hashes(pack);

    FS_DPrintf("%s: %u files, %u skipped, %u hash%s\n",
               packfile, pack->num_files, (int)(num_files_cd - num_files),
               pack->hash_size, zip64 ? ", zip64" : "");

    return pack;

fail1:
    pack_free(pack);
    return NULL;

fail2:
    fclose(fp);
    return NULL;
}
#endif

// Picks the loader by looking inside the container rather than trusting its
// extension. The rerelease ships two of them and neither uses one of our names:
// its data is baseq2/pak0.pak (a plain PACK) and Q2Game.kpf (a plain zip). The
// extension stays the tiebreaker for anything we cannot identify, so a zip with
// junk prepended - which load_zip_file handles, since it searches for the
// end-of-central-directory record - still loads off its .pkz/.kpf name.
static pack_t *load_pack_file(const char *packfile)
{
#if USE_ZLIB
    byte    ident[4];
    FILE    *fp;
    size_t  got = 0;
    size_t  len = strlen(packfile);

    fp = fopen(packfile, "rb");
    if (fp) {
        got = fread(ident, 1, sizeof(ident), fp);
        fclose(fp);
    }

    if (got == sizeof(ident)) {
        if (ident[0] == 'P' && ident[1] == 'A' && ident[2] == 'C' && ident[3] == 'K')
            return load_pak_file(packfile);
        if (ident[0] == 'P' && ident[1] == 'K' && ident[2] == 3 && ident[3] == 4)
            return load_zip_file(packfile);
    }

    if (len > 4 && (!Q_stricmp(packfile + len - 4, ".pkz") ||
                    !Q_stricmp(packfile + len - 4, ".kpf")))
        return load_zip_file(packfile);
#endif
    return load_pak_file(packfile);
}

// True if `dir` is the rerelease game directory, i.e. its last component is
// REREL_GAME. Only that directory gets the nested mount in add_game_dir.
static bool is_rerelease_dir(const char *dir)
{
    const char *p = strrchr(dir, '/');

    return !Q_stricmp(p ? p + 1 : dir, REREL_GAME);
}

// this is complicated as we need pakXX.pak loaded first,
// sorted in numerical order, then the rest of the paks in
// alphabetical order, e.g. pak0.pak, pak2.pak, pak17.pak, abc.pak...
static int pakcmp(const void *p1, const void *p2)
{
    char *s1 = *(char **)p1;
    char *s2 = *(char **)p2;

    if (!Q_stricmpn(s1, "pak", 3)) {
        if (!Q_stricmpn(s2, "pak", 3)) {
            unsigned long n1 = strtoul(s1 + 3, &s1, 10);
            unsigned long n2 = strtoul(s2 + 3, &s2, 10);
            if (n1 > n2) {
                return 1;
            }
            if (n1 < n2) {
                return -1;
            }
            goto alphacmp;
        }
        return -1;
    }
    if (!Q_stricmpn(s2, "pak", 3)) {
        return 1;
    }

alphacmp:
    return Q_stricmp(s1, s2);
}

// Loads every pack file in `dir` and pushes them onto the head of the search
// path, pakXX.pak first in numerical order and the rest alphabetically.
// With a (prefix), only packs whose file name starts with it are loaded.
// Returns how many were added.
static int add_pack_files(unsigned mode, const char *dir, const char *prefix)
{
    searchpath_t    *search;
    pack_t          *pack;
    listfiles_t     list;
    char            path[MAX_OSPATH];
    size_t          len;
    int             i, count = 0;

    memset(&list, 0, sizeof(list));
#if USE_ZLIB
    // .kpf is the rerelease's own pack extension; it holds a plain zip.
    list.filter = ".pak;.pkz;.kpf";
#else
    list.filter = ".pak";
#endif
    Sys_ListFiles_r(&list, dir, 0);

    qsort(list.files, list.count, sizeof(list.files[0]), pakcmp);

    for (i = 0; i < list.count; i++) {
        if (prefix && Q_stricmpn(list.files[i], prefix, strlen(prefix)))
            continue;
        len = Q_concat(path, sizeof(path), dir, "/", list.files[i]);
        if (len >= sizeof(path)) {
            Com_EPrintf("%s: refusing oversize path\n", __func__);
            continue;
        }
        pack = load_pack_file(path);
        if (!pack) {
            Com_EPrintf("Couldn't load %s: %s\n", path, Com_GetLastError());
            continue;
        }
        search = FS_Malloc(sizeof(searchpath_t));
        search->mode = mode;
        search->filename[0] = 0;
        search->pack = pack_get(pack);
        search->next = fs_searchpaths;
        fs_searchpaths = search;
        count++;
    }

    for (i = 0; i < list.count; i++) {
        Z_Free(list.files[i]);
    }

    return count;
}

// Drops from this one mount of (pack) every entry that also exists as a loose
// file under (dir), by unlinking it from the pack's lookup hash. Each mount
// loads its own pack_t, so other mounts of the same file are unaffected.
static int pack_hide_loose(pack_t *pack, const char *dir)
{
    char path[MAX_OSPATH];
    int hidden = 0;

    for (unsigned i = 0; i < pack->hash_size; i++) {
        packfile_t **link = &pack->file_hash[i];

        while (*link) {
            const char *name = pack->names + (*link)->nameofs;

            if (Q_concat(path, sizeof(path), dir, "/", name) < sizeof(path)
                && Sys_IsFile(path)) {
                *link = (*link)->hash_next;
                hidden++;
            } else {
                link = &(*link)->hash_next;
            }
        }
    }
    return hidden;
}

// Pushes the directory itself onto the head of the search path. Whatever goes
// on last wins, so a loose file always beats the same name inside a pack that
// was added before it - that is what keeps rerelease/overrides, /materials and
// our own loose textures in front of anything of the same name in a mounted pak.
static void add_dir_path(unsigned mode, const char *dir)
{
    searchpath_t    *search;
    size_t          len = strlen(dir);

    search = FS_Malloc(sizeof(searchpath_t) + len);
    search->mode = mode;
    search->pack = NULL;
    memcpy(search->filename, dir, len + 1);
    search->next = fs_searchpaths;
    fs_searchpaths = search;
}

// sets fs_gamedir, adds the directory to the head of the path,
// then loads and adds pak*.pak, then anything else in alphabethical order.
static void q_printf(2, 3) add_game_dir(unsigned mode, const char *fmt, ...)
{
    va_list         argptr;
    char            nested[MAX_OSPATH];
    size_t          len;
    int             count = 0;

    va_start(argptr, fmt);
    len = Q_vsnprintf(fs_gamedir, sizeof(fs_gamedir), fmt, argptr);
    va_end(argptr);

    if (len >= sizeof(fs_gamedir)) {
        Com_EPrintf("%s: refusing oversize path\n", __func__);
        return;
    }

#ifdef _WIN32
    FS_ReplaceSeparators(fs_gamedir, '/');
#endif

    // The rerelease keeps its assets one level down, in <install>/rerelease/
    // baseq2 (pak0.pak, plus loose music/ and video/), with Q2Game.kpf sitting
    // beside it at the top. Mount that subdirectory too, so a user can drop the
    // rerelease folder from their Quake II install in verbatim instead of
    // extracting the pak by hand. It goes on the path *before* the gamedir
    // proper, which puts it underneath: our loose files and our own paks still
    // win every lookup they take part in.
    if ((mode & FS_PATH_GAME) && is_rerelease_dir(fs_gamedir) &&
        Q_concat(nested, sizeof(nested), fs_gamedir, "/" BASEGAME) < sizeof(nested) &&
        Sys_IsDir(nested)) {
        add_pack_files(mode, nested, NULL);
        add_dir_path(mode, nested);
    }

    count = add_pack_files(mode, fs_gamedir, NULL);

    /* Q2RTX'S OWN MEDIA HAS TO SIT ABOVE THE REREL PAK, NOT BELOW IT.

       q2rtx_media.pkz ships in baseq2, and baseq2 is the bottom of the search
       path. For the classic game that is the right place: it only has to beat
       id's pak0.pak, which is also in baseq2 and loads first. The rerelease
       breaks that. Its pak0.pak is in the GAME dir and re-ships the very
       assets the media pack replaces, under their classic names - 4466 .wal
       textures, 501 .pcx skins, pics/conchars.png - and every lookup that
       prefers the game dir (images: "even if format might be 'inferior'";
       models: .md3/.md5 probed per location) stops at the rerelease copy and
       never reaches baseq2. Measured against a stock install: 343 of the
       pack's images and 43 of its .md3 models were unreachable, the console
       font among them.

       Extracting the pack into the rerelease dir by hand hides most of this,
       which is why it showed mainly on a fresh install - though not all of
       it: the menu art (m_banner_*, m_main_*, conback) was shadowed in such a
       tree too, because the rerelease's .pcx files were in the game dir
       and those Q2RTX .tga files were not.
       Mounting the pack here gives that layering without the extraction:
       above the rerelease's paks, below its loose files, so a replacement
       dropped into rerelease/ still wins over both.

       Only q2rtx_media*.pkz - id's paks must stay under the rerelease, and
       shaders.pkz has to keep losing to a loose baseq2/shader_vkpt/. The pack
       stays mounted in baseq2 as well; FS_PATH_BASE lookups still see it. */
    if ((mode & FS_PATH_GAME) && is_rerelease_dir(fs_gamedir)) {
        char base[MAX_OSPATH];
        const char *slash = strrchr(fs_gamedir, '/');
        size_t dirlen = slash ? (size_t)(slash - fs_gamedir) + 1 : 0;

        if (dirlen + sizeof(BASEGAME) <= sizeof(base)) {
            /* Only three files are shipped under the same NAME by both
               packs, and Q2RTX's copy is the one wanted for all of them:
               armor/effect/skin.tga and keys/data_cd/tris.md2 are fixes, and
               pics/conchars.png is the 256x256 font. The rerelease's 128x128
               one is what made console and menu text fuzzy - 8-texel glyphs
               magnified 3-4x at 1440p. (The glyph-edge lines that once argued
               for it are clamped away in stretch_pic.frag for any font.) */
            /* BUT A LOOSE FILE IN BASEQ2 STILL BEATS THE PACK. The pack ships
               NVIDIA's stock q2rtx.menu, q2rtx.cfg, pt_toggles.cfg and
               maps/*.cfg, and this fork overrides every one of them loose in
               baseq2 - which, in baseq2's own layering, sits above the pack.
               Mounting the pack up here without this put the stock copies on
               top, and the New Game menu lost the three expansions. So this
               mount carries only what baseq2 does not override. */
            searchpath_t *before = fs_searchpaths, *search;

            memcpy(base, fs_gamedir, dirlen);
            memcpy(base + dirlen, BASEGAME, sizeof(BASEGAME));
            count += add_pack_files(mode, base, "q2rtx_media");

            for (search = fs_searchpaths; search != before; search = search->next) {
                int hidden = pack_hide_loose(search->pack, base);
                if (hidden)
                    Com_DPrintf("%s: %d file(s) of %s overridden loose in %s\n",
                                __func__, hidden, search->pack->filename, base);
            }
        }
    }

    // Can't exit early for game directory
    if (!(mode & FS_PATH_GAME) && !count) {
        return;
    }

    // add the directory to the search path
    // the directory has priority over the pak files
    add_dir_path(mode, fs_gamedir);
}

/*
=================
FS_CopyInfo
=================
*/
file_info_t *FS_CopyInfo(const char *name, int64_t size, time_t ctime, time_t mtime)
{
    file_info_t *out;
    size_t len;

    if (!name) {
        return NULL;
    }

    len = strlen(name);
    out = FS_Mallocz(sizeof(*out) + len);
    out->size = size;
    out->ctime = ctime;
    out->mtime = mtime;
    memcpy(out->name, name, len + 1);

    return out;
}

void **FS_CopyList(void **list, int count)
{
    void **out;
    int i;

    if (!count) {
        return NULL;
    }

    out = FS_Malloc(sizeof(void *) * (count + 1));
    for (i = 0; i < count; i++) {
        out[i] = list[i];
    }
    out[i] = NULL;

    return out;
}

bool FS_WildCmp(const char *filter, const char *string)
{
    do {
        if (Com_WildCmpEx(filter, string, ';', true)) {
            return true;
        }
        filter = strchr(filter, ';');
        if (filter) filter++;
    } while (filter);

    return false;
}

bool FS_ExtCmp(const char *ext, const char *name)
{
    size_t name_len = strlen(name);

    while (1) {
        char *p = Q_strchrnul(ext, ';');
        size_t len = p - ext;
        if (name_len >= len && !Q_stricmpn(name + name_len - len, ext, len))
            return true;
        if (!*p)
            break;
        ext = p + 1;
    }

    return false;
}

static int infocmp(const void *p1, const void *p2)
{
    file_info_t *n1 = *(file_info_t **)p1;
    file_info_t *n2 = *(file_info_t **)p2;

    return FS_pathcmp(n1->name, n2->name);
}

static int alphacmp(const void *p1, const void *p2)
{
    char *s1 = *(char **)p1;
    char *s2 = *(char **)p2;

    return FS_pathcmp(s1, s2);
}

/*
=================
FS_ListFiles
=================
*/
void **FS_ListFiles(const char *path, const char *filter, unsigned flags, int *count_p)
{
    searchpath_t    *search;
    pack_t          *pack;
    packfile_t      *file;
    void            *info;
    int             i, j, total;
    char            normalized[MAX_OSPATH], buffer[MAX_OSPATH];
    listfiles_t     list;
    size_t          len, pathlen;
    char            *s, *p;
    int             valid;

    memset(&list, 0, sizeof(list));
    valid = PATH_NOT_CHECKED;

    if (count_p) {
        *count_p = 0;
    }

    if (!path) {
        path = "";
        pathlen = 0;
    } else {
        // normalize the path
        pathlen = FS_NormalizePathBuffer(normalized, path, sizeof(normalized));
        if (pathlen >= sizeof(normalized)) {
            return NULL;
        }

        path = normalized;
    }

    // can't mix directory search with other flags
    if ((flags & FS_SEARCH_DIRSONLY) && (flags & FS_SEARCH_MASK & ~FS_SEARCH_DIRSONLY)) {
        return NULL;
    }

    for (search = fs_searchpaths; search; search = search->next) {
        if (flags & FS_PATH_MASK) {
            if ((flags & search->mode & FS_PATH_MASK) == 0) {
                continue;
            }
        }
        if (search->pack) {
            if ((flags & FS_TYPE_MASK) == FS_TYPE_REAL) {
                continue; // don't search in paks
            }

            pack = search->pack;
            for (i = 0; i < pack->num_files; i++) {
                file = &pack->files[i];
                s = pack->names + file->nameofs;

                // check path
                if (pathlen) {
                    if (file->namelen < pathlen) {
                        continue;
                    }
                    if (FS_pathcmpn(s, path, pathlen)) {
                        continue;
                    }
                    if (s[pathlen] != '/') {
                        continue;   // matched prefix must be a directory
                    }
                    if (flags & FS_SEARCH_BYFILTER) {
                        s += pathlen + 1;
                    }
                } else if (path == normalized) {
                    if (!(flags & FS_SEARCH_DIRSONLY) && strchr(s, '/')) {
                        continue;   // must be a file in the root directory
                    }
                }

                // check filter
                if (filter) {
                    if (flags & FS_SEARCH_BYFILTER) {
                        if (!FS_WildCmp(filter, s)) {
                            continue;
                        }
                    } else {
                        if (!FS_ExtCmp(filter, s)) {
                            continue;
                        }
                    }
                }

                // copy name off
                if (flags & (FS_SEARCH_DIRSONLY | FS_SEARCH_STRIPEXT)) {
                    s = strcpy(buffer, s);
                }

                // hacky directory search support for pak files
                if (flags & FS_SEARCH_DIRSONLY) {
                    p = s;
                    if (pathlen) {
                        p += pathlen + 1;
                    }
                    p = strchr(p, '/');
                    if (!p) {
                        continue;   // does not have directory component
                    }
                    *p = 0;
                    for (j = 0; j < list.count; j++) {
                        if (!FS_pathcmp(list.files[j], s)) {
                            break;
                        }
                    }
                    if (j != list.count) {
                        continue;   // already listed this directory
                    }
                }

                // strip path
                if (!(flags & FS_SEARCH_SAVEPATH)) {
                    s = COM_SkipPath(s);
                }

                // strip extension
                if (flags & FS_SEARCH_STRIPEXT) {
                    *COM_FileExtension(s) = 0;
                }

                if (!*s) {
                    continue;
                }

                // copy info off
                if (flags & FS_SEARCH_EXTRAINFO) {
                    info = FS_CopyInfo(s, file->filelen, 0, 0);
                } else {
                    info = FS_CopyString(s);
                }

                list.files = FS_ReallocList(list.files, list.count + 1);
                list.files[list.count++] = info;

                if (list.count >= MAX_LISTED_FILES) {
                    break;
                }
            }
        } else {
            if ((flags & FS_TYPE_MASK) == FS_TYPE_PAK) {
                continue; // don't search in filesystem
            }

            len = strlen(search->filename);

            if (pathlen) {
                if (len + pathlen + 1 >= MAX_OSPATH) {
                    continue;
                }
                if (valid == PATH_NOT_CHECKED) {
                    valid = FS_ValidatePath(path);
                }
                if (valid == PATH_INVALID) {
                    continue;
                }
                s = memcpy(buffer, search->filename, len);
                s[len++] = '/';
                memcpy(s + len, path, pathlen + 1);
            } else {
                s = search->filename;
            }

            if (flags & FS_SEARCH_BYFILTER) {
                len += pathlen + 1;
            }

            list.filter = filter;
            list.flags = flags;
            list.baselen = len;
            Sys_ListFiles_r(&list, s, 0);
        }

        if (list.count >= MAX_LISTED_FILES) {
            break;
        }
    }

    if (!list.count) {
        return NULL;
    }

    if (flags & FS_SEARCH_EXTRAINFO) {
        // TODO
        qsort(list.files, list.count, sizeof(list.files[0]), infocmp);
        total = list.count;
    } else {
        // sort alphabetically
        qsort(list.files, list.count, sizeof(list.files[0]), alphacmp);

        // remove duplicates
        for (i = total = 0; i < list.count; i++, total++) {
            info = list.files[i];
            while (i + 1 < list.count && !FS_pathcmp(list.files[i + 1], info)) {
                Z_Free(list.files[++i]);
            }
            list.files[total] = info;
        }
    }

    if (count_p) {
        *count_p = total;
    }

    list.files = FS_ReallocList(list.files, total + 1);
    list.files[total] = NULL;

    return list.files;
}

/*
=================
FS_FreeList
=================
*/
void FS_FreeList(void **list)
{
    void **p;

    if (!list) {
        return;
    }

    for (p = list; *p; p++) {
        Z_Free(*p);
    }

    Z_Free(list);
}

void FS_File_g(const char *path, const char *ext, unsigned flags, genctx_t *ctx)
{
    int i, numFiles;
    void **list;
    char *s;

    list = FS_ListFiles(path, ext, flags, &numFiles);
    if (!list) {
        return;
    }

    for (i = 0; i < numFiles; i++) {
        s = list[i];
        if (ctx->count < ctx->size && !strncmp(s, ctx->partial, ctx->length)) {
            ctx->matches = Z_Realloc(ctx->matches, ALIGN(ctx->count + 1, MIN_MATCHES) * sizeof(char *));
            ctx->matches[ctx->count++] = s;
        } else {
            Z_Free(s);
        }
    }

    Z_Free(list);
}

static void print_file_list(const char *path, const char *ext, unsigned flags)
{
    void    **list;
    int     i, total;

    list = FS_ListFiles(path, ext, flags, &total);
    for (i = 0; i < total; i++) {
        Com_Printf("%s\n", (char *)list[i]);
    }
    Com_Printf("%i files listed\n", total);
    FS_FreeList(list);
}

/*
============
FS_FDir_f
============
*/
static void FS_FDir_f(void)
{
    unsigned flags;
    char *filter;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <filter> [full_path]\n", Cmd_Argv(0));
        return;
    }

    filter = Cmd_Argv(1);

    flags = FS_SEARCH_BYFILTER;
    if (Cmd_Argc() > 2) {
        flags |= FS_SEARCH_SAVEPATH;
    }

    print_file_list(NULL, filter, flags);
}

/*
============
FS_Dir_f
============
*/
static void FS_Dir_f(void)
{
    char    *path, *ext;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <directory> [.extension]\n", Cmd_Argv(0));
        return;
    }

    path = Cmd_Argv(1);
    if (Cmd_Argc() > 2) {
        ext = Cmd_Argv(2);
    } else {
        ext = NULL;
    }

    print_file_list(path, ext, 0);
}

/*
============
FS_WhereIs_f

Verbosely looks up a filename with exactly the same logic as expand_open_file_read.
============
*/
static void FS_WhereIs_f(void)
{
    char            normalized[MAX_OSPATH], fullpath[MAX_OSPATH];
    searchpath_t    *search;
    pack_t          *pak;
    packfile_t      *entry;
    symlink_t       *link;
    unsigned        hash;
    file_info_t     info;
    int             ret, total, valid;
    size_t          len, namelen;
    bool            report_all;

    if (Cmd_Argc() < 2) {
        Com_Printf("Usage: %s <path> [all]\n", Cmd_Argv(0));
        return;
    }

// normalize path
    namelen = FS_NormalizePathBuffer(normalized, Cmd_Argv(1), MAX_OSPATH);
    if (namelen >= MAX_OSPATH) {
        Com_Printf("Refusing to lookup oversize path.\n");
        return;
    }

// expand hard symlinks
    link = expand_links(&fs_hard_links, normalized, &namelen);
    if (link) {
        if (namelen >= MAX_OSPATH) {
            Com_Printf("Oversize symbolic link ('%s --> '%s').\n",
                       link->name, link->target);
            return;
        }

        Com_Printf("Symbolic link ('%s' --> '%s') in effect.\n",
                   link->name, link->target);
    }

    report_all = Cmd_Argc() >= 3;
    total = 0;
    link = NULL;

// reject empty paths
    if (namelen == 0) {
        Com_Printf("Refusing to lookup empty path.\n");
        return;
    }

recheck:

// warn about non-standard path length
    if (namelen >= MAX_QPATH) {
        Com_Printf("Not searching for '%s' in pack files "
                   "since path length exceedes %d characters.\n",
                   normalized, MAX_QPATH - 1);
    }

    hash = FS_HashPath(normalized, 0);

    valid = PATH_NOT_CHECKED;

// search through the path, one element at a time
    for (search = fs_searchpaths; search; search = search->next) {
        // is the element a pak file?
        if (search->pack) {
            // don't bother searching in paks if length exceedes MAX_QPATH
            if (namelen >= MAX_QPATH) {
                continue;
            }
            // look through all the pak file elements
            pak = search->pack;
            entry = pak->file_hash[hash & (pak->hash_size - 1)];
            for (; entry; entry = entry->hash_next) {
                if (entry->namelen != namelen) {
                    continue;
                }
                if (!FS_pathcmp(pak->names + entry->nameofs, normalized)) {
                    // found it!
                    Com_Printf("%s/%s (%"PRId64" bytes)\n", pak->filename,
                               normalized, entry->filelen);
                    if (!report_all) {
                        return;
                    }
                    total++;
                }
            }
        } else {
            if (valid == PATH_NOT_CHECKED) {
                valid = FS_ValidatePath(normalized);
                if (valid == PATH_INVALID) {
                    // warn about invalid path
                    Com_Printf("Not searching for '%s' in physical file "
                               "system since path contains invalid characters.\n",
                               normalized);
                }
            }
            if (valid == PATH_INVALID) {
                continue;
            }

            // check a file in the directory tree
            len = Q_concat(fullpath, MAX_OSPATH,
                           search->filename, "/", normalized);
            if (len >= MAX_OSPATH) {
                Com_WPrintf("Full path length '%s/%s' exceeded %d characters.\n",
                            search->filename, normalized, MAX_OSPATH - 1);
                if (!report_all) {
                    return;
                }
                continue;
            }

            ret = get_path_info(fullpath, &info);

#ifndef _WIN32
            if (ret == Q_ERR(ENOENT) && valid == PATH_MIXED_CASE) {
                Q_strlwr(fullpath + strlen(search->filename) + 1);
                ret = get_path_info(fullpath, &info);
                if (ret == Q_ERR_SUCCESS)
                    Com_Printf("Physical path found after converting to lower case.\n");
            }
#endif

            if (ret == Q_ERR_SUCCESS) {
                Com_Printf("%s (%"PRId64" bytes)\n", fullpath, info.size);
                if (!report_all) {
                    return;
                }
                total++;
            } else if (ret != Q_ERR(ENOENT)) {
                Com_EPrintf("Couldn't get info on '%s': %s\n",
                            fullpath, Q_ErrorString(ret));
                if (!report_all) {
                    return;
                }
            }
        }
    }

    if ((total == 0 || report_all) && link == NULL) {
        // expand soft symlinks
        link = expand_links(&fs_soft_links, normalized, &namelen);
        if (link) {
            if (namelen >= MAX_OSPATH) {
                Com_Printf("Oversize symbolic link ('%s --> '%s').\n",
                           link->name, link->target);
                return;
            }

            Com_Printf("Symbolic link ('%s' --> '%s') in effect.\n",
                       link->name, link->target);
            goto recheck;
        }
    }

    if (total) {
        Com_Printf("%d instances of %s\n", total, normalized);
    } else {
        Com_Printf("%s was not found\n", normalized);
    }
}

/*
============
FS_Path_f
============
*/
static void FS_Path_f(void)
{
    searchpath_t *s;
    int numFilesInPAK = 0;
#if USE_ZLIB
    int numFilesInZIP = 0;
#endif
    Com_Printf("Current search path:\n");
    for (s = fs_searchpaths; s; s = s->next) {
        if (s->pack) {
#if USE_ZLIB
            if (s->pack->type == FS_ZIP)
                numFilesInZIP += s->pack->num_files;
            else
#endif
                numFilesInPAK += s->pack->num_files;
            Com_Printf("%s (%i files)\n", s->pack->filename, s->pack->num_files);
        } else {
            Com_Printf("%s\n", s->filename);
        }
    }

    if (numFilesInPAK) {
        Com_Printf("%i files in PAK files\n", numFilesInPAK);
    }

#if USE_ZLIB
    if (numFilesInZIP) {
        Com_Printf("%i files in PKZ files\n", numFilesInZIP);
    }
#endif
}

#if USE_DEBUG
/*
================
FS_Stats_f
================
*/
static void FS_Stats_f(void)
{
    searchpath_t *path;
    pack_t *pack, *maxpack = NULL;
    packfile_t *file, *max = NULL;
    int i;
    int len, maxLen = 0;
    int totalHashSize, totalLen;

    totalHashSize = totalLen = 0;
    for (path = fs_searchpaths; path; path = path->next) {
        if (!(pack = path->pack)) {
            continue;
        }
        for (i = 0; i < pack->hash_size; i++) {
            if (!(file = pack->file_hash[i])) {
                continue;
            }
            len = 0;
            for (; file; file = file->hash_next) {
                len++;
            }
            if (maxLen < len) {
                max = pack->file_hash[i];
                maxpack = pack;
                maxLen = len;
            }
            totalLen += len;
            totalHashSize++;
        }
        //totalHashSize += pack->hash_size;
    }

    Com_Printf("File slots allocated: %d\n", fs_num_files);
    Com_Printf("Total calls to open_file_read: %d\n", fs_count_read);
    Com_Printf("Total path comparsions: %d\n", fs_count_strcmp);
    Com_Printf("Total calls to open_from_disk: %d\n", fs_count_open);
    Com_Printf("Total mixed-case reopens: %d\n", fs_count_strlwr);

    if (!totalHashSize) {
        Com_Printf("No stats to display\n");
        return;
    }

    Com_Printf("Maximum hash bucket length is %d, average is %.2f\n", maxLen, (float)totalLen / totalHashSize);
    if (max) {
        Com_Printf("Dumping longest bucket (%s):\n", maxpack->filename);
        for (file = max; file; file = file->hash_next) {
            Com_Printf("%s\n", maxpack->names + file->nameofs);
        }
    }
}
#endif // USE_DEBUG

static void FS_Link_g(genctx_t *ctx)
{
    list_t *list;
    symlink_t *link;

    if (!strncmp(Cmd_Argv(ctx->argnum - 1), "soft", 4))
        list = &fs_soft_links;
    else
        list = &fs_hard_links;

    FOR_EACH_SYMLINK(link, list)
        Prompt_AddMatch(ctx, link->name);
}

static void FS_Link_c(genctx_t *ctx, int argnum)
{
    if (argnum == 1) {
        FS_Link_g(ctx);
    }
}

static void free_all_links(list_t *list)
{
    symlink_t *link, *next;

    FOR_EACH_SYMLINK_SAFE(link, next, list) {
        Z_Free(link->target);
        Z_Free(link);
    }

    List_Init(list);
}

static void FS_UnLink_f(void)
{
    static const cmd_option_t options[] = {
        { "a", "all", "delete all links" },
        { "h", "help", "display this message" },
        { NULL }
    };
    list_t *list;
    symlink_t *link;
    char *name;
    int c;

    if (!strncmp(Cmd_Argv(0), "soft", 4))
        list = &fs_soft_links;
    else
        list = &fs_hard_links;

    while ((c = Cmd_ParseOptions(options)) != -1) {
        switch (c) {
        case 'h':
            Cmd_PrintUsage(options, "<name>");
            Com_Printf("Deletes a symbolic link with the specified name.");
            Cmd_PrintHelp(options);
            return;
        case 'a':
            free_all_links(list);
            Com_Printf("Deleted all symbolic links.\n");
            return;
        default:
            return;
        }
    }

    name = cmd_optarg;
    if (!name[0]) {
        Com_Printf("Missing name argument.\n");
        Cmd_PrintHint();
        return;
    }

    FOR_EACH_SYMLINK(link, list) {
        if (!FS_pathcmp(link->name, name)) {
            List_Remove(&link->entry);
            Z_Free(link->target);
            Z_Free(link);
            return;
        }
    }

    Com_Printf("Symbolic link '%s' does not exist.\n", name);
}

static void FS_Link_f(void)
{
    int argc, count;
    list_t *list;
    symlink_t *link;
    size_t namelen, targlen;
    char name[MAX_OSPATH];
    char target[MAX_OSPATH];

    if (!strncmp(Cmd_Argv(0), "soft", 4))
        list = &fs_soft_links;
    else
        list = &fs_hard_links;

    argc = Cmd_Argc();
    if (argc == 1) {
        count = 0;
        FOR_EACH_SYMLINK(link, list) {
            Com_Printf("%s --> %s\n", link->name, link->target);
            count++;
        }
        Com_Printf("------------------\n"
                   "%d symbolic link%s listed.\n", count, count == 1 ? "" : "s");
        return;
    }

    if (argc != 3) {
        Com_Printf("Usage: %s <name> <target>\n"
                   "Creates symbolic link to target with the specified name.\n"
                   "Virtual quake paths are accepted.\n"
                   "Links are effective only for reading.\n",
                   Cmd_Argv(0));
        return;
    }

    namelen = FS_NormalizePathBuffer(name, Cmd_Argv(1), sizeof(name));
    if (namelen == 0 || namelen >= sizeof(name)) {
        Com_Printf("Invalid symbolic link name.\n");
        return;
    }

    targlen = FS_NormalizePathBuffer(target, Cmd_Argv(2), sizeof(target));
    if (targlen == 0 || targlen >= sizeof(target)) {
        Com_Printf("Invalid symbolic link target.\n");
        return;
    }

    // search for existing link with this name
    FOR_EACH_SYMLINK(link, list) {
        if (!FS_pathcmp(link->name, name)) {
            Z_Free(link->target);
            goto update;
        }
    }

    // create new link
    link = FS_Malloc(sizeof(*link) + namelen);
    memcpy(link->name, name, namelen + 1);
    link->namelen = namelen;
    List_Append(list, &link->entry);

update:
    link->target = FS_CopyString(target);
    link->targlen = targlen;
}

static void free_search_path(searchpath_t *path)
{
    pack_put(path->pack);
    Z_Free(path);
}

static void free_all_paths(void)
{
    searchpath_t *path, *next;

    for (path = fs_searchpaths; path; path = next) {
        next = path->next;
        free_search_path(path);
    }

    fs_searchpaths = NULL;
    free_doom3_paths();
}

static void free_game_paths(void)
{
    searchpath_t *path, *next;

    for (path = fs_searchpaths; path != fs_base_searchpaths; path = next) {
        next = path->next;
        free_search_path(path);
    }

    fs_searchpaths = fs_base_searchpaths;
}

/* THE CLASSIC GAME HAS NO PLAYER MODELS OF ITS OWN ON A STEAM INSTALL.

   Quake II put players/ (male, female, cyborg) on disk loose, never in a pak,
   and the remaster's baseq2/pak0.pak - the copy the README tells people to use
   - doesn't carry them either. On such an install the Player Setup menu says
   "No player models found." The remaster's own pak0.pak has all three, so
   mount just its players/ entries at the bottom of the base path. Everything
   else in that pak stays out: its textures and models re-use classic names and
   would leak into the classic game. Anything in baseq2 - loose or packed -
   still wins, and FS_ListFiles drops the duplicate names. */
static void add_rerelease_players(void)
{
    static const char prefix[] = "players/";
    static const char *const paks[] = {
        REREL_GAME "/" BASEGAME "/pak0.pak",  // the remaster's folder, verbatim
        REREL_GAME "/pak0.pak",               // its pak copied up one level
    };
    char path[MAX_OSPATH];

    for (int i = 0; i < q_countof(paks); i++) {
        searchpath_t *search;
        packfile_t *file;
        pack_t *pack;
        unsigned kept = 0;

        if (Q_concat(path, sizeof(path), sys_basedir->string, "/", paks[i]) >= sizeof(path))
            continue;
        if (!Sys_IsFile(path) || !(pack = load_pack_file(path)))
            continue;

        for (unsigned j = 0; j < pack->num_files; j++) {
            file = &pack->files[j];
            if (!Q_stricmpn(pack->names + file->nameofs, prefix, sizeof(prefix) - 1))
                pack->files[kept++] = *file;
        }

        if (!kept) {
            pack_free(pack);
            continue;
        }

        pack->num_files = kept;
        Z_Free(pack->file_hash);
        pack_calc_hashes(pack);
        Com_DPrintf("%s: %u player file(s) from %s\n", __func__, kept, path);

        search = FS_Malloc(sizeof(searchpath_t));
        search->mode = FS_PATH_BASE | FS_PATH_GAME;
        search->filename[0] = 0;
        search->pack = pack_get(pack);
        search->next = fs_searchpaths;
        fs_searchpaths = search;
        return;
    }
}

/*
QUAKE III ARENA DATA, FOR ITS MAPS.

<basedir>/baseq3 holds a retail Quake III install - pak0..pak8.pk3, zips like
any other - and the bot match can be played on its maps (common/bsp_q3.c).
Its packs, then the directory itself for loose overrides (baseq3/maps,
/materials, /materialDev), go on the path BEFORE baseq2, which leaves them
underneath everything else: every name Quake II or a mod also has is still
theirs, and Quake III only answers for what nothing above it has - its
textures/, scripts/, sound/, models/ and maps/. Within baseq3, later packs
override earlier ones, as they do in Quake III.

fs_quake3 says whether any were found, for the menu (declared up top).

TEAM ARENA (Matt, 11-25): baseq3/missionpack/*.pk3, the expansion's data, go
on FIRST, so they sit underneath every Quake III pak: Quake III itself plays
exactly as before, and Team Arena answers only for what Quake III has not got -
its maps, models, textures, sounds, ui/ and fonts/. The 42 files both have but
differently are Quake III's for an ordinary lookup; "missionpack/<path>" asks
for Team Arena's copy (q3shader.c reads its shader scripts that way, so the
shaders it added to the scripts it shares with Quake III are there too).
fs_quake3_ta says whether it was found.
*/
static int add_quake3_packs(const char *dir, unsigned mode)
{
    int count = 0;
#if USE_ZLIB
    char            path[MAX_OSPATH];
    listfiles_t     list;

    memset(&list, 0, sizeof(list));
    list.filter = ".pk3";
    Sys_ListFiles_r(&list, dir, 0);
    qsort(list.files, list.count, sizeof(list.files[0]), pakcmp);

    for (int i = 0; i < list.count; i++) {
        if (Q_concat(path, sizeof(path), dir, "/", list.files[i]) < sizeof(path)) {
            pack_t *pack = load_pack_file(path);
            if (pack) {
                searchpath_t *search = FS_Malloc(sizeof(searchpath_t));
                search->mode = mode;
                search->filename[0] = 0;
                search->pack = pack_get(pack);
                search->next = fs_searchpaths;
                fs_searchpaths = search;
                count++;
            } else {
                Com_EPrintf("Couldn't load %s: %s\n", path, Com_GetLastError());
            }
        }
        Z_Free(list.files[i]);
    }
    Z_Free(list.files);
#endif
    return count;
}

// a file that is run as commands (FS_SEARCH_DOWNLOADED): a script, a menu
static bool fs_runnable_name(const char *name)
{
    const char *ext = COM_FileExtension(name);

    return !Q_stricmp(ext, ".cfg") || !Q_stricmp(ext, ".menu");
}

// a downloaded pak on the path, at its very end (FS_SEARCH_DOWNLOADED)
static bool add_downloaded_pack(const char *path)
{
#if USE_ZLIB
    searchpath_t *search, **tail;
    pack_t *pack = load_pack_file(path);

    if (!pack) {
        Com_EPrintf("Couldn't load %s: %s\n", path, Com_GetLastError());
        return false;
    }
    search = FS_Malloc(sizeof(searchpath_t));
    search->mode = FS_PATH_BASE | FS_PATH_GAME | FS_SEARCH_QUAKE3 | FS_SEARCH_DOWNLOADED;
    search->filename[0] = 0;
    search->pack = pack_get(pack);
    search->next = NULL;
    for (tail = &fs_searchpaths; *tail; tail = &(*tail)->next)
        ;
    *tail = search;
    return true;
#else
    return false;
#endif
}

// the paks downloaded before (<basedir>/baseq3/downloads)
static int add_downloaded_packs(const char *dir)
{
    int count = 0;
    char path[MAX_OSPATH];
    listfiles_t list;

    if (!Sys_IsDir(dir))
        return 0;
    memset(&list, 0, sizeof(list));
    list.filter = ".pk3";
    Sys_ListFiles_r(&list, dir, 0);
    qsort(list.files, list.count, sizeof(list.files[0]), pakcmp);
    for (int i = 0; i < list.count; i++) {
        if (Q_concat(path, sizeof(path), dir, "/", list.files[i]) < sizeof(path) && add_downloaded_pack(path))
            count++;
        Z_Free(list.files[i]);
    }
    Z_Free(list.files);
    return count;
}

/*
=================
FS_AddDownloadedPak

A pak a Quake III server sent (client/q3live.c), now in <basedir>/baseq3/
downloads: on the path at once, for the map it is for (FS_SEARCH_DOWNLOADED).
=================
*/
bool FS_AddDownloadedPak(const char *path)
{
    return add_downloaded_pack(path);
}

/*
=================
FS_FromDownloadedPak

Whether the copy of (path) a read finds is in a downloaded pak (common/
q3shader.c: such a script's shaders only add to the stock ones).
=================
*/
bool FS_FromDownloadedPak(const char *path)
{
    char pakname[MAX_OSPATH];

    if (FS_RealPath(path, 0, pakname, sizeof(pakname)) != FS_REALPATH_PACK)
        return false;
    for (searchpath_t *search = fs_searchpaths; search; search = search->next)
        if (search->pack && (search->mode & FS_SEARCH_DOWNLOADED) && !strcmp(search->pack->filename, pakname))
            return true;
    return false;
}

static void add_quake3_paths(void)
{
    char            dir[MAX_OSPATH], tadir[MAX_OSPATH];
    int             count = 0, ta_count = 0;

    Cvar_SetByVar(fs_quake3_ta, "0", FROM_CODE);
    if (Q_concat(dir, sizeof(dir), sys_basedir->string, "/baseq3") >= sizeof(dir) || !Sys_IsDir(dir)) {
        Cvar_SetByVar(fs_quake3, "0", FROM_CODE);
        return;
    }

    // Team Arena first: underneath Quake III (above)
    if (Q_concat(tadir, sizeof(tadir), dir, "/missionpack") < sizeof(tadir) && Sys_IsDir(tadir))
        ta_count = add_quake3_packs(tadir, FS_PATH_BASE | FS_PATH_GAME | FS_SEARCH_QUAKE3 | FS_SEARCH_TEAMARENA);

    count = add_quake3_packs(dir, FS_PATH_BASE | FS_PATH_GAME | FS_SEARCH_QUAKE3);

    add_dir_path(FS_PATH_BASE | FS_PATH_GAME | FS_SEARCH_QUAKE3, dir);

    if (count)
        Com_Printf("Quake III Arena data: %d pk3 file(s) in %s\n", count, dir);
    // what Quake III servers sent before (FS_SEARCH_DOWNLOADED), below all
    if (count) {
        char dldir[MAX_OSPATH];
        int downloaded = 0;
        if (Q_concat(dldir, sizeof(dldir), dir, "/downloads") < sizeof(dldir))
            downloaded = add_downloaded_packs(dldir);
        if (downloaded)
            Com_Printf("Quake III downloads: %d pk3 file(s) in %s/downloads\n", downloaded, dir);
    }
    if (count && ta_count)
        Com_Printf("Quake III Team Arena data: %d pk3 file(s) in %s\n", ta_count, tadir);
    Cvar_SetByVar(fs_quake3, count ? "1" : "0", FROM_CODE);
    // Team Arena needs Quake III's own data under it
    Cvar_SetByVar(fs_quake3_ta, count && ta_count ? "1" : "0", FROM_CODE);
}

/*
QUAKE 1 DATA, FOR ITS MAPS.

<basedir>/id1 holds the Quake 1 rerelease's episodes, a folder each with a
pak0.pak: id1 (Quake), hipnotic (Scourge of Armagon), rogue (Dissolution of
Eternity), dopa (Dimension of the Past), mg1 (Dimension of the Machine), mg3
(Dimension of the Fallen), ctf (Capture the Flag). Every episode goes on the
path at once, below Quake III and baseq2, so as with Quake III only names
nothing above has come from Quake 1: progs/, gfx/, sound/ it alone has.

Their maps are renamed as they load, because every episode has a start.bsp
(and an end, a hub, a dm1...): id1's go under maps/q1/ and the others' under
maps/q1/<episode>/, so "map q1/e1m1", "map q1/mg1/hub", and the map's own
files follow the name like any other (maps/lights/q1/e1m1.cfg, levelshots/
q1/e1m1). Everything else keeps its name, id1's copy winning over an
add-on's.

Then <basedir>/id1 itself as a loose directory: materials/, materialDev/,
maps/lights/, overrides of anything. Its episode folders are reachable
through it too ("id1/hipnotic/music/track02.ogg"), which is how a Quake 1 map
gets its own music rather than Quake II's of the same name.

Each pak is tagged with its episode (FS_Q1_EPISODE_SHIFT): "id1/<episode>/
<path>" reads that episode's copy first, then id1's (open_file_read).
q1_episodes is defined further up, where the lookup needs it.
*/

// maps/<x> -> maps/q1/<x> (id1) or maps/q1/<episode>/<x>
static void rename_quake1_maps(pack_t *pack, const char *episode)
{
    char prefix[MAX_QPATH];
    size_t total = 0, plen;
    char *names, *cursor;

    if (!strcmp(episode, "id1"))
        plen = Q_strlcpy(prefix, "maps/q1/", sizeof(prefix));
    else
        plen = Q_concat(prefix, sizeof(prefix), "maps/q1/", episode, "/");

    for (unsigned i = 0; i < pack->num_files; i++) {
        const packfile_t *file = &pack->files[i];
        const char *name = pack->names + file->nameofs;
        total += file->namelen + 1;
        if (!Q_strncasecmp(name, "maps/", 5))
            total += plen - 5;
    }

    names = cursor = FS_Malloc(total);
    for (unsigned i = 0; i < pack->num_files; i++) {
        packfile_t *file = &pack->files[i];
        const char *name = pack->names + file->nameofs;
        size_t len;

        if (!Q_strncasecmp(name, "maps/", 5) && plen + file->namelen - 5 < 256) {
            memcpy(cursor, prefix, plen);
            memcpy(cursor + plen, name + 5, file->namelen - 5 + 1);
            len = plen + file->namelen - 5;
        } else {
            memcpy(cursor, name, file->namelen + 1);
            len = file->namelen;
        }
        file->nameofs = cursor - names;
        file->namelen = (uint8_t)len;
        cursor += len + 1;
    }

    Z_Free(pack->names);
    pack->names = names;
    Z_Free(pack->file_hash);
    pack_calc_hashes(pack);
}

static void add_quake1_paths(void)
{
    char        root[MAX_OSPATH], path[MAX_OSPATH], games[MAX_QPATH * 2];
    int         count = 0;

    games[0] = 0;
    // fs_quake1_<episode>: 1 when that episode's paks are there (the menu's
    // Quake page lists those campaigns)
    for (int i = 0; i < q_countof(q1_episodes); i++)
        Cvar_FullSet(va("fs_quake1_%s", q1_episodes[i]), "0", CVAR_ROM, FROM_CODE);

    if (Q_concat(root, sizeof(root), sys_basedir->string, "/id1") >= sizeof(root) || !Sys_IsDir(root)) {
        Cvar_SetByVar(fs_quake1, "0", FROM_CODE);
        Cvar_SetByVar(fs_quake1_games, "", FROM_CODE);
        return;
    }

    for (int i = 0; i < q_countof(q1_episodes); i++) {
        bool found = false;

        for (int n = 0; n < 10; n++) {
            char pakname[16];
            Q_snprintf(pakname, sizeof(pakname), "pak%d.pak", n);
            if (Q_concat(path, sizeof(path), root, "/", q1_episodes[i], "/", pakname) >= sizeof(path))
                break;
            if (!Sys_IsFile(path))
                break;

            pack_t *pack = load_pak_file(path);
            if (!pack) {
                Com_EPrintf("Couldn't load %s: %s\n", path, Com_GetLastError());
                break;
            }
            rename_quake1_maps(pack, q1_episodes[i]);

            searchpath_t *search = FS_Malloc(sizeof(searchpath_t));
            search->mode = FS_PATH_BASE | FS_PATH_GAME | FS_SEARCH_QUAKE1
                         | ((unsigned)(i + 1) << FS_Q1_EPISODE_SHIFT);
            search->filename[0] = 0;
            search->pack = pack_get(pack);
            search->next = fs_searchpaths;
            fs_searchpaths = search;
            found = true;
        }

        if (found) {
            count++;
            Cvar_FullSet(va("fs_quake1_%s", q1_episodes[i]), "1", CVAR_ROM, FROM_CODE);
            // listed highest priority first
            char tmp[sizeof(games)];
            Q_concat(tmp, sizeof(tmp), q1_episodes[i], games[0] ? " " : "", games);
            Q_strlcpy(games, tmp, sizeof(games));
        }
    }

    /* The loose directory only with an episode to go with it. A release carries
       <basedir>/id1 - quake1.mat, its maps, the maps/ cfgs - for whoever copies
       Quake's paks in; without them, none of it has anything to apply to, and
       quake1.mat's 2,700 definitions would load into every Quake II game. */
    if (count) {
        add_dir_path(FS_PATH_BASE | FS_PATH_GAME | FS_SEARCH_QUAKE1, root);
        Com_Printf("Quake 1 data: %d episode(s) in %s (%s)\n", count, root, games);
    }
    Cvar_SetByVar(fs_quake1, va("%d", count), FROM_CODE);
    Cvar_SetByVar(fs_quake1_games, games, FROM_CODE);
}

/*
DOOM 3 DATA (Matt, 2026-11-27): the original Doom 3 - not the BFG Edition,
whose data is repacked into formats of its own - as Steam installs it:
<basedir>/base/pak000..pak008.pk4 and <basedir>/d3xp/pak000..pak001.pk4
(Resurrection of Evil). Zips with long names (D3_MAX_NAME). The game*.pk4
hold only the 32-bit game libraries and are skipped.

They go in fs_doom3_paths / fs_d3xp_paths, never on fs_searchpaths: only a
"doom3/" or "d3xp/" name reaches them (doom3_open_file_read). Within a game,
later paks override earlier ones and the loose directory overrides them all,
as in Doom 3.
*/
static int add_doom3_packs(const char *dir, searchpath_t **list)
{
    int count = 0;
#if USE_ZLIB
    char            path[MAX_OSPATH];
    listfiles_t     list_files;

    memset(&list_files, 0, sizeof(list_files));
    list_files.filter = ".pk4";
    Sys_ListFiles_r(&list_files, dir, 0);
    qsort(list_files.files, list_files.count, sizeof(list_files.files[0]), pakcmp);

    zip_max_name = D3_MAX_NAME;
    for (int i = 0; i < list_files.count; i++) {
        const char *base = COM_SkipPath(list_files.files[i]);
        if (Q_strncasecmp(base, "pak", 3) || strchr(list_files.files[i], '/')) {
            Z_Free(list_files.files[i]);
            continue;   // game0x.pk4: a game library; and nothing from subfolders
        }
        if (Q_concat(path, sizeof(path), dir, "/", list_files.files[i]) < sizeof(path)) {
            pack_t *pack = load_zip_file(path);
            if (pack) {
                searchpath_t *search = FS_Malloc(sizeof(searchpath_t));
                search->mode = FS_PATH_BASE | FS_PATH_GAME;
                search->filename[0] = 0;
                search->pack = pack_get(pack);
                search->next = *list;
                *list = search;
                count++;
            } else {
                Com_EPrintf("Couldn't load %s: %s\n", path, Com_GetLastError());
            }
        }
        Z_Free(list_files.files[i]);
    }
    zip_max_name = MAX_QPATH;
    Z_Free(list_files.files);
#endif
    return count;
}

static int add_doom3_game(const char *name, searchpath_t **list)
{
    char    dir[MAX_OSPATH];
    int     count;

    if (Q_concat(dir, sizeof(dir), sys_basedir->string, "/", name) >= sizeof(dir) || !Sys_IsDir(dir))
        return 0;

    count = add_doom3_packs(dir, list);
    if (count) {
        // the loose directory last, so it is searched first
        size_t len = strlen(dir);
        searchpath_t *search = FS_Malloc(sizeof(searchpath_t) + len);
        search->mode = FS_PATH_BASE | FS_PATH_GAME;
        search->pack = NULL;
        memcpy(search->filename, dir, len + 1);
        search->next = *list;
        *list = search;
        Com_Printf("Doom 3 data (%s): %d pk4 file(s) in %s\n", name, count, dir);
    }
    return count;
}

static void free_doom3_paths(void)
{
    searchpath_t *path, *next;

    for (path = fs_doom3_paths; path; path = next) {
        next = path->next;
        free_search_path(path);
    }
    for (path = fs_d3xp_paths; path; path = next) {
        next = path->next;
        free_search_path(path);
    }
    fs_doom3_paths = fs_d3xp_paths = NULL;
}

static void add_doom3_paths(void)
{
    int base, xp = 0;

    free_doom3_paths();
    base = add_doom3_game("base", &fs_doom3_paths);
    if (base)   // the expansion needs the game under it
        xp = add_doom3_game("d3xp", &fs_d3xp_paths);
    Cvar_SetByVar(fs_doom3, base ? "1" : "0", FROM_CODE);
    Cvar_SetByVar(fs_doom3_xp, xp ? "1" : "0", FROM_CODE);
}

/*
Doom 3's files under (dir), by extension: the names, without "doom3/" or
"d3xp/", of every file in the game's paks and loose directory whose path
starts with (dir) and ends in (ext) - each name once, in no particular order.
(game) 1 = Doom 3, 2 = Resurrection of Evil (its own files and Doom 3's).
Free with FS_FreeList. *count_p gets how many.
*/
void **FS_Doom3ListFiles(int game, const char *dir, const char *ext, int *count_p)
{
    void            **list = NULL;
    int             count = 0, alloc = 0;
    size_t          dirlen = strlen(dir), extlen = strlen(ext);
    const searchpath_t *lists[2] = { game == 2 ? fs_d3xp_paths : NULL, fs_doom3_paths };

    for (int l = 0; l < 2; l++) {
        for (const searchpath_t *search = lists[l]; search; search = search->next) {
            if (search->pack) {
                const pack_t *pack = search->pack;
                for (unsigned i = 0; i < pack->num_files; i++) {
                    const packfile_t *file = &pack->files[i];
                    const char *s = pack->names + file->nameofs;
                    if (file->namelen <= dirlen + extlen || Q_strncasecmp(s, dir, dirlen) ||
                        Q_stricmp(s + file->namelen - extlen, ext))
                        continue;
                    bool dup = false;
                    for (int k = 0; k < count && !dup; k++)
                        dup = !Q_stricmp(list[k], s);
                    if (dup)
                        continue;
                    if (count + 1 >= alloc) {
                        alloc = alloc ? alloc * 2 : 64;
                        list = Z_Realloc(list, sizeof(void *) * alloc);
                    }
                    list[count++] = FS_CopyString(s);
                }
            } else {
                listfiles_t lf;
                char path[MAX_OSPATH];
                memset(&lf, 0, sizeof(lf));
                lf.filter = ext;
                if (Q_concat(path, sizeof(path), search->filename, "/", dir) >= sizeof(path) || !Sys_IsDir(path))
                    continue;
                Sys_ListFiles_r(&lf, path, 0);
                for (int i = 0; i < lf.count; i++) {
                    char full[MAX_OSPATH];
                    Q_concat(full, sizeof(full), dir, "/", (char *)lf.files[i]);
                    FS_NormalizePath(full);
                    bool dup = false;
                    for (int k = 0; k < count && !dup; k++)
                        dup = !Q_stricmp(list[k], full);
                    if (!dup) {
                        if (count + 1 >= alloc) {
                            alloc = alloc ? alloc * 2 : 64;
                            list = Z_Realloc(list, sizeof(void *) * alloc);
                        }
                        list[count++] = FS_CopyString(full);
                    }
                    Z_Free(lf.files[i]);
                }
                Z_Free(lf.files);
            }
        }
    }

    if (list)
        list[count] = NULL;
    *count_p = count;
    return list;
}

static void setup_base_paths(void)
{
    add_doom3_paths();
    add_quake1_paths();
    add_quake3_paths();
    add_rerelease_players();

    // base paths have both BASE and GAME bits set by default
    // the GAME bit will be removed once gamedir is set,
    // and will be put back once gamedir is reset to basegame
    add_game_dir(FS_PATH_BASE | FS_PATH_GAME, "%s/"BASEGAME, sys_basedir->string);
    fs_base_searchpaths = fs_searchpaths;
}

// Sets the gamedir and path to a different directory.
static void setup_game_paths(void)
{
    searchpath_t *path;

    if (fs_game->string[0]) {
        // add system path first
        add_game_dir(FS_PATH_GAME, "%s/%s", sys_basedir->string, fs_game->string);

        // home paths override system paths
        if (sys_homedir->string[0]) {
            add_game_dir(FS_PATH_BASE, "%s/"BASEGAME, sys_homedir->string);
            add_game_dir(FS_PATH_GAME, "%s/%s", sys_homedir->string, fs_game->string);
        }

        // remove the game bit from base paths
        for (path = fs_base_searchpaths; path; path = path->next) {
            path->mode &= ~FS_PATH_GAME;
        }

        // this var is set for compatibility with server browsers, etc
        Cvar_FullSet("gamedir", fs_game->string, CVAR_ROM | CVAR_SERVERINFO, FROM_CODE);

    } else {
        if (sys_homedir->string[0]) {
            add_game_dir(FS_PATH_BASE | FS_PATH_GAME,
                         "%s/"BASEGAME, sys_homedir->string);
        }

        // add the game bit to base paths
        for (path = fs_base_searchpaths; path; path = path->next) {
            path->mode |= FS_PATH_GAME;
        }

        Cvar_FullSet("gamedir", "", CVAR_ROM, FROM_CODE);
    }

    // this var is used by the game library to find it's home directory
    Cvar_FullSet("fs_gamedir", fs_gamedir, CVAR_ROM, FROM_CODE);
}

/*
================
FS_Restart

Unless total is true, reloads paks only up to base dir
================
*/
void FS_Restart(bool total)
{
    Com_Printf("----- FS_Restart -----\n");

    if (total) {
        // perform full reset
        free_all_paths();
        setup_base_paths();
    } else {
        // just change gamedir
        free_game_paths();
        Q_snprintf(fs_gamedir, sizeof(fs_gamedir), "%s/"BASEGAME, sys_basedir->string);
#ifdef _WIN32
        FS_ReplaceSeparators(fs_gamedir, '/');
#endif
    }

    setup_game_paths();

    FS_Path_f();

    Com_Printf("----------------------\n");
}

/*
============
FS_Restart_f

Console command to fully re-start the file system.
============
*/
static void FS_Restart_f(void)
{
    CL_RestartFilesystem(true);
}

static const cmdreg_t c_fs[] = {
    { "path", FS_Path_f },
    { "fdir", FS_FDir_f },
    { "dir", FS_Dir_f },
#if USE_DEBUG
    { "fs_stats", FS_Stats_f },
#endif
    { "whereis", FS_WhereIs_f },
    { "link", FS_Link_f, FS_Link_c },
    { "unlink", FS_UnLink_f, FS_Link_c },
    { "softlink", FS_Link_f, FS_Link_c },
    { "softunlink", FS_UnLink_f, FS_Link_c },
    { "fs_restart", FS_Restart_f },

    { NULL }
};

/*
================
FS_Shutdown
================
*/
void FS_Shutdown(void)
{
    file_t *file;
    int i;

    if (!fs_searchpaths) {
        return;
    }

    // close file handles
    for (i = 0, file = fs_files; i < fs_num_files; i++, file++) {
        if (file->type != FS_FREE) {
            Com_WPrintf("%s: closing handle %d\n", __func__, i + 1);
            FS_CloseFile(i + 1);
        }
    }
    fs_num_files = 0;

    // free symbolic links
    free_all_links(&fs_hard_links);
    free_all_links(&fs_soft_links);

    // free search paths
    free_all_paths();

#if USE_ZLIB
    inflateEnd(&fs_zipstream.stream);
#endif

    Z_LeakTest(TAG_FILESYSTEM);

    Cmd_Deregister(c_fs);
}

/* THE REMASTER'S DEFAULTS. Fog is on by default in the remaster, whose maps
   author it, and off in the classic game. Everything else about the fog is the
   same in both - same knobs, same defaults - so that one setting gives one look.
   Laser beams light their surroundings five times harder in the remaster, whose
   maps lean on them as light sources (pt_beam_lights, transparency.c).
   The classic column must match each cvar's own Cvar_Get / UBO_CVAR_DO default,
   since it is what a switch back restores. */
static const struct {
    const char *name, *classic, *rerelease;
} rerelease_defaults[] = {
    { "cl_fog",                    "0",   "1"    },
    { "pt_fog_sky_pvs",            "0.5", "0"    },
    { "pt_beam_lights",            "1.0", "5"    },
};

// Runs before the new game's configs, so its q2config.cfg still has the last
// word; this only decides what a cvar the player never set starts at.
static void set_game_defaults(bool rerelease)
{
    for (int i = 0; i < q_countof(rerelease_defaults); i++) {
        const char *name = rerelease_defaults[i].name;

        if (rerelease)
            Cvar_SetDefault(name, rerelease_defaults[i].rerelease);
        else if (Cvar_FindVar(name))
            Cvar_SetDefault(name, rerelease_defaults[i].classic);
    }
}

// One of the cvars above. Cvar_WriteVariables leaves them out of q2config.cfg
// while they sit at the running game's default: the original game and the
// rerelease share one config (fs_config_home), and a written value would pin
// the one game's default on the other.
bool FS_IsGameDefault(const char *name)
{
    for (int i = 0; i < q_countof(rerelease_defaults); i++)
        if (!Q_stricmp(name, rerelease_defaults[i].name))
            return true;
    return false;
}

// The rerelease's data in <basedir>/rerelease: its pak, where the remaster
// keeps it or copied up a level (as add_rerelease_players looks for it), or
// unpacked by hand. Q2RTX's own files in rerelease/ (materials, map settings)
// are not the game, so the folder alone does not count.
static bool rerelease_installed(void)
{
    static const char *const probes[] = {
        REREL_GAME "/" BASEGAME "/pak0.pak",
        REREL_GAME "/pak0.pak",
        REREL_GAME "/maps/base1.bsp",
    };
    char path[MAX_OSPATH];

    for (int i = 0; i < q_countof(probes); i++) {
        if (Q_concat(path, sizeof(path), sys_basedir->string, "/", probes[i]) < sizeof(path) &&
            Sys_IsFile(path))
            return true;
    }
    return false;
}

// this is called when local server starts up and gets it's latched variables,
// client receives a serverdata packet, or user changes the game by hand while
// disconnected
static void fs_game_changed(cvar_t *self)
{
    char *s = self->string;

    // validate it
    if (*s) {
        if (!Q_stricmp(s, BASEGAME)) {
            Cvar_Reset(self);
        } else if (!COM_IsPath(s)) {
            Com_Printf("'%s' should contain characters [A-Za-z0-9_-] only.\n", self->name);
            Cvar_Reset(self);
        }
    }

    // let the client know whether the rerelease is the active game. Set here
    // rather than in the first time startup branch below, so that it follows a
    // runtime gamedir switch too.
    Cvar_Set("fs_rerelease", Q_stricmp(self->string, REREL_GAME) ? "0" : "1");
    if (fs_rerelease->integer)
        Cvar_Set("fs_rerelease_installed", "1");   // it is running, so it is there

    // check for the first time startup
    if (!fs_base_searchpaths) {
        set_game_defaults(fs_rerelease->integer);

        // start up with baseq2 by default
        setup_base_paths();

        // check for game override
        setup_game_paths();

        // the config this session reads and writes in either Quake II game
        // (fs_config_home)
        fs_config_home[0] = 0;
        if (!self->string[0] || !Q_stricmp(self->string, REREL_GAME))
            Q_strlcpy(fs_config_home, fs_gamedir, sizeof(fs_config_home));

        FS_Path_f();

		// Detect if we're running full version of the game.
		// Shareware version can't have multiplayer enabled for legal reasons.
		if (FS_FileExists("maps/base1.bsp"))
			Cvar_Set("fs_shareware", "0");
		else
			Cvar_Set("fs_shareware", "1");

        bool have_conchars = FS_FileExists("pics/conchars.pcx") || FS_FileExists("pics/conchars.png"); // PCX: original release, PNG: rerelease
        if (!FS_FileExists("pics/colormap.pcx") || !have_conchars || !FS_FileExists("default.cfg"))
		{
			Com_Error(ERR_FATAL, "No game data files detected. Please make sure that there are .pak files"
				" in the game directory: %s.\nReinstalling the game can fix the issue.", fs_gamedir);
		}

        return;
    }

    // otherwise, restart the filesystem. That writes the config of the game
    // being left (CL_WriteConfig), so the new game's defaults come after it:
    // before, the old game's config got the new one's (cl_fog 0 written into
    // the rerelease's on the way to the original game).
    CL_RestartFilesystem(false);
    set_game_defaults(fs_rerelease->integer);

    Com_AddConfigFile(COM_DEFAULT_CFG, FS_PATH_GAME);
    Com_AddConfigFile(COM_Q2RTX_CFG, 0);
    Com_AddConfigFile(COM_CONFIG_CFG, FS_TYPE_REAL | FS_PATH_GAME);

    // If baseq2/autoexec.cfg exists exec it again after default.cfg and config.cfg.
    // Assumes user prefers to do configuration via autoexec.cfg and hopefully
    // settings and binds will be restored to their preference whenever gamedir changes after startup.
    if(Q_stricmp(s, BASEGAME) && FS_FileExistsEx(COM_AUTOEXEC_CFG, FS_TYPE_REAL | FS_PATH_BASE)) {
        Com_AddConfigFile(COM_AUTOEXEC_CFG, FS_TYPE_REAL | FS_PATH_BASE);
    }

    // exec autoexec.cfg (must be a real file within the game directory)
    Com_AddConfigFile(COM_AUTOEXEC_CFG, FS_TYPE_REAL | FS_PATH_GAME);

    // exec postexec.cfg (must be a real file)
    Com_AddConfigFile(COM_POSTEXEC_CFG, FS_TYPE_REAL);
}

/*
================
FS_Init
================
*/
void FS_Init(void)
{
    Com_Printf("------- FS_Init -------\n");

    List_Init(&fs_hard_links);
    List_Init(&fs_soft_links);

    Cmd_Register(c_fs);

#if USE_DEBUG
    fs_debug = Cvar_Get("fs_debug", "0", 0);
#endif

	fs_shareware = Cvar_Get("fs_shareware", "0", CVAR_ROM);
	fs_rerelease = Cvar_Get("fs_rerelease", "0", CVAR_ROM);
    fs_quake3 = Cvar_Get("fs_quake3", "0", CVAR_ROM);
    fs_quake3_ta = Cvar_Get("fs_quake3_ta", "0", CVAR_ROM);
    fs_quake1 = Cvar_Get("fs_quake1", "0", CVAR_ROM);
    fs_doom3 = Cvar_Get("fs_doom3", "0", CVAR_ROM);
    fs_doom3_xp = Cvar_Get("fs_doom3_xp", "0", CVAR_ROM);
    fs_quake1_games = Cvar_Get("fs_quake1_games", "", CVAR_ROM);
    fs_rerelease_installed = Cvar_Get("fs_rerelease_installed", rerelease_installed() ? "1" : "0", CVAR_ROM);

    // get the game cvar and start the filesystem
    bool game_given = Cvar_FindVar("game") != NULL;     // +game / +set game
    fs_game = Cvar_Get("game", DEFGAME, CVAR_LATCH | CVAR_SERVERINFO);

    /* NO +game AND THE RERELEASE INSTALLED: START IN IT (Matt, 2026-12-18: "so
       I can just load q2rtx without using +game rerelease"). Its campaigns,
       Doom 3's materials and map settings, and the config the original game
       plays on too (fs_config_home) all live there; the GAME menu's Quake II
       page goes to the original game from it (client/main.c ui_newgame).
       "+game baseq2" still starts in the original - as does the arcade
       machine's child, which passes its parent's game (arcade.c). A dedicated
       server stays where it was told. Set before ->changed, so this is still
       the first time startup below and not a restart. */
    if (!game_given && !COM_DEDICATED && fs_rerelease_installed->integer)
        Cvar_SetByVar(fs_game, REREL_GAME, FROM_CODE);

    fs_game->changed = fs_game_changed;
    fs_game_changed(fs_game);

    Com_Printf("-----------------------\n");
}

