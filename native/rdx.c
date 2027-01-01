// librdx.so — RDR (Android) Mali fix without Vulkan debug layers.
//
// How it is loaded: the game's NativeGameActivity loads the library named in its manifest
// (<meta-data android:name="android.app.lib_name" android:value="rdr"/>). The patch changes that
// value to "rdx" (same length, one string in the binary manifest). This library then loads the
// game's own library (librdr.so in Rockstar builds) unchanged and forwards ANativeActivity_onCreate to it.
//
// What it changes: the game library gets Vulkan through dlopen/dlsym. Only its GOT slots for dlsym (or direct vk* imports)
// is redirected here, so vkGetInstanceProcAddr / vkGetDeviceProcAddr / vkCreateShaderModule can be
// wrapped. vkCreateShaderModule adds the SPIR-V decoration Invariant to the BuiltIn Position output
// of every shader. On Mali this makes the depth computed in the depth prepass and in the main pass
// identical, so dynamic models (people, horses, wagons, train, crates) no longer cut holes in
// themselves. Nothing else in the game, its files or its protection is touched.
//
// Second fix (1.1): depth/stencil attachments are created without AFBC framebuffer compression
// (VK_EXT_image_compression_control). On Mali the compressed depth buffer produced blocky
// staircase squares along the edges of lamp light and around characters.
//
// Version independence: the patcher writes the game's own library name (android.app.lib_name of
// the build being patched) into g_orig below, so the same file works for any build of the game.
//
// Control (optional, for testing over adb): setprop debug.rdrfix.inv 0|1, debug.rdrfix.afbc 0|1
// (default: auto = both on Mali only)
#include <android/log.h>
#include <android/native_activity.h>
#include <sys/system_properties.h>
#include <sys/mman.h>
#include <link.h>
#include <dlfcn.h>
#include <elf.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>
#include <stdio.h>
#include <vulkan/vulkan.h>

#define TAG "RDRFIX"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define EXPORT __attribute__((visibility("default")))
#define RDX_VERSION "1.1"

// Patched by the patcher: "RDXORIG=" followed by the game's library name (without lib/.so), NUL-padded.
__attribute__((used)) static volatile char g_orig[64] = "RDXORIG=rdr";
static const char* orig_name(void) { return (const char*)g_orig + 8; }

static int g_enabled = -1, g_afbc = -1;
static unsigned g_mods, g_patched;
static PFN_vkGetInstanceProcAddr real_gipa;
static PFN_vkGetDeviceProcAddr real_gdpa;
static PFN_vkCreateShaderModule real_csm;
static PFN_vkCreateDevice real_cdev;
static PFN_vkCreateImage real_cimg;
static int g_cc_on; static unsigned g_imgs_cc;

static int is_mali(void) {
    char egl[PROP_VALUE_MAX] = {0}, vk[PROP_VALUE_MAX] = {0};
    __system_property_get("ro.hardware.egl", egl);
    __system_property_get("ro.hardware.vulkan", vk);
    return strstr(egl, "mali") || strstr(vk, "mali") || strstr(egl, "Mali") || strstr(vk, "Mali");
}
static int decide(const char* prop, int mali) {
    char v[PROP_VALUE_MAX] = {0};
    if (__system_property_get(prop, v) > 0) return atoi(v) != 0;
    return mali;
}

// ---- SPIR-V: insert Invariant right after the BuiltIn Position decoration ----
static uint32_t* add_invariant(const uint32_t* w, size_t nw, size_t* outn) {
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    size_t posAt = 0; int member = 0;
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) return NULL;
        if (op == 71 && len == 4 && w[i + 2] == 11 && w[i + 3] == 0) { posAt = i + len; member = 0; }   // OpDecorate %v BuiltIn Position
        if (op == 72 && len == 5 && w[i + 3] == 11 && w[i + 4] == 0) { posAt = i + len; member = 1; }   // OpMemberDecorate %s m BuiltIn Position
        if ((op == 71 && len >= 3 && w[i + 2] == 18) || (op == 72 && len >= 4 && w[i + 3] == 18)) return NULL; // already Invariant
        if (op == 54) break;                                                                           // OpFunction: no more annotations
        i += len;
    }
    if (!posAt) return NULL;
    size_t n = nw + (member ? 4 : 3);
    uint32_t* v = malloc(n * 4); if (!v) return NULL;
    memcpy(v, w, posAt * 4); size_t k = posAt;
    if (member) { const uint32_t* d = w + posAt - 5; v[k++] = (4u << 16) | 72; v[k++] = d[1]; v[k++] = d[2]; v[k++] = 18; }
    else        { const uint32_t* d = w + posAt - 4; v[k++] = (3u << 16) | 71; v[k++] = d[1]; v[k++] = 18; }
    memcpy(v + k, w + posAt, (nw - posAt) * 4);
    *outn = n; return v;
}

