#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

/* Minimal Android hardware/hwvulkan.h ABI for LP64 */
typedef struct hw_module_methods_t hw_module_methods_t;
typedef struct hw_device_t hw_device_t;

typedef struct hw_module_t {
	uint32_t tag;
	uint16_t module_api_version;
	uint16_t hal_api_version;
	const char *id;
	const char *name;
	const char *author;
	hw_module_methods_t *methods;
	void *dso;
	uint64_t reserved[32 - 7];
} hw_module_t;

struct hw_module_methods_t {
	int (*open)(const struct hw_module_t *module, const char *id,
		    struct hw_device_t **device);
};

struct hw_device_t {
	uint32_t tag;
	uint32_t version;
	struct hw_module_t *module;
	uint64_t reserved[12];
	int (*close)(struct hw_device_t *device);
};

typedef struct hwvulkan_device_t {
	struct hw_device_t common;
	PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
	PFN_vkCreateInstance CreateInstance;
	PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
} hwvulkan_device_t;

extern int hw_get_module(const char *id, const struct hw_module_t **module);

static pthread_mutex_t icd_lock = PTHREAD_MUTEX_INITIALIZER;
static hwvulkan_device_t *hwdev = NULL;

static hwvulkan_device_t *get_hwdev(void)
{
	pthread_mutex_lock(&icd_lock);
	if (!hwdev) {
		const hw_module_t *mod = NULL;
		if (hw_get_module("vulkan", &mod) == 0 && mod && mod->methods && mod->methods->open) {
			hw_device_t *dev = NULL;
			if (mod->methods->open(mod, "vk0", &dev) == 0 && dev)
				hwdev = (hwvulkan_device_t *)dev;
		}
	}
	pthread_mutex_unlock(&icd_lock);
	return hwdev;
}

__attribute__((visibility("default")))
VkResult vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *pSupportedVersion)
{
	if (!pSupportedVersion)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (*pSupportedVersion > 5)
		*pSupportedVersion = 5;
	return VK_SUCCESS;
}

__attribute__((visibility("default")))
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance instance, const char *pName)
{
	hwvulkan_device_t *dev = get_hwdev();
	if (!dev || !pName)
		return NULL;

	if (!instance) {
		if (strcmp(pName, "vkEnumerateInstanceExtensionProperties") == 0)
			return (PFN_vkVoidFunction)dev->EnumerateInstanceExtensionProperties;
		if (strcmp(pName, "vkCreateInstance") == 0)
			return (PFN_vkVoidFunction)dev->CreateInstance;
	}

	return dev->GetInstanceProcAddr(instance, pName);
}
