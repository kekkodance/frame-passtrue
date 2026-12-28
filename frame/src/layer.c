/*
 * libVkLayer_frame_passtrue.so - Steam Frame Vulkan implicit layer
 *
 * Scoped strictly to SteamVR's `vrcompositor` process. Intercepts
 * vkCreateShaderModule via the frozen Khronos Vulkan Loader Layer ABI
 * (v2), structurally verifies & patches only Steam Link's SE2 chroma-key
 * fragment shaders to decode out-of-gamut YUV passthrough when the PC
 * sends the in-band magic block, and fails open to Valve's unmodified
 * SPIR-V on any mismatch, error, or kill-switch.
 *
 * Zero rootfs edits. Zero LD_PRELOAD conflicts (coexists cleanly with
 * frame-rechargeables and any other SteamVR drop-ins).
 */

#define _GNU_SOURCE
#include "spirv_patch.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#define PASSTRUE_LAYER_NAME "VK_LAYER_FRAME_passtrue"
#include "../../version.h"

/* Ownership marker inspected by install/status/uninstall */
__attribute__((visibility("default")))
const char frame_passtrue_marker[] = "frame-passtrue-vk-layer:" PASSTRUE_BUILD_STR;

/* ---- Dispatch table tracking (instance & device keyed by loader dispatch pointer) ---- */
static inline void *dispatch_key(const void *obj) {
    return *(void *const *)obj;
}

typedef struct inst_entry {
    struct inst_entry *next;
    void *key;
    uint32_t api_version;
    PFN_vkGetInstanceProcAddr get_instance_proc_addr;
    PFN_vkDestroyInstance destroy_instance;
    PFN_vkGetPhysicalDeviceFeatures2 get_phys_features2;
    PFN_vkGetPhysicalDeviceMemoryProperties get_phys_mem_props;
    PFN_vkEnumerateDeviceExtensionProperties enum_dev_exts;
} inst_entry_t;

typedef struct patched_module {
    VkShaderModule handle;
    struct patched_module *next;
} patched_module_t;

typedef struct dev_entry {
    struct dev_entry *next;
    patched_module_t *modules;
    void *key;
    VkDevice device_handle;
    PFN_vkGetDeviceProcAddr get_device_proc_addr;
    PFN_vkDestroyDevice destroy_device;
    PFN_vkCreateShaderModule create_shader_module;
    PFN_vkDestroyShaderModule destroy_shader_module;
    PFN_vkCreateGraphicsPipelines create_graphics_pipelines;
    /* Optional 64-byte PhysicalStorageBuffer probe for PC-fix presence detection */
    PFN_vkDestroyBuffer destroy_buffer;
    PFN_vkFreeMemory free_memory;
    PFN_vkUnmapMemory unmap_memory;
    VkBuffer probe_buf;
    VkDeviceMemory probe_mem;
    volatile uint32_t *probe_mapped;
    uint64_t probe_gpu_addr;
} dev_entry_t;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static inst_entry_t *g_insts;
static dev_entry_t *g_devs;

static pthread_once_t g_role_once = PTHREAD_ONCE_INIT;
static bool g_is_vrcompositor = false;

static pthread_once_t g_probe_thread_once = PTHREAD_ONCE_INIT;

static uint32_t g_distort_patched = 0;
static uint32_t g_fsharp_patched = 0;
static uint32_t g_fallback_count = 0;
static char g_pc_status[16] = "idle";
static uint32_t g_missing_streak = 0;
static char g_last_note[160] = "initialized";

static void init_role(void) {
    const char *dis = getenv("DISABLE_VK_LAYER_FRAME_PASSTRUE");
    if (dis && dis[0] != '\0' && strcmp(dis, "0") != 0) {
        return;
    }

    char comm[64] = {0};
    FILE *f = fopen("/proc/self/comm", "r");
    if (f) {
        if (fgets(comm, sizeof(comm), f)) {
            size_t len = strlen(comm);
            while (len > 0 && (comm[len - 1] == '\n' || comm[len - 1] == '\r')) {
                comm[--len] = '\0';
            }
            if (strcmp(comm, "vrcompositor") == 0) {
                g_is_vrcompositor = true;
            }
        }
        fclose(f);
    }
}

static bool check_is_vrcompositor(void) {
    pthread_once(&g_role_once, init_role);
    return g_is_vrcompositor;
}