static VKAPI_ATTR VkResult VKAPI_CALL my_csm(VkDevice dev, const VkShaderModuleCreateInfo* ci, const VkAllocationCallbacks* a, VkShaderModule* out) {
    g_mods++;
    size_t n = 0; uint32_t* v = g_enabled ? add_invariant(ci->pCode, ci->codeSize / 4, &n) : NULL;
    VkResult r;
    if (v) { VkShaderModuleCreateInfo m = *ci; m.pCode = v; m.codeSize = n * 4; r = real_csm(dev, &m, a, out); free(v); g_patched++; }
    else r = real_csm(dev, ci, a, out);
    if ((g_mods & (g_mods - 1)) == 0) LOGI("shaders: %u created, %u patched", g_mods, g_patched);
    return r;
}


// ---- AFBC off for depth/stencil attachments ----
static VKAPI_ATTR VkResult VKAPI_CALL my_cdev(VkPhysicalDevice pd, const VkDeviceCreateInfo* ci, const VkAllocationCallbacks* a, VkDevice* out) {
    g_cc_on = 0;
    if (!g_afbc) return real_cdev(pd, ci, a, out);
    static PFN_vkEnumerateDeviceExtensionProperties enumExt;
    if (!enumExt) { void* vk = dlopen("libvulkan.so", RTLD_NOW); if (vk) enumExt = (PFN_vkEnumerateDeviceExtensionProperties)dlsym(vk, "vkEnumerateDeviceExtensionProperties"); }
    int has = 0, already = 0;
    if (enumExt) { uint32_t n = 0; enumExt(pd, NULL, &n, NULL);
        VkExtensionProperties* e = calloc(n ? n : 1, sizeof(*e));
        if (e) { enumExt(pd, NULL, &n, e); for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, "VK_EXT_image_compression_control")) has = 1; free(e); } }
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) if (!strcmp(ci->ppEnabledExtensionNames[i], "VK_EXT_image_compression_control")) already = 1;
    if (!has) { LOGI("VK_EXT_image_compression_control not available: depth compression left as is"); return real_cdev(pd, ci, a, out); }
    VkDeviceCreateInfo m = *ci;
    const char** exts = NULL;
    VkPhysicalDeviceImageCompressionControlFeaturesEXT f = { (VkStructureType)1000338000, NULL, VK_TRUE };
    if (!already) {
        exts = malloc((ci->enabledExtensionCount + 1) * sizeof(char*)); if (!exts) return real_cdev(pd, ci, a, out);
        if (ci->enabledExtensionCount) memcpy(exts, ci->ppEnabledExtensionNames, ci->enabledExtensionCount * sizeof(char*));
        exts[ci->enabledExtensionCount] = "VK_EXT_image_compression_control";
        m.enabledExtensionCount = ci->enabledExtensionCount + 1; m.ppEnabledExtensionNames = exts;
    }
    int hasFeat = 0; for (const VkBaseInStructure* b = (const VkBaseInStructure*)ci->pNext; b; b = b->pNext) if ((int)b->sType == 1000338000) hasFeat = 1;
    if (!hasFeat) { f.pNext = (void*)m.pNext; m.pNext = &f; }
    VkResult r = real_cdev(pd, &m, a, out);
    if (r != VK_SUCCESS) { LOGI("vkCreateDevice with compression control failed (%d), retrying without", r); r = real_cdev(pd, ci, a, out); }
    else g_cc_on = 1;
    free(exts);
    LOGI("depth compression control: %s", g_cc_on ? "on" : "off");
    return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL my_cimg(VkDevice dev, const VkImageCreateInfo* ci, const VkAllocationCallbacks* a, VkImage* out) {
    if (!g_cc_on || !(ci->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) return real_cimg(dev, ci, a, out);
    for (const VkBaseInStructure* b = (const VkBaseInStructure*)ci->pNext; b; b = b->pNext) if ((int)b->sType == 1000338001) return real_cimg(dev, ci, a, out);
    VkImageCompressionControlEXT cc = { (VkStructureType)1000338001, ci->pNext, VK_IMAGE_COMPRESSION_DISABLED_EXT, 0, NULL };
    VkImageCreateInfo m = *ci; m.pNext = &cc;
    VkResult r = real_cimg(dev, &m, a, out);
    if (r != VK_SUCCESS) return real_cimg(dev, ci, a, out);
    if (++g_imgs_cc <= 4 || (g_imgs_cc & (g_imgs_cc - 1)) == 0) LOGI("depth images without compression: %u", g_imgs_cc);
    return r;
}

static PFN_vkVoidFunction wrap(const char* name, PFN_vkVoidFunction f);
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_gdpa(VkDevice dev, const char* name) { return wrap(name, real_gdpa(dev, name)); }
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL my_gipa(VkInstance inst, const char* name) { return wrap(name, real_gipa(inst, name)); }

static PFN_vkVoidFunction wrap(const char* name, PFN_vkVoidFunction f) {
    if (!f || !name) return f;
    if (!strcmp(name, "vkGetInstanceProcAddr")) { if (f == (PFN_vkVoidFunction)my_gipa) return f; real_gipa = (PFN_vkGetInstanceProcAddr)f; return (PFN_vkVoidFunction)my_gipa; }
    if (!strcmp(name, "vkGetDeviceProcAddr"))   { if (f == (PFN_vkVoidFunction)my_gdpa) return f; real_gdpa = (PFN_vkGetDeviceProcAddr)f;   return (PFN_vkVoidFunction)my_gdpa; }
    if (!strcmp(name, "vkCreateShaderModule"))  { if (f != (PFN_vkVoidFunction)my_csm) real_csm = (PFN_vkCreateShaderModule)f; return (PFN_vkVoidFunction)my_csm; }
    if (!strcmp(name, "vkCreateDevice"))        { if (f != (PFN_vkVoidFunction)my_cdev) real_cdev = (PFN_vkCreateDevice)f; return (PFN_vkVoidFunction)my_cdev; }
    if (!strcmp(name, "vkCreateImage"))         { if (f != (PFN_vkVoidFunction)my_cimg) real_cimg = (PFN_vkCreateImage)f; return (PFN_vkVoidFunction)my_cimg; }
    return f;
}

static void* my_dlsym(void* h, const char* name) {
    void* f = dlsym(h, name);
    if (name && name[0] == 'v' && name[1] == 'k') {
        static int logged; if (!logged++) LOGI("game asked for %s", name);
        return (void*)wrap(name, (PFN_vkVoidFunction)f);
    }
    return f;
}

// ---- patch the game library GOT slots (dlsym and direct vk* imports) ----
static int find_rdr(struct dl_phdr_info* info, size_t sz, void* data) {
    (void)sz;
    char want[80]; snprintf(want, sizeof want, "/lib%s.so", orig_name());
    if (info->dlpi_name && strstr(info->dlpi_name, want)) { *(struct dl_phdr_info*)data = *info; return 1; }
    return 0;
}
static int hook_got(void) {
    struct dl_phdr_info rdr; memset(&rdr, 0, sizeof(rdr));
    if (!dl_iterate_phdr(find_rdr, &rdr)) { LOGI("lib%s.so not loaded", orig_name()); return 0; }
    ElfW(Addr) base = rdr.dlpi_addr; const ElfW(Dyn)* dyn = NULL;
    for (int i = 0; i < rdr.dlpi_phnum; i++) if (rdr.dlpi_phdr[i].p_type == PT_DYNAMIC) dyn = (const ElfW(Dyn)*)(base + rdr.dlpi_phdr[i].p_vaddr);
    if (!dyn) return 0;
    const ElfW(Sym)* symtab = NULL; const char* strtab = NULL; const ElfW(Rela)* jmprel = NULL, *rela = NULL; size_t jmpsz = 0, relasz = 0;
    for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        case DT_SYMTAB: symtab = (const ElfW(Sym)*)(base + d->d_un.d_ptr); break;
        case DT_STRTAB: strtab = (const char*)(base + d->d_un.d_ptr); break;
        case DT_JMPREL: jmprel = (const ElfW(Rela)*)(base + d->d_un.d_ptr); break;
        case DT_PLTRELSZ: jmpsz = d->d_un.d_val; break;
        case DT_RELA: rela = (const ElfW(Rela)*)(base + d->d_un.d_ptr); break;
        case DT_RELASZ: relasz = d->d_un.d_val; break;
        }
    }
    if (!symtab || !strtab) return 0;
    int hooked = 0; long pg = sysconf(_SC_PAGESIZE);
    const ElfW(Rela)* tabs[2] = { jmprel, rela }; size_t szs[2] = { jmpsz, relasz };
    for (int t = 0; t < 2; t++) {
        if (!tabs[t]) continue;
        for (size_t i = 0; i < szs[t] / sizeof(ElfW(Rela)); i++) {
            const ElfW(Rela)* r = &tabs[t][i];
            uint32_t type = ELF64_R_TYPE(r->r_info), si = ELF64_R_SYM(r->r_info);
            if (!si || (type != R_AARCH64_JUMP_SLOT && type != R_AARCH64_GLOB_DAT && type != R_AARCH64_ABS64)) continue;
            // only imports: the game may define its own variables named like Vulkan functions (loader tables)
            if (symtab[si].st_shndx != SHN_UNDEF) continue;
            const char* sn = strtab + symtab[si].st_name; void* repl;
            if (!strcmp(sn, "dlsym")) repl = (void*)my_dlsym;
            else if (sn[0] == 'v' && sn[1] == 'k' && type == R_AARCH64_JUMP_SLOT && (!strcmp(sn, "vkGetInstanceProcAddr") || !strcmp(sn, "vkGetDeviceProcAddr") ||
                     !strcmp(sn, "vkCreateShaderModule") || !strcmp(sn, "vkCreateDevice") || !strcmp(sn, "vkCreateImage"))) {
                void* cur = *(void**)(base + r->r_offset); if (!cur) continue;
                repl = (void*)wrap(sn, (PFN_vkVoidFunction)cur); if (repl == cur) continue;
            } else continue;
            void** slot = (void**)(base + r->r_offset);
            uintptr_t page = (uintptr_t)slot & ~(uintptr_t)(pg - 1);
            if (mprotect((void*)page, pg, PROT_READ | PROT_WRITE)) { LOGI("mprotect failed"); continue; }
            *slot = repl; __builtin___clear_cache((char*)slot, (char*)(slot + 1));
            mprotect((void*)page, pg, PROT_READ);
            hooked++;
        }
    }
    return hooked;
}

