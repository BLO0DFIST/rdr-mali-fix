// VK_LAYER_RDRFIX — diagnostic/fix Vulkan layer for RDR (Android) on Mali.
// Modes via system properties (adb shell setprop ...), read at vkCreateDevice:
//   debug.rdrfix.log   1 = verbose log (default 0)
//   debug.rdrfix.depth 1 = depth/stencil loadOp NONE|DONT_CARE -> LOAD, storeOp NONE|DONT_CARE -> STORE
//                      2 = same for every attachment
//   debug.rdrfix.hide  comma list of device extensions to hide from the game
//   debug.rdrfix.afbc  3 = (default) no AFBC on depth/stencil attachments: fixes blocky light edges (Mali)
//                      0 off, 1 all attachments, 4 color only, 5 formats from debug.rdrfix.afbcf
//   debug.rdrfix.inv   1 = (default) decorate gl_Position Invariant in every shader: fixes speckled/holey
//                      dynamic models on Mali (depth of prepass vs main pass mismatch)
#include <vulkan/vulkan.h>
#include <android/log.h>
#include <sys/system_properties.h>
#include <pthread.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#define TAG "RDRFIX"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#ifndef LAYER_NAME
#define LAYER_NAME "VK_LAYER_RDRFIX"
#endif
#define EXPORT __attribute__((visibility("default")))

// ---- minimal vk_layer.h ----
typedef enum { VK_LAYER_LINK_INFO = 0, VK_LOADER_DATA_CALLBACK = 1 } VkLayerFunction_;
typedef struct VkLayerInstanceLink_ { struct VkLayerInstanceLink_* pNext; PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr; void* pfnNextGetPhysicalDeviceProcAddr; } VkLayerInstanceLink;
typedef struct { VkStructureType sType; const void* pNext; VkLayerFunction_ function; union { VkLayerInstanceLink* pLayerInfo; void* pfnSetInstanceLoaderData; } u; } VkLayerInstanceCreateInfo;
typedef struct VkLayerDeviceLink_ { struct VkLayerDeviceLink_* pNext; PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr; PFN_vkGetDeviceProcAddr pfnNextGetDeviceProcAddr; } VkLayerDeviceLink;
typedef struct { VkStructureType sType; const void* pNext; VkLayerFunction_ function; union { VkLayerDeviceLink* pLayerInfo; void* pfnSetDeviceLoaderData; } u; } VkLayerDeviceCreateInfo;
#define VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO_ 47
#define VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO_ 48

static inline void* key(const void* h) { return *(void**)h; }

typedef struct { void* k; VkInstance inst; PFN_vkGetInstanceProcAddr gipa; PFN_vkDestroyInstance destroy;
                 PFN_vkEnumerateDeviceExtensionProperties enumDevExt; PFN_vkGetPhysicalDeviceProperties props; } InstData;
typedef struct { void* k; VkDevice dev; PFN_vkGetDeviceProcAddr gdpa; PFN_vkDestroyDevice destroy;
                 PFN_vkCreateRenderPass crp; PFN_vkCreateRenderPass2 crp2; PFN_vkCreateRenderPass2 crp2khr;
                 PFN_vkCmdBeginRendering cbr; PFN_vkCmdBeginRendering cbrkhr; void (VKAPI_PTR *bar)(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*); PFN_vkCreateShaderModule csm; PFN_vkCreateImage ci; int hasCC; PFN_vkCreateGraphicsPipelines cgp; } DevData;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static InstData g_inst[8]; static DevData g_dev[8];
static int g_undef, g_relax, g_afbc, g_dtest, g_inv; static int g_log = 1, g_depth = 0; static char g_hide[512];
static int g_rp_logged = 0, g_br_logged = 0; static int g_dump, g_sg; static char g_afbcf[128]; static PFN_vkGetPhysicalDeviceProperties2 g_gpdp2, g_gpdp2khr;
#include <sys/stat.h>
#include <unistd.h>

static int prop_int(const char* n, int def) { char v[PROP_VALUE_MAX] = {0}; if (__system_property_get(n, v) > 0) return atoi(v); return def; }
static void read_props(void) {
    g_log = prop_int("debug.rdrfix.log", 0); g_depth = prop_int("debug.rdrfix.depth", 0);
    g_hide[0] = 0; __system_property_get("debug.rdrfix.hide", g_hide); g_dump = prop_int("debug.rdrfix.dump", 0); g_afbcf[0] = 0; __system_property_get("debug.rdrfix.afbcf", g_afbcf); g_sg = prop_int("debug.rdrfix.sg", 0); LOGI("props2: dump=%d sg=%d", g_dump, g_sg); g_undef = prop_int("debug.rdrfix.undef", 0); g_relax = prop_int("debug.rdrfix.relax", 0); g_afbc = prop_int("debug.rdrfix.afbc", 3); g_dtest = prop_int("debug.rdrfix.dtest", 0); g_inv = prop_int("debug.rdrfix.inv", 1);
    LOGI("props: log=%d depth=%d undef=%d relax=%d afbc=%d dtest=%d inv=%d hide='%s'", g_log, g_depth, g_undef, g_relax, g_afbc, g_dtest, g_inv, g_hide);
}
static InstData* inst_get(void* k) { for (int i = 0; i < 8; i++) if (g_inst[i].k == k) return &g_inst[i]; return NULL; }
static DevData* dev_get(void* k) { for (int i = 0; i < 8; i++) if (g_dev[i].k == k) return &g_dev[i]; return NULL; }
static InstData* inst_any(void) { for (int i = 0; i < 8; i++) if (g_inst[i].k) return &g_inst[i]; return NULL; }