/* Write compact runtime state file under $XDG_RUNTIME_DIR/frame-passtrue/state */
static void write_runtime_state_locked(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char dir_path[256];
    char tmp_path[300];
    char final_path[300];

    if (rt && rt[0] == '/') {
        snprintf(dir_path, sizeof(dir_path), "%s/frame-passtrue", rt);
    } else {
        snprintf(dir_path, sizeof(dir_path), "/run/user/%u/frame-passtrue", (unsigned)getuid());
    }
    (void)mkdir(dir_path, 0700);

    snprintf(tmp_path, sizeof(tmp_path), "%s/state.%d.tmp", dir_path, (int)getpid());
    snprintf(final_path, sizeof(final_path), "%s/state", dir_path);

    FILE *f = fopen(tmp_path, "w");
    if (!f) return;
    fprintf(f,
            "version=%s\n"
            "pid=%d\n"
            "updated=%lld\n"
            "distort_ck_patched=%u\n"
            "fsharp_ck_patched=%u\n"
            "fallback_count=%u\n"
            "pc_status=%s\n"
            "last_note=%s\n",
            PASSTRUE_BUILD_STR,
            (int)getpid(),
            (long long)time(NULL),
            g_distort_patched,
            g_fsharp_patched,
            g_fallback_count,
            g_pc_status,
            g_last_note);
    fclose(f);
    (void)rename(tmp_path, final_path);
}

static void *probe_monitor_main(void *arg) {
    (void)arg;
    struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
    for (;;) {
        nanosleep(&ts, NULL);
        pthread_mutex_lock(&g_lock);
        uint32_t seen_oog = 0;
        uint32_t seen_stock = 0;
        for (dev_entry_t *d = g_devs; d; d = d->next) {
            if (!d->probe_mapped) continue;
            seen_oog |= __atomic_exchange_n(&d->probe_mapped[0], 0u, __ATOMIC_ACQ_REL);
            seen_stock |= __atomic_exchange_n(&d->probe_mapped[1], 0u, __ATOMIC_ACQ_REL);
        }
        const char *next_status = g_pc_status;
        if (seen_oog) {
            g_missing_streak = 0;
            next_status = "active";
        } else if (seen_stock) {
            if (g_missing_streak < 100u) g_missing_streak++;
            if (g_missing_streak >= 2u) {
                next_status = "missing";
            }
        } else {
            g_missing_streak = 0;
            next_status = "idle";
        }
        if (strcmp(next_status, g_pc_status) != 0) {
            snprintf(g_pc_status, sizeof(g_pc_status), "%s", next_status);
            write_runtime_state_locked();
        }
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

static void start_probe_monitor_once(void) {
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    (void)pthread_create(&th, &attr, probe_monitor_main, NULL);
    pthread_attr_destroy(&attr);
}

static inst_entry_t *find_inst_locked(void *key) {
    for (inst_entry_t *e = g_insts; e; e = e->next) {
        if (e->key == key) return e;
    }
    return NULL;
}

static dev_entry_t *find_dev_locked(void *key) {
    for (dev_entry_t *e = g_devs; e; e = e->next) {
        if (e->key == key) return e;
    }
    return NULL;
}

static VkLayerInstanceCreateInfo *find_instance_chain_info(const VkInstanceCreateInfo *pCreateInfo) {
    VkLayerInstanceCreateInfo *chain = (VkLayerInstanceCreateInfo *)pCreateInfo->pNext;
    while (chain &&
           !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
             chain->function == VK_LAYER_LINK_INFO)) {
        chain = (VkLayerInstanceCreateInfo *)chain->pNext;
    }
    return chain;
}

static VkLayerDeviceCreateInfo *find_device_chain_info(const VkDeviceCreateInfo *pCreateInfo) {
    VkLayerDeviceCreateInfo *chain = (VkLayerDeviceCreateInfo *)pCreateInfo->pNext;
    while (chain &&
           !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
             chain->function == VK_LAYER_LINK_INFO)) {
        chain = (VkLayerDeviceCreateInfo *)chain->pNext;
    }
    return chain;
}

static void untrack_patched_mod_locked(dev_entry_t *dev, VkShaderModule mod) {
    for (patched_module_t **p = &dev->modules; *p; p = &(*p)->next) {
        if ((*p)->handle == mod) {
            patched_module_t *removed = *p;
            *p = removed->next;
            free(removed);
            return;
        }
    }
}

static bool is_patched_mod_locked(const dev_entry_t *dev, VkShaderModule mod) {
    for (const patched_module_t *p = dev->modules; p; p = p->next) {
        if (p->handle == mod) return true;
    }
    return false;
}

/* ---- Hooked Vulkan functions ---- */

