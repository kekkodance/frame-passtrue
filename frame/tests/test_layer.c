/* Exercise the layer with an in-process Vulkan loader and driver stub. */
#include "../src/layer.c"
#undef NDEBUG
#include <assert.h>

enum { OBJECTS = 40, MODULES = 70 };
static void *instances[OBJECTS], *devices[OBJECTS];
static unsigned created_instances, created_devices, destroyed_instances, destroyed_devices;
static uintptr_t next_module;
static bool reject_patch;
static const uint32_t *original;

static VkResult create_instance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a,
                                VkInstance *out) {
    (void)ci; (void)a;
    void **slot = &instances[created_instances++];
    *slot = slot;
    *out = (VkInstance)slot;
    return VK_SUCCESS;
}

static VkResult create_device(VkPhysicalDevice gpu, const VkDeviceCreateInfo *ci,
                              const VkAllocationCallbacks *a, VkDevice *out) {
    (void)gpu; (void)ci; (void)a;
    void **slot = &devices[created_devices++];
    *slot = slot;
    *out = (VkDevice)slot;
    return VK_SUCCESS;
}

static void destroy_instance(VkInstance instance, const VkAllocationCallbacks *a) {
    (void)instance; (void)a;
    ++destroyed_instances;
}

static void destroy_device(VkDevice device, const VkAllocationCallbacks *a) {
    (void)device; (void)a;
    ++destroyed_devices;
}

static VkResult create_module(VkDevice device, const VkShaderModuleCreateInfo *ci,
                              const VkAllocationCallbacks *a, VkShaderModule *out) {
    (void)device; (void)a;
    if (reject_patch && ci->pCode != original) return VK_ERROR_UNKNOWN;
    assert((ci->pCode == original) == reject_patch);
    *out = (VkShaderModule)++next_module;
    return VK_SUCCESS;
}

static PFN_vkVoidFunction get_instance_proc(VkInstance instance, const char *name) {
    (void)instance;
    if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)create_instance;
    if (!strcmp(name, "vkDestroyInstance")) return (PFN_vkVoidFunction)destroy_instance;
    if (!strcmp(name, "vkCreateDevice")) return (PFN_vkVoidFunction)create_device;
    return NULL;
}

static PFN_vkVoidFunction get_device_proc(VkDevice device, const char *name) {
    (void)device;
    if (!strcmp(name, "vkDestroyDevice")) return (PFN_vkVoidFunction)destroy_device;
    if (!strcmp(name, "vkCreateShaderModule")) return (PFN_vkVoidFunction)create_module;
    return NULL;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    FILE *f = fopen(argv[1], "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    long length = ftell(f);
    assert(length > 0);
    rewind(f);
    uint32_t *words = malloc((size_t)length);
    assert(words && fread(words, (size_t)length, 1, f) == 1);
    fclose(f);
    original = words;
    VkShaderModuleCreateInfo shader = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = (size_t)length, .pCode = words};
    VkInstance inst[OBJECTS];
    VkDevice dev[OBJECTS];
    for (unsigned i = 0; i < OBJECTS; ++i) {
        VkLayerInstanceLink il = {.pfnNextGetInstanceProcAddr = get_instance_proc};
        VkLayerInstanceCreateInfo ic = {.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
                                        .function = VK_LAYER_LINK_INFO, .u.pLayerInfo = &il};
        VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pNext = &ic};
        assert(passtrue_CreateInstance(&ici, NULL, &inst[i]) == VK_SUCCESS);
        VkLayerDeviceLink dl = {.pfnNextGetInstanceProcAddr = get_instance_proc,
                                .pfnNextGetDeviceProcAddr = get_device_proc};
        VkLayerDeviceCreateInfo dc = {.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                      .function = VK_LAYER_LINK_INFO, .u.pLayerInfo = &dl};
        VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &dc};
        assert(passtrue_CreateDevice(VK_NULL_HANDLE, &dci, NULL, &dev[i]) == VK_SUCCESS);
    }
    dev_entry_t *first = find_dev_locked(dispatch_key(dev[0]));
    dev_entry_t *last = find_dev_locked(dispatch_key(dev[OBJECTS-1]));
    assert(first && last && first != last);
    VkShaderModule modules[MODULES], other;
    for (unsigned i = 0; i < MODULES; ++i) {
        assert(passtrue_CreateShaderModule(dev[0], &shader, NULL, &modules[i]) == VK_SUCCESS);
        assert(is_patched_mod_locked(first, modules[i]));
    }
    /* A second device can reuse the same numeric handle independently. */
    next_module = 0;
    assert(passtrue_CreateShaderModule(dev[OBJECTS-1], &shader, NULL, &other) == VK_SUCCESS);
    assert(other == modules[0] && is_patched_mod_locked(last, other));
    passtrue_DestroyShaderModule(dev[0], modules[0], NULL);
    assert(!is_patched_mod_locked(first, other) && is_patched_mod_locked(last, other));
    reject_patch = true;
    assert(passtrue_CreateShaderModule(dev[OBJECTS-1], &shader, NULL, &other) == VK_SUCCESS);
    assert(g_fallback_count == 1 && !is_patched_mod_locked(last, other));
    for (unsigned i = 0; i < OBJECTS; ++i) {
        passtrue_DestroyDevice(dev[i], NULL);
        passtrue_DestroyInstance(inst[i], NULL);
    }
    assert(!g_insts && !g_devs && destroyed_devices == OBJECTS && destroyed_instances == OBJECTS);
    free(words);
    puts("Vulkan dispatch and per-device module tests passed");
    return 0;
}