static int is_ds_format(VkFormat f) {
    switch (f) { case VK_FORMAT_D16_UNORM: case VK_FORMAT_X8_D24_UNORM_PACK32: case VK_FORMAT_D32_SFLOAT: case VK_FORMAT_S8_UINT:
        case VK_FORMAT_D16_UNORM_S8_UINT: case VK_FORMAT_D24_UNORM_S8_UINT: case VK_FORMAT_D32_SFLOAT_S8_UINT: return 1; default: return 0; }
}
static const char* lop(VkAttachmentLoadOp o) { switch ((int)o) { case 0: return "LOAD"; case 1: return "CLEAR"; case 2: return "DONTCARE"; case 1000400000: return "NONE"; default: return "?"; } }
static const char* sop(VkAttachmentStoreOp o) { switch ((int)o) { case 0: return "STORE"; case 1: return "DONTCARE"; case 1000301000: return "NONE"; default: return "?"; } }
static void fix_ops(VkFormat f, VkAttachmentLoadOp* l, VkAttachmentStoreOp* s, VkAttachmentLoadOp* sl, VkAttachmentStoreOp* ss) {
    if (!g_depth) return;
    if (g_depth == 1 && !is_ds_format(f)) return;
    if (*l == VK_ATTACHMENT_LOAD_OP_DONT_CARE || (int)*l == 1000400000) *l = VK_ATTACHMENT_LOAD_OP_LOAD;
    if (*s == VK_ATTACHMENT_STORE_OP_DONT_CARE || (int)*s == 1000301000) *s = VK_ATTACHMENT_STORE_OP_STORE;
    if (sl && (*sl == VK_ATTACHMENT_LOAD_OP_DONT_CARE || (int)*sl == 1000400000)) *sl = VK_ATTACHMENT_LOAD_OP_LOAD;
    if (ss && (*ss == VK_ATTACHMENT_STORE_OP_DONT_CARE || (int)*ss == 1000301000)) *ss = VK_ATTACHMENT_STORE_OP_STORE;
}
static void fix_layout(VkFormat f, VkAttachmentLoadOp l, VkImageLayout* init) {
    // LOAD from UNDEFINED is undefined content: keep contents by using the final-ish layout
    (void)f; (void)l; (void)init;
}