static VKAPI_ATTR VkResult VKAPI_CALL passtrue_CreateShaderModule(
    VkDevice device,
    const VkShaderModuleCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkShaderModule *pShaderModule
) {
    PFN_vkCreateShaderModule next_fn = NULL;
    uint64_t probe_addr = 0;
    pthread_mutex_lock(&g_lock);
    dev_entry_t *de = find_dev_locked(dispatch_key(device));
    if (de) {
        next_fn = de->create_shader_module;
        probe_addr = de->probe_gpu_addr;
    }
    pthread_mutex_unlock(&g_lock);

    if (!next_fn) return VK_ERROR_INITIALIZATION_FAILED;

    if (!pCreateInfo || !pCreateInfo->pCode || pCreateInfo->codeSize < 20 ||
        (pCreateInfo->codeSize % 4) != 0) {
        return next_fn(device, pCreateInfo, pAllocator, pShaderModule);
    }

    uint32_t *patched_words = NULL;
    size_t patched_count = 0;
    passtrue_shader_kind_t kind = PASSTRUE_SHADER_NONE;
    char reason[128] = {0};

    passtrue_spv_status_t st = passtrue_patch_spirv_ex(
        pCreateInfo->pCode,
        pCreateInfo->codeSize / 4,
        probe_addr,
        &patched_words,
        &patched_count,
        &kind,
        reason,
        sizeof(reason)
    );

    if (st == PASSTRUE_SPV_PATCHED && patched_words && patched_count >= 5) {
        VkShaderModuleCreateInfo mod_ci = *pCreateInfo;
        mod_ci.pCode = patched_words;
        mod_ci.codeSize = patched_count * sizeof(uint32_t);

        patched_module_t *tracked = malloc(sizeof(*tracked));
        if (!tracked) {
            free(patched_words);
            pthread_mutex_lock(&g_lock);
            g_fallback_count++;
            snprintf(g_last_note, sizeof(g_last_note), "cannot track shader module; fell back to stock");
            write_runtime_state_locked();
            pthread_mutex_unlock(&g_lock);
            return next_fn(device, pCreateInfo, pAllocator, pShaderModule);
        }
        VkResult res = next_fn(device, &mod_ci, pAllocator, pShaderModule);
        free(patched_words);

        /* If driver rejected the probe-instrumented shader, retry cleanly without probe. */
        bool used_probe = (probe_addr != 0 && kind == PASSTRUE_SHADER_DISTORT_CK);
        if (res != VK_SUCCESS && used_probe) {
            uint32_t *plain_words = NULL;
            size_t plain_count = 0;
            passtrue_spv_status_t pst = passtrue_patch_spirv_ex(
                pCreateInfo->pCode,
                pCreateInfo->codeSize / 4,
                0,
                &plain_words,
                &plain_count,
                &kind,
                reason,
                sizeof(reason)
            );
            if (pst == PASSTRUE_SPV_PATCHED && plain_words && plain_count >= 5) {
                mod_ci.pCode = plain_words;
                mod_ci.codeSize = plain_count * sizeof(uint32_t);
                res = next_fn(device, &mod_ci, pAllocator, pShaderModule);
                patched_count = plain_count;
                used_probe = false;
            }
            free(plain_words);
        }

        if (res == VK_SUCCESS) {
            pthread_mutex_lock(&g_lock);
            tracked->handle = *pShaderModule;
            tracked->next = de->modules;
            de->modules = tracked;
            if (kind == PASSTRUE_SHADER_DISTORT_CK) g_distort_patched++;
            else if (kind == PASSTRUE_SHADER_FSHARP_CK) g_fsharp_patched++;
            snprintf(g_last_note, sizeof(g_last_note), "%s", reason);
            write_runtime_state_locked();
            pthread_mutex_unlock(&g_lock);
            if (used_probe) {
                pthread_once(&g_probe_thread_once, start_probe_monitor_once);
            }
            fprintf(stderr, "[frame-passtrue] %s (words %zu -> %zu%s)\n",
                    reason, pCreateInfo->codeSize / 4, patched_count,
                    used_probe ? ", probe" : "");
            return VK_SUCCESS;
        }

        free(tracked);
        /* Driver rejected patched module -> fail open to Valve's original SPIR-V */
        pthread_mutex_lock(&g_lock);
        g_fallback_count++;
        snprintf(g_last_note, sizeof(g_last_note), "driver rejected patched shader (%d), fell back to stock", (int)res);
        write_runtime_state_locked();
        pthread_mutex_unlock(&g_lock);
        fprintf(stderr, "[frame-passtrue] WARNING: driver rejected patched shader (%d), falling back to stock\n", (int)res);
        return next_fn(device, pCreateInfo, pAllocator, pShaderModule);
    }

    free(patched_words);

    if (st == PASSTRUE_SPV_FALLBACK_ABI) {
        pthread_mutex_lock(&g_lock);
        g_fallback_count++;
        snprintf(g_last_note, sizeof(g_last_note), "ABI fallback: %s", reason);
        write_runtime_state_locked();
        pthread_mutex_unlock(&g_lock);
        fprintf(stderr, "[frame-passtrue] WARNING: ABI fallback (%s), passing stock shader through\n", reason);
    }

    return next_fn(device, pCreateInfo, pAllocator, pShaderModule);
}

