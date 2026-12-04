/*
D3D12 textures: the bindless image table, its four samplers and the
byte-per-image sampler table (shader/global_textures.h, VKPT_D3D12).

As on Vulkan, IMG_Load only keeps the pixels (image->pix_data, which the shared
material and image code reads too) and the GPU texture is made at the start of
the next frame or at the end of registration, for every registered image that
has pixels and no texture yet. A qhandle_t is its own descriptor index.

Every texture gets vkpt's mip chain (upload_levels below), built on the CPU at
upload (mipgen.c) - a map load's on every logical processor (make_pending_textures).
*/

#include "d3d12pt.h"
#include "mipgen.h"
#include "system/system.h"
#include "common/cpuprof.h"     // the profiler's texture counts
#include <SDL.h>
#include "../vkpt/shader/constants.h"
#include "../vkpt/texture_mips.h"
#include "../stb/stb_image.h"

static ID3D12Resource   *tex[MAX_RIMAGES];
static ID3D12Resource   *blue_noise;
static bool             tex_pending;        // some image is waiting for its texture
static void tex_made(int w, int h, int bpp);    // EDITED IN PLACE's counts

/* THE BINDLESS TABLE, ONE COPY PER FRAME PARITY. A frame reads the copy of its
   parity (d3d12_bindless_base: the world's textures sets and the 2D layer). Every
   write - a texture made, an image unloaded - goes into a CPU-only staging heap,
   from which a copy is brought up to date only in a frame of its parity, after
   R_BeginFrame's wait for the last frame that read it. Written straight into one
   shader-visible table, a slot changed under the frame still on the GPU: a
   cinematic unloads its picture and registers the next into the same slot every
   video frame (cin.c), and that frame drew the slot null, or the next picture
   before its upload had run - the video flickered. vkpt keeps a textures
   descriptor set per frame in flight for the same reason. */
typedef char bindless_copies_check[D3D12_BINDLESS_COPIES == D3D12_FRAMES_IN_FLIGHT ? 1 : -1];
static ID3D12DescriptorHeap *bindless_staging;     // CPU only, MAX_RIMAGES
static uint32_t         bindless_dirty[D3D12_BINDLESS_COPIES][MAX_RIMAGES / 32];

static uint8_t          sampler_kind[MAX_RIMAGES];
static bool             sampler_table_dirty;
static ID3D12Resource   *sampler_table;     // MAX_RIMAGES bytes, a UAV (storage buffers all are)

static cvar_t *pt_nearest, *pt_bilerp_chars, *pt_bilerp_pics;
static cvar_t *d3d12_texture_threads;

static void sampler_settings_changed(cvar_t *self)
{
    (void)self;
    sampler_table_dirty = true;
}

/* The four samplers, in VKPT_SAMPLER_* order, at the start of the sampler heap
   (d3d12_global_sampler_desc has the settings and how they differ from vkpt's).
   Set instances that bind them (the textures set's binding 900) copy them. */
static void create_samplers(void)
{
    D3D12_CPU_DESCRIPTOR_HANDLE h;
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(d3d.sampler_heap, &h);
    for (int i = 0; i < D3D12_NUM_GLOBAL_SAMPLERS; i++) {
        D3D12_SAMPLER_DESC s;
        d3d12_global_sampler_desc(i, &s);
        ID3D12Device5_CreateSampler(d3d.device, &s, h);
        h.ptr += d3d.sampler_increment;
    }
}

UINT d3d12_bindless_base(int odd)
{
    return D3D12_HEAP_BINDLESS_BASE + (UINT)(odd & 1) * MAX_RIMAGES;
}

// image `index`'s descriptor in the staging heap
static D3D12_CPU_DESCRIPTOR_HANDLE staging_cpu(int index)
{
    D3D12_CPU_DESCRIPTOR_HANDLE h;
    ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(bindless_staging, &h);
    h.ptr += (SIZE_T)index * d3d.srv_increment;
    return h;
}

// image `index`'s staging descriptor was rewritten: every copy is behind
static void bindless_changed(int index)
{
    for (int c = 0; c < D3D12_BINDLESS_COPIES; c++)
        bindless_dirty[c][index >> 5] |= 1u << (index & 31);
}

// Copy `c` brought up to date, a run of changed slots at a time. No frame that
// reads it may still be on the GPU: the caller's to know.
static void bindless_refresh(int c)
{
    uint32_t *dirty = bindless_dirty[c];
    for (int i = 0; i < MAX_RIMAGES;) {
        if (!dirty[i >> 5]) {
            i = (i | 31) + 1;   // the next word
            continue;
        }
        if (!(dirty[i >> 5] & (1u << (i & 31)))) {
            i++;
            continue;
        }
        int end = i;
        while (end < MAX_RIMAGES && (dirty[end >> 5] & (1u << (end & 31)))) {
            dirty[end >> 5] &= ~(1u << (end & 31));
            end++;
        }
        ID3D12Device5_CopyDescriptorsSimple(d3d.device, (UINT)(end - i), d3d12_srv_cpu(d3d12_bindless_base(c) + (UINT)i),
                                            staging_cpu(i), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        i = end;
    }
}

static void write_null_srv(int index)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC sv = { 0 };
    sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = 1;
    ID3D12Device5_CreateShaderResourceView(d3d.device, NULL, &sv, staging_cpu(index));
    bindless_changed(index);
}