// ---------------- render pass hooks ----------------
static VKAPI_ATTR VkResult VKAPI_CALL rf_CreateRenderPass(VkDevice d, const VkRenderPassCreateInfo* ci, const VkAllocationCallbacks* a, VkRenderPass* rp) {
    DevData* dd = dev_get(key(d));
    VkAttachmentDescription att[16]; VkRenderPassCreateInfo c = *ci;
    if (ci->attachmentCount <= 16) { memcpy(att, ci->pAttachments, sizeof(att[0]) * ci->attachmentCount); c.pAttachments = att; }
    for (uint32_t i = 0; i < ci->attachmentCount && i < 16; i++) {
        if (g_log && g_rp_logged < 400)
            LOGI("RP1 #%d att%u fmt=%d samples=%d load=%s store=%s sload=%s sstore=%s init=%d final=%d", g_rp_logged, i, att[i].format, att[i].samples,
                 lop(att[i].loadOp), sop(att[i].storeOp), lop(att[i].stencilLoadOp), sop(att[i].stencilStoreOp), att[i].initialLayout, att[i].finalLayout);
        fix_ops(att[i].format, &att[i].loadOp, &att[i].storeOp, &att[i].stencilLoadOp, &att[i].stencilStoreOp);
    }
    if (g_log && g_rp_logged < 400) LOGI("RP1 #%d subpasses=%u deps=%u", g_rp_logged, ci->subpassCount, ci->dependencyCount);
    g_rp_logged++;
    return dd->crp(d, &c, a, rp);
}
static VkResult rp2_common(PFN_vkCreateRenderPass2 next, VkDevice d, const VkRenderPassCreateInfo2* ci, const VkAllocationCallbacks* a, VkRenderPass* rp) {
    VkAttachmentDescription2 att[16]; VkRenderPassCreateInfo2 c = *ci;
    if (ci->attachmentCount <= 16) { memcpy(att, ci->pAttachments, sizeof(att[0]) * ci->attachmentCount); c.pAttachments = att; }
    int n = g_rp_logged;
    for (uint32_t i = 0; i < ci->attachmentCount && i < 16; i++) {
        if (g_log && n < 400)
            LOGI("RP2 #%d att%u fmt=%d samples=%d load=%s store=%s sload=%s sstore=%s init=%d final=%d", n, i, att[i].format, att[i].samples,
                 lop(att[i].loadOp), sop(att[i].storeOp), lop(att[i].stencilLoadOp), sop(att[i].stencilStoreOp), att[i].initialLayout, att[i].finalLayout);
        fix_ops(att[i].format, &att[i].loadOp, &att[i].storeOp, &att[i].stencilLoadOp, &att[i].stencilStoreOp);
    }
    if (g_log && n < 400) {
        for (uint32_t s = 0; s < ci->subpassCount; s++) {
            const VkSubpassDescription2* sp = &ci->pSubpasses[s];
            LOGI("RP2 #%d sub%u color=%u input=%u depth=%d (layout %d) resolve=%p", n, s, sp->colorAttachmentCount, sp->inputAttachmentCount,
                 sp->pDepthStencilAttachment ? (int)sp->pDepthStencilAttachment->attachment : -1,
                 sp->pDepthStencilAttachment ? (int)sp->pDepthStencilAttachment->layout : -1, (void*)sp->pResolveAttachments);
        }
        LOGI("RP2 #%d subpasses=%u deps=%u", n, ci->subpassCount, ci->dependencyCount);
    }
    g_rp_logged++;
    return next(d, &c, a, rp);
}
static VKAPI_ATTR VkResult VKAPI_CALL rf_CreateRenderPass2(VkDevice d, const VkRenderPassCreateInfo2* ci, const VkAllocationCallbacks* a, VkRenderPass* rp) {
    return rp2_common(dev_get(key(d))->crp2, d, ci, a, rp);
}
static VKAPI_ATTR VkResult VKAPI_CALL rf_CreateRenderPass2KHR(VkDevice d, const VkRenderPassCreateInfo2* ci, const VkAllocationCallbacks* a, VkRenderPass* rp) {
    DevData* dd = dev_get(key(d)); return rp2_common(dd->crp2khr ? dd->crp2khr : dd->crp2, d, ci, a, rp);
}
static void br_common(PFN_vkCmdBeginRendering next, VkCommandBuffer cb, const VkRenderingInfo* ri) {
    VkRenderingInfo r = *ri; VkRenderingAttachmentInfo col[8], dep, sten;
    if (ri->colorAttachmentCount <= 8) { memcpy(col, ri->pColorAttachments, sizeof(col[0]) * ri->colorAttachmentCount); r.pColorAttachments = col; }
    if (ri->pDepthAttachment) { dep = *ri->pDepthAttachment; r.pDepthAttachment = &dep; }
    if (ri->pStencilAttachment) { sten = *ri->pStencilAttachment; r.pStencilAttachment = &sten; }
    if (g_log && g_br_logged < 200) {
        LOGI("BR #%d colors=%u depth=%s/%s stencil=%s/%s", g_br_logged, ri->colorAttachmentCount,
             ri->pDepthAttachment ? lop(dep.loadOp) : "-", ri->pDepthAttachment ? sop(dep.storeOp) : "-",
             ri->pStencilAttachment ? lop(sten.loadOp) : "-", ri->pStencilAttachment ? sop(sten.storeOp) : "-");
        g_br_logged++;
    }
    if (g_depth) {
        if (ri->pDepthAttachment) fix_ops(VK_FORMAT_D32_SFLOAT, &dep.loadOp, &dep.storeOp, NULL, NULL);
        if (ri->pStencilAttachment) fix_ops(VK_FORMAT_S8_UINT, &sten.loadOp, &sten.storeOp, NULL, NULL);
        if (g_depth == 2) for (uint32_t i = 0; i < ri->colorAttachmentCount && i < 8; i++) fix_ops(VK_FORMAT_R8G8B8A8_UNORM, &col[i].loadOp, &col[i].storeOp, NULL, NULL);
    }
    next(cb, &r);
}
static VKAPI_ATTR void VKAPI_CALL rf_CmdBeginRendering(VkCommandBuffer cb, const VkRenderingInfo* ri) { br_common(dev_get(key(cb))->cbr, cb, ri); }
static VKAPI_ATTR void VKAPI_CALL rf_CmdBeginRenderingKHR(VkCommandBuffer cb, const VkRenderingInfo* ri) { DevData* dd = dev_get(key(cb)); br_common(dd->cbrkhr ? dd->cbrkhr : dd->cbr, cb, ri); }

// ---------------- barriers ----------------
static unsigned g_undef_cnt[4];
static void fix_img_barriers(uint32_t n, const VkImageMemoryBarrier* in, VkImageMemoryBarrier* out) {
    for (uint32_t i = 0; i < n; i++) {
        out[i] = in[i];
        if (in[i].oldLayout != VK_IMAGE_LAYOUT_UNDEFINED) continue;
        VkImageAspectFlags asp = in[i].subresourceRange.aspectMask;
        int isds = (asp & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) != 0;
        unsigned c = ++g_undef_cnt[isds];
        if (g_log && (c <= 40 || (c & (c - 1)) == 0))
            LOGI("BAR undef#%u %s new=%d aspect=0x%x mips=%u layers=%u img=%p", c, isds ? "DS" : "COL", in[i].newLayout, asp,
                 in[i].subresourceRange.levelCount, in[i].subresourceRange.layerCount, (void*)in[i].image);
        if ((g_undef == 1 && isds) || g_undef == 2) out[i].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
}
typedef void (VKAPI_PTR *PFN_bar)(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*);
static VKAPI_ATTR void VKAPI_CALL rf_CmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags s, VkPipelineStageFlags d, VkDependencyFlags f,
        uint32_t mc, const VkMemoryBarrier* m, uint32_t bc, const VkBufferMemoryBarrier* b, uint32_t ic, const VkImageMemoryBarrier* im) {
    DevData* dd = dev_get(key(cb));
    if (ic == 0) { dd->bar(cb, s, d, f, mc, m, bc, b, ic, im); return; }
    VkImageMemoryBarrier tmp[32]; VkImageMemoryBarrier* o = ic <= 32 ? tmp : malloc(sizeof(*o) * ic);
    fix_img_barriers(ic, im, o);
    dd->bar(cb, s, d, f, mc, m, bc, b, ic, o);
    if (o != tmp) free(o);
}