static VKAPI_ATTR void VKAPI_CALL passtrue_DestroyShaderModule(
    VkDevice device,
    VkShaderModule shaderModule,
    const VkAllocationCallbacks *pAllocator
) {
    PFN_vkDestroyShaderModule next_fn = NULL;
    pthread_mutex_lock(&g_lock);
    dev_entry_t *de = find_dev_locked(dispatch_key(device));
    if (de) next_fn = de->destroy_shader_module;
    if (de) untrack_patched_mod_locked(de, shaderModule);
    pthread_mutex_unlock(&g_lock);
    if (next_fn) next_fn(device, shaderModule, pAllocator);
}

typedef struct {
    PFN_vkCreateGraphicsPipelines fn;
    VkDevice device;
    VkPipelineCache pipelineCache;
    uint32_t createInfoCount;
    const VkGraphicsPipelineCreateInfo *pCreateInfos;
    const VkAllocationCallbacks *pAllocator;
    VkPipeline *pPipelines;
    VkResult result;
} pipe_compile_job_t;

static void *pipe_compile_worker(void *arg) {
    pipe_compile_job_t *j = (pipe_compile_job_t *)arg;
    /* Ensure this helper thread runs as normal SCHED_OTHER so cold Turnip NIR
     * compilation never hits SteamOS's 200ms RT RLIMIT_RTTIME (SIGXCPU) watchdog. */
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    (void)sched_setscheduler(0, SCHED_OTHER, &sp);
    j->result = j->fn(j->device, j->pipelineCache, j->createInfoCount,
                      j->pCreateInfos, j->pAllocator, j->pPipelines);
    return NULL;
}

static VKAPI_ATTR VkResult VKAPI_CALL passtrue_CreateGraphicsPipelines(
    VkDevice device,
    VkPipelineCache pipelineCache,
    uint32_t createInfoCount,
    const VkGraphicsPipelineCreateInfo *pCreateInfos,
    const VkAllocationCallbacks *pAllocator,
    VkPipeline *pPipelines
) {
    PFN_vkCreateGraphicsPipelines next_fn = NULL;
    bool touches_patched = false;

    pthread_mutex_lock(&g_lock);
    dev_entry_t *de = find_dev_locked(dispatch_key(device));
    if (de) next_fn = de->create_graphics_pipelines;
    if (de && pCreateInfos) {
        for (uint32_t i = 0; i < createInfoCount && !touches_patched; i++) {
            const VkGraphicsPipelineCreateInfo *ci = &pCreateInfos[i];
            if (!ci->pStages) continue;
            for (uint32_t s = 0; s < ci->stageCount; s++) {
                if (is_patched_mod_locked(de, ci->pStages[s].module)) {
                    touches_patched = true;
                    break;
                }
            }
        }
    }
    pthread_mutex_unlock(&g_lock);

    if (!next_fn) return VK_ERROR_INITIALIZATION_FAILED;

    if (touches_patched) {
        int pol = sched_getscheduler(0);
        if (pol >= 0) {
            int base_pol = pol & ~SCHED_RESET_ON_FORK;
            if (base_pol == SCHED_FIFO || base_pol == SCHED_RR) {
                pipe_compile_job_t job = {
                    .fn = next_fn,
                    .device = device,
                    .pipelineCache = pipelineCache,
                    .createInfoCount = createInfoCount,
                    .pCreateInfos = pCreateInfos,
                    .pAllocator = pAllocator,
                    .pPipelines = pPipelines,
                    .result = VK_ERROR_UNKNOWN,
                };
                pthread_attr_t attr;
                pthread_attr_init(&attr);
                pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
                pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
                struct sched_param sp;
                memset(&sp, 0, sizeof(sp));
                pthread_attr_setschedparam(&attr, &sp);

                pthread_t th;
                int rc = pthread_create(&th, &attr, pipe_compile_worker, &job);
                pthread_attr_destroy(&attr);
                if (rc == 0) {
                    pthread_join(th, NULL);
                    return job.result;
                }
            }
        }
    }

    return next_fn(device, pipelineCache, createInfoCount, pCreateInfos, pAllocator, pPipelines);
}