bool d3d12_textures_init(void)
{
    memset(tex, 0, sizeof(tex));
    memset(sampler_kind, 0, sizeof(sampler_kind));

    // the same cvars, names and defaults as vkpt's (main.c)
    pt_nearest = Cvar_Get("pt_nearest", "0", CVAR_ARCHIVE);
    pt_bilerp_chars = Cvar_Get("pt_bilerp_chars", "0", CVAR_ARCHIVE);
    pt_bilerp_pics = Cvar_Get("pt_bilerp_pics", "0", CVAR_ARCHIVE);
    pt_nearest->changed = pt_bilerp_chars->changed = pt_bilerp_pics->changed = sampler_settings_changed;
    // the map-load mip chain workers (make_pending_textures): 0 every logical
    // processor, 1 the main thread alone, as before 11-06 - an A/B, not saved
    d3d12_texture_threads = Cvar_Get("d3d12_texture_threads", "0", 0);

    create_samplers();
    D3D12_DESCRIPTOR_HEAP_DESC hd = { 0 };
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = MAX_RIMAGES;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (!D3D_CHECK(ID3D12Device5_CreateDescriptorHeap(d3d.device, &hd, &IID_ID3D12DescriptorHeap,
                                                      (void **)&bindless_staging)))
        return false;
    d3d12_set_name((ID3D12Object *)bindless_staging, "bindless staging");
    for (int i = 0; i < MAX_RIMAGES; i++)
        write_null_srv(i);
    // nothing has been submitted yet: both copies now
    for (int c = 0; c < D3D12_BINDLESS_COPIES; c++)
        bindless_refresh(c);

    sampler_table = d3d12_create_buffer(MAX_RIMAGES, D3D12_HEAP_TYPE_DEFAULT,
                                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, "sampler table");
    if (!sampler_table)
        return false;
    sampler_table_dirty = true;
    tex_pending = true;
    return true;
}

void d3d12_textures_shutdown(void)
{
    if (pt_nearest && pt_nearest->changed == sampler_settings_changed)
        pt_nearest->changed = pt_bilerp_chars->changed = pt_bilerp_pics->changed = NULL;

    // the GPU is idle here
    for (int i = 0; i < MAX_RIMAGES; i++)
        D3D12_RELEASE(tex[i]);
    D3D12_RELEASE(sampler_table);
    D3D12_RELEASE(blue_noise);
    D3D12_RELEASE(bindless_staging);
    memset(bindless_dirty, 0, sizeof(bindless_dirty));
}

// vkpt_texture_on_gpu for this renderer: the slot's texture is made (one
// registered mid-frame gets it at the next d3d12_textures_begin_frame)
bool d3d12_texture_on_gpu(int index)
{
    return index >= 0 && index < MAX_RIMAGES && tex[index] != NULL;
}

// d3d12_vram: what every image's texture takes, as the device lays it out (main thread,
// between loads - the load's workers fill tex[])
uint64_t d3d12_textures_memory(int *count)
{
    uint64_t total = 0;
    *count = 0;
    for (int i = 0; i < MAX_RIMAGES; i++) {
        if (!tex[i])
            continue;
        D3D12_RESOURCE_DESC rd;
        ID3D12Resource_GetDesc(tex[i], &rd);
        D3D12_RESOURCE_ALLOCATION_INFO ai;
        ID3D12Device5_GetResourceAllocationInfo(d3d.device, &ai, 0, 1, &rd);
        total += ai.SizeInBytes;
        (*count)++;
    }
    return total;
}

/* THE BLUE NOISE the path tracer draws its random numbers from (TEX_BLUE_NOISE,
   get_rng in path_tracer_rgen.h): vkpt's load_blue_noise, the same files and
   layout. 128 RGBA 16-bit PNGs become 512 R16 layers of 256x256, layer
   4 * file + channel - 64 MB. Made on first use (the world's init), recorded
   into the upload batch; NULL if the files are missing. */
ID3D12Resource *d3d12_blue_noise(void)
{
    if (blue_noise)
        return blue_noise;

    const int res = BLUE_NOISE_RES;
    const size_t layer_pixels = (size_t)res * res;

    D3D12_HEAP_PROPERTIES hp = { 0 };
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = { 0 };
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = (UINT64)res;
    rd.Height = (UINT)res;
    rd.DepthOrArraySize = NUM_BLUE_NOISE_TEX;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R16_UNORM;
    rd.SampleDesc.Count = 1;
    ID3D12Resource *res_tex = NULL;
    if (!D3D_CHECK(ID3D12Device5_CreateCommittedResource(d3d.device, &hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                         D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                         (void **)&res_tex)))
        return NULL;
    d3d12_set_name((ID3D12Object *)res_tex, "blue noise");

    uint16_t *layer = Z_Malloc(layer_pixels * sizeof(uint16_t));
    bool ok = true;
    for (int i = 0; i < NUM_BLUE_NOISE_TEX / 4 && ok; i++) {
        char name[MAX_QPATH];
        Q_snprintf(name, sizeof(name), "blue_noise/%d_%d/HDR_RGBA_%04d.png", res, res, i);
        byte *file = NULL;
        int len = FS_LoadFile(name, (void **)&file);
        int w = 0, h = 0, n = 0;
        uint16_t *data = NULL;
        if (file) {
            data = stbi_load_16_from_memory(file, len, &w, &h, &n, 4);
            FS_FreeFile(file);
        }
        if (!data || w != res || h != res) {
            Com_EPrintf("D3D12: error loading blue noise tex %s\n", name);
            ok = false;
        } else {
            for (int c = 0; c < 4 && ok; c++) {
                for (size_t p = 0; p < layer_pixels; p++)
                    layer[p] = data[p * 4 + c];
                ok = d3d12_upload_subresource(res_tex, (uint32_t)(i * 4 + c), layer, res, res, sizeof(uint16_t));
            }
        }
        if (data)
            stbi_image_free(data);
    }
    Z_Free(layer);

    ID3D12GraphicsCommandList *cmd = ok ? d3d12_upload_list() : NULL;
    if (!cmd) {
        // the upload batch may already hold copies into it: run it first
        d3d12_upload_flush();
        d3d12_wait_idle();
        D3D12_RELEASE(res_tex);
        return NULL;
    }
    D3D12_RESOURCE_BARRIER b = { 0 };
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res_tex;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
    ID3D12GraphicsCommandList_ResourceBarrier(cmd, 1, &b);

    blue_noise = res_tex;
    return blue_noise;
}