// ---------------- shaders: strip RelaxedPrecision ----------------
static unsigned g_sh_n, g_sh_relax, g_sh_f16, g_sh_i16, g_sh_inv;
static VKAPI_ATTR VkResult VKAPI_CALL rf_CreateShaderModule(VkDevice dev, const VkShaderModuleCreateInfo* ci, const VkAllocationCallbacks* a, VkShaderModule* out) {
    DevData* dd = dev_get(key(dev));
    size_t nw = ci->codeSize / 4; const uint32_t* w = ci->pCode;
    if (nw < 5 || w[0] != 0x07230203) return dd->csm(dev, ci, a, out);
    uint32_t* c = NULL; unsigned relax = 0, f16 = 0, i16 = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) break;
        int kill = 0;
        if (op == 71 && len >= 3 && w[i + 2] == 0) kill = 1;            // OpDecorate X RelaxedPrecision
        if (op == 72 && len >= 4 && w[i + 3] == 0) kill = 1;            // OpMemberDecorate
        if (op == 22 && len >= 3 && w[i + 2] == 16) f16++;              // OpTypeFloat 16
        if (op == 21 && len >= 3 && w[i + 2] == 16) i16++;              // OpTypeInt 16
        if (kill) { relax++;
            if (g_relax) { if (!c) { c = malloc(ci->codeSize); memcpy(c, w, ci->codeSize); }
                for (uint32_t k = 0; k < len; k++) c[i + k] = 0x00010000; } } // OpNop
        i += len;
    }
    g_sh_n++; g_sh_relax += relax; g_sh_f16 += f16 ? 1 : 0; g_sh_i16 += i16 ? 1 : 0;
    if ((g_sh_n & (g_sh_n - 1)) == 0) LOGI("SHADER #%u inv=%u relaxDecos=%u modsWithF16=%u modsWithI16=%u (this: relax=%u f16=%u)", g_sh_n, g_sh_inv, g_sh_relax, g_sh_f16, g_sh_i16, relax, f16);
    { // analysis: stage, local size, capabilities, subgroup builtins; optional dump
        int model = -1; uint32_t lx = 0, ly = 0, lz = 0; char caps[256]; size_t cl = 0; caps[0] = 0; int sgb = 0, gnu = 0, wg = 0, bar = 0, atom = 0;
        for (size_t i = 5; i < nw;) { uint32_t op = w[i] & 0xffff, len = w[i] >> 16; if (!len || i + len > nw) break;
            if (op == 17 && len >= 2 && cl < 240) cl += snprintf(caps + cl, sizeof(caps) - cl, "%u,", w[i + 1]);
            if (op == 15 && model < 0) model = (int)w[i + 1];
            if (op == 16 && len >= 6 && w[i + 2] == 17) { lx = w[i + 3]; ly = w[i + 4]; lz = w[i + 5]; }
            if (op == 71 && len >= 4 && w[i + 2] == 11 && (w[i + 3] == 36 || w[i + 3] == 38 || w[i + 3] == 40 || w[i + 3] == 41)) sgb |= 1 << (w[i + 3] - 36);
            if (op >= 333 && op <= 366) gnu++;            // OpGroupNonUniform*
            if (op == 59 && len >= 4 && w[i + 3] == 4) wg++; // OpVariable Workgroup
            if (op == 224) bar++;                          // OpControlBarrier
            if (op >= 227 && op <= 242) atom++;            // atomics
            i += len; }
        if (model == 5 || gnu) LOGI("CS #%u model=%d local=%ux%ux%u caps=%s sgBuiltins=0x%x groupOps=%d wgVars=%d barriers=%d atomics=%d words=%zu",
                                    g_sh_n, model, lx, ly, lz, caps, sgb, gnu, wg, bar, atom, nw);
        if (g_dump && (model == 5 || gnu || g_dump == 2)) { char fn[128]; mkdir("/data/data/com.rockstargames.rdr/files/sh", 0700);
            snprintf(fn, sizeof fn, "/data/data/com.rockstargames.rdr/files/sh/%04u_m%d.spv", g_sh_n, model);
            FILE* f = fopen(fn, "wb"); if (f) { fwrite(w, 4, nw, f); fclose(f); } }
    }
    // invariant gl_Position: insert Invariant decoration right after BuiltIn Position decoration
    uint32_t* v = NULL; size_t vn = 0;
    if (g_inv) { const uint32_t* src = c ? c : w; int already = 0; size_t posAt = 0; int member = 0;
        for (size_t i = 5; i < nw;) { uint32_t op = src[i] & 0xffff, len = src[i] >> 16; if (!len || i + len > nw) break;
            if (op == 71 && len == 4 && src[i + 2] == 11 && src[i + 3] == 0) { posAt = i + len; member = 0; }
            if (op == 72 && len == 5 && src[i + 3] == 11 && src[i + 4] == 0) { posAt = i + len; member = 1; }
            if ((op == 71 && len >= 3 && src[i + 2] == 18) || (op == 72 && len >= 4 && src[i + 3] == 18)) already = 1;
            if (op == 54) break; // OpFunction: annotations are over
            i += len; }
        if (posAt && !already) { vn = nw + (member ? 4 : 3); v = malloc(vn * 4);
            memcpy(v, src, posAt * 4); size_t k = posAt;
            if (member) { size_t d = posAt - 5; v[k++] = (4u << 16) | 72; v[k++] = src[d + 1]; v[k++] = src[d + 2]; v[k++] = 18; }
            else { size_t d = posAt - 4; v[k++] = (3u << 16) | 71; v[k++] = src[d + 1]; v[k++] = 18; }
            memcpy(v + k, src + posAt, (nw - posAt) * 4); g_sh_inv++; } }
    VkResult r;
    if (v) { VkShaderModuleCreateInfo m = *ci; m.pCode = v; m.codeSize = vn * 4; r = dd->csm(dev, &m, a, out); free(v); free(c); }
    else if (c) { VkShaderModuleCreateInfo m = *ci; m.pCode = c; r = dd->csm(dev, &m, a, out); free(c); }
    else r = dd->csm(dev, ci, a, out);
    return r;
}