static VKAPI_ATTR VkResult VKAPI_CALL passtrue_CreateInstance(
    const VkInstanceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkInstance *pInstance
) {
    VkLayerInstanceCreateInfo *chain = find_instance_chain_info(pCreateInfo);
    if (!chain || !chain->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;

    PFN_vkGetInstanceProcAddr next_gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;

    PFN_vkCreateInstance next_ci = (PFN_vkCreateInstance)next_gipa(VK_NULL_HANDLE, "vkCreateInstance");
    if (!next_ci) return VK_ERROR_INITIALIZATION_FAILED;

    inst_entry_t *slot = calloc(1, sizeof(*slot));
    if (!slot) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkResult res = next_ci(pCreateInfo, pAllocator, pInstance);
    if (res != VK_SUCCESS) { free(slot); return res; }
    slot->key = dispatch_key(*pInstance);
    slot->api_version = (pCreateInfo && pCreateInfo->pApplicationInfo &&
                         pCreateInfo->pApplicationInfo->apiVersion)
                            ? pCreateInfo->pApplicationInfo->apiVersion
                            : VK_API_VERSION_1_0;
    slot->get_instance_proc_addr = next_gipa;
    slot->destroy_instance = (PFN_vkDestroyInstance)next_gipa(*pInstance, "vkDestroyInstance");
    slot->get_phys_features2 = (PFN_vkGetPhysicalDeviceFeatures2)next_gipa(*pInstance, "vkGetPhysicalDeviceFeatures2");
    if (!slot->get_phys_features2) {
        slot->get_phys_features2 = (PFN_vkGetPhysicalDeviceFeatures2)next_gipa(*pInstance, "vkGetPhysicalDeviceFeatures2KHR");
    }
    slot->get_phys_mem_props = (PFN_vkGetPhysicalDeviceMemoryProperties)next_gipa(*pInstance, "vkGetPhysicalDeviceMemoryProperties");
    slot->enum_dev_exts = (PFN_vkEnumerateDeviceExtensionProperties)next_gipa(*pInstance, "vkEnumerateDeviceExtensionProperties");
    pthread_mutex_lock(&g_lock);
    slot->next = g_insts;
    g_insts = slot;
    if (check_is_vrcompositor()) {
        write_runtime_state_locked();
    }
    pthread_mutex_unlock(&g_lock);

    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL passtrue_DestroyInstance(
    VkInstance instance,
    const VkAllocationCallbacks *pAllocator
) {
    if (instance == VK_NULL_HANDLE) return;
    PFN_vkDestroyInstance next_di = NULL;
    pthread_mutex_lock(&g_lock);
    inst_entry_t **link = &g_insts;
    while (*link && (*link)->key != dispatch_key(instance)) link = &(*link)->next;
    if (*link) {
        inst_entry_t *slot = *link;
        next_di = slot->destroy_instance;
        *link = slot->next;
        free(slot);
    }
    pthread_mutex_unlock(&g_lock);
    if (next_di) next_di(instance, pAllocator);
}

static bool phys_device_supports_bda(const inst_entry_t *inst, VkPhysicalDevice phys, bool *out_needs_ext) {
    *out_needs_ext = false;
    if (!inst || phys == VK_NULL_HANDLE || !inst->get_phys_features2 || !inst->get_phys_mem_props) {
        return false;
    }
    if (inst->api_version < VK_API_VERSION_1_2) {
        if (!inst->enum_dev_exts) return false;
        uint32_t count = 0;
        if (inst->enum_dev_exts(phys, NULL, &count, NULL) != VK_SUCCESS || count == 0) {
            return false;
        }
        VkExtensionProperties *exts = calloc(count, sizeof(*exts));
        if (!exts) return false;
        bool has_khr = false;
        if (inst->enum_dev_exts(phys, NULL, &count, exts) == VK_SUCCESS) {
            for (uint32_t i = 0; i < count; i++) {
                if (strcmp(exts[i].extensionName, VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0) {
                    has_khr = true;
                    break;
                }
            }
        }
        free(exts);
        if (!has_khr) return false;
        *out_needs_ext = true;
    }
    VkPhysicalDeviceBufferDeviceAddressFeatures bda = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES,
    };
    VkPhysicalDeviceFeatures2 f2 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &bda,
    };
    inst->get_phys_features2(phys, &f2);
    return bda.bufferDeviceAddress == VK_TRUE;
}

static void init_probe_buffer(
    const inst_entry_t *inst,
    VkPhysicalDevice phys,
    VkDevice dev,
    PFN_vkGetDeviceProcAddr next_gdpa,
    dev_entry_t *slot
) {
    PFN_vkCreateBuffer create_buf = (PFN_vkCreateBuffer)next_gdpa(dev, "vkCreateBuffer");
    PFN_vkDestroyBuffer destroy_buf = (PFN_vkDestroyBuffer)next_gdpa(dev, "vkDestroyBuffer");
    PFN_vkGetBufferMemoryRequirements get_reqs = (PFN_vkGetBufferMemoryRequirements)next_gdpa(dev, "vkGetBufferMemoryRequirements");
    PFN_vkAllocateMemory alloc_mem = (PFN_vkAllocateMemory)next_gdpa(dev, "vkAllocateMemory");
    PFN_vkFreeMemory free_mem = (PFN_vkFreeMemory)next_gdpa(dev, "vkFreeMemory");
    PFN_vkBindBufferMemory bind_mem = (PFN_vkBindBufferMemory)next_gdpa(dev, "vkBindBufferMemory");
    PFN_vkMapMemory map_mem = (PFN_vkMapMemory)next_gdpa(dev, "vkMapMemory");
    PFN_vkUnmapMemory unmap_mem = (PFN_vkUnmapMemory)next_gdpa(dev, "vkUnmapMemory");
    PFN_vkGetBufferDeviceAddress get_bda = (PFN_vkGetBufferDeviceAddress)next_gdpa(dev, "vkGetBufferDeviceAddress");
    if (!get_bda) {
        get_bda = (PFN_vkGetBufferDeviceAddress)next_gdpa(dev, "vkGetBufferDeviceAddressKHR");
    }
    if (!create_buf || !destroy_buf || !get_reqs || !alloc_mem || !free_mem ||
        !bind_mem || !map_mem || !unmap_mem || !get_bda || !inst->get_phys_mem_props) {
        return;
    }

    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 64,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VkBuffer buf = VK_NULL_HANDLE;
    if (create_buf(dev, &bci, NULL, &buf) != VK_SUCCESS) {
        return;
    }

    VkMemoryRequirements reqs;
    memset(&reqs, 0, sizeof(reqs));
    get_reqs(dev, buf, &reqs);

    VkPhysicalDeviceMemoryProperties mprops;
    memset(&mprops, 0, sizeof(mprops));
    inst->get_phys_mem_props(phys, &mprops);

    uint32_t want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t mem_idx = UINT32_MAX;
    for (uint32_t i = 0; i < mprops.memoryTypeCount; i++) {
        if ((reqs.memoryTypeBits & (1u << i)) &&
            (mprops.memoryTypes[i].propertyFlags & want) == want) {
            mem_idx = i;
            break;
        }
    }
    if (mem_idx == UINT32_MAX) {
        destroy_buf(dev, buf, NULL);
        return;
    }

    VkMemoryAllocateFlagsInfo flags_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
        .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT,
    };
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &flags_info,
        .allocationSize = reqs.size,
        .memoryTypeIndex = mem_idx,
    };
    VkDeviceMemory mem = VK_NULL_HANDLE;
    if (alloc_mem(dev, &mai, NULL, &mem) != VK_SUCCESS) {
        destroy_buf(dev, buf, NULL);
        return;
    }
    if (bind_mem(dev, buf, mem, 0) != VK_SUCCESS) {
        free_mem(dev, mem, NULL);
        destroy_buf(dev, buf, NULL);
        return;
    }
    void *mapped = NULL;
    if (map_mem(dev, mem, 0, 64, 0, &mapped) != VK_SUCCESS || !mapped) {
        free_mem(dev, mem, NULL);
        destroy_buf(dev, buf, NULL);
        return;
    }
    memset(mapped, 0, 64);

    VkBufferDeviceAddressInfo bdai = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
        .buffer = buf,
    };
    uint64_t addr = (uint64_t)get_bda(dev, &bdai);
    if (addr == 0) {
        unmap_mem(dev, mem);
        free_mem(dev, mem, NULL);
        destroy_buf(dev, buf, NULL);
        return;
    }

    slot->destroy_buffer = destroy_buf;
    slot->free_memory = free_mem;
    slot->unmap_memory = unmap_mem;
    slot->probe_buf = buf;
    slot->probe_mem = mem;
    slot->probe_mapped = (volatile uint32_t *)mapped;
    slot->probe_gpu_addr = addr;
}

