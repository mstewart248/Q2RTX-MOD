/*
Copyright (C) 1999-2005 Id Software, Inc.
Copyright (C) 2026 Q2RTX contributors

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

/*
A CLIENT OF QUAKE III'S OWN SERVERS: see inc/common/q3client.h. Ported from
ioquake3 (GPL 2 or later): the adaptive Huffman coder below is
qcommon/huffman.c's, the rest follows net_chan.c, msg.c, cl_main.c,
cl_input.c, cl_net_chan.c, cl_parse.c and files.c. No engine code: the
engine (client/q3live.c) and a test program build it as it is.
*/

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stddef.h>
#include "common/q3client.h"
#define Q3HUFF_CODE_ONLY
#include "shared/q3huff.h"

#define FRAGMENT_BIT        (1u << 31)
#define FRAGMENT_SIZE       1300            // MAX_PACKETLEN - 100
#define RETRANSMIT_MSEC     1000    // (ioq3 servers answer a challenge once their dead authorize server times out, ~5 s)
#define MAX_CONNECT_TRIES   12
#define SERVER_TIMEOUT_MSEC 30000
#define GENTITYNUM_BITS     10
#define FLOAT_INT_BITS      13
#define MAX_PACKET_USERCMDS 32

enum { svc_bad, svc_nop, svc_gamestate, svc_configstring, svc_baseline, svc_serverCommand,
       svc_download, svc_snapshot, svc_EOF };
enum { clc_bad, clc_nop, clc_move, clc_moveNoDelta, clc_clientCommand, clc_EOF };

// entityStateFields, 1.32's order: each field's bits, 0 a float
static const signed char es_bits[51] = {
    32, 0, 0, 0, 0, 0, 0, 0, 0, 10, 0, 8, 8, 8, 8, GENTITYNUM_BITS,
    8, 19, GENTITYNUM_BITS, 8, 8, 0, 32, 8, 0, 0, 0, 24, 16, 8, GENTITYNUM_BITS, 8,
    8, 0, 0, 0, 8, 0, 32, 32, 32, 0, 0, 0, 0, 32, 0, 0,
    0, 32, 16
};

/*
==============================================================================

BITS (msg.c MSG_WriteBits / MSG_ReadBits, out of band off): n & 7 bits as
they are, then each byte as its Huffman code

==============================================================================
*/

typedef struct {
    unsigned char   *data;
    int             maxsize, cursize, bit;
    bool            overflow;
} q3msg_t;

static void put_bit(q3msg_t *m, int b)
{
    if (m->bit >= m->maxsize * 8) {
        m->overflow = true;
        return;
    }
    if (!(m->bit & 7))
        m->data[m->bit >> 3] = 0;
    m->data[m->bit >> 3] |= (unsigned char)(b << (m->bit & 7));
    m->bit++;
}

static void write_bits(q3msg_t *m, int value, int bits)
{
    unsigned v = (unsigned)value;
    int i, n;

    if (bits < 0)
        bits = -bits;
    if (bits < 32)
        v &= (1u << bits) - 1;
    n = bits & 7;
    for (i = 0; i < n; i++, v >>= 1)
        put_bit(m, v & 1);
    for (i = n; i < bits; i += 8, v >>= 8) {
        const int s = v & 0xff;
        for (int k = 0; k < q3huff_codes[s].len; k++)
            put_bit(m, (q3huff_codes[s].bits >> k) & 1);
    }
    m->cursize = (m->bit >> 3) + 1;
}

static void write_byte(q3msg_t *m, int c)   { write_bits(m, c, 8); }
static void write_long(q3msg_t *m, int c)   { write_bits(m, c, 32); }

// MSG_WriteString: 0x80 and up, and %, as '.' (old clients choked on them)
static void write_string(q3msg_t *m, const char *s)
{
    for (; *s; s++) {
        int c = (unsigned char)*s;
        write_byte(m, (c > 127 || c == '%') ? '.' : c);
    }
    write_byte(m, 0);
}

typedef struct {
    const unsigned char *data;
    int             size, bit;
    bool            bad;
} q3read_t;

static int read_bits(q3read_t *r, const q3huff_tree_t *tree, int bits)
{
    int value = 0, i, n;

    if (bits < 0)
        bits = -bits;
    n = bits & 7;
    for (i = 0; i < n; i++) {
        if (r->bit >= r->size * 8) {
            r->bad = true;
            return 0;
        }
        value |= ((r->data[r->bit >> 3] >> (r->bit & 7)) & 1) << i;
        r->bit++;
    }
    for (i = n; i < bits; i += 8) {
        int s = Q3Huff_Symbol(tree, r->data, r->size, &r->bit);
        if (s < 0 || s > 255) {
            r->bad = true;
            return 0;
        }
        value |= s << i;
    }
    return value;
}

// MSG_ReadString / MSG_ReadBigString: % and 0x80 and up as '.'
static void read_string(q3read_t *r, const q3huff_tree_t *tree, char *out, int size)
{
    int n = 0;

    for (;;) {
        int c = read_bits(r, tree, 8);
        if (r->bad || !c)
            break;
        if (c == '%' || c > 127)
            c = '.';
        if (n < size - 1)
            out[n++] = (char)c;
    }
    out[n] = 0;
}

// playerStateFields, 1.32's order: where, and its bits (0 a float, < 0 signed)
#define PSF(f, b) { (int)offsetof(q3c_ps_t, f), b }
static const struct { int ofs, bits; } ps_fields[48] = {
    PSF(commandTime, 32), PSF(origin[0], 0), PSF(origin[1], 0), PSF(bobCycle, 8),
    PSF(velocity[0], 0), PSF(velocity[1], 0), PSF(viewangles[1], 0), PSF(viewangles[0], 0),
    PSF(weaponTime, -16), PSF(origin[2], 0), PSF(velocity[2], 0), PSF(legsTimer, 8),
    PSF(pm_time, -16), PSF(eventSequence, 16), PSF(torsoAnim, 8), PSF(movementDir, 4),
    PSF(events[0], 8), PSF(legsAnim, 8), PSF(events[1], 8), PSF(pm_flags, 16),
    PSF(groundEntityNum, GENTITYNUM_BITS), PSF(weaponstate, 4), PSF(eFlags, 16), PSF(externalEvent, 10),
    PSF(gravity, 16), PSF(speed, 16), PSF(delta_angles[1], 16), PSF(externalEventParm, 8),
    PSF(viewheight, -8), PSF(damageEvent, 8), PSF(damageYaw, 8), PSF(damagePitch, 8),
    PSF(damageCount, 8), PSF(generic1, 8), PSF(pm_type, 8), PSF(delta_angles[0], 16),
    PSF(delta_angles[2], 16), PSF(torsoTimer, 12), PSF(eventParms[0], 8), PSF(eventParms[1], 8),
    PSF(clientNum, 8), PSF(weapon, 5), PSF(viewangles[2], 0), PSF(grapplePoint[0], 0),
    PSF(grapplePoint[1], 0), PSF(grapplePoint[2], 0), PSF(jumppad_ent, GENTITYNUM_BITS), PSF(loopSound, 16),
};
#undef PSF