// ---------------- images: AFBC control ----------------
static unsigned g_img_n;
static VKAPI_ATTR VkResult VKAPI_CALL rf_CreateImage(VkDevice dev, const VkImageCreateInfo* ci, const VkAllocationCallbacks* a, VkImage* out) {
    DevData* dd = dev_get(key(dev));
    int att = (ci->usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) != 0;
    if (!att) return dd->ci(dev, ci, a, out);
    VkImageCreateInfo m = *ci; VkImageCompressionControlEXT cc = { (VkStructureType)1000338001, NULL, VK_IMAGE_COMPRESSION_DISABLED_EXT, 0, NULL };
    const char* how = "-";
    int sel = g_afbc == 1 || g_afbc == 2 || (g_afbc == 3 && (ci->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) ||
              (g_afbc == 4 && (ci->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    if (g_afbc == 5) { char t[16]; snprintf(t, sizeof t, ",%d,", ci->format); char l[132]; snprintf(l, sizeof l, ",%s,", g_afbcf); sel = strstr(l, t) != NULL; }
    if (sel && dd->hasCC) { cc.pNext = m.pNext; m.pNext = &cc; how = "CC"; }
    else if (g_afbc == 2 && (ci->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) { m.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; how = "MUT"; }
    VkResult r = dd->ci(dev, &m, a, out);
    if (r != VK_SUCCESS && m.pNext != ci->pNext) { how = "CCfail"; r = dd->ci(dev, ci, a, out); }
    g_img_n++;
    if (g_log && g_img_n <= 80) LOGI("IMG #%u fmt=%d %ux%ux%u mips=%u layers=%u samples=%d usage=0x%x flags=0x%x tiling=%d %s -> %d", g_img_n, ci->format,
        ci->extent.width, ci->extent.height, ci->extent.depth, ci->mipLevels, ci->arrayLayers, ci->samples, ci->usage, ci->flags, ci->tiling, how, r);
    return r;
}

// ---------------- pipelines ----------------
#define MAXSIG 64
static char g_sig[MAXSIG][160]; static unsigned g_sigcnt[MAXSIG], g_nsig, g_pipes;
static int is_int_fmt(VkFormat f) { return (f >= 13 && f <= 14) || (f >= 20 && f <= 21) || (f >= 41 && f <= 42) || (f >= 74 && f <= 75) || (f >= 95 && f <= 96) || (f >= 98 && f <= 99) || (f >= 101 && f <= 102) || (f >= 104 && f <= 105) || (f >= 107 && f <= 108); }
static VKAPI_ATTR VkResult VKAPI_CALL rf_CreateGraphicsPipelines(VkDevice dev, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo* ci, const VkAllocationCallbacks* a, VkPipeline* out) {
    DevData* dd = dev_get(key(dev));
    VkGraphicsPipelineCreateInfo* m = malloc(sizeof(*m) * (n ? n : 1)); VkPipelineDepthStencilStateCreateInfo* ds = malloc(sizeof(*ds) * (n ? n : 1));
    memcpy(m, ci, sizeof(*m) * n);
    for (uint32_t i = 0; i < n; i++) {
        const VkPipelineVertexInputStateCreateInfo* vi = ci[i].pVertexInputState; int hasInt = 0;
        char sig[160]; int o = 0; sig[0] = 0;
        if (vi) for (uint32_t k = 0; k < vi->vertexAttributeDescriptionCount && o < 150; k++) {
            const VkVertexInputAttributeDescription* d = &vi->pVertexAttributeDescriptions[k];
            if (is_int_fmt(d->format)) hasInt = 1;
            o += snprintf(sig + o, sizeof(sig) - o, "%u:%d ", d->location, d->format); }
        const VkPipelineDepthStencilStateCreateInfo* d0 = ci[i].pDepthStencilState;
        if (d0) { int j; for (j = 0; j < (int)g_nsig; j++) if (!strcmp(g_sig[j], sig)) break;
            if (j == (int)g_nsig && g_nsig < MAXSIG) { strcpy(g_sig[g_nsig++], sig); }
            if (j < MAXSIG) { g_sigcnt[j]++; if (g_log && g_sigcnt[j] == 1) LOGI("PSIG new #%d int=%d dtest=%d dwrite=%d op=%d : %s", j, hasInt, d0->depthTestEnable, d0->depthWriteEnable, d0->depthCompareOp, sig); } }
        if (d0 && d0->depthTestEnable && (g_dtest == 1 || (g_dtest == 2 && hasInt))) {
            ds[i] = *d0; ds[i].depthCompareOp = VK_COMPARE_OP_ALWAYS; m[i].pDepthStencilState = &ds[i]; }
    }
    g_pipes += n;
    VkResult r = dd->cgp(dev, pc, n, m, a, out);
    free(m); free(ds); return r;
}

// ---------------- instance ----------------
static VKAPI_ATTR VkResult VKAPI_CALL rf_CreateInstance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks* a, VkInstance* out) {
    read_props();
    VkLayerInstanceCreateInfo* li = (VkLayerInstanceCreateInfo*)ci->pNext;
    while (li && !(li->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO_ && li->function == VK_LAYER_LINK_INFO)) li = (VkLayerInstanceCreateInfo*)li->pNext;
    if (!li) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = li->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    li->u.pLayerInfo = li->u.pLayerInfo->pNext;
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
    LOGI("vkCreateInstance api=0x%x app=%s engine=%s layers=%u exts=%u", ci->pApplicationInfo ? ci->pApplicationInfo->apiVersion : 0,
         ci->pApplicationInfo && ci->pApplicationInfo->pApplicationName ? ci->pApplicationInfo->pApplicationName : "-",
         ci->pApplicationInfo && ci->pApplicationInfo->pEngineName ? ci->pApplicationInfo->pEngineName : "-", ci->enabledLayerCount, ci->enabledExtensionCount);
    for (uint32_t i = 0; i < ci->enabledLayerCount; i++) LOGI("  inst layer %s", ci->ppEnabledLayerNames[i]);
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) LOGI("  inst ext %s", ci->ppEnabledExtensionNames[i]);
    VkResult r = create(ci, a, out);
    if (r != VK_SUCCESS) return r;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 8; i++) if (!g_inst[i].k) {
        g_inst[i].k = key(*out); g_inst[i].inst = *out; g_inst[i].gipa = gipa;
        g_inst[i].destroy = (PFN_vkDestroyInstance)gipa(*out, "vkDestroyInstance");
        g_inst[i].enumDevExt = (PFN_vkEnumerateDeviceExtensionProperties)gipa(*out, "vkEnumerateDeviceExtensionProperties");
        g_inst[i].props = (PFN_vkGetPhysicalDeviceProperties)gipa(*out, "vkGetPhysicalDeviceProperties");
        g_gpdp2 = (PFN_vkGetPhysicalDeviceProperties2)gipa(*out, "vkGetPhysicalDeviceProperties2");
        g_gpdp2khr = (PFN_vkGetPhysicalDeviceProperties2)gipa(*out, "vkGetPhysicalDeviceProperties2KHR");
        break; }
    pthread_mutex_unlock(&g_lock);
    return r;
}

// ---------------- subgroup properties (debug.rdrfix.sg) ----------------
static void sg_fix(VkPhysicalDeviceProperties2* p) {
    for (VkBaseOutStructure* b = (VkBaseOutStructure*)p->pNext; b; b = b->pNext) {
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES) { VkPhysicalDeviceSubgroupProperties* s = (void*)b;
            LOGI("subgroup props: size=%u stages=0x%x ops=0x%x quad=%u%s", s->subgroupSize, s->supportedStages, s->supportedOperations, s->quadOperationsInAllStages, g_sg ? " -> hiding ops" : "");
            if (g_sg) s->supportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT; }
        else if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES) { VkPhysicalDeviceVulkan11Properties* s = (void*)b;
            LOGI("vk11 props: subgroupSize=%u ops=0x%x", s->subgroupSize, s->subgroupSupportedOperations);
            if (g_sg) s->subgroupSupportedOperations = VK_SUBGROUP_FEATURE_BASIC_BIT; }
        else if (b->sType == 1000225000) { LOGI("subgroup size control props queried"); }
    }
}
static VKAPI_ATTR void VKAPI_CALL rf_GetPhysicalDeviceProperties2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2* p) { g_gpdp2(pd, p); sg_fix(p); }
static VKAPI_ATTR void VKAPI_CALL rf_GetPhysicalDeviceProperties2KHR(VkPhysicalDevice pd, VkPhysicalDeviceProperties2* p) { (g_gpdp2khr ? g_gpdp2khr : g_gpdp2)(pd, p); sg_fix(p); }
static VKAPI_ATTR void VKAPI_CALL rf_DestroyInstance(VkInstance inst, const VkAllocationCallbacks* a) {
    InstData* d = inst_get(key(inst)); PFN_vkDestroyInstance f = d ? d->destroy : NULL;
    if (d) memset(d, 0, sizeof(*d)); if (f) f(inst, a);
}
static int hidden(const char* n) {
    if (!g_hide[0]) return 0; size_t l = strlen(n); const char* p = g_hide;
    while ((p = strstr(p, n))) { if ((p == g_hide || p[-1] == ',') && (p[l] == 0 || p[l] == ',')) return 1; p += l; }
    return 0;
}
static VKAPI_ATTR VkResult VKAPI_CALL rf_EnumerateDeviceExtensionProperties(VkPhysicalDevice pd, const char* layer, uint32_t* cnt, VkExtensionProperties* props) {
    if (layer && !strcmp(layer, LAYER_NAME)) { *cnt = 0; return VK_SUCCESS; }
    InstData* id = inst_get(key(pd)); if (!id) id = inst_any();
    if (layer || !g_hide[0]) return id->enumDevExt(pd, layer, cnt, props);
    uint32_t n = 0; id->enumDevExt(pd, NULL, &n, NULL);
    VkExtensionProperties* all = calloc(n ? n : 1, sizeof(*all)); id->enumDevExt(pd, NULL, &n, all);
    uint32_t k = 0; for (uint32_t i = 0; i < n; i++) if (!hidden(all[i].extensionName)) all[k++] = all[i];
    VkResult r = VK_SUCCESS;
    if (!props) *cnt = k; else { uint32_t c = *cnt < k ? *cnt : k; memcpy(props, all, c * sizeof(*all)); if (c < k) r = VK_INCOMPLETE; *cnt = c; }
    free(all); return r;
}