static VKAPI_ATTR VkResult VKAPI_CALL passtrue_CreateDevice(
    VkPhysicalDevice physicalDevice,
    const VkDeviceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator,
    VkDevice *pDevice
) {
    VkLayerDeviceCreateInfo *chain = find_device_chain_info(pCreateInfo);
    if (!chain || !chain->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;

    PFN_vkGetInstanceProcAddr next_gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr next_gdpa = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;

    PFN_vkCreateDevice next_cd = (PFN_vkCreateDevice)next_gipa(VK_NULL_HANDLE, "vkCreateDevice");
    if (!next_cd) return VK_ERROR_INITIALIZATION_FAILED;

    dev_entry_t *slot = calloc(1, sizeof(*slot));
    if (!slot) return VK_ERROR_OUT_OF_HOST_MEMORY;

    inst_entry_t inst_copy = {0};
    bool have_inst = false;
    if (physicalDevice != VK_NULL_HANDLE && check_is_vrcompositor()) {
        pthread_mutex_lock(&g_lock);
        inst_entry_t *ie = find_inst_locked(dispatch_key(physicalDevice));
        if (ie) {
            inst_copy = *ie;
            have_inst = true;
        }
        pthread_mutex_unlock(&g_lock);
    }

    bool bda_enabled = false;
    bool modified_ci = false;
    VkDeviceCreateInfo mod_ci = *pCreateInfo;
    VkPhysicalDeviceBufferDeviceAddressFeatures bda_feat = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES,
        .bufferDeviceAddress = VK_TRUE,
    };
    const char **ext_list = NULL;

    if (have_inst) {
        bool needs_ext = false;
        if (phys_device_supports_bda(&inst_copy, physicalDevice, &needs_ext)) {
            bool has_v12 = false;
            bool has_bda_struct = false;
            bool already_enabled = false;
            for (const VkBaseInStructure *s = (const VkBaseInStructure *)pCreateInfo->pNext;
                 s; s = s->pNext) {
                if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
                    has_v12 = true;
                    if (((const VkPhysicalDeviceVulkan12Features *)s)->bufferDeviceAddress == VK_TRUE) {
                        already_enabled = true;
                    }
                } else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES) {
                    has_bda_struct = true;
                    if (((const VkPhysicalDeviceBufferDeviceAddressFeatures *)s)->bufferDeviceAddress == VK_TRUE) {
                        already_enabled = true;
                    }
                }
            }
            if (already_enabled) {
                bda_enabled = true;
            } else if (!has_v12 && !has_bda_struct) {
                bda_feat.pNext = (void *)mod_ci.pNext;
                mod_ci.pNext = &bda_feat;
                bda_enabled = true;
                modified_ci = true;
            }
            if (bda_enabled && needs_ext) {
                bool has_ext = false;
                for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; i++) {
                    if (strcmp(pCreateInfo->ppEnabledExtensionNames[i],
                               VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0) {
                        has_ext = true;
                        break;
                    }
                }
                if (!has_ext) {
                    ext_list = malloc((size_t)(pCreateInfo->enabledExtensionCount + 1) * sizeof(const char *));
                    if (ext_list) {
                        if (pCreateInfo->enabledExtensionCount > 0) {
                            memcpy(ext_list, pCreateInfo->ppEnabledExtensionNames,
                                   (size_t)pCreateInfo->enabledExtensionCount * sizeof(const char *));
                        }
                        ext_list[pCreateInfo->enabledExtensionCount] = VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME;
                        mod_ci.enabledExtensionCount = pCreateInfo->enabledExtensionCount + 1;
                        mod_ci.ppEnabledExtensionNames = ext_list;
                        modified_ci = true;
                    } else {
                        mod_ci = *pCreateInfo;
                        bda_enabled = false;
                        modified_ci = false;
                    }
                }
            }
        }
    }

    VkResult res = next_cd(physicalDevice, modified_ci ? &mod_ci : pCreateInfo, pAllocator, pDevice);
    free(ext_list);
    if (res != VK_SUCCESS && modified_ci) {
        /* Fail open: retry device creation completely unmodified */
        bda_enabled = false;
        res = next_cd(physicalDevice, pCreateInfo, pAllocator, pDevice);
    }
    if (res != VK_SUCCESS) { free(slot); return res; }
    slot->key = dispatch_key(*pDevice);
    slot->device_handle = *pDevice;
    slot->get_device_proc_addr = next_gdpa;
    slot->destroy_device = (PFN_vkDestroyDevice)next_gdpa(*pDevice, "vkDestroyDevice");
    slot->create_shader_module = (PFN_vkCreateShaderModule)next_gdpa(*pDevice, "vkCreateShaderModule");
    slot->destroy_shader_module = (PFN_vkDestroyShaderModule)next_gdpa(*pDevice, "vkDestroyShaderModule");
    slot->create_graphics_pipelines = (PFN_vkCreateGraphicsPipelines)next_gdpa(*pDevice, "vkCreateGraphicsPipelines");
    if (have_inst && bda_enabled) {
        init_probe_buffer(&inst_copy, physicalDevice, *pDevice, next_gdpa, slot);
    }
    pthread_mutex_lock(&g_lock);
    slot->next = g_devs;
    g_devs = slot;
    pthread_mutex_unlock(&g_lock);

    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL passtrue_DestroyDevice(
    VkDevice device,
    const VkAllocationCallbacks *pAllocator
) {
    if (device == VK_NULL_HANDLE) return;
    PFN_vkDestroyDevice next_dd = NULL;
    dev_entry_t *removed = NULL;
    pthread_mutex_lock(&g_lock);
    dev_entry_t **link = &g_devs;
    while (*link && (*link)->key != dispatch_key(device)) link = &(*link)->next;
    if (*link) {
        removed = *link;
        next_dd = removed->destroy_device;
        *link = removed->next;
        while (removed->modules) untrack_patched_mod_locked(removed, removed->modules->handle);
    }
    pthread_mutex_unlock(&g_lock);
    if (removed) {
        if (removed->probe_mapped && removed->unmap_memory && removed->probe_mem != VK_NULL_HANDLE) {
            removed->unmap_memory(device, removed->probe_mem);
        }
        if (removed->probe_mem != VK_NULL_HANDLE && removed->free_memory) {
            removed->free_memory(device, removed->probe_mem, NULL);
        }
        if (removed->probe_buf != VK_NULL_HANDLE && removed->destroy_buffer) {
            removed->destroy_buffer(device, removed->probe_buf, NULL);
        }
        free(removed);
    }
    if (next_dd) next_dd(device, pAllocator);
}