// MSG_ReadBits with negative bits: the value sign-extended
static int read_signed(q3read_t *r, const q3huff_tree_t *tree, int bits)
{
    int v = read_bits(r, tree, bits);

    if (bits < 0) {
        bits = -bits;
        if (bits < 32 && (v & (1 << (bits - 1))))
            v |= -1 ^ ((1 << bits) - 1);
    }
    return v;
}

// MSG_ReadDeltaPlayerstate
static void read_playerstate(q3read_t *r, const q3huff_tree_t *tree, const q3c_ps_t *from, q3c_ps_t *to)
{
    int lc, i, bits;

    if (from)
        *to = *from;
    else
        memset(to, 0, sizeof(*to));
    lc = read_bits(r, tree, 8);
    if (lc > (int)(sizeof(ps_fields) / sizeof(ps_fields[0]))) {
        r->bad = true;
        return;
    }
    for (i = 0; i < lc && !r->bad; i++) {
        void *field = (unsigned char *)to + ps_fields[i].ofs;

        if (!read_bits(r, tree, 1))
            continue;   // no change
        if (!ps_fields[i].bits) {
            float f;
            if (!read_bits(r, tree, 1)) {
                f = (float)(read_bits(r, tree, FLOAT_INT_BITS) - (1 << (FLOAT_INT_BITS - 1)));
            } else {
                int v = read_bits(r, tree, 32);
                memcpy(&f, &v, sizeof(f));
            }
            memcpy(field, &f, sizeof(f));
        } else {
            int v = read_signed(r, tree, ps_fields[i].bits);
            memcpy(field, &v, sizeof(v));
        }
    }
    // the arrays: stats, persistant, ammo, powerups
    if (read_bits(r, tree, 1)) {
        int *const arrays[4] = { to->stats, to->persistant, to->ammo, to->powerups };
        for (int a = 0; a < 4 && !r->bad; a++) {
            if (!read_bits(r, tree, 1))
                continue;
            bits = read_bits(r, tree, 16);
            for (i = 0; i < 16; i++)
                if (bits & (1 << i))
                    arrays[a][i] = a < 3 ? (short)read_bits(r, tree, 16) : read_bits(r, tree, 32);
        }
    }
}

// MSG_ReadDeltaEntity from nothing (a gamestate's baselines): each field's
// value in vals (a float's bits for a float field), in es_bits' order
#define ES_ETYPE        11
#define ES_MODELINDEX   29
#define ES_ORIGIN2_2    33
#define ES_ORIGIN2_0    34
#define ES_ORIGIN2_1    35
static void read_delta_entity(q3read_t *r, const q3huff_tree_t *tree, int *vals)
{
    int lc, i;

    memset(vals, 0, sizeof(int) * (sizeof(es_bits) / sizeof(es_bits[0])));
    if (read_bits(r, tree, 1))
        return;     // removed
    if (!read_bits(r, tree, 1))
        return;     // no change
    lc = read_bits(r, tree, 8);
    if (lc > (int)(sizeof(es_bits) / sizeof(es_bits[0]))) {
        r->bad = true;
        return;
    }
    for (i = 0; i < lc && !r->bad; i++) {
        if (!read_bits(r, tree, 1))
            continue;
        if (!es_bits[i]) {
            if (read_bits(r, tree, 1)) {
                float f;
                if (!read_bits(r, tree, 1)) {
                    f = (float)(read_bits(r, tree, FLOAT_INT_BITS) - (1 << (FLOAT_INT_BITS - 1)));
                    memcpy(&vals[i], &f, sizeof(f));
                } else {
                    vals[i] = read_bits(r, tree, 32);
                }
            }
        } else if (read_bits(r, tree, 1)) {
            vals[i] = read_bits(r, tree, es_bits[i]);
        }
    }
}

static float val_float(const int *vals, int i)
{
    float f;

    memcpy(&f, &vals[i], sizeof(f));
    return f;
}

/*
==============================================================================

ADAPTIVE HUFFMAN (huffman.c Huff_Compress): only "connect"'s userinfo is
packed with it - a tree that grows as it goes, from the not-yet-sent node

==============================================================================
*/

#define HMAX            256
#define NYT             HMAX
#define INTERNAL_NODE   (HMAX + 1)

typedef struct hnode_s {
    struct hnode_s  *left, *right, *parent;
    struct hnode_s  *next, *prev;
    struct hnode_s  **head;
    int             weight, symbol;
} hnode_t;

typedef struct {
    int             blocNode, blocPtrs;
    hnode_t         *tree, *lhead, *ltail;
    hnode_t         *loc[HMAX + 1];
    hnode_t         **freelist;
    hnode_t         nodeList[768];
    hnode_t         *nodePtrs[768];
    int             bloc;
} ahuff_t;

static void ah_add_bit(ahuff_t *h, int bit, unsigned char *fout)
{
    if (!(h->bloc & 7))
        fout[h->bloc >> 3] = 0;
    fout[h->bloc >> 3] |= (unsigned char)(bit << (h->bloc & 7));
    h->bloc++;
}

static hnode_t **ah_get_ppnode(ahuff_t *h)
{
    hnode_t **p;

    if (!h->freelist)
        return &h->nodePtrs[h->blocPtrs++];
    p = h->freelist;
    h->freelist = (hnode_t **)*p;
    return p;
}

static void ah_free_ppnode(ahuff_t *h, hnode_t **p)
{
    *p = (hnode_t *)h->freelist;
    h->freelist = p;
}

static void ah_swap(ahuff_t *h, hnode_t *n1, hnode_t *n2)
{
    hnode_t *p1 = n1->parent, *p2 = n2->parent;

    if (p1) {
        if (p1->left == n1)
            p1->left = n2;
        else
            p1->right = n2;
    } else {
        h->tree = n2;
    }
    if (p2) {
        if (p2->left == n2)
            p2->left = n1;
        else
            p2->right = n1;
    } else {
        h->tree = n1;
    }
    n1->parent = p2;
    n2->parent = p1;
}

static void ah_swaplist(hnode_t *n1, hnode_t *n2)
{
    hnode_t *p;

    p = n1->next;
    n1->next = n2->next;
    n2->next = p;
    p = n1->prev;
    n1->prev = n2->prev;
    n2->prev = p;
    if (n1->next == n1)
        n1->next = n2;
    if (n2->next == n2)
        n2->next = n1;
    if (n1->next)
        n1->next->prev = n1;
    if (n2->next)
        n2->next->prev = n2;
    if (n1->prev)
        n1->prev->next = n1;
    if (n2->prev)
        n2->prev->next = n2;
}

static void ah_increment(ahuff_t *h, hnode_t *node)
{
    hnode_t *lnode;

    if (!node)
        return;
    if (node->next && node->next->weight == node->weight) {
        lnode = *node->head;
        if (lnode != node->parent)
            ah_swap(h, lnode, node);
        ah_swaplist(lnode, node);
    }
    if (node->prev && node->prev->weight == node->weight) {
        *node->head = node->prev;
    } else {
        *node->head = NULL;
        ah_free_ppnode(h, node->head);
    }
    node->weight++;
    if (node->next && node->next->weight == node->weight) {
        node->head = node->next->head;
    } else {
        node->head = ah_get_ppnode(h);
        *node->head = node;
    }
    if (node->parent) {
        ah_increment(h, node->parent);
        if (node->prev == node->parent) {
            ah_swaplist(node, node->parent);
            if (*node->head == node)
                *node->head = node->parent;
        }
    }
}