// ---- "Patched by" toast; any failure is swallowed and never affects the game ----
static void show_toast(ANativeActivity* act) {
    JNIEnv* env = act ? act->env : NULL; if (!env || !act->clazz) return;
    if ((*env)->PushLocalFrame(env, 8) != 0) { (*env)->ExceptionClear(env); return; }
    jclass toast = (*env)->FindClass(env, "android/widget/Toast");
    jmethodID make = toast ? (*env)->GetStaticMethodID(env, toast, "makeText", "(Landroid/content/Context;Ljava/lang/CharSequence;I)Landroid/widget/Toast;") : NULL;
    jmethodID show = toast ? (*env)->GetMethodID(env, toast, "show", "()V") : NULL;
    jstring text = (*env)->NewStringUTF(env, "Patched by t.me/revkore");
    if (!(*env)->ExceptionCheck(env) && make && show && text) {
        jobject t = (*env)->CallStaticObjectMethod(env, toast, make, act->clazz, text, 1 /* LENGTH_LONG */);
        if (!(*env)->ExceptionCheck(env) && t) (*env)->CallVoidMethod(env, t, show);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->PopLocalFrame(env, NULL);
}

typedef void (*PFN_onCreate)(ANativeActivity*, void*, size_t);

EXPORT void ANativeActivity_onCreate(ANativeActivity* act, void* state, size_t size) {
    static PFN_onCreate real_onCreate; static int done;
    if (!done) {
        done = 1;
        int mali = is_mali();
        if (g_enabled < 0) g_enabled = decide("debug.rdrfix.inv", mali);
        if (g_afbc < 0) g_afbc = decide("debug.rdrfix.afbc", mali);
        char lib[80]; snprintf(lib, sizeof lib, "lib%s.so", orig_name());
        void* h = dlopen(lib, RTLD_NOW);
        if (!h) { LOGI("dlopen %s failed: %s", lib, dlerror()); abort(); }
        real_onCreate = (PFN_onCreate)dlsym(h, "ANativeActivity_onCreate");
        int n = hook_got();
        LOGI("RDR Mali fix " RDX_VERSION ": game lib %s, invariant=%s, depth-afbc-off=%s, hooks=%d", lib, g_enabled ? "on" : "off", g_afbc ? "on" : "off", n);
    }
    real_onCreate(act, state, size);
    static int toasted; if (!toasted++) show_toast(act);
}