/* ---- Exported Khronos Layer Entry Points ---- */

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL passtrue_GetDeviceProcAddr(VkDevice device, const char *pName) {
    if (!pName) return NULL;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)passtrue_GetDeviceProcAddr;
    if (strcmp(pName, "vkDestroyDevice") == 0) return (PFN_vkVoidFunction)passtrue_DestroyDevice;
    if (check_is_vrcompositor()) {
        if (strcmp(pName, "vkCreateShaderModule") == 0) return (PFN_vkVoidFunction)passtrue_CreateShaderModule;
        if (strcmp(pName, "vkDestroyShaderModule") == 0) return (PFN_vkVoidFunction)passtrue_DestroyShaderModule;
        if (strcmp(pName, "vkCreateGraphicsPipelines") == 0) return (PFN_vkVoidFunction)passtrue_CreateGraphicsPipelines;
    }

    PFN_vkGetDeviceProcAddr next_gdpa = NULL;
    if (device != VK_NULL_HANDLE) {
        pthread_mutex_lock(&g_lock);
        dev_entry_t *slot = find_dev_locked(dispatch_key(device));
        if (slot) next_gdpa = slot->get_device_proc_addr;
        pthread_mutex_unlock(&g_lock);
    }
    return next_gdpa ? next_gdpa(device, pName) : NULL;
}