D3D12_GPU_VIRTUAL_ADDRESS d3d12_sampler_index_buffer(void)
{
    return sampler_table ? ID3D12Resource_GetGPUVirtualAddress(sampler_table) : 0;
}

ID3D12Resource *d3d12_sampler_index_resource(void)
{
    return sampler_table;
}

static int sampler_kind_of(const image_t *image)
{
    return d3d12_frontend_sampler_kind(image, pt_nearest->integer, pt_bilerp_chars->integer,
                                       pt_bilerp_pics->integer);
}

/* ------------------------------------------------------------------------- */

static DXGI_FORMAT image_format(const image_t *image, int *bytes_per_pixel)
{
    switch (image->pixel_format) {
    case PF_R16_UNORM:
        *bytes_per_pixel = 2;
        return DXGI_FORMAT_R16_UNORM;
    case PF_R8G8B8A8_UNORM:
    default:
        *bytes_per_pixel = 4;
        return image->is_srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

/* THE MIP CHAIN, as vkpt/textures.c builds it (its phases 3 and 4):
   - level count: vkpt_image_num_miplevels (1 + log2 of the larger side; IF_NO_MIPMAPS,
     the video frames, get none);
   - POM height maps (IF_HEIGHT_MAP): vkpt's max-filtered chain, vkpt_downsample_max;
   - a linear (not sRGB) normal map (IF_NORMAL_MAP): renormalised first, as
     normalize_normal_map.comp does to vkpt's level 0, so the chain is built from that;
     pix_data keeps what was loaded (materials read it);
   - a material's rough_scale / metal_scale / emissive_scale (vkpt_image_upload_scale):
     level 0 is pix_data with every texel an N x N block, pix_data again as loaded;
   - everything else: the linear blit chain (mipgen.c), filtered in linear light for
     sRGB images.
   build_chain makes all of it but level 0 as loaded into one buffer, level after level,
   each from the one before; upload_levels puts each level into the upload batch as its
   own copy. */
typedef struct {
    int     w, h, bpp, levels;
    bool    max_mips, normalize, srgb;
    int     scale;          // vkpt_image_upload_scale: w x h is pix_data's size times this
    bool    own0;           // level 0 is made (renormalised or upscaled), first in the chain buffer
} chain_t;

static bool chain_of(const image_t *image, chain_t *c)
{
    image_format(image, &c->bpp);
    c->scale = vkpt_image_upload_scale(image);
    c->w = image->upload_width * c->scale;
    c->h = image->upload_height * c->scale;
    if (c->w <= 0 || c->h <= 0)
        return false;
    c->levels = vkpt_image_num_miplevels(image);
    c->max_mips = vkpt_image_has_max_mips(image);
    c->normalize = !c->max_mips && (image->flags & IF_NORMAL_MAP) && !image->is_srgb && c->bpp == 4;
    c->srgb = image->is_srgb && c->bpp == 4;
    c->own0 = c->normalize || c->scale > 1;
    return true;
}

// build_chain's buffer: a level 0 made from pix_data (a normal map's renormalised,
// an upscaled map's blocks), then levels 1 and down, tightly packed. 0 for a texture
// that is level 0 as loaded and nothing else.
static size_t chain_bytes(const chain_t *c)
{
    size_t total = c->own0 ? (size_t)c->w * c->h * c->bpp : 0;
    int lw = c->w, lh = c->h;
    for (int mip = 1; mip < c->levels; mip++) {
        lw = lw > 1 ? lw >> 1 : lw;
        lh = lh > 1 ? lh >> 1 : lh;
        total += (size_t)lw * lh * c->bpp;
    }
    return total;
}

// Fills `out` (chain_bytes of it). Only reads the image's pixels and calls mipgen.c's
// pure functions, so a worker thread may run it (make_pending_textures).
static void build_chain(const image_t *image, const chain_t *c, uint8_t *out)
{
    const uint8_t *level = image->pix_data;
    if (c->own0) {
        // pix_data keeps what was loaded: the materials read it
        vkpt_image_expand_nearest(level, image->upload_width, image->upload_height, c->bpp, c->scale, out);
        if (c->normalize)
            d3d12_mip_normalize_normals(out, (size_t)c->w * c->h);
        level = out;
        out += (size_t)c->w * c->h * c->bpp;
    }
    // an upscale of 2 or 4: level k is pix_data at scale >> k - exactly what averaging
    // the blocks above would give, without averaging 16 times the texels
    const bool pow2 = c->scale > 1 && (c->scale & (c->scale - 1)) == 0 && !c->normalize && !c->max_mips;
    int lw = c->w, lh = c->h;
    for (int mip = 1; mip < c->levels; mip++) {
        const int nw = lw > 1 ? lw >> 1 : lw, nh = lh > 1 ? lh >> 1 : lh;
        if (pow2 && (c->scale >> mip) >= 1)
            vkpt_image_expand_nearest(image->pix_data, image->upload_width, image->upload_height, c->bpp,
                                      c->scale >> mip, out);
        else if (c->max_mips)
            vkpt_downsample_max(level, lw, lh, out, nw, nh, c->bpp);
        else
            d3d12_mip_downsample(level, lw, lh, out, nw, nh, c->bpp, c->srgb);
        level = out;
        out += (size_t)nw * nh * c->bpp;
        lw = nw;
        lh = nh;
    }
}

// Level 0 of an upscaled image straight from pix_data into rows (pitch) bytes apart:
// the way in when there was no memory for its chain (prep_texture)
static void expand_rows(uint8_t *out, size_t pitch, UINT rows, const image_t *image, const chain_t *c)
{
    const size_t in_row = (size_t)image->upload_width * c->bpp;
    for (UINT y = 0; y < rows && y < (UINT)c->h; y++) {
        const uint8_t *in = image->pix_data + (size_t)(y / c->scale) * in_row;
        uint8_t *o = out + (size_t)y * pitch;
        for (int x = 0; x < c->w; x++, o += c->bpp)
            memcpy(o, in + (size_t)(x / c->scale) * c->bpp, c->bpp);
    }
}

// `chain` is build_chain's buffer, already made, or NULL to make it here
static bool upload_levels(ID3D12Resource *res, const image_t *image, const chain_t *c, const uint8_t *chain)
{
    uint8_t *own = NULL;
    const size_t bytes = chain_bytes(c);
    if (bytes && !chain) {
        own = malloc(bytes);
        if (!own) {
            // level 0 as loaded beats no texture at all - but an upscaled texture's
            // level 0 is not pix_data, and reading it at that size would run off its end
            if (c->scale > 1) {
                Com_EPrintf("D3D12: %s: no memory for its %dx upscale\n", image->name, c->scale);
                return false;
            }
            const bool ok = d3d12_upload_subresource(res, 0, image->pix_data, c->w, c->h, c->bpp);
            return ok && c->levels == 1;
        }
        build_chain(image, c, own);
        chain = own;
    }

    const uint8_t *level0 = c->own0 ? chain : image->pix_data;
    const uint8_t *next = chain ? chain + (c->own0 ? (size_t)c->w * c->h * c->bpp : 0) : NULL;
    bool ok = d3d12_upload_subresource(res, 0, level0, c->w, c->h, c->bpp);
    int lw = c->w, lh = c->h;
    for (int mip = 1; mip < c->levels && ok; mip++) {
        lw = lw > 1 ? lw >> 1 : lw;
        lh = lh > 1 ? lh >> 1 : lh;
        ok = d3d12_upload_subresource(res, (uint32_t)mip, next, lw, lh, c->bpp);
        next += (size_t)lw * lh * c->bpp;
    }
    free(own);
    return ok;
}

static void create_texture(int index, const uint8_t *chain)
{
    image_t *image = r_images + index;
    chain_t c;
    if (!chain_of(image, &c))
        return;
    const DXGI_FORMAT format = image_format(image, &c.bpp);
    const int w = c.w, h = c.h, levels = c.levels;

    D3D12_HEAP_PROPERTIES hp = { 0 };
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = { 0 };
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = (UINT64)w;
    rd.Height = (UINT)h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = (UINT16)levels;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    ID3D12Resource *res = NULL;
    if (!D3D_CHECK(ID3D12Device5_CreateCommittedResource(d3d.device, &hp, D3D12_HEAP_FLAG_NONE, &rd,
                                                         D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                         (void **)&res)))
        return;
    d3d12_set_name((ID3D12Object *)res, image->name);
    if (!upload_levels(res, image, &c, chain))
        Com_EPrintf("D3D12: %s: not every mip level was uploaded\n", image->name);

    // every level to shader reads, uploaded or not, so nothing samples a COPY_DEST texture
    ID3D12GraphicsCommandList *cmd = d3d12_upload_list();
    if (cmd) {
        D3D12_RESOURCE_BARRIER b = { 0 };
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
        ID3D12GraphicsCommandList_ResourceBarrier(cmd, 1, &b);
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC sv = { 0 };
    sv.Format = format;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = (UINT)levels;
    ID3D12Device5_CreateShaderResourceView(d3d.device, res, &sv, staging_cpu(index));
    bindless_changed(index);

    tex[index] = res;
    tex_made(w, h, c.bpp);

    uint8_t kind = (uint8_t)sampler_kind_of(image);
    if (kind != sampler_kind[index]) {
        sampler_kind[index] = kind;
        sampler_table_dirty = true;
    }
}

/* A MAP LOAD'S TEXTURES, ON EVERY CORE. The first frame after a map load makes every
   texture the map registered - hundreds on a rerelease map, many 2048 square, with
   their normal maps - and their mip chains and renormalisation are CPU work here,
   where vkpt hands them to the GPU (blits, normalize_normal_map.comp). On the main
   thread alone that kept the world black for about 5 s after the level's music had
   started (Matt, 11-06).

   11-06: the chains were made on every logical processor, and the main thread then
   created each texture and copied every level into the upload chunks - 954 textures
   in 468 ms on base1, 98 of it the chains (Matt's 11-12 log). 11-12, on the D3D12 map
   load being slower than Vulkan's: now the workers do all of it but the recording. A
   batch of textures (biggest first, at most PREP_BATCH_BYTES of staging) gets one
   piece of upload memory (d3d12_upload_reserve), each texture its place in it as
   GetCopyableFootprints lays its levels out; then on every logical processor
   (d3d12_parallel_for, the main thread too) each texture is created - not zeroed,
   every level is written - its chain built in cached memory, and every level written
   into its place; then the main thread records the copies, the barriers and the views,
   and sends the batch to the GPU, which copies it while the next batch is made. The
   bytes are the same as before. The workers use malloc, not Z_Malloc, which is not
   thread-safe. A few textures (a HUD picture, a cinematic frame) skip all this. */
#define PREP_BATCH_BYTES    ((uint64_t)512 << 20)
#define PREP_MIN_BYTES      ((size_t)8 << 20)
#define PREP_MAX_LEVELS     16      // a 32768-texel side; more goes the one-thread way

typedef struct {
    int             index;          // the r_images slot
    chain_t         chain;
    size_t          bytes;          // chain_bytes, 0 = nothing to make
    // the batched way's:
    D3D12_RESOURCE_DESC desc;
    uint64_t        upload_bytes;   // every level, as GetCopyableFootprints lays them out
    uint64_t        upload_at;      // its place in the batch's upload memory
    int             levels;         // levels written: chain.levels, or 1 if its chain failed
    ID3D12Resource  *res;           // the worker's; NULL = failed (hr says why)
    HRESULT         hr;
} tex_job_t;

static tex_job_t    tex_jobs[MAX_RIMAGES];

typedef struct {
    tex_job_t       *jobs;
    uint8_t         *upload;        // the batch's upload memory, mapped
} prep_batch_t;

static int prep_order(const void *a, const void *b)
{
    const tex_job_t *x = a, *y = b;
    if (x->upload_bytes != y->upload_bytes)
        return x->upload_bytes < y->upload_bytes ? 1 : -1;
    return x->index - y->index;
}

// the texture's resource desc, as create_texture makes it; false for none
static bool job_desc(tex_job_t *j)
{
    const image_t *image = r_images + j->index;
    if (!chain_of(image, &j->chain) || j->chain.levels > PREP_MAX_LEVELS)
        return false;
    int bpp;
    memset(&j->desc, 0, sizeof(j->desc));
    j->desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    j->desc.Width = (UINT64)j->chain.w;
    j->desc.Height = (UINT)j->chain.h;
    j->desc.DepthOrArraySize = 1;
    j->desc.MipLevels = (UINT16)j->chain.levels;
    j->desc.Format = image_format(image, &bpp);
    j->desc.SampleDesc.Count = 1;
    j->desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    UINT64 total = 0;
    ID3D12Device5_GetCopyableFootprints(d3d.device, &j->desc, 0, (UINT)j->chain.levels, 0, NULL, NULL, NULL, &total);
    j->upload_bytes = total;
    return total != 0 && total != UINT64_MAX;
}

// a job's chain, in cached memory (building it in write-combined upload memory would
// read that back): NULL for none - none needed, or no memory for it (then j->levels
// is 1, level 0 as loaded alone). Free-threaded.
static uint8_t *job_chain(tex_job_t *j)
{
    uint8_t *chain = NULL;
    if (j->bytes) {
        chain = malloc(j->bytes);
        if (chain)
            build_chain(r_images + j->index, &j->chain, chain);
    }
    j->levels = j->bytes && !chain ? 1 : j->chain.levels;
    return chain;
}

// every level of a job written at `base`, its place in upload memory, as
// GetCopyableFootprints lays out j->desc's levels. Free-threaded.
static void job_write_levels(const tex_job_t *j, const uint8_t *chain, uint8_t *base)
{
    const image_t *image = r_images + j->index;
    const chain_t *c = &j->chain;

    // where each level goes (the full chain's layout: its first levels are the same
    // with fewer of them)
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp[PREP_MAX_LEVELS];
    UINT rows[PREP_MAX_LEVELS];
    UINT64 row_size[PREP_MAX_LEVELS];
    ID3D12Device5_GetCopyableFootprints(d3d.device, &j->desc, 0, (UINT)c->levels, 0, fp, rows, row_size, NULL);

    const uint8_t *level = c->own0 && chain ? chain : image->pix_data;
    const uint8_t *next = chain ? chain + (c->own0 ? (size_t)c->w * c->h * c->bpp : 0) : NULL;
    int lw = c->w, lh = c->h;
    for (int mip = 0; mip < j->levels; mip++) {
        if (mip) {
            lw = lw > 1 ? lw >> 1 : lw;
            lh = lh > 1 ? lh >> 1 : lh;
            level = next;
            next += (size_t)lw * lh * c->bpp;
        }
        uint8_t *out = base + fp[mip].Offset;
        if (!mip && level == image->pix_data && c->scale > 1) {
            // no chain: an upscaled level 0 made straight from pix_data
            expand_rows(out, (size_t)fp[0].Footprint.RowPitch, rows[0], image, c);
            continue;
        }
        const size_t pitch = (size_t)lw * c->bpp;
        const size_t copy = pitch < (size_t)row_size[mip] ? pitch : (size_t)row_size[mip];
        for (UINT y = 0; y < rows[mip] && y < (UINT)lh; y++)
            memcpy(out + (size_t)y * fp[mip].Footprint.RowPitch, level + (size_t)y * pitch, copy);
    }
}

// d3d12_parallel_for's job: texture k of the batch made, and every level of it written
// into the batch's upload memory. Free-threaded calls only.
static void prep_texture(void *ctx, int k)
{
    prep_batch_t *b = ctx;
    tex_job_t *j = &b->jobs[k];
    const image_t *image = r_images + j->index;

    // the chain first; without memory for it, level 0 as loaded alone
    uint8_t *chain = job_chain(j);
    D3D12_RESOURCE_DESC desc = j->desc;
    desc.MipLevels = (UINT16)j->levels;

    // not zeroed: every level is written; a runtime without the flag gets it zeroed
    D3D12_HEAP_PROPERTIES hp = { 0 };
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    j->hr = ID3D12Device5_CreateCommittedResource(d3d.device, &hp, D3D12_HEAP_FLAG_CREATE_NOT_ZEROED, &desc,
                                                  D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                  (void **)&j->res);
    if (FAILED(j->hr))
        j->hr = ID3D12Device5_CreateCommittedResource(d3d.device, &hp, D3D12_HEAP_FLAG_NONE, &desc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, NULL, &IID_ID3D12Resource,
                                                      (void **)&j->res);
    if (FAILED(j->hr)) {
        j->res = NULL;
        free(chain);
        return;
    }
    d3d12_set_name((ID3D12Object *)j->res, image->name);

    job_write_levels(j, chain, b->upload + j->upload_at);
    free(chain);
}

// a texture the batch made: its copies, its barrier and its view (main thread)
static void finish_texture(tex_job_t *j, ID3D12GraphicsCommandList *cmd, ID3D12Resource *upload,
                           uint64_t upload_offset)
{
    const image_t *image = r_images + j->index;
    if (!j->res) {
        Com_EPrintf("D3D12: %s: no texture (%ux%u, 0x%08x)\n", image->name, (unsigned)j->desc.Width,
                    (unsigned)j->desc.Height, (unsigned)j->hr);
        return;
    }
    if (j->levels < j->chain.levels)
        Com_EPrintf("D3D12: %s: no memory for its mip chain - level 0 alone\n", image->name);

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp[PREP_MAX_LEVELS];
    ID3D12Device5_GetCopyableFootprints(d3d.device, &j->desc, 0, (UINT)j->chain.levels, upload_offset + j->upload_at,
                                        fp, NULL, NULL, NULL);
    for (int mip = 0; mip < j->levels; mip++) {
        D3D12_TEXTURE_COPY_LOCATION to = { 0 }, from = { 0 };
        to.pResource = j->res;
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.SubresourceIndex = (UINT)mip;
        from.pResource = upload;
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = fp[mip];
        ID3D12GraphicsCommandList_CopyTextureRegion(cmd, &to, 0, 0, 0, &from, NULL);
    }

    D3D12_RESOURCE_BARRIER b = { 0 };
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = j->res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
    ID3D12GraphicsCommandList_ResourceBarrier(cmd, 1, &b);

    D3D12_SHADER_RESOURCE_VIEW_DESC sv = { 0 };
    sv.Format = j->desc.Format;
    sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sv.Texture2D.MipLevels = (UINT)j->levels;
    ID3D12Device5_CreateShaderResourceView(d3d.device, j->res, &sv, staging_cpu(j->index));
    bindless_changed(j->index);
    tex[j->index] = j->res;
    j->res = NULL;
    tex_made(j->chain.w, j->chain.h, j->chain.bpp);

    uint8_t kind = (uint8_t)sampler_kind_of(image);
    if (kind != sampler_kind[j->index]) {
        sampler_kind[j->index] = kind;
        sampler_table_dirty = true;
    }
}

// one batch on every logical processor; false: no upload memory for it (nothing done)
static bool make_batch(tex_job_t *jobs, int count, int threads)
{
    uint64_t total = 0;
    for (int k = 0; k < count; k++) {
        total = (total + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) &
                ~(uint64_t)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
        jobs[k].upload_at = total;
        total += jobs[k].upload_bytes;
    }
    ID3D12Resource *upload = NULL;
    uint64_t upload_offset = 0;
    uint8_t *map = d3d12_upload_reserve(total, &upload, &upload_offset);
    ID3D12GraphicsCommandList *cmd = map ? d3d12_upload_list() : NULL;
    if (!cmd)
        return false;

    prep_batch_t b = { .jobs = jobs, .upload = map };
    for (int k = 0; k < count; k++)
        jobs[k].res = NULL;
    d3d12_parallel_for(count, prep_texture, &b, threads);

    for (int k = 0; k < count; k++)
        finish_texture(&jobs[k], cmd, upload, upload_offset);
    // to the GPU now: it copies this batch while the next one is made, and the
    // batch's upload memory goes once it is done
    d3d12_upload_flush();
    return true;
}

static void make_pending_textures(void)
{
    int count = 0, with_chain = 0;
    size_t chain_total = 0;
    for (int i = 0; i < MAX_RIMAGES; i++) {
        const image_t *image = r_images + i;
        if (tex[i] || !image->registration_sequence || !image->pix_data)
            continue;
        tex_job_t *j = &tex_jobs[count++];
        j->index = i;
        j->res = NULL;
        j->bytes = chain_of(image, &j->chain) ? chain_bytes(&j->chain) : 0;
        chain_total += j->bytes;
        with_chain += j->bytes > 0;
    }
    if (!count)
        return;

    const uint64_t start = Sys_Microseconds();
    int threads = d3d12_texture_threads->integer > 0 ? d3d12_texture_threads->integer : SDL_GetCPUCount();
    threads = threads < 1 ? 1 : threads;
    if (with_chain < 2 || chain_total < PREP_MIN_BYTES)
        threads = 1;

    int batches = 0;
    if (threads == 1) {
        // create_texture makes each chain itself, on this thread
        for (int k = 0; k < count; k++)
            create_texture(tex_jobs[k].index, NULL);
    } else {
        d3d12_mip_init();   // the sRGB tables, before any worker reads them

        // the batched way's textures first (biggest first, so a batch does not end
        // on one big texture), then any it cannot take, one at a time
        int batched = 0;
        for (int k = 0; k < count; k++) {
            if (job_desc(&tex_jobs[k])) {
                tex_job_t t = tex_jobs[batched];
                tex_jobs[batched++] = tex_jobs[k];
                tex_jobs[k] = t;
            }
        }
        qsort(tex_jobs, (size_t)batched, sizeof(tex_jobs[0]), prep_order);

        for (int first = 0; first < batched;) {
            int end = first;
            uint64_t held = 0;
            while (end < batched && (end == first || held + tex_jobs[end].upload_bytes +
                                     D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT <= PREP_BATCH_BYTES))
                held += tex_jobs[end++].upload_bytes + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
            if (make_batch(tex_jobs + first, end - first, threads)) {
                batches++;
            } else {
                // no upload memory in one piece: one at a time, as before
                for (int k = first; k < end; k++)
                    create_texture(tex_jobs[k].index, NULL);
            }
            first = end;
        }
        for (int k = batched; k < count; k++)
            create_texture(tex_jobs[k].index, NULL);
    }

    // a map load's: one line, to compare with d3d12_texture_threads 1 and with Vulkan
    if (count >= 64) {
        const int total_ms = (int)((Sys_Microseconds() - start) / 1000);
        if (threads > 1)
            Com_Printf("D3D12: %d textures made in %d ms (%d batches on %d threads)\n", count, total_ms, batches,
                       threads);
        else
            Com_Printf("D3D12: %d textures made in %d ms (one thread)\n", count, total_ms);
        Com_LoadMark("textures");
    }
}

/* EDITED IN PLACE (2026-12-02). Matt, in mc_underground on D3D12: "begin frame" up to
   15-27 ms, but only facing the pipe shaft ("when I turn away it goes down"); his
   d3d12_slow_log 1 readout put 6-11 ms of a frame in the textures step and 1-1.8 in
   the garbage. Facing the shaft, Doom 3's in-world screens are in view, and each
   one's picture comes up to 30 times a second (d3e_guiRate; vkpt/material.c
   vkpt_d3_gui_update -> IMG_PixelsEdited). Every picture was a new texture: the old
   one dropped (D3D12_DEFER_RELEASE - the garbage step frees it a few frames on), a new
   committed resource made, and its 10-level mip chain built on the main thread, one
   texture after another (with_chain < 2 / chain_total < 8 MB was "a few, one thread").
   Now an image whose new pixels fit its texture - the same size, format and levels -
   keeps it: IMG_Load_D3D12 marks it (tex_edit), and the next frame's
   d3d12_textures_begin_frame builds every such chain at once on every logical
   processor (more than one), writes the levels into one piece of upload memory, and
   copies them over the old levels between two barriers (shader resource -> copy dest
   -> shader resource). The uploads go on the frames' own queue ahead of the frame's
   list, so the copy waits for the frames before it that read the old picture. The
   view and the bindless slot stay. A texture that does not fit is made again, as
   before. The counts go to d3d12_slow_log's line (d3d12_textures_frame_stats). */
static bool tex_edit[MAX_RIMAGES];      // new pixels for a texture that keeps its resource
#define EDIT_MIN_THREADED_BYTES ((size_t)1 << 20)   // chains past this, two or more: every core

static struct {
    int     made, edited;               // textures made new / rewritten in place
    size_t  made_bytes, edited_bytes;   // their level 0s
} tex_stats;

static void tex_made(int w, int h, int bpp)
{
    tex_stats.made++;
    tex_stats.made_bytes += (size_t)w * h * bpp;
}

// this begin frame's textures (d3d12_slow_log): made new, rewritten in place, MB of each
void d3d12_textures_frame_stats(int *made, double *made_mb, int *edited, double *edited_mb)
{
    *made = tex_stats.made;
    *made_mb = (double)tex_stats.made_bytes / (1024.0 * 1024.0);
    *edited = tex_stats.edited;
    *edited_mb = (double)tex_stats.edited_bytes / (1024.0 * 1024.0);
}

// a texture that is not to be kept: gone (the frames in flight keep it until they are
// done), made again from its pixels by make_pending_textures
static void drop_texture(int index)
{
    tex_edit[index] = false;
    D3D12_DEFER_RELEASE(tex[index]);
    write_null_srv(index);
}

// d3d12_parallel_for's job: an edited texture's chain built and its levels written
// into the batch's upload memory. Free-threaded.
static void prep_edit(void *ctx, int k)
{
    prep_batch_t *b = ctx;
    tex_job_t *j = &b->jobs[k];
    uint8_t *chain = job_chain(j);
    job_write_levels(j, chain, b->upload + j->upload_at);
    free(chain);
}

static void transition_edits(ID3D12GraphicsCommandList *cmd, const tex_job_t *jobs, int count,
                             D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b[64];
    for (int first = 0; first < count; first += 64) {
        const int n = count - first < 64 ? count - first : 64;
        for (int k = 0; k < n; k++) {
            memset(&b[k], 0, sizeof(b[k]));
            b[k].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b[k].Transition.pResource = tex[jobs[first + k].index];
            b[k].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b[k].Transition.StateBefore = from;
            b[k].Transition.StateAfter = to;
        }
        ID3D12GraphicsCommandList_ResourceBarrier(cmd, (UINT)n, b);
    }
}

static void edit_pending_textures(void)
{
    int count = 0;
    size_t chain_total = 0;
    for (int i = 0; i < MAX_RIMAGES; i++) {
        if (!tex_edit[i])
            continue;
        tex_edit[i] = false;
        const image_t *image = r_images + i;
        if (!tex[i] || !image->registration_sequence || !image->pix_data)
            continue;
        tex_job_t *j = &tex_jobs[count];
        j->index = i;
        j->res = NULL;
        // the texture it has must be the one it would be made as now
        D3D12_RESOURCE_DESC have;
        ID3D12Resource_GetDesc(tex[i], &have);
        if (!job_desc(j) || have.Width != j->desc.Width || have.Height != j->desc.Height ||
            have.MipLevels != j->desc.MipLevels || have.Format != j->desc.Format) {
            drop_texture(i);
            continue;
        }
        j->bytes = chain_bytes(&j->chain);
        chain_total += j->bytes;
        count++;
    }
    if (!count)
        return;

    uint64_t total = 0;
    for (int k = 0; k < count; k++) {
        total = (total + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) &
                ~(uint64_t)(D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1);
        tex_jobs[k].upload_at = total;
        total += tex_jobs[k].upload_bytes;
    }
    ID3D12Resource *upload = NULL;
    uint64_t upload_offset = 0;
    uint8_t *map = d3d12_upload_reserve(total, &upload, &upload_offset);
    ID3D12GraphicsCommandList *cmd = map ? d3d12_upload_list() : NULL;
    if (!cmd) {
        // no upload memory in one piece: made again, one at a time, as before
        for (int k = 0; k < count; k++)
            drop_texture(tex_jobs[k].index);
        return;
    }

    d3d12_mip_init();   // the sRGB tables, before any worker reads them
    const int threads = count >= 2 && chain_total >= EDIT_MIN_THREADED_BYTES ? SDL_GetCPUCount() : 1;
    prep_batch_t b = { .jobs = tex_jobs, .upload = map };
    d3d12_parallel_for(count, prep_edit, &b, threads);

    transition_edits(cmd, tex_jobs, count, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    for (int k = 0; k < count; k++) {
        tex_job_t *j = &tex_jobs[k];
        if (j->levels < j->chain.levels)
            Com_EPrintf("D3D12: %s: no memory for its mip chain - level 0 alone made new\n", r_images[j->index].name);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp[PREP_MAX_LEVELS];
        ID3D12Device5_GetCopyableFootprints(d3d.device, &j->desc, 0, (UINT)j->chain.levels,
                                            upload_offset + j->upload_at, fp, NULL, NULL, NULL);
        for (int mip = 0; mip < j->levels; mip++) {
            D3D12_TEXTURE_COPY_LOCATION to = { 0 }, from = { 0 };
            to.pResource = tex[j->index];
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.SubresourceIndex = (UINT)mip;
            from.pResource = upload;
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint = fp[mip];
            ID3D12GraphicsCommandList_CopyTextureRegion(cmd, &to, 0, 0, 0, &from, NULL);
        }
        tex_stats.edited++;
        tex_stats.edited_bytes += (size_t)j->chain.w * j->chain.h * j->chain.bpp;

        const uint8_t kind = (uint8_t)sampler_kind_of(r_images + j->index);
        if (kind != sampler_kind[j->index]) {
            sampler_kind[j->index] = kind;
            sampler_table_dirty = true;
        }
    }
    transition_edits(cmd, tex_jobs, count, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
}

/* Called at the start of every frame and before its 2D layer is drawn (R_EndFrame).
   Records into the upload batch, which runs before the frame's commands, and brings
   the frame's copy of the bindless table up to date. */
void d3d12_textures_begin_frame(void)
{
    memset(&tex_stats, 0, sizeof(tex_stats));   // this call's (d3d12_textures_frame_stats)
    if (tex_pending) {
        tex_pending = false;
        // the edits first: one that cannot be kept is dropped there and made below
        edit_pending_textures();
        make_pending_textures();
        // the profiler's "textures:" line (profiler.c), this frame's two calls added
        CPUPROF_COUNT_ADD(TEX_MADE, tex_stats.made);
        CPUPROF_COUNT_ADD(TEX_MADE_KB, tex_stats.made_bytes / 1024);
        CPUPROF_COUNT_ADD(TEX_EDITED, tex_stats.edited);
        CPUPROF_COUNT_ADD(TEX_EDITED_KB, tex_stats.edited_bytes / 1024);
    }

    if (sampler_table_dirty) {
        sampler_table_dirty = false;
        for (int i = 0; i < MAX_RIMAGES; i++)
            sampler_kind[i] = (uint8_t)(r_images[i].registration_sequence ? sampler_kind_of(r_images + i) : 0);
        // a buffer in COMMON is promoted to COPY_DEST by the copy and decays
        // back when the batch completes: no barriers
        d3d12_upload_buffer(sampler_table, 0, sampler_kind, sizeof(sampler_kind));
    }

    // R_BeginFrame waited for the last frame of this one's parity: its copy is free
    if (d3d.frame_open && bindless_staging)
        bindless_refresh((int)(d3d.frame_counter & 1));
}

void IMG_Load_D3D12(image_t *image, byte *pic)
{
    // kept, like vkpt's: materials and the image code read pix_data later
    image->pix_data = pic;
    tex_pending = true;

    /* A RELOAD (IMG_ReloadFrom: reload_textures) into a slot with a texture: it was
       never made again, so an edited file changed nothing on screen. Now the next
       frame's d3d12_textures_begin_frame writes the new pixels into it when they fit
       (EDITED IN PLACE - a Doom 3 screen's every picture, a painted map), and makes
       it again from them when they do not (edit_pending_textures drops the old one
       as IMG_Unload's does - it lives on until the frames in flight are done). */
    const int index = (int)(image - r_images);
    if (index >= 0 && index < MAX_RIMAGES && tex[index])
        tex_edit[index] = true;
}

void IMG_Unload_D3D12(image_t *image)
{
    int index = (int)(image - r_images);

    if (image->pix_data)
        Z_Free(image->pix_data);
    image->pix_data = NULL;

    if (index >= 0 && index < MAX_RIMAGES)
        tex_edit[index] = false;
    if (index >= 0 && index < MAX_RIMAGES && tex[index]) {
        /* A frame still in flight may sample this slot through its own copy of
           the table, which still names this texture: it lives on until that frame
           is done (the deferred release). The slot goes null in the staging heap,
           and so in each copy at its next frame (bindless_refresh). */
        D3D12_DEFER_RELEASE(tex[index]);
        write_null_srv(index);
    }
}

byte *IMG_ReadPixels_D3D12(int *width, int *height, int *rowbytes)
{
    return d3d12_read_frame_target(width, height, rowbytes);
}