// ---------------- device ----------------
static VKAPI_ATTR VkResult VKAPI_CALL rf_CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo* ci, const VkAllocationCallbacks* a, VkDevice* out) {
    read_props();
    VkLayerDeviceCreateInfo* li = (VkLayerDeviceCreateInfo*)ci->pNext;
    while (li && !(li->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO_ && li->function == VK_LAYER_LINK_INFO)) li = (VkLayerDeviceCreateInfo*)li->pNext;
    if (!li) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr gipa = li->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr gdpa = li->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    li->u.pLayerInfo = li->u.pLayerInfo->pNext;
    InstData* id = inst_get(key(pd)); if (!id) id = inst_any();
    PFN_vkCreateDevice create = (PFN_vkCreateDevice)gipa(id ? id->inst : VK_NULL_HANDLE, "vkCreateDevice");
    if (id && id->props) { VkPhysicalDeviceProperties p; id->props(pd, &p);
        LOGI("GPU %s api=%u.%u.%u driver=0x%x", p.deviceName, VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion), p.driverVersion); }
    LOGI("vkCreateDevice exts=%u", ci->enabledExtensionCount);
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) LOGI("  dev ext %s", ci->ppEnabledExtensionNames[i]);
    for (const VkBaseInStructure* s = ci->pNext; s; s = s->pNext) LOGI("  dev pNext sType=%d", s->sType);
    int hasCC = 0;
    if (id) { uint32_t n = 0; id->enumDevExt(pd, NULL, &n, NULL);
        VkExtensionProperties* all = calloc(n ? n : 1, sizeof(*all)); id->enumDevExt(pd, NULL, &n, all);
        char line[900]; line[0] = 0;
        for (uint32_t i = 0; i < n; i++) { if (!strcmp(all[i].extensionName, "VK_EXT_image_compression_control")) hasCC = 1;
            if (strlen(line) + strlen(all[i].extensionName) > 850) { if (g_log) LOGI("avail: %s", line); line[0] = 0; }
            strcat(line, all[i].extensionName + 3); strcat(line, " "); }
        if (g_log && line[0]) LOGI("avail: %s", line);
        free(all); }
    VkDeviceCreateInfo m = *ci; const char* exts[64]; VkPhysicalDeviceImageCompressionControlFeaturesEXT ccf = { (VkStructureType)1000338000, NULL, VK_TRUE };
    int useCC = g_afbc && hasCC && ci->enabledExtensionCount < 63;
    if (useCC) { memcpy(exts, ci->ppEnabledExtensionNames, ci->enabledExtensionCount * sizeof(char*)); exts[ci->enabledExtensionCount] = "VK_EXT_image_compression_control";
        m.enabledExtensionCount++; m.ppEnabledExtensionNames = exts; ccf.pNext = m.pNext; m.pNext = &ccf; }
    LOGI("compression control avail=%d used=%d", hasCC, useCC);
    VkResult r = create(pd, &m, a, out);
    LOGI("vkCreateDevice -> %d", r);
    if (r != VK_SUCCESS) return r;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 8; i++) if (!g_dev[i].k) {
        DevData* d = &g_dev[i]; d->k = key(*out); d->dev = *out; d->gdpa = gdpa;
        d->destroy = (PFN_vkDestroyDevice)gdpa(*out, "vkDestroyDevice");
        d->crp = (PFN_vkCreateRenderPass)gdpa(*out, "vkCreateRenderPass");
        d->crp2 = (PFN_vkCreateRenderPass2)gdpa(*out, "vkCreateRenderPass2");
        d->crp2khr = (PFN_vkCreateRenderPass2)gdpa(*out, "vkCreateRenderPass2KHR");
        d->cbr = (PFN_vkCmdBeginRendering)gdpa(*out, "vkCmdBeginRendering");
        d->cbrkhr = (PFN_vkCmdBeginRendering)gdpa(*out, "vkCmdBeginRenderingKHR");
        d->bar = (void*)gdpa(*out, "vkCmdPipelineBarrier");
        d->csm = (PFN_vkCreateShaderModule)gdpa(*out, "vkCreateShaderModule");
        d->ci = (PFN_vkCreateImage)gdpa(*out, "vkCreateImage"); d->hasCC = useCC;
        d->cgp = (PFN_vkCreateGraphicsPipelines)gdpa(*out, "vkCreateGraphicsPipelines");
        break; }
    pthread_mutex_unlock(&g_lock);
    return r;
}
static VKAPI_ATTR void VKAPI_CALL rf_DestroyDevice(VkDevice dev, const VkAllocationCallbacks* a) {
    DevData* d = dev_get(key(dev)); PFN_vkDestroyDevice f = d ? d->destroy : NULL;
    if (d) memset(d, 0, sizeof(*d)); if (f) f(dev, a);
}