__attribute__((visibility("default")))
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL passtrue_GetInstanceProcAddr(VkInstance instance, const char *pName) {
    if (!pName) return NULL;
    if (strcmp(pName, "vkGetInstanceProcAddr") == 0) return (PFN_vkVoidFunction)passtrue_GetInstanceProcAddr;
    if (strcmp(pName, "vkCreateInstance") == 0) return (PFN_vkVoidFunction)passtrue_CreateInstance;
    if (strcmp(pName, "vkDestroyInstance") == 0) return (PFN_vkVoidFunction)passtrue_DestroyInstance;
    if (strcmp(pName, "vkCreateDevice") == 0) return (PFN_vkVoidFunction)passtrue_CreateDevice;
    if (strcmp(pName, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)passtrue_GetDeviceProcAddr;
    if (strcmp(pName, "vkDestroyDevice") == 0) return (PFN_vkVoidFunction)passtrue_DestroyDevice;
    if (check_is_vrcompositor()) {
        if (strcmp(pName, "vkCreateShaderModule") == 0) return (PFN_vkVoidFunction)passtrue_CreateShaderModule;
        if (strcmp(pName, "vkDestroyShaderModule") == 0) return (PFN_vkVoidFunction)passtrue_DestroyShaderModule;
        if (strcmp(pName, "vkCreateGraphicsPipelines") == 0) return (PFN_vkVoidFunction)passtrue_CreateGraphicsPipelines;
    }

    PFN_vkGetInstanceProcAddr next_gipa = NULL;
    if (instance != VK_NULL_HANDLE) {
        pthread_mutex_lock(&g_lock);
        inst_entry_t *slot = find_inst_locked(dispatch_key(instance));
        if (slot) next_gipa = slot->get_instance_proc_addr;
        pthread_mutex_unlock(&g_lock);
    }
    return next_gipa ? next_gipa(instance, pName) : NULL;
}

__attribute__((visibility("default")))
VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (pVersionStruct->loaderLayerInterfaceVersion > 2) {
        pVersionStruct->loaderLayerInterfaceVersion = 2;
    }
    pVersionStruct->pfnGetInstanceProcAddr = passtrue_GetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr = passtrue_GetDeviceProcAddr;
    pVersionStruct->pfnGetPhysicalDeviceProcAddr = NULL;
    return VK_SUCCESS;
}
