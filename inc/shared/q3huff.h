/*
Copyright (C) 1999-2005 Id Software, Inc.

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
QUAKE III'S MESSAGE HUFFMAN CODE (protocol 66 and later: 1.29-1.32 demos, as
baseq3 pak6/pak8's demos/four.dm_66 / four.dm_68).

From protocol 66 every message is a bit stream, least significant bit first,
in which a read of n bits takes n & 7 bits as they are and then each whole
byte as a Huffman code (ioq3 qcommon/msg.c MSG_ReadBits). The code is fixed:
ioq3's adaptive tree (qcommon/huffman.c) fed msg.c's msg_hData frequencies
once at start-up (MSG_initHuffman). This is that tree, worked out once
offline by a straight port of huffman.c (Claude's session scratchpad,
2026-12-08: huff.py), as each symbol's code - its bits in the order they are
read from the root, the first in bit 0 (1 = right). Symbol 256 is the NYT
node, which a message never holds. A demo the table decodes is read to its
end marker, every snapshot's delta found (q3parse68.py on four.dm_68).

Shared by the engine (server/commands.c SV_Q3Demo_f: the map name) and the
game (baseq2 g_q3demo.c).
*/

#ifndef Q3HUFF_H
#define Q3HUFF_H

#define Q3HUFF_SYMBOLS  257

static const struct {
    unsigned char   len;
    unsigned short  bits;
} q3huff_codes[Q3HUFF_SYMBOLS] = {
    { 2,0x002}, { 5,0x01b}, { 7,0x048}, { 7,0x06c}, { 8,0x0a1}, { 8,0x011}, { 7,0x010}, { 6,0x03f},
    { 5,0x015}, { 7,0x034}, { 7,0x069}, { 7,0x00b}, { 7,0x013}, { 6,0x02d}, { 8,0x039}, { 9,0x0ac},
    { 7,0x025}, { 9,0x058}, { 9,0x1f0}, { 9,0x1f8}, {10,0x1dd}, {10,0x3f3}, {10,0x22b}, {10,0x323},
    { 9,0x0f4}, {10,0x18d}, {10,0x0ab}, {10,0x363}, {10,0x1eb}, { 8,0x043}, { 9,0x04f}, { 8,0x0d4},
    { 6,0x037}, {10,0x0d3}, { 9,0x044}, {10,0x2cd}, {10,0x3c5}, {10,0x3f9}, {10,0x30d}, {10,0x3cd},
    { 9,0x094}, {10,0x1ac}, {10,0x033}, {10,0x014}, {10,0x271}, {10,0x2f0}, { 9,0x1f4}, { 8,0x078},
    { 7,0x027}, { 8,0x0c3}, { 8,0x0ef}, { 9,0x197}, { 8,0x053}, { 8,0x0b1}, { 9,0x00d}, { 9,0x161},
    { 9,0x007}, { 9,0x0f1}, { 9,0x199}, {10,0x191}, {10,0x123}, { 9,0x0bc}, { 9,0x144}, {10,0x1f3},
    { 8,0x0cf}, { 7,0x050}, { 7,0x07c}, { 7,0x004}, { 8,0x021}, { 8,0x051}, { 9,0x080}, { 9,0x070},
    { 9,0x13d}, {10,0x063}, {10,0x2d7}, {10,0x371}, { 9,0x19d}, {10,0x2ab}, {10,0x1c7}, {10,0x333},
    { 9,0x12c}, {10,0x09d}, {10,0x16b}, {10,0x36b}, {10,0x1d3}, {10,0x171}, {10,0x1e3}, {10,0x233},
    {10,0x0d7}, {10,0x2cb}, { 9,0x170}, { 9,0x0a8}, { 9,0x0c7}, { 9,0x105}, { 9,0x0eb}, { 8,0x0d8},
    { 9,0x0f3}, { 8,0x03c}, { 9,0x1ab}, { 9,0x18f}, { 9,0x097}, { 7,0x030}, { 8,0x041}, { 9,0x14f},
    { 6,0x01c}, { 8,0x028}, { 9,0x0bd}, { 9,0x0c4}, { 8,0x098}, { 9,0x08f}, { 8,0x00c}, { 8,0x0b3},
    { 8,0x085}, { 8,0x08c}, { 8,0x047}, { 8,0x079}, { 7,0x059}, { 7,0x040}, { 8,0x017}, { 8,0x019},
    { 8,0x04b}, { 8,0x0e1}, { 8,0x0a3}, { 8,0x073}, { 8,0x06f}, { 7,0x068}, { 7,0x008}, { 7,0x065},
    { 6,0x01f}, { 7,0x029}, { 7,0x04c}, { 7,0x07d}, { 8,0x00f}, { 8,0x083}, { 8,0x001}, { 8,0x087},
    { 8,0x067}, { 8,0x0e7}, { 8,0x057}, { 8,0x074}, { 9,0x1cb}, { 9,0x1c4}, { 9,0x081}, { 9,0x04d},
    { 9,0x131}, {10,0x163}, { 9,0x180}, {10,0x3d7}, {10,0x02b}, {10,0x145}, {10,0x06b}, {10,0x03d},
    {10,0x32b}, {10,0x0f9}, {10,0x0e3}, {10,0x245}, {10,0x12b}, {10,0x031}, {10,0x3eb}, {10,0x1b9},
    { 9,0x114}, {10,0x1f9}, {10,0x133}, {10,0x02c}, {10,0x2dd}, {10,0x1c1}, {10,0x31d}, {10,0x1d1},
    { 9,0x138}, {10,0x061}, {10,0x2e3}, {10,0x345}, {10,0x26b}, {10,0x0cd}, {10,0x0cb}, {10,0x14d},
    { 9,0x038}, {10,0x3c1}, {10,0x23d}, {10,0x3bc}, {10,0x0c5}, {10,0x3ac}, {10,0x3e3}, {10,0x299},
    {10,0x3d3}, {10,0x214}, {10,0x203}, {10,0x1bc}, {10,0x29d}, {10,0x381}, {10,0x263}, {10,0x08d},
    { 8,0x054}, { 9,0x103}, { 8,0x05d}, { 6,0x020}, { 7,0x009}, {10,0x3c7}, {10,0x307}, { 8,0x0b8},
    { 9,0x1f1}, {10,0x22c}, {10,0x045}, {10,0x003}, {10,0x11d}, {10,0x1c5}, {10,0x34d}, {10,0x01d},
    { 9,0x000}, {10,0x3b9}, {10,0x0dd}, {10,0x181}, {10,0x10d}, {10,0x0b9}, {10,0x1cd}, {10,0x394},
    {10,0x1bd}, {10,0x194}, {10,0x38d}, {10,0x158}, {10,0x3bd}, {10,0x0c1}, {10,0x3dd}, {10,0x0f8},
    { 9,0x0d1}, { 9,0x091}, {10,0x099}, {10,0x2f8}, {10,0x023}, {10,0x071}, {10,0x2d3}, {10,0x391},
    { 7,0x049}, {10,0x231}, {10,0x107}, {10,0x261}, {10,0x223}, { 8,0x018}, {10,0x205}, {10,0x2c1},
    {10,0x1d7}, {10,0x0f0}, {10,0x2c5}, {10,0x300}, {10,0x3d1}, {10,0x3a8}, {10,0x21d}, {11,0x500},
    {10,0x005}, {10,0x358}, {10,0x2f9}, {10,0x1a8}, {10,0x2b9}, {10,0x28d}, { 7,0x02f}, { 6,0x024},
    {11,0x100},
};