static void ah_add_ref(ahuff_t *h, unsigned char ch)
{
    hnode_t *tnode, *tnode2;

    if (h->loc[ch]) {
        ah_increment(h, h->loc[ch]);
        return;
    }
    tnode = &h->nodeList[h->blocNode++];
    tnode2 = &h->nodeList[h->blocNode++];

    tnode2->symbol = INTERNAL_NODE;
    tnode2->weight = 1;
    tnode2->next = h->lhead->next;
    if (h->lhead->next) {
        h->lhead->next->prev = tnode2;
        if (h->lhead->next->weight == 1) {
            tnode2->head = h->lhead->next->head;
        } else {
            tnode2->head = ah_get_ppnode(h);
            *tnode2->head = tnode2;
        }
    } else {
        tnode2->head = ah_get_ppnode(h);
        *tnode2->head = tnode2;
    }
    h->lhead->next = tnode2;
    tnode2->prev = h->lhead;

    tnode->symbol = ch;
    tnode->weight = 1;
    tnode->next = h->lhead->next;
    if (h->lhead->next) {
        h->lhead->next->prev = tnode;
        if (h->lhead->next->weight == 1) {
            tnode->head = h->lhead->next->head;
        } else {
            tnode->head = ah_get_ppnode(h);
            *tnode->head = tnode2;
        }
    } else {
        tnode->head = ah_get_ppnode(h);
        *tnode->head = tnode;
    }
    h->lhead->next = tnode;
    tnode->prev = h->lhead;
    tnode->left = tnode->right = NULL;

    if (h->lhead->parent) {
        if (h->lhead->parent->left == h->lhead)
            h->lhead->parent->left = tnode2;
        else
            h->lhead->parent->right = tnode2;
    } else {
        h->tree = tnode2;
    }
    tnode2->right = tnode;
    tnode2->left = h->lhead;
    tnode2->parent = h->lhead->parent;
    h->lhead->parent = tnode->parent = tnode2;
    h->loc[ch] = tnode;
    ah_increment(h, tnode2->parent);
}

static void ah_send(ahuff_t *h, hnode_t *node, hnode_t *child, unsigned char *fout, int maxoffset)
{
    if (node->parent)
        ah_send(h, node->parent, node, fout, maxoffset);
    if (child) {
        if (h->bloc >= maxoffset) {
            h->bloc = maxoffset + 1;
            return;
        }
        ah_add_bit(h, node->right == child, fout);
    }
}

static void ah_transmit(ahuff_t *h, int ch, unsigned char *fout, int maxoffset)
{
    if (!h->loc[ch]) {
        ah_transmit(h, NYT, fout, maxoffset);
        for (int i = 7; i >= 0; i--)
            ah_add_bit(h, (ch >> i) & 1, fout);
    } else {
        ah_send(h, h->loc[ch], NULL, fout, maxoffset);
    }
}

// Huff_Compress: data[offset..len) packed in place; the new length
static int ah_compress(unsigned char *data, int len, int offset)
{
    static ahuff_t h;
    static unsigned char seq[65536];
    const int size = len - offset;

    if (size <= 0)
        return len;
    memset(&h, 0, sizeof(h));
    h.tree = h.lhead = h.loc[NYT] = &h.nodeList[h.blocNode++];
    h.tree->symbol = NYT;
    h.tree->weight = 0;
    h.lhead->next = h.lhead->prev = NULL;
    h.tree->parent = h.tree->left = h.tree->right = NULL;

    seq[0] = (unsigned char)(size >> 8);
    seq[1] = (unsigned char)(size & 0xff);
    h.bloc = 16;
    for (int i = 0; i < size; i++) {
        const int ch = data[offset + i];
        ah_transmit(&h, ch, seq, size << 3);
        ah_add_ref(&h, (unsigned char)ch);
    }
    h.bloc += 8;
    memcpy(data + offset, seq, h.bloc >> 3);
    return (h.bloc >> 3) + offset;
}

/*
==============================================================================

MD4 (RFC 1320) for files.c's pak checksums: Com_BlockChecksum is the four
words of a block's digest xored together

==============================================================================
*/

#define MD4_F(x, y, z) (((x) & (y)) | (~(x) & (z)))
#define MD4_G(x, y, z) (((x) & (y)) | ((x) & (z)) | ((y) & (z)))
#define MD4_H(x, y, z) ((x) ^ (y) ^ (z))
#define MD4_ROL(x, n)  (((x) << (n)) | ((x) >> (32 - (n))))