// ---------------- enumeration / proc addr ----------------
static const VkLayerProperties g_props = { LAYER_NAME, VK_MAKE_VERSION(1, 3, 0), 1, "RDR Mali fix layer" };
EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t* c, VkLayerProperties* p) {
    if (!p) { *c = 1; return VK_SUCCESS; } if (*c < 1) return VK_INCOMPLETE; p[0] = g_props; *c = 1; return VK_SUCCESS; }
EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(VkPhysicalDevice pd, uint32_t* c, VkLayerProperties* p) { (void)pd; return vkEnumerateInstanceLayerProperties(c, p); }
EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(const char* l, uint32_t* c, VkExtensionProperties* p) {
    (void)p; if (l && !strcmp(l, LAYER_NAME)) { *c = 0; return VK_SUCCESS; } return VK_ERROR_LAYER_NOT_PRESENT; }
EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice pd, const char* l, uint32_t* c, VkExtensionProperties* p) {
    if (!pd) { if (l && !strcmp(l, LAYER_NAME)) { *c = 0; return VK_SUCCESS; } return VK_ERROR_LAYER_NOT_PRESENT; }
    return rf_EnumerateDeviceExtensionProperties(pd, l, c, p); }

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice dev, const char* n);
static PFN_vkVoidFunction dev_hook(const char* n);
#define HOOK(name, fn) if (!strcmp(n, name)) return (PFN_vkVoidFunction)fn;
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance inst, const char* n) {
    HOOK("vkGetInstanceProcAddr", vkGetInstanceProcAddr)
    HOOK("vkGetDeviceProcAddr", vkGetDeviceProcAddr)
    HOOK("vkCreateInstance", rf_CreateInstance)
    HOOK("vkDestroyInstance", rf_DestroyInstance)
    HOOK("vkCreateDevice", rf_CreateDevice)
    HOOK("vkEnumerateInstanceLayerProperties", vkEnumerateInstanceLayerProperties)
    HOOK("vkEnumerateInstanceExtensionProperties", vkEnumerateInstanceExtensionProperties)
    HOOK("vkEnumerateDeviceLayerProperties", vkEnumerateDeviceLayerProperties)
    HOOK("vkEnumerateDeviceExtensionProperties", rf_EnumerateDeviceExtensionProperties)
    if (!inst) return NULL;
    if (!strcmp(n, "vkGetPhysicalDeviceProperties2")) return g_gpdp2 ? (PFN_vkVoidFunction)rf_GetPhysicalDeviceProperties2 : NULL;
    if (!strcmp(n, "vkGetPhysicalDeviceProperties2KHR")) return g_gpdp2khr ? (PFN_vkVoidFunction)rf_GetPhysicalDeviceProperties2KHR : NULL;
    InstData* id = inst_get(key(inst)); if (!id) return NULL;
    PFN_vkVoidFunction next = id->gipa(inst, n);
    if (!next) return NULL;
    PFN_vkVoidFunction h = dev_hook(n);
    return h ? h : next;
}
static PFN_vkVoidFunction dev_hook(const char* n) {
    HOOK("vkDestroyDevice", rf_DestroyDevice)
    HOOK("vkCreateRenderPass", rf_CreateRenderPass)
    HOOK("vkCreateRenderPass2", rf_CreateRenderPass2)
    HOOK("vkCreateRenderPass2KHR", rf_CreateRenderPass2KHR)
    HOOK("vkCmdBeginRendering", rf_CmdBeginRendering)
    HOOK("vkCmdBeginRenderingKHR", rf_CmdBeginRenderingKHR)
    HOOK("vkCmdPipelineBarrier", rf_CmdPipelineBarrier)
    HOOK("vkCreateShaderModule", rf_CreateShaderModule)
    HOOK("vkCreateImage", rf_CreateImage)
    HOOK("vkCreateGraphicsPipelines", rf_CreateGraphicsPipelines)
    return NULL;
}
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice dev, const char* n) {
    HOOK("vkGetDeviceProcAddr", vkGetDeviceProcAddr)
    if (!dev) return NULL;
    DevData* d = dev_get(key(dev)); if (!d) return NULL;
    PFN_vkVoidFunction next = d->gdpa(dev, n);
    if (!next) return NULL;
    PFN_vkVoidFunction h = dev_hook(n);
    return h ? h : next;
}