/*
The decoding tree: node 0 the root, a child >= 1 another node, <= -1 the
symbol -child - 1, 0 none (a bad stream). A full binary tree of 257 leaves
has 256 inner nodes.
*/
typedef struct {
    short   child[256][2];
    int     nodes;
} q3huff_tree_t;

static inline void Q3Huff_Build(q3huff_tree_t *t)
{
    int s, i;

    memset(t, 0, sizeof(*t));
    t->nodes = 1;
    for (s = 0; s < Q3HUFF_SYMBOLS; s++) {
        int node = 0, len = q3huff_codes[s].len;

        for (i = 0; i < len; i++) {
            int b = (q3huff_codes[s].bits >> i) & 1;

            if (i == len - 1) {
                t->child[node][b] = (short)(-s - 1);
            } else {
                if (t->child[node][b] <= 0) {
                    if (t->nodes >= 256)
                        return;     // can't happen with this table
                    t->child[node][b] = (short)t->nodes++;
                }
                node = t->child[node][b];
            }
        }
    }
}

// the protocol a demo's extension says it is (.dm_68 68), 0 for none: from
// Q3HUFF_PROTOCOL on Huffman coded (ioq3 CL_PlayDemo_f goes by the name too).
// .dm3 is the retail release's (1.09, protocol 43: baseq3 pak0's demo001 and
// demo002), with no reliable acknowledge before the gamestate
#define Q3HUFF_PROTOCOL     66
#define Q3HUFF_DM3_PROTOCOL 43

#ifndef Q3HUFF_CODE_ONLY    // (common/q3client.c: the code alone, no engine)
static inline int Q3Huff_DemoProtocol(const char *path)
{
    const char *ext = COM_FileExtension(path);

    if (!Q_stricmp(ext, ".dm3"))
        return Q3HUFF_DM3_PROTOCOL;
    if (Q_strncasecmp(ext, ".dm_", 4))
        return 0;
    return atoi(ext + 4);
}
#endif

/*
One symbol from 'data' (size bytes) at bit *bit, moved past it; -1 past the
end or on a code the tree lacks.
*/
static inline int Q3Huff_Symbol(const q3huff_tree_t *t, const unsigned char *data, int size, int *bit)
{
    int node = 0;

    for (;;) {
        int b, c;

        if (*bit >= size * 8)
            return -1;
        b = (data[*bit >> 3] >> (*bit & 7)) & 1;
        (*bit)++;
        c = t->child[node][b];
        if (c < 0)
            return -c - 1;
        if (!c)
            return -1;
        node = c;
    }
}

/*
A message read as nothing but bytes, each a Huffman code, into out (at most
max): good up to the first read that isn't a whole byte - the gamestate's
configstrings, as far as its first entity baseline. The number decoded.
*/
static inline int Q3Huff_DecodeBytes(const q3huff_tree_t *t, const unsigned char *in, int size,
                                     unsigned char *out, int max)
{
    int bit = 0, n = 0;

    while (n < max) {
        int c = Q3Huff_Symbol(t, in, size, &bit);

        if (c < 0 || c > 255)
            break;
        out[n++] = (unsigned char)c;
    }
    return n;
}

#endif // Q3HUFF_H