static void md4_block(unsigned st[4], const unsigned char *p)
{
    unsigned x[16], a = st[0], b = st[1], c = st[2], d = st[3];
    static const int r1[4] = { 3, 7, 11, 19 }, r2[4] = { 3, 5, 9, 13 }, r3[4] = { 3, 9, 11, 15 };
    static const int o3[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
    int i;

    for (i = 0; i < 16; i++)
        x[i] = p[i * 4] | (p[i * 4 + 1] << 8) | (p[i * 4 + 2] << 16) | ((unsigned)p[i * 4 + 3] << 24);
    for (i = 0; i < 16; i++) {
        unsigned t = a + MD4_F(b, c, d) + x[i];
        t = MD4_ROL(t, r1[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    for (i = 0; i < 16; i++) {
        const int k = (i & 3) * 4 + (i >> 2);
        unsigned t = a + MD4_G(b, c, d) + x[k] + 0x5A827999u;
        t = MD4_ROL(t, r2[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    for (i = 0; i < 16; i++) {
        unsigned t = a + MD4_H(b, c, d) + x[o3[i]] + 0x6ED9EBA1u;
        t = MD4_ROL(t, r3[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
}

static int block_checksum(const unsigned char *data, size_t len)
{
    unsigned st[4] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u };
    unsigned char tail[128];
    size_t i, rest;
    unsigned long long bits = (unsigned long long)len * 8;

    for (i = 0; i + 64 <= len; i += 64)
        md4_block(st, data + i);
    rest = len - i;
    memset(tail, 0, sizeof(tail));
    memcpy(tail, data + i, rest);
    tail[rest] = 0x80;
    rest = rest < 56 ? 64 : 128;
    for (i = 0; i < 8; i++)
        tail[rest - 8 + i] = (unsigned char)(bits >> (8 * i));
    md4_block(st, tail);
    if (rest == 128)
        md4_block(st, tail + 64);
    return (int)(st[0] ^ st[1] ^ st[2] ^ st[3]);
}

/*
==============================================================================

PAKS (files.c FS_LoadZipFile): a pak's checksum is its files' CRCs - each
with a size, in its central directory's order - through Com_BlockChecksum;
its pure checksum the same with the server's feed before them

==============================================================================
*/

static unsigned rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static unsigned rd32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }

bool Q3C_PakInfo(const unsigned char *tail, int len, q3c_pak_t *pak)
{
    int eocd = -1, i, pos, entries, n = 0;
    unsigned cd_size;

    memset(pak, 0, sizeof(*pak));
    for (i = len - 22; i >= 0 && i >= len - 22 - 65535; i--) {
        if (rd32(tail + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0)
        return false;
    entries = (int)rd16(tail + eocd + 10);
    cd_size = rd32(tail + eocd + 12);
    if (cd_size > (unsigned)eocd)
        return false;   // not all of the directory in the tail
    pak->crcs = malloc(sizeof(unsigned) * (entries + 1));
    if (!pak->crcs)
        return false;
    pos = eocd - (int)cd_size;
    for (i = 0; i < entries; i++) {
        unsigned name_len, extra_len, comment_len, usize, crc;
        char name[64];

        if (pos + 46 > eocd || rd32(tail + pos) != 0x02014b50)
            break;
        crc = rd32(tail + pos + 16);
        usize = rd32(tail + pos + 24);
        name_len = rd16(tail + pos + 28);
        extra_len = rd16(tail + pos + 30);
        comment_len = rd16(tail + pos + 32);
        if (usize > 0)
            pak->crcs[n++] = crc;
        if (name_len < sizeof(name)) {
            memcpy(name, tail + pos + 46, name_len);
            name[name_len] = 0;
            for (char *s = name; *s; s++)
                if (*s >= 'A' && *s <= 'Z')
                    *s += 'a' - 'A';
            if (!strcmp(name, "vm/cgame.qvm"))
                pak->has_cgame = true;
            if (!strcmp(name, "vm/ui.qvm"))
                pak->has_ui = true;
        }
        pos += 46 + name_len + extra_len + comment_len;
    }
    pak->crcs_count = n;
    pak->checksum = block_checksum((const unsigned char *)pak->crcs, sizeof(unsigned) * n);
    return i == entries;
}

void Q3C_FreePak(q3c_pak_t *pak)
{
    free(pak->crcs);
    memset(pak, 0, sizeof(*pak));
}

static int pak_pure_checksum(const q3c_pak_t *pak, int feed)
{
    unsigned *longs = malloc(sizeof(unsigned) * (pak->crcs_count + 1));
    int sum;

    if (!longs)
        return 0;
    longs[0] = (unsigned)feed;
    memcpy(longs + 1, pak->crcs, sizeof(unsigned) * pak->crcs_count);
    sum = block_checksum((const unsigned char *)longs, sizeof(unsigned) * (pak->crcs_count + 1));
    free(longs);
    return sum;
}

/*
==============================================================================

INFO STRINGS

==============================================================================
*/

const char *Q3C_InfoValue(const char *info, const char *key, char *out, int size)
{
    const size_t keylen = strlen(key);
    const char *p = info;

    out[0] = 0;
    while (p && *p == '\\') {
        const char *k = p + 1, *v = strchr(k, '\\'), *e;
        if (!v)
            break;
        e = strchr(v + 1, '\\');
        if (!e)
            e = v + 1 + strlen(v + 1);
        if ((size_t)(v - k) == keylen && !strncmp(k, key, keylen)) {
            int n = (int)(e - (v + 1));
            if (n > size - 1)
                n = size - 1;
            memcpy(out, v + 1, n);
            out[n] = 0;
            break;
        }
        p = e;
    }
    return out;
}

static void info_set(char *info, int size, const char *key, const char *value)
{
    char out[Q3C_MAX_STRING], k[Q3C_MAX_STRING], v[Q3C_MAX_STRING];
    const char *p = info;

    out[0] = 0;
    while (*p == '\\') {
        const char *ks = p + 1, *vs = strchr(ks, '\\'), *e;
        if (!vs)
            break;
        e = strchr(vs + 1, '\\');
        if (!e)
            e = vs + 1 + strlen(vs + 1);
        snprintf(k, sizeof(k), "%.*s", (int)(vs - ks), ks);
        snprintf(v, sizeof(v), "%.*s", (int)(e - (vs + 1)), vs + 1);
        if (strcmp(k, key) && strlen(out) + strlen(k) + strlen(v) + 3 < sizeof(out)) {
            strcat(out, "\\");
            strcat(out, k);
            strcat(out, "\\");
            strcat(out, v);
        }
        p = e;
    }
    snprintf(info, size, "%s\\%s\\%s", out, key, value);
}

/*
==============================================================================

THE CONNECTION

==============================================================================
*/

static void drop(q3client_t *c, const char *reason)
{
    if (c->state == Q3C_DISCONNECTED)
        return;
    snprintf(c->reason, sizeof(c->reason), "%s", reason);
    c->state = Q3C_DISCONNECTED;
}

static void send_oob(q3client_t *c, const char *text)
{
    unsigned char buf[Q3C_MAX_STRING + 16];
    const int n = (int)strlen(text);

    memset(buf, 0xff, 4);
    memcpy(buf + 4, text, n);
    c->send(c->ctx, buf, n + 4);
}

void Q3C_Init(q3client_t *c, void (*send)(void *ctx, const unsigned char *data, int len), void *ctx)
{
    static q3huff_tree_t tree;
    static bool built;

    memset(c, 0, sizeof(*c));
    c->send = send;
    c->ctx = ctx;
    if (!built) {
        Q3Huff_Build(&tree);
        built = true;
    }
    c->huff = &tree;
}

void Q3C_Free(q3client_t *c)
{
    int i;

    for (i = 0; i < Q3C_MAX_CONFIGSTRINGS; i++) {
        free(c->configstrings[i]);
        c->configstrings[i] = NULL;
    }
    for (i = 0; i < Q3C_QUEUE; i++) {
        free(c->queue[i].data);
        c->queue[i].data = NULL;
    }
    c->queue_count = 0;
    Q3C_EndDownload(c);
}

void Q3C_BeginDownload(q3client_t *c, const char *remote)
{
    char cmd[Q3C_MAX_STRING];

    Q3C_EndDownload(c);
    c->dl_active = true;
    snprintf(cmd, sizeof(cmd), "download %s", remote);
    Q3C_AddCommand(c, cmd);
}

void Q3C_EndDownload(q3client_t *c)
{
    free(c->dl_data);
    c->dl_data = NULL;
    c->dl_cap = c->dl_size = c->dl_count = c->dl_block = 0;
    c->dl_active = c->dl_done = false;
    c->dl_error[0] = 0;
}

// a block of the download: kept, and acknowledged; none: it is whole
static void download_block(q3client_t *c, int block, const unsigned char *data, int size)
{
    char cmd[32];

    if ((c->dl_block & 0xffff) != block)
        return;     // not the one wanted next: the server sends it again
    if (size) {
        if (c->dl_count + size > Q3C_MAX_DOWNLOAD) {
            snprintf(c->dl_error, sizeof(c->dl_error), "the file is over %d MB", Q3C_MAX_DOWNLOAD >> 20);
            c->dl_active = false;
            Q3C_AddCommand(c, "stopdl");
            return;
        }
        if (c->dl_count + size > c->dl_cap) {
            int cap = c->dl_cap ? c->dl_cap * 2 : 1 << 20;
            unsigned char *grown;
            while (cap < c->dl_count + size)
                cap *= 2;
            grown = realloc(c->dl_data, cap);
            if (!grown) {
                snprintf(c->dl_error, sizeof(c->dl_error), "out of memory");
                c->dl_active = false;
                Q3C_AddCommand(c, "stopdl");
                return;
            }
            c->dl_data = grown;
            c->dl_cap = cap;
        }
        memcpy(c->dl_data + c->dl_count, data, size);
        c->dl_count += size;
    }
    snprintf(cmd, sizeof(cmd), "nextdl %d", c->dl_block);
    Q3C_AddCommand(c, cmd);
    c->dl_block++;
    if (!size) {
        c->dl_active = false;   // a zero length block: the end
        c->dl_done = true;
    }
}

static void send_challenge(q3client_t *c, int now)
{
    char text[64];

    snprintf(text, sizeof(text), "getchallenge %d Quake3Arena", c->client_challenge);
    send_oob(c, text);
    c->connect_time = now;
    c->connect_count++;
}

static void send_connect(q3client_t *c, int now)
{
    char info[Q3C_MAX_STRING], num[32];
    unsigned char buf[Q3C_MAX_STRING * 2];
    int len;

    snprintf(info, sizeof(info), "%s", c->userinfo);
    snprintf(num, sizeof(num), "%d", Q3C_PROTOCOL);
    info_set(info, sizeof(info), "protocol", num);
    snprintf(num, sizeof(num), "%d", c->qport);
    info_set(info, sizeof(info), "qport", num);
    snprintf(num, sizeof(num), "%d", c->challenge);
    info_set(info, sizeof(info), "challenge", num);

    memset(buf, 0xff, 4);
    len = 4 + snprintf((char *)buf + 4, sizeof(buf) - 4, "connect \"%s\"", info);
    len = ah_compress(buf, len, 12);    // NET_OutOfBandData
    c->send(c->ctx, buf, len);
    c->connect_time = now;
    c->connect_count++;
}

void Q3C_Connect(q3client_t *c, const char *userinfo, int qport, int now)
{
    Q3C_Free(c);
    snprintf(c->userinfo, sizeof(c->userinfo), "%s", userinfo);
    c->qport = qport & 0xffff;
    c->client_challenge = ((rand() << 16) ^ rand() ^ now) & 0x7fffffff;
    c->reason[0] = 0;
    c->state = Q3C_CHALLENGING;
    c->connect_count = 0;
    c->outgoing_sequence = 1;
    c->incoming_sequence = 0;
    c->fragment_length = 0;
    c->reliable_sequence = c->reliable_acknowledge = 0;
    c->server_command_sequence = 0;
    c->server_message_sequence = 0;
    memset(c->reliable_commands, 0, sizeof(c->reliable_commands));
    memset(c->server_commands, 0, sizeof(c->server_commands));
    c->server_id = c->checksum_feed = 0;
    c->client_num = -1;
    c->gamestate_message = -1;
    c->snap_valid = false;
    c->snap_ps_valid = false;
    c->snap_count = 0;
    memset(c->ps_backup_msg, 0xff, sizeof(c->ps_backup_msg));
    c->snap_server_time = c->snap_received = c->last_heard = 0;
    c->cmd_number = 0;
    memset(c->packet_cmd, 0, sizeof(c->packet_cmd));
    c->queue_head = c->queue_count = 0;
    c->last_packet_time = now;
    send_challenge(c, now);
}

// the scrambling of an outgoing message (cl_net_chan.c CL_Netchan_Encode)
static void encode(q3client_t *c, unsigned char *data, int len)
{
    const unsigned char *s = (const unsigned char *)c->server_commands[c->server_command_sequence & (Q3C_MAX_RELIABLE - 1)];
    unsigned char key = (unsigned char)(c->challenge ^ c->server_id ^ c->server_message_sequence);
    int i, index = 0;

    for (i = 12; i < len; i++) {
        if (!s[index])
            index = 0;
        if (s[index] > 127 || s[index] == '%')
            key ^= (unsigned char)('.' << (i & 1));
        else
            key ^= (unsigned char)(s[index] << (i & 1));
        index++;
        data[i] ^= key;
    }
}

// MSG_HashKey
static int hash_key(const char *s, int maxlen)
{
    int hash = 0, i;

    for (i = 0; i < maxlen && s[i]; i++) {
        if ((s[i] & 0x80) || s[i] == '%')
            hash += '.' * (119 + i);
        else
            hash += s[i] * (119 + i);
    }
    return hash ^ (hash >> 10) ^ (hash >> 20);
}

static void write_delta_key(q3msg_t *m, int key, int oldv, int newv, int bits)
{
    if (oldv == newv) {
        write_bits(m, 0, 1);
        return;
    }
    write_bits(m, 1, 1);
    write_bits(m, newv ^ key, bits);
}

// MSG_WriteDeltaUsercmdKey
static void write_cmd(q3msg_t *m, int key, const q3usercmd_t *from, const q3usercmd_t *to)
{
    if (to->serverTime - from->serverTime < 256) {
        write_bits(m, 1, 1);
        write_bits(m, to->serverTime - from->serverTime, 8);
    } else {
        write_bits(m, 0, 1);
        write_bits(m, to->serverTime, 32);
    }
    if (from->angles[0] == to->angles[0] && from->angles[1] == to->angles[1] &&
        from->angles[2] == to->angles[2] && from->forwardmove == to->forwardmove &&
        from->rightmove == to->rightmove && from->upmove == to->upmove &&
        from->buttons == to->buttons && from->weapon == to->weapon) {
        write_bits(m, 0, 1);
        return;
    }
    key ^= to->serverTime;
    write_bits(m, 1, 1);
    write_delta_key(m, key, from->angles[0], to->angles[0], 16);
    write_delta_key(m, key, from->angles[1], to->angles[1], 16);
    write_delta_key(m, key, from->angles[2], to->angles[2], 16);
    write_delta_key(m, key, from->forwardmove, to->forwardmove, 8);
    write_delta_key(m, key, from->rightmove, to->rightmove, 8);
    write_delta_key(m, key, from->upmove, to->upmove, 8);
    write_delta_key(m, key, from->buttons, to->buttons, 16);
    write_delta_key(m, key, from->weapon, to->weapon, 8);
}

/*
CL_WritePacket: the acknowledges, the client commands the server hasn't
acknowledged, the usercmds since the packet before last (no delta: the
server sends each snapshot whole, which a lost packet can't break), EOF -
scrambled from its 13th byte and sent in the netchan.
*/
void Q3C_SendPacket(q3client_t *c, int now)
{
    unsigned char data[Q3C_MAX_MSGLEN], packet[Q3C_MAX_MSGLEN + 8];
    q3msg_t m = { data, sizeof(data), 0, 0, false };
    q3usercmd_t nullcmd;
    const q3usercmd_t *old = &nullcmd;
    int i, count;

    if (c->state < Q3C_CONNECTED)
        return;
    memset(&nullcmd, 0, sizeof(nullcmd));

    write_long(&m, c->server_id);
    write_long(&m, c->server_message_sequence);
    write_long(&m, c->server_command_sequence);
    for (i = c->reliable_acknowledge + 1; i <= c->reliable_sequence; i++) {
        write_byte(&m, clc_clientCommand);
        write_long(&m, i);
        write_string(&m, c->reliable_commands[i & (Q3C_MAX_RELIABLE - 1)]);
    }

    count = c->cmd_number - c->packet_cmd[(c->outgoing_sequence - 2) & 31];
    if (count > MAX_PACKET_USERCMDS)
        count = MAX_PACKET_USERCMDS;
    if (count > c->cmd_number)
        count = c->cmd_number;
    if (count >= 1 && c->state >= Q3C_PRIMED) {
        const int key = c->checksum_feed ^ c->server_message_sequence ^
                        hash_key(c->server_commands[c->server_command_sequence & (Q3C_MAX_RELIABLE - 1)], 32);
        write_byte(&m, clc_moveNoDelta);
        write_byte(&m, count);
        for (i = 0; i < count; i++) {
            const q3usercmd_t *cmd = &c->cmds[(c->cmd_number - count + i + 1) & (Q3C_CMD_BACKUP - 1)];
            write_cmd(&m, key, old, cmd);
            old = cmd;
        }
    }
    c->packet_cmd[c->outgoing_sequence & 31] = c->cmd_number;
    write_byte(&m, clc_EOF);
    if (m.overflow || m.cursize > FRAGMENT_SIZE)
        return;     // (a client's packet is never this big)

    encode(c, data, m.cursize);

    // Netchan_Transmit: the sequence, the qport, the message
    packet[0] = (unsigned char)c->outgoing_sequence;
    packet[1] = (unsigned char)(c->outgoing_sequence >> 8);
    packet[2] = (unsigned char)(c->outgoing_sequence >> 16);
    packet[3] = (unsigned char)(c->outgoing_sequence >> 24);
    packet[4] = (unsigned char)c->qport;
    packet[5] = (unsigned char)(c->qport >> 8);
    memcpy(packet + 6, data, m.cursize);
    c->outgoing_sequence++;
    c->send(c->ctx, packet, m.cursize + 6);
    c->last_packet_time = now;
}

void Q3C_AddCommand(q3client_t *c, const char *cmd)
{
    if (c->reliable_sequence - c->reliable_acknowledge >= Q3C_MAX_RELIABLE)
        return;     // the server isn't taking them: it will drop us anyway
    c->reliable_sequence++;
    snprintf(c->reliable_commands[c->reliable_sequence & (Q3C_MAX_RELIABLE - 1)], Q3C_MAX_STRING, "%s", cmd);
}

int Q3C_ServerTime(const q3client_t *c, int now)
{
    if (!c->snap_received)
        return c->snap_server_time;
    return c->snap_server_time + (now - c->snap_received);
}

void Q3C_AddCmd(q3client_t *c, const q3usercmd_t *cmd, int now)
{
    q3usercmd_t *slot;
    int time;

    if (c->state < Q3C_PRIMED)
        return;
    slot = &c->cmds[++c->cmd_number & (Q3C_CMD_BACKUP - 1)];
    *slot = *cmd;
    // each after the one before, in the server's time
    time = cmd->serverTime ? cmd->serverTime : Q3C_ServerTime(c, now);
    if (c->cmd_number > 1) {
        const int last = c->cmds[(c->cmd_number - 1) & (Q3C_CMD_BACKUP - 1)].serverTime;
        if (time <= last)
            time = last + 1;
    }
    slot->serverTime = time;
}

void Q3C_SendCmd(q3client_t *c, const q3usercmd_t *cmd, int now)
{
    if (c->state < Q3C_PRIMED)
        return;
    Q3C_AddCmd(c, cmd, now);
    Q3C_SendPacket(c, now);
}

void Q3C_Disconnect(q3client_t *c)
{
    if (c->state >= Q3C_CONNECTED) {
        Q3C_AddCommand(c, "disconnect");
        for (int i = 0; i < 3; i++)
            Q3C_SendPacket(c, c->last_packet_time);
    }
    drop(c, "disconnected");
}

void Q3C_Frame(q3client_t *c, int now)
{
    switch (c->state) {
    case Q3C_CHALLENGING:
    case Q3C_CONNECTING:
        if (now - c->connect_time < RETRANSMIT_MSEC)
            break;
        if (c->connect_count >= MAX_CONNECT_TRIES) {
            drop(c, "the server didn't answer");
            break;
        }
        if (c->state == Q3C_CHALLENGING)
            send_challenge(c, now);
        else
            send_connect(c, now);
        break;
    case Q3C_CONNECTED:
    case Q3C_PRIMED:
        // until in the game: a packet a second, the acknowledges (the
        // server sends the gamestate on the first, CL_ReadyToSendPacket) -
        // one every 16 ms while a download comes, its blocks acknowledged
        if (now - c->last_packet_time >= (c->dl_active ? 16 : 1000))
            Q3C_SendPacket(c, now);
        // fall through
    case Q3C_ACTIVE:
        if (c->dl_active && c->state == Q3C_ACTIVE && now - c->last_packet_time >= 16)
            Q3C_SendPacket(c, now);
        if (c->last_heard && now - c->last_heard > SERVER_TIMEOUT_MSEC)
            drop(c, "the server stopped answering");
        break;
    default:
        break;
    }
}

const char *Q3C_ConfigString(const q3client_t *c, int index)
{
    if (index < 0 || index >= Q3C_MAX_CONFIGSTRINGS || !c->configstrings[index])
        return "";
    return c->configstrings[index];
}

static void set_configstring(q3client_t *c, int index, const char *s)
{
    char value[64];
    size_t n;

    if (index < 0 || index >= Q3C_MAX_CONFIGSTRINGS)
        return;
    free(c->configstrings[index]);
    n = strlen(s) + 1;
    c->configstrings[index] = malloc(n);
    if (c->configstrings[index])
        memcpy(c->configstrings[index], s, n);
    if (index == 1)     // CS_SYSTEMINFO: the server's id this map
        c->server_id = atoi(Q3C_InfoValue(s, "sv_serverid", value, sizeof(value)));
}

// a "cs"/"bcs" server command (CL_GetServerCommand): the configstring it changes
static void server_command(q3client_t *c, const char *s)
{
    static char big[Q3C_MAX_STRING * 8];
    char word[16];
    const char *p = s, *q;
    int index, n = 0;

    while (*p && *p != ' ' && n < (int)sizeof(word) - 1)
        word[n++] = *p++;
    word[n] = 0;
    while (*p == ' ')
        p++;
    index = atoi(p);
    while (*p && *p != ' ')
        p++;
    while (*p == ' ')
        p++;
    if (*p == '"')
        p++;
    q = p + strlen(p);
    if (q > p && q[-1] == '"' && strcmp(word, "bcs0") && strcmp(word, "bcs1"))
        q--;
    if (!strcmp(word, "cs")) {
        char v[Q3C_MAX_STRING];
        snprintf(v, sizeof(v), "%.*s", (int)(q - p), p);
        set_configstring(c, index, v);
    } else if (!strcmp(word, "bcs0")) {
        snprintf(big, sizeof(big), "%.*s", (int)(q - p), p);
    } else if (!strcmp(word, "bcs1")) {
        const size_t len = strlen(big);
        snprintf(big + len, sizeof(big) - len, "%.*s", (int)(q - p), p);
    } else if (!strcmp(word, "bcs2")) {
        const size_t len = strlen(big);
        snprintf(big + len, sizeof(big) - len, "%.*s", (int)(q - p), p);
        set_configstring(c, index, big);
    } else if (!strcmp(word, "disconnect")) {
        char reason[256];
        snprintf(reason, sizeof(reason), "the server dropped us: %s", *s ? s + strlen("disconnect") : "");
        drop(c, reason);
    }
}

static void parse_gamestate(q3client_t *c, q3read_t *r)
{
    const q3huff_tree_t *tree = c->huff;
    char s[Q3C_MAX_STRING * 8];
    int i;

    for (i = 0; i < Q3C_MAX_CONFIGSTRINGS; i++) {
        free(c->configstrings[i]);
        c->configstrings[i] = NULL;
    }
    c->num_triggers = 0;
    c->server_command_sequence = read_bits(r, tree, 32);
    for (;;) {
        const int cmd = read_bits(r, tree, 8);
        if (r->bad || cmd == svc_EOF)
            break;
        if (cmd == svc_configstring) {
            const int index = read_bits(r, tree, 16);
            read_string(r, tree, s, sizeof(s));
            set_configstring(c, index, s);
        } else if (cmd == svc_baseline) {
            // each one; the jump pads and teleporters kept (q3c_trigger_t)
            int vals[sizeof(es_bits) / sizeof(es_bits[0])];
            const int number = read_bits(r, tree, GENTITYNUM_BITS);

            read_delta_entity(r, tree, vals);
            if ((vals[ES_ETYPE] == Q3C_ET_PUSH_TRIGGER || vals[ES_ETYPE] == Q3C_ET_TELEPORT_TRIGGER) &&
                vals[ES_MODELINDEX] > 0 && c->num_triggers < Q3C_MAX_TRIGGERS) {
                q3c_trigger_t *t = &c->triggers[c->num_triggers++];
                t->number = number;
                t->type = vals[ES_ETYPE];
                t->model = vals[ES_MODELINDEX];
                t->push[0] = val_float(vals, ES_ORIGIN2_0);
                t->push[1] = val_float(vals, ES_ORIGIN2_1);
                t->push[2] = val_float(vals, ES_ORIGIN2_2);
            }
        } else {
            r->bad = true;
            break;
        }
    }
    c->client_num = read_bits(r, tree, 32);
    c->checksum_feed = read_bits(r, tree, 32);
    c->gamestate_message = c->server_message_sequence;
    c->snap_valid = false;
    if (!r->bad && c->state < Q3C_PRIMED)
        c->state = Q3C_PRIMED;
}

// what the client must know of a message (CL_ParseServerMessage)
static void parse_message(q3client_t *c, const unsigned char *data, int len, int now)
{
    const q3huff_tree_t *tree = c->huff;
    q3read_t r = { data, len, 0, false };
    char s[Q3C_MAX_STRING];
    int ack;

    ack = read_bits(&r, tree, 32);
    if (ack < c->reliable_sequence - Q3C_MAX_RELIABLE)
        ack = c->reliable_sequence;
    c->reliable_acknowledge = ack;

    while (!r.bad && r.bit < len * 8) {
        const int cmd = read_bits(&r, tree, 8);
        if (r.bad || cmd == svc_EOF)
            break;
        switch (cmd) {
        case svc_nop:
            break;
        case svc_serverCommand: {
            const int seq = read_bits(&r, tree, 32);
            read_string(&r, tree, s, sizeof(s));
            if (r.bad || c->server_command_sequence >= seq)
                break;
            c->server_command_sequence = seq;
            snprintf(c->server_commands[seq & (Q3C_MAX_RELIABLE - 1)], Q3C_MAX_STRING, "%s", s);
            server_command(c, s);
            break;
        }
        case svc_gamestate:
            parse_gamestate(c, &r);
            return;
        case svc_snapshot: {
            // CL_ParseSnapshot: the time, the delta, the flags, the areas,
            // then our player (kept by message number, for a delta from it)
            const int time = read_bits(&r, tree, 32);
            const int delta = read_bits(&r, tree, 8);
            const q3c_ps_t *from = NULL;
            q3c_ps_t ps;
            int len, slot;

            read_bits(&r, tree, 8);     // snapFlags
            len = read_bits(&r, tree, 8);
            for (int i = 0; i < len; i++)
                read_bits(&r, tree, 8);     // the area mask
            bool lost = false;

            if (delta) {
                const int base = c->server_message_sequence - delta;
                slot = base & (Q3C_PS_BACKUP - 1);
                if (c->ps_backup_msg[slot] != base)
                    lost = true;    // its base is lost: read for its length only
                else
                    from = &c->ps_backup[slot];
            }
            read_playerstate(&r, tree, from, &ps);
            // the entities, read for their length (the reader's): a 1.32
            // server writes a download's block after them
            for (;;) {
                int vals[sizeof(es_bits) / sizeof(es_bits[0])];
                const int num = read_bits(&r, tree, GENTITYNUM_BITS);
                if (r.bad || num == (1 << GENTITYNUM_BITS) - 1)
                    break;
                read_delta_entity(&r, tree, vals);
            }
            if (r.bad)
                return;
            if (lost)
                break;
            slot = c->server_message_sequence & (Q3C_PS_BACKUP - 1);
            c->ps_backup[slot] = ps;
            c->ps_backup_msg[slot] = c->server_message_sequence;
            c->snap_server_time = time;
            c->snap_received = now;
            c->snap_message = c->server_message_sequence;
            c->snap_valid = true;
            c->snap_ps = ps;
            c->snap_ps_valid = true;
            c->snap_count++;
            if (c->state == Q3C_PRIMED)
                c->state = Q3C_ACTIVE;
            break;
        }
        case svc_download: {
            // CL_ParseDownload: the block, the size first in block 0 (or a
            // refusal: a negative size and why), the bytes
            static unsigned char data[Q3C_MAX_MSGLEN];
            const int block = read_bits(&r, tree, 16) & 0xffff;
            int size;

            if (!block && !c->dl_block) {
                c->dl_size = read_bits(&r, tree, 32);
                if (c->dl_size < 0) {
                    read_string(&r, tree, c->dl_error, sizeof(c->dl_error));
                    if (!c->dl_error[0])
                        snprintf(c->dl_error, sizeof(c->dl_error), "the server refused");
                    c->dl_active = false;
                    return;
                }
            }
            size = (short)read_bits(&r, tree, 16);
            if (size < 0 || size > (int)sizeof(data)) {
                r.bad = true;
                return;
            }
            for (int i = 0; i < size; i++)
                data[i] = (unsigned char)read_bits(&r, tree, 8);
            if (r.bad)
                return;
            if (c->dl_active)
                download_block(c, block, data, size);
            else if (!c->dl_done)
                Q3C_AddCommand(c, "stopdl");    // nothing was asked for
            break;
        }
        default:
            return;     // voip: not ours
        }
    }
}

static void queue_message(q3client_t *c, int seq, const unsigned char *data, int len)
{
    q3c_message_t *m;

    if (c->queue_count == Q3C_QUEUE) {
        // the reader is behind: the oldest goes (snapshots are whole)
        Q3C_PopMessage(c);
    }
    m = &c->queue[(c->queue_head + c->queue_count) % Q3C_QUEUE];
    free(m->data);
    m->data = malloc(len);
    if (!m->data)
        return;
    memcpy(m->data, data, len);
    m->len = len;
    m->seq = seq;
    c->queue_count++;
}

const q3c_message_t *Q3C_PeekMessage(const q3client_t *c)
{
    return c->queue_count ? &c->queue[c->queue_head] : NULL;
}

void Q3C_PopMessage(q3client_t *c)
{
    if (!c->queue_count)
        return;
    free(c->queue[c->queue_head].data);
    c->queue[c->queue_head].data = NULL;
    c->queue_head = (c->queue_head + 1) % Q3C_QUEUE;
    c->queue_count--;
}

static void oob_packet(q3client_t *c, const unsigned char *data, int len, int now)
{
    char text[Q3C_MAX_STRING];
    int n = len - 4;

    if (n <= 0)
        return;
    if (n > (int)sizeof(text) - 1)
        n = sizeof(text) - 1;
    memcpy(text, data + 4, n);
    text[n] = 0;

    if (!strncmp(text, "challengeResponse", 17)) {
        if (c->state != Q3C_CHALLENGING)
            return;
        c->challenge = atoi(text + 17);
        c->state = Q3C_CONNECTING;
        c->connect_count = 0;
        send_connect(c, now);
    } else if (!strncmp(text, "connectResponse", 15)) {
        if (c->state != Q3C_CONNECTING)
            return;
        c->state = Q3C_CONNECTED;
        c->last_packet_time = now - 1000;
        c->last_heard = now;
        Q3C_SendPacket(c, now);     // the gamestate comes back
    } else if (!strncmp(text, "print", 5)) {
        // a refusal while connecting: "Server is full.", "Invalid password", ...
        if (c->state == Q3C_CHALLENGING || c->state == Q3C_CONNECTING) {
            char *t = text + 5;
            while (*t == '\n' || *t == ' ')
                t++;
            for (char *e = t + strlen(t); e > t && (e[-1] == '\n' || e[-1] == ' '); )
                *--e = 0;
            drop(c, *t ? t : "the server refused");
        }
    } else if (!strncmp(text, "disconnect", 10)) {
        if (c->state >= Q3C_CONNECTED)
            drop(c, "the server dropped us");
    }
}

/*
A packet from the server: out of band in the handshake, else the netchan
(Netchan_Process: in order, fragments put back together), unscrambled
(CL_Netchan_Decode), read for what the client must know, and queued.
*/
void Q3C_Packet(q3client_t *c, const unsigned char *data, int len, int now)
{
    static unsigned char full[Q3C_MAX_MSGLEN + 4];
    unsigned seq;
    bool fragmented;
    const unsigned char *payload;
    int plen;

    if (len < 4 || c->state == Q3C_DISCONNECTED)
        return;
    if (rd32(data) == 0xffffffffu) {
        oob_packet(c, data, len, now);
        return;
    }
    if (c->state < Q3C_CONNECTED)
        return;

    seq = rd32(data);
    fragmented = (seq & FRAGMENT_BIT) != 0;
    seq &= ~FRAGMENT_BIT;
    payload = data + 4;
    plen = len - 4;
    if ((int)seq <= c->incoming_sequence)
        return;     // late or a duplicate

    if (fragmented) {
        int start, flen;

        if (plen < 4)
            return;
        start = (int)rd16(payload);
        flen = (int)rd16(payload + 2);
        payload += 4;
        plen -= 4;
        if ((int)seq != c->fragment_sequence) {
            c->fragment_sequence = (int)seq;
            c->fragment_length = 0;
        }
        if (start != c->fragment_length || flen < 0 || flen > plen ||
            c->fragment_length + flen > Q3C_MAX_MSGLEN)
            return;     // one lost: the server sends the message again
        memcpy(c->fragment_buffer + c->fragment_length, payload, flen);
        c->fragment_length += flen;
        if (flen == FRAGMENT_SIZE)
            return;     // more to come
        payload = c->fragment_buffer;
        plen = c->fragment_length;
        c->fragment_length = 0;
    }
    c->incoming_sequence = (int)seq;
    c->server_message_sequence = (int)seq;
    c->last_heard = now;

    // unscramble: from the payload's fifth byte, keyed by the challenge, the
    // sequence and our command the server last acknowledged
    memcpy(full, payload, plen);
    {
        q3read_t r = { full, plen, 0, false };
        const int ack = read_bits(&r, c->huff, 32);
        const unsigned char *s = (const unsigned char *)c->reliable_commands[ack & (Q3C_MAX_RELIABLE - 1)];
        unsigned char key = (unsigned char)(c->challenge ^ (int)seq);
        int i, index = 0;

        for (i = 4; i < plen; i++) {
            const int pos = i + 4;  // the byte's place in the packet: its parity keys
            if (!s[index])
                index = 0;
            if (s[index] > 127 || s[index] == '%')
                key ^= (unsigned char)('.' << (pos & 1));
            else
                key ^= (unsigned char)(s[index] << (pos & 1));
            index++;
            full[i] ^= key;
        }
    }

    parse_message(c, full, plen, now);
    queue_message(c, (int)seq, full, plen);
}

/*
The "cp" a pure server wants (CL_SendPureChecksums, FS_ReferencedPakPureChecksums):
the pure checksums of the paks the server's cgame and ui are in - the last
of the paks it has holding them, as its search finds them - then "@", every
pak both have, and their count folded into the feed. False: the server is
pure and we haven't its cgame's pak (a mod's): -1; it isn't pure at all: 0.
*/
int Q3C_PurePaks(q3client_t *c, const q3c_pak_t *paks, int count)
{
    char sys_paks[Q3C_MAX_STRING * 8], cmd[Q3C_MAX_STRING * 4], num[32];
    const char *sys = Q3C_ConfigString(c, 1);
    int cgame = -1, ui = -1, i, sum, n = 0;
    bool common[Q3C_MAX_PAKS] = { false };

    if (atoi(Q3C_InfoValue(sys, "sv_pure", num, sizeof(num))) == 0)
        return 0;
    Q3C_InfoValue(sys, "sv_paks", sys_paks, sizeof(sys_paks));
    // no list: a server with hundreds of map paks can't fit it in its
    // systeminfo (BIG_INFO_STRING), and leaves it out - the A51 servers,
    // Matt 2026-12-08. A Quake III client then goes by its own paks
    // (FS_PureServerSetLoadedPaks with none), which the server checks
    // against its own copies: ours are id's, as theirs are
    if (!sys_paks[0]) {
        for (i = 0; i < count && i < Q3C_MAX_PAKS; i++)
            common[i] = true;
    }
    for (i = 0; i < count && i < Q3C_MAX_PAKS && sys_paks[0]; i++) {
        const char *p = sys_paks;
        while (*p) {
            while (*p == ' ')
                p++;
            if (*p && atoi(p) == paks[i].checksum) {
                common[i] = true;
                break;
            }
            while (*p && *p != ' ')
                p++;
        }
    }
    for (i = count - 1; i >= 0; i--) {
        if (i < Q3C_MAX_PAKS && common[i] && paks[i].has_cgame && cgame < 0)
            cgame = i;
        if (i < Q3C_MAX_PAKS && common[i] && paks[i].has_ui && ui < 0)
            ui = i;
    }
    if (cgame < 0 || ui < 0)
        return -1;

    snprintf(cmd, sizeof(cmd), "cp %d %d %d @", c->server_id,
             pak_pure_checksum(&paks[cgame], c->checksum_feed), pak_pure_checksum(&paks[ui], c->checksum_feed));
    sum = c->checksum_feed;
    for (i = 0; i < count && i < Q3C_MAX_PAKS; i++) {
        if (!common[i])
            continue;
        const int pure = pak_pure_checksum(&paks[i], c->checksum_feed);
        const size_t l = strlen(cmd);
        snprintf(cmd + l, sizeof(cmd) - l, " %d", pure);
        sum ^= pure;
        n++;
    }
    sum ^= n;
    {
        const size_t l = strlen(cmd);
        snprintf(cmd + l, sizeof(cmd) - l, " %d", sum);
    }
    Q3C_AddCommand(c, cmd);
    return 1;
}
