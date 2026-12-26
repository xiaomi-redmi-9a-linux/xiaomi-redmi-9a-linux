#define _GNU_SOURCE
#define VK_USE_PLATFORM_WAYLAND_KHR

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <drm/drm_fourcc.h>
#include <wayland-client.h>
#include <vulkan/vulkan.h>
#include "linux-dmabuf-unstable-v1-client-protocol.h"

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

/* Captured driver instance/device state */
static VkInstance g_instance = VK_NULL_HANDLE;
static VkPhysicalDevice g_phys_dev = VK_NULL_HANDLE;
static PFN_vkGetDeviceProcAddr drv_GetDeviceProcAddr = NULL;
static PFN_vkEnumerateDeviceExtensionProperties drv_EnumerateDeviceExtensionProperties = NULL;
static PFN_vkCreateDevice drv_CreateDevice = NULL;
static PFN_vkGetPhysicalDeviceProperties drv_GetPhysicalDeviceProperties = NULL;
static PFN_vkGetPhysicalDeviceProperties2 drv_GetPhysicalDeviceProperties2 = NULL;
static PFN_vkGetPhysicalDeviceFeatures2 drv_GetPhysicalDeviceFeatures2 = NULL;
static PFN_vkGetPhysicalDeviceMemoryProperties drv_GetPhysicalDeviceMemoryProperties = NULL;
static PFN_vkGetPhysicalDeviceQueueFamilyProperties drv_GetPhysicalDeviceQueueFamilyProperties = NULL;

typedef struct {
	VkDevice device;
	uint32_t queue_family_index;
	VkQueue queue;
	VkPhysicalDeviceMemoryProperties mem_props;
	PFN_vkDeviceWaitIdle DeviceWaitIdle;
	PFN_vkGetDeviceQueue GetDeviceQueue;
	PFN_vkCreateImage CreateImage;
	PFN_vkDestroyImage DestroyImage;
	PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
	PFN_vkGetImageSubresourceLayout GetImageSubresourceLayout;
	PFN_vkAllocateMemory AllocateMemory;
	PFN_vkFreeMemory FreeMemory;
	PFN_vkGetMemoryFdKHR GetMemoryFdKHR;
	PFN_vkBindImageMemory BindImageMemory;
	PFN_vkCreateBuffer CreateBuffer;
	PFN_vkDestroyBuffer DestroyBuffer;
	PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
	PFN_vkBindBufferMemory BindBufferMemory;
	PFN_vkMapMemory MapMemory;
	PFN_vkUnmapMemory UnmapMemory;
	PFN_vkCreateCommandPool CreateCommandPool;
	PFN_vkDestroyCommandPool DestroyCommandPool;
	PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
	PFN_vkFreeCommandBuffers FreeCommandBuffers;
	PFN_vkBeginCommandBuffer BeginCommandBuffer;
	PFN_vkEndCommandBuffer EndCommandBuffer;
	PFN_vkResetCommandBuffer ResetCommandBuffer;
	PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
	PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
	PFN_vkQueueSubmit QueueSubmit;
	PFN_vkQueueWaitIdle QueueWaitIdle;
	PFN_vkCreateSemaphore CreateSemaphore;
	PFN_vkDestroySemaphore DestroySemaphore;
} PvrDeviceCtx;

static PvrDeviceCtx g_dev;

/* --- Timeline Semaphore Emulation (Vulkan 1.2 core) --- */
#define MAX_TIMELINE_SEMS 256
#define TL_MAGIC 0x544C53454D3132ULL

typedef struct {
	uint64_t magic;
	uint64_t value;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	bool in_use;
} PvrTimelineSem;

static PvrTimelineSem g_tl_sems[MAX_TIMELINE_SEMS];
static pthread_mutex_t g_tl_lock = PTHREAD_MUTEX_INITIALIZER;

static PvrTimelineSem *tl_from_handle(VkSemaphore sem)
{
	uintptr_t raw = (uintptr_t)sem;
	for (int i = 0; i < MAX_TIMELINE_SEMS; i++) {
		if (g_tl_sems[i].in_use && (uintptr_t)&g_tl_sems[i] == raw)
			return &g_tl_sems[i];
	}
	return NULL;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_CreateSemaphore(
	VkDevice device,
	const VkSemaphoreCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkSemaphore *pSemaphore)
{
	if (!pCreateInfo || !pSemaphore)
		return VK_ERROR_INITIALIZATION_FAILED;

	const VkSemaphoreTypeCreateInfo *tci = NULL;
	for (const VkBaseInStructure *st = (const VkBaseInStructure *)pCreateInfo->pNext;
	     st; st = st->pNext) {
		if (st->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO) {
			tci = (const VkSemaphoreTypeCreateInfo *)st;
			break;
		}
	}

	if (tci && tci->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE) {
		pthread_mutex_lock(&g_tl_lock);
		for (int i = 0; i < MAX_TIMELINE_SEMS; i++) {
			if (!g_tl_sems[i].in_use) {
				g_tl_sems[i].in_use = true;
				g_tl_sems[i].magic = TL_MAGIC;
				g_tl_sems[i].value = tci->initialValue;
				pthread_mutex_init(&g_tl_sems[i].mu, NULL);
				pthread_cond_init(&g_tl_sems[i].cv, NULL);
				*pSemaphore = (VkSemaphore)(uintptr_t)&g_tl_sems[i];
				pthread_mutex_unlock(&g_tl_lock);
				return VK_SUCCESS;
			}
		}
		pthread_mutex_unlock(&g_tl_lock);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	return g_dev.CreateSemaphore(device, pCreateInfo, pAllocator, pSemaphore);
}

static VKAPI_ATTR void VKAPI_CALL pvr_DestroySemaphore(
	VkDevice device,
	VkSemaphore semaphore,
	const VkAllocationCallbacks *pAllocator)
{
	PvrTimelineSem *ts = tl_from_handle(semaphore);
	if (ts) {
		pthread_mutex_lock(&g_tl_lock);
		pthread_cond_destroy(&ts->cv);
		pthread_mutex_destroy(&ts->mu);
		ts->in_use = false;
		pthread_mutex_unlock(&g_tl_lock);
		return;
	}
	if (g_dev.DestroySemaphore)
		g_dev.DestroySemaphore(device, semaphore, pAllocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_GetSemaphoreCounterValue(
	VkDevice device,
	VkSemaphore semaphore,
	uint64_t *pValue)
{
	(void)device;
	PvrTimelineSem *ts = tl_from_handle(semaphore);
	if (!ts || !pValue)
		return VK_ERROR_INITIALIZATION_FAILED;
	pthread_mutex_lock(&ts->mu);
	*pValue = ts->value;
	pthread_mutex_unlock(&ts->mu);
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_SignalSemaphore(
	VkDevice device,
	const VkSemaphoreSignalInfo *pSignalInfo)
{
	(void)device;
	if (!pSignalInfo)
		return VK_ERROR_INITIALIZATION_FAILED;
	PvrTimelineSem *ts = tl_from_handle(pSignalInfo->semaphore);
	if (!ts)
		return VK_SUCCESS;
	pthread_mutex_lock(&ts->mu);
	if (pSignalInfo->value > ts->value)
		ts->value = pSignalInfo->value;
	pthread_cond_broadcast(&ts->cv);
	pthread_mutex_unlock(&ts->mu);
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_WaitSemaphores(
	VkDevice device,
	const VkSemaphoreWaitInfo *pWaitInfo,
	uint64_t timeout)
{
	(void)device;
	if (!pWaitInfo)
		return VK_ERROR_INITIALIZATION_FAILED;
	for (uint32_t i = 0; i < pWaitInfo->semaphoreCount; i++) {
		PvrTimelineSem *ts = tl_from_handle(pWaitInfo->pSemaphores[i]);
		if (!ts)
			continue;
		uint64_t target = pWaitInfo->pValues ? pWaitInfo->pValues[i] : 0;
		pthread_mutex_lock(&ts->mu);
		if (timeout == 0 && ts->value < target) {
			pthread_mutex_unlock(&ts->mu);
			return VK_TIMEOUT;
		}
		while (ts->value < target) {
			if (timeout == UINT64_MAX) {
				pthread_cond_wait(&ts->cv, &ts->mu);
			} else {
				struct timespec absts;
				clock_gettime(CLOCK_REALTIME, &absts);
				uint64_t ns = absts.tv_nsec + (timeout % 1000000000ULL);
				absts.tv_sec += (time_t)(timeout / 1000000000ULL + ns / 1000000000ULL);
				absts.tv_nsec = (long)(ns % 1000000000ULL);
				if (pthread_cond_timedwait(&ts->cv, &ts->mu, &absts) == ETIMEDOUT &&
				    ts->value < target) {
					pthread_mutex_unlock(&ts->mu);
					return VK_TIMEOUT;
				}
			}
		}
		pthread_mutex_unlock(&ts->mu);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_QueueSubmit(
	VkQueue queue,
	uint32_t submitCount,
	const VkSubmitInfo *pSubmits,
	VkFence fence)
{
	if (submitCount == 0 || !pSubmits)
		return g_dev.QueueSubmit(queue, submitCount, pSubmits, fence);

	bool has_tl = false;
	for (uint32_t i = 0; i < submitCount; i++) {
		for (const VkBaseInStructure *st = (const VkBaseInStructure *)pSubmits[i].pNext;
		     st; st = st->pNext) {
			if (st->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
				has_tl = true;
				break;
			}
		}
		for (uint32_t j = 0; j < pSubmits[i].waitSemaphoreCount && !has_tl; j++) {
			if (tl_from_handle(pSubmits[i].pWaitSemaphores[j]))
				has_tl = true;
		}
		for (uint32_t j = 0; j < pSubmits[i].signalSemaphoreCount && !has_tl; j++) {
			if (tl_from_handle(pSubmits[i].pSignalSemaphores[j]))
				has_tl = true;
		}
	}

	if (!has_tl)
		return g_dev.QueueSubmit(queue, submitCount, pSubmits, fence);

	VkResult last_res = VK_SUCCESS;
	for (uint32_t i = 0; i < submitCount; i++) {
		const VkTimelineSemaphoreSubmitInfo *tli = NULL;
		for (const VkBaseInStructure *st = (const VkBaseInStructure *)pSubmits[i].pNext;
		     st; st = st->pNext) {
			if (st->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
				tli = (const VkTimelineSemaphoreSubmitInfo *)st;
				break;
			}
		}

		VkSubmitInfo si = pSubmits[i];
		si.pNext = NULL;

		VkSemaphore wait_sems[32];
		VkPipelineStageFlags wait_stages[32];
		uint32_t wc = 0;
		for (uint32_t j = 0; j < pSubmits[i].waitSemaphoreCount; j++) {
			PvrTimelineSem *ts = tl_from_handle(pSubmits[i].pWaitSemaphores[j]);
			if (ts) {
				uint64_t val = (tli && tli->pWaitSemaphoreValues &&
						j < tli->waitSemaphoreValueCount)
					       ? tli->pWaitSemaphoreValues[j] : 0;
				pthread_mutex_lock(&ts->mu);
				while (ts->value < val)
					pthread_cond_wait(&ts->cv, &ts->mu);
				pthread_mutex_unlock(&ts->mu);
			} else if (wc < 32) {
				wait_sems[wc] = pSubmits[i].pWaitSemaphores[j];
				wait_stages[wc] = pSubmits[i].pWaitDstStageMask
						  ? pSubmits[i].pWaitDstStageMask[j]
						  : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
				wc++;
			}
		}
		si.waitSemaphoreCount = wc;
		si.pWaitSemaphores = wc ? wait_sems : NULL;
		si.pWaitDstStageMask = wc ? wait_stages : NULL;

		VkSemaphore sig_sems[32];
		uint32_t sc_n = 0;
		for (uint32_t j = 0; j < pSubmits[i].signalSemaphoreCount; j++) {
			if (!tl_from_handle(pSubmits[i].pSignalSemaphores[j]) && sc_n < 32)
				sig_sems[sc_n++] = pSubmits[i].pSignalSemaphores[j];
		}
		si.signalSemaphoreCount = sc_n;
		si.pSignalSemaphores = sc_n ? sig_sems : NULL;

		VkFence f = (i == submitCount - 1) ? fence : VK_NULL_HANDLE;
		last_res = g_dev.QueueSubmit(queue, 1, &si, f);

		bool has_tl_sig = false;
		for (uint32_t j = 0; j < pSubmits[i].signalSemaphoreCount; j++) {
			if (tl_from_handle(pSubmits[i].pSignalSemaphores[j])) {
				has_tl_sig = true;
				break;
			}
		}
		if (has_tl_sig) {
			g_dev.QueueWaitIdle(queue);
			for (uint32_t j = 0; j < pSubmits[i].signalSemaphoreCount; j++) {
				PvrTimelineSem *ts = tl_from_handle(pSubmits[i].pSignalSemaphores[j]);
				if (ts) {
					uint64_t val = (tli && tli->pSignalSemaphoreValues &&
							j < tli->signalSemaphoreValueCount)
						       ? tli->pSignalSemaphoreValues[j] : 0;
					pthread_mutex_lock(&ts->mu);
					if (val > ts->value)
						ts->value = val;
					pthread_cond_broadcast(&ts->cv);
					pthread_mutex_unlock(&ts->mu);
				}
			}
		}
	}
	return last_res;
}

typedef struct {
	struct wl_display *dpy;
	struct wl_surface *surface;
	struct wl_shm *shm;
	struct zwp_linux_dmabuf_v1 *dmabuf;
	struct wl_event_queue *queue;
} PvrWlSurface;

#define MAX_SWAPCHAIN_IMAGES 3

typedef struct {
	VkImage image;
	VkDeviceMemory image_mem;
	VkBuffer staging_buf;
	VkDeviceMemory staging_mem;
	void *staging_ptr;
	struct wl_buffer *wl_buf;
	void *shm_ptr;
	size_t shm_size;
	VkCommandBuffer cmd;
	bool is_dmabuf;
	bool busy;
} PvrSwapImage;

typedef struct {
	PvrWlSurface *surf;
	VkFormat format;
	uint32_t width;
	uint32_t height;
	uint32_t image_count;
	uint32_t next_idx;
	VkCommandPool cmd_pool;
	PvrSwapImage images[MAX_SWAPCHAIN_IMAGES];
} PvrWlSwapchain;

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

static int create_shm_fd(size_t size)
{
	char tmpl[] = "/tmp/pvr-vk-shm-XXXXXX";
	int fd = mkstemp(tmpl);
	if (fd < 0)
		return -1;
	unlink(tmpl);
	if (ftruncate(fd, (off_t)size) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static int32_t find_mem_type(const VkPhysicalDeviceMemoryProperties *props,
			     uint32_t type_bits, VkMemoryPropertyFlags req)
{
	for (uint32_t i = 0; i < props->memoryTypeCount; i++) {
		if ((type_bits & (1u << i)) &&
		    (props->memoryTypes[i].propertyFlags & req) == req) {
			return (int32_t)i;
		}
	}
	return -1;
}

/* Wayland registry listener to bind wl_shm on a private queue */
static void wl_reg_global(void *data, struct wl_registry *reg,
			  uint32_t name, const char *iface, uint32_t ver)
{
	PvrWlSurface *s = (PvrWlSurface *)data;
	if (strcmp(iface, wl_shm_interface.name) == 0 && !s->shm) {
		s->shm = (struct wl_shm *)wl_registry_bind(reg, name, &wl_shm_interface, 1);
	} else if (strcmp(iface, zwp_linux_dmabuf_v1_interface.name) == 0 && !s->dmabuf && ver >= 2) {
		uint32_t v = ver >= 3 ? 3 : 2;
		s->dmabuf = (struct zwp_linux_dmabuf_v1 *)wl_registry_bind(
			reg, name, &zwp_linux_dmabuf_v1_interface, v);
	}
}

static void wl_reg_remove(void *data, struct wl_registry *reg, uint32_t name)
{
	(void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener wl_reg_listener = {
	.global = wl_reg_global,
	.global_remove = wl_reg_remove,
};

static void wl_buf_release(void *data, struct wl_buffer *buf)
{
	(void)buf;
	PvrSwapImage *img = (PvrSwapImage *)data;
	img->busy = false;
}

static const struct wl_buffer_listener wl_buf_listener = {
	.release = wl_buf_release,
};

/* --- VK_KHR_surface & VK_KHR_wayland_surface --- */

static VKAPI_ATTR VkResult VKAPI_CALL pvr_CreateWaylandSurfaceKHR(
	VkInstance instance,
	const VkWaylandSurfaceCreateInfoKHR *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkSurfaceKHR *pSurface)
{
	(void)instance;
	(void)pAllocator;
	if (!pCreateInfo || !pCreateInfo->display || !pCreateInfo->surface || !pSurface)
		return VK_ERROR_INITIALIZATION_FAILED;

	PvrWlSurface *s = (PvrWlSurface *)calloc(1, sizeof(PvrWlSurface));
	if (!s)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	s->dpy = pCreateInfo->display;
	s->surface = pCreateInfo->surface;
	s->queue = wl_display_create_queue(s->dpy);
	if (!s->queue) {
		free(s);
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	struct wl_registry *reg = wl_display_get_registry(s->dpy);
	wl_proxy_set_queue((struct wl_proxy *)reg, s->queue);
	wl_registry_add_listener(reg, &wl_reg_listener, s);
	wl_display_roundtrip_queue(s->dpy, s->queue);
	wl_registry_destroy(reg);

	if (!s->shm) {
		wl_event_queue_destroy(s->queue);
		free(s);
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	*pSurface = (VkSurfaceKHR)(uintptr_t)s;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pvr_DestroySurfaceKHR(
	VkInstance instance,
	VkSurfaceKHR surface,
	const VkAllocationCallbacks *pAllocator)
{
	(void)instance;
	(void)pAllocator;
	PvrWlSurface *s = (PvrWlSurface *)(uintptr_t)surface;
	if (!s)
		return;
	if (s->dmabuf)
		zwp_linux_dmabuf_v1_destroy(s->dmabuf);
	if (s->shm)
		wl_shm_destroy(s->shm);
	if (s->queue)
		wl_event_queue_destroy(s->queue);
	free(s);
}

static VKAPI_ATTR VkBool32 VKAPI_CALL pvr_GetPhysicalDeviceWaylandPresentationSupportKHR(
	VkPhysicalDevice physicalDevice,
	uint32_t queueFamilyIndex,
	struct wl_display *display)
{
	(void)physicalDevice;
	(void)queueFamilyIndex;
	return display ? VK_TRUE : VK_FALSE;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_GetPhysicalDeviceSurfaceSupportKHR(
	VkPhysicalDevice physicalDevice,
	uint32_t queueFamilyIndex,
	VkSurfaceKHR surface,
	VkBool32 *pSupported)
{
	(void)physicalDevice;
	(void)queueFamilyIndex;
	(void)surface;
	if (pSupported)
		*pSupported = VK_TRUE;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_GetPhysicalDeviceSurfaceCapabilitiesKHR(
	VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface,
	VkSurfaceCapabilitiesKHR *pCaps)
{
	(void)physicalDevice;
	(void)surface;
	if (!pCaps)
		return VK_ERROR_INITIALIZATION_FAILED;
	memset(pCaps, 0, sizeof(*pCaps));
	pCaps->minImageCount = 2;
	pCaps->maxImageCount = MAX_SWAPCHAIN_IMAGES;
	pCaps->currentExtent.width = 0xFFFFFFFFu;
	pCaps->currentExtent.height = 0xFFFFFFFFu;
	pCaps->minImageExtent.width = 1;
	pCaps->minImageExtent.height = 1;
	pCaps->maxImageExtent.width = 4096;
	pCaps->maxImageExtent.height = 4096;
	pCaps->maxImageArrayLayers = 1;
	pCaps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	pCaps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	pCaps->supportedCompositeAlpha =
		VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR | VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
	pCaps->supportedUsageFlags =
		VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
		VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_GetPhysicalDeviceSurfaceFormatsKHR(
	VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface,
	uint32_t *pSurfaceFormatCount,
	VkSurfaceFormatKHR *pSurfaceFormats)
{
	(void)physicalDevice;
	(void)surface;
	static const VkSurfaceFormatKHR formats[] = {
		{ VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
		{ VK_FORMAT_B8G8R8A8_SRGB,  VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
	};
	const uint32_t total = (uint32_t)(sizeof(formats) / sizeof(formats[0]));
	if (!pSurfaceFormats) {
		*pSurfaceFormatCount = total;
		return VK_SUCCESS;
	}
	uint32_t n = *pSurfaceFormatCount < total ? *pSurfaceFormatCount : total;
	memcpy(pSurfaceFormats, formats, n * sizeof(VkSurfaceFormatKHR));
	*pSurfaceFormatCount = n;
	return (n < total) ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_GetPhysicalDeviceSurfacePresentModesKHR(
	VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface,
	uint32_t *pPresentModeCount,
	VkPresentModeKHR *pPresentModes)
{
	(void)physicalDevice;
	(void)surface;
	static const VkPresentModeKHR modes[] = {
		VK_PRESENT_MODE_FIFO_KHR,
		VK_PRESENT_MODE_IMMEDIATE_KHR,
	};
	const uint32_t total = (uint32_t)(sizeof(modes) / sizeof(modes[0]));
	if (!pPresentModes) {
		*pPresentModeCount = total;
		return VK_SUCCESS;
	}
	uint32_t n = *pPresentModeCount < total ? *pPresentModeCount : total;
	memcpy(pPresentModes, modes, n * sizeof(VkPresentModeKHR));
	*pPresentModeCount = n;
	return (n < total) ? VK_INCOMPLETE : VK_SUCCESS;
}

/* --- VK_KHR_swapchain --- */

static void destroy_swapchain_resources(VkDevice device, PvrWlSwapchain *sc)
{
	if (!sc)
		return;
	if (g_dev.DeviceWaitIdle)
		g_dev.DeviceWaitIdle(device);

	for (uint32_t i = 0; i < sc->image_count; i++) {
		PvrSwapImage *im = &sc->images[i];
		if (im->cmd && sc->cmd_pool && g_dev.FreeCommandBuffers)
			g_dev.FreeCommandBuffers(device, sc->cmd_pool, 1, &im->cmd);
		if (im->wl_buf)
			wl_buffer_destroy(im->wl_buf);
		if (im->shm_ptr && im->shm_ptr != MAP_FAILED)
			munmap(im->shm_ptr, im->shm_size);
		if (im->staging_ptr && im->staging_mem && g_dev.UnmapMemory)
			g_dev.UnmapMemory(device, im->staging_mem);
		if (im->staging_buf && g_dev.DestroyBuffer)
			g_dev.DestroyBuffer(device, im->staging_buf, NULL);
		if (im->staging_mem && g_dev.FreeMemory)
			g_dev.FreeMemory(device, im->staging_mem, NULL);
		if (im->image && g_dev.DestroyImage)
			g_dev.DestroyImage(device, im->image, NULL);
		if (im->image_mem && g_dev.FreeMemory)
			g_dev.FreeMemory(device, im->image_mem, NULL);
	}
	if (sc->cmd_pool && g_dev.DestroyCommandPool)
		g_dev.DestroyCommandPool(device, sc->cmd_pool, NULL);
	free(sc);
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_CreateSwapchainKHR(
	VkDevice device,
	const VkSwapchainCreateInfoKHR *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkSwapchainKHR *pSwapchain)
{
	(void)pAllocator;
	if (!pCreateInfo || !pSwapchain || !pCreateInfo->surface)
		return VK_ERROR_INITIALIZATION_FAILED;

	PvrWlSwapchain *sc = (PvrWlSwapchain *)calloc(1, sizeof(PvrWlSwapchain));
	if (!sc)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	sc->surf = (PvrWlSurface *)(uintptr_t)pCreateInfo->surface;
	sc->format = pCreateInfo->imageFormat;
	sc->width = pCreateInfo->imageExtent.width ? pCreateInfo->imageExtent.width : 720;
	sc->height = pCreateInfo->imageExtent.height ? pCreateInfo->imageExtent.height : 1600;
	sc->image_count = pCreateInfo->minImageCount;
	if (sc->image_count < 2)
		sc->image_count = 2;
	if (sc->image_count > MAX_SWAPCHAIN_IMAGES)
		sc->image_count = MAX_SWAPCHAIN_IMAGES;

	VkCommandPoolCreateInfo cpci = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
		.queueFamilyIndex = g_dev.queue_family_index,
	};
	if (g_dev.CreateCommandPool(device, &cpci, NULL, &sc->cmd_pool) != VK_SUCCESS) {
		free(sc);
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	size_t frame_bytes = (size_t)sc->width * (size_t)sc->height * 4;
	uint32_t wl_fmt = WL_SHM_FORMAT_ARGB8888;
	uint32_t drm_fmt = DRM_FORMAT_ARGB8888;
	if (pCreateInfo->compositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
		wl_fmt = WL_SHM_FORMAT_XRGB8888;
		drm_fmt = DRM_FORMAT_XRGB8888;
	}
	bool try_dmabuf = (sc->surf->dmabuf != NULL &&
			   g_dev.GetMemoryFdKHR != NULL &&
			   g_dev.GetImageSubresourceLayout != NULL &&
			   (sc->format == VK_FORMAT_B8G8R8A8_UNORM ||
			    sc->format == VK_FORMAT_B8G8R8A8_SRGB));

	for (uint32_t i = 0; i < sc->image_count; i++) {
		PvrSwapImage *im = &sc->images[i];

		if (try_dmabuf) {
			VkExternalMemoryImageCreateInfo emici = {
				.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
				.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
			};
			VkImageCreateInfo lici = {
				.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
				.pNext = &emici,
				.imageType = VK_IMAGE_TYPE_2D,
				.format = sc->format,
				.extent = { sc->width, sc->height, 1 },
				.mipLevels = 1,
				.arrayLayers = 1,
				.samples = VK_SAMPLE_COUNT_1_BIT,
				.tiling = VK_IMAGE_TILING_LINEAR,
				.usage = pCreateInfo->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
				.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
				.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			};
			if (g_dev.CreateImage(device, &lici, NULL, &im->image) == VK_SUCCESS) {
				VkMemoryRequirements im_req;
				g_dev.GetImageMemoryRequirements(device, im->image, &im_req);
				int32_t dev_mt = find_mem_type(&g_dev.mem_props, im_req.memoryTypeBits,
							       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
				if (dev_mt < 0)
					dev_mt = find_mem_type(&g_dev.mem_props, im_req.memoryTypeBits, 0);
				VkExportMemoryAllocateInfo emai = {
					.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
					.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
				};
				VkMemoryAllocateInfo im_alloc = {
					.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
					.pNext = &emai,
					.allocationSize = im_req.size,
					.memoryTypeIndex = (uint32_t)dev_mt,
				};
				if (g_dev.AllocateMemory(device, &im_alloc, NULL, &im->image_mem) == VK_SUCCESS &&
				    g_dev.BindImageMemory(device, im->image, im->image_mem, 0) == VK_SUCCESS) {
					VkImageSubresource sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
					VkSubresourceLayout lay = {0};
					g_dev.GetImageSubresourceLayout(device, im->image, &sub, &lay);
					VkMemoryGetFdInfoKHR gfi = {
						.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
						.memory = im->image_mem,
						.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
					};
					int dmabuf_fd = -1;
					if (g_dev.GetMemoryFdKHR(device, &gfi, &dmabuf_fd) == VK_SUCCESS && dmabuf_fd >= 0) {
						struct zwp_linux_buffer_params_v1 *params =
							zwp_linux_dmabuf_v1_create_params(sc->surf->dmabuf);
						zwp_linux_buffer_params_v1_add(
							params, dmabuf_fd, 0,
							(uint32_t)lay.offset, (uint32_t)lay.rowPitch,
							0, 0);
						im->wl_buf = zwp_linux_buffer_params_v1_create_immed(
							params, (int32_t)sc->width, (int32_t)sc->height,
							drm_fmt, 0);
						zwp_linux_buffer_params_v1_destroy(params);
						close(dmabuf_fd);
						if (im->wl_buf) {
							wl_proxy_set_queue((struct wl_proxy *)im->wl_buf, sc->surf->queue);
							wl_buffer_add_listener(im->wl_buf, &wl_buf_listener, im);
							im->is_dmabuf = true;
							continue;
						}
					}
				}
				/* Cleanup failed dmabuf attempt before falling back to wl_shm */
				if (im->image && g_dev.DestroyImage) {
					g_dev.DestroyImage(device, im->image, NULL);
					im->image = VK_NULL_HANDLE;
				}
				if (im->image_mem && g_dev.FreeMemory) {
					g_dev.FreeMemory(device, im->image_mem, NULL);
					im->image_mem = VK_NULL_HANDLE;
				}
			}
			try_dmabuf = false;
		}

		VkImageCreateInfo ici = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
			.imageType = VK_IMAGE_TYPE_2D,
			.format = sc->format,
			.extent = { sc->width, sc->height, 1 },
			.mipLevels = 1,
			.arrayLayers = 1,
			.samples = VK_SAMPLE_COUNT_1_BIT,
			.tiling = VK_IMAGE_TILING_OPTIMAL,
			.usage = pCreateInfo->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
			.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
			.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		};
		if (g_dev.CreateImage(device, &ici, NULL, &im->image) != VK_SUCCESS) {
			destroy_swapchain_resources(device, sc);
			return VK_ERROR_INITIALIZATION_FAILED;
		}

		VkMemoryRequirements im_req;
		g_dev.GetImageMemoryRequirements(device, im->image, &im_req);
		int32_t dev_mt = find_mem_type(&g_dev.mem_props, im_req.memoryTypeBits,
					       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		if (dev_mt < 0)
			dev_mt = find_mem_type(&g_dev.mem_props, im_req.memoryTypeBits, 0);
		VkMemoryAllocateInfo im_alloc = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
			.allocationSize = im_req.size,
			.memoryTypeIndex = (uint32_t)dev_mt,
		};
		if (g_dev.AllocateMemory(device, &im_alloc, NULL, &im->image_mem) != VK_SUCCESS ||
		    g_dev.BindImageMemory(device, im->image, im->image_mem, 0) != VK_SUCCESS) {
			destroy_swapchain_resources(device, sc);
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;
		}

		VkBufferCreateInfo bci = {
			.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
			.size = frame_bytes,
			.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
			.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		};
		if (g_dev.CreateBuffer(device, &bci, NULL, &im->staging_buf) != VK_SUCCESS) {
			destroy_swapchain_resources(device, sc);
			return VK_ERROR_INITIALIZATION_FAILED;
		}
		VkMemoryRequirements buf_req;
		g_dev.GetBufferMemoryRequirements(device, im->staging_buf, &buf_req);
		int32_t host_mt = find_mem_type(&g_dev.mem_props, buf_req.memoryTypeBits,
						VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
						VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
		if (host_mt < 0)
			host_mt = find_mem_type(&g_dev.mem_props, buf_req.memoryTypeBits,
						VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
		VkMemoryAllocateInfo buf_alloc = {
			.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
			.allocationSize = buf_req.size,
			.memoryTypeIndex = (uint32_t)host_mt,
		};
		if (g_dev.AllocateMemory(device, &buf_alloc, NULL, &im->staging_mem) != VK_SUCCESS ||
		    g_dev.BindBufferMemory(device, im->staging_buf, im->staging_mem, 0) != VK_SUCCESS ||
		    g_dev.MapMemory(device, im->staging_mem, 0, frame_bytes, 0, &im->staging_ptr) != VK_SUCCESS) {
			destroy_swapchain_resources(device, sc);
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		}

		int fd = create_shm_fd(frame_bytes);
		if (fd < 0) {
			destroy_swapchain_resources(device, sc);
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		}
		im->shm_size = frame_bytes;
		im->shm_ptr = mmap(NULL, frame_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (im->shm_ptr == MAP_FAILED) {
			close(fd);
			destroy_swapchain_resources(device, sc);
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		}
		struct wl_shm_pool *pool = wl_shm_create_pool(sc->surf->shm, fd, (int32_t)frame_bytes);
		im->wl_buf = wl_shm_pool_create_buffer(pool, 0, (int32_t)sc->width, (int32_t)sc->height,
						       (int32_t)(sc->width * 4), wl_fmt);
		wl_shm_pool_destroy(pool);
		close(fd);
		wl_proxy_set_queue((struct wl_proxy *)im->wl_buf, sc->surf->queue);
		wl_buffer_add_listener(im->wl_buf, &wl_buf_listener, im);

		VkCommandBufferAllocateInfo cbai = {
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
			.commandPool = sc->cmd_pool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
			.commandBufferCount = 1,
		};
		if (g_dev.AllocateCommandBuffers(device, &cbai, &im->cmd) != VK_SUCCESS) {
			destroy_swapchain_resources(device, sc);
			return VK_ERROR_INITIALIZATION_FAILED;
		}
	}

	*pSwapchain = (VkSwapchainKHR)(uintptr_t)sc;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pvr_DestroySwapchainKHR(
	VkDevice device,
	VkSwapchainKHR swapchain,
	const VkAllocationCallbacks *pAllocator)
{
	(void)pAllocator;
	PvrWlSwapchain *sc = (PvrWlSwapchain *)(uintptr_t)swapchain;
	destroy_swapchain_resources(device, sc);
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_GetSwapchainImagesKHR(
	VkDevice device,
	VkSwapchainKHR swapchain,
	uint32_t *pSwapchainImageCount,
	VkImage *pSwapchainImages)
{
	(void)device;
	PvrWlSwapchain *sc = (PvrWlSwapchain *)(uintptr_t)swapchain;
	if (!sc || !pSwapchainImageCount)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (!pSwapchainImages) {
		*pSwapchainImageCount = sc->image_count;
		return VK_SUCCESS;
	}
	uint32_t n = *pSwapchainImageCount < sc->image_count ? *pSwapchainImageCount : sc->image_count;
	for (uint32_t i = 0; i < n; i++)
		pSwapchainImages[i] = sc->images[i].image;
	*pSwapchainImageCount = n;
	return (n < sc->image_count) ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_AcquireNextImageKHR(
	VkDevice device,
	VkSwapchainKHR swapchain,
	uint64_t timeout,
	VkSemaphore semaphore,
	VkFence fence,
	uint32_t *pImageIndex)
{
	(void)device;
	(void)timeout;
	(void)semaphore;
	(void)fence;
	PvrWlSwapchain *sc = (PvrWlSwapchain *)(uintptr_t)swapchain;
	if (!sc || !pImageIndex)
		return VK_ERROR_INITIALIZATION_FAILED;

	wl_display_dispatch_queue_pending(sc->surf->dpy, sc->surf->queue);
	uint32_t idx = sc->next_idx % sc->image_count;
	sc->next_idx++;
	*pImageIndex = idx;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_QueuePresentKHR(
	VkQueue queue,
	const VkPresentInfoKHR *pPresentInfo)
{
	if (!pPresentInfo || pPresentInfo->swapchainCount == 0)
		return VK_SUCCESS;

	g_dev.QueueWaitIdle(queue);

	for (uint32_t s = 0; s < pPresentInfo->swapchainCount; s++) {
		PvrWlSwapchain *sc = (PvrWlSwapchain *)(uintptr_t)pPresentInfo->pSwapchains[s];
		uint32_t idx = pPresentInfo->pImageIndices[s];
		if (!sc || idx >= sc->image_count)
			continue;
		PvrSwapImage *im = &sc->images[idx];

		if (im->is_dmabuf) {
			im->busy = true;
			wl_surface_attach(sc->surf->surface, im->wl_buf, 0, 0);
			wl_surface_damage(sc->surf->surface, 0, 0,
					  (int32_t)sc->width, (int32_t)sc->height);
			wl_surface_commit(sc->surf->surface);
			wl_display_flush(sc->surf->dpy);
			continue;
		}

		g_dev.ResetCommandBuffer(im->cmd, 0);
		VkCommandBufferBeginInfo cbbi = {
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
			.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
		};
		g_dev.BeginCommandBuffer(im->cmd, &cbbi);

		VkImageMemoryBarrier to_src = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
			.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = im->image,
			.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
		};
		g_dev.CmdPipelineBarrier(im->cmd,
					 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
					 VK_PIPELINE_STAGE_TRANSFER_BIT,
					 0, 0, NULL, 0, NULL, 1, &to_src);

		VkBufferImageCopy region = {
			.bufferOffset = 0,
			.bufferRowLength = 0,
			.bufferImageHeight = 0,
			.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
			.imageOffset = { 0, 0, 0 },
			.imageExtent = { sc->width, sc->height, 1 },
		};
		g_dev.CmdCopyImageToBuffer(im->cmd, im->image,
					   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
					   im->staging_buf, 1, &region);

		VkImageMemoryBarrier to_pres = {
			.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
			.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
			.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
			.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
			.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
			.image = im->image,
			.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
		};
		g_dev.CmdPipelineBarrier(im->cmd,
					 VK_PIPELINE_STAGE_TRANSFER_BIT,
					 VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
					 0, 0, NULL, 0, NULL, 1, &to_pres);

		g_dev.EndCommandBuffer(im->cmd);

		VkSubmitInfo si = {
			.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
			.commandBufferCount = 1,
			.pCommandBuffers = &im->cmd,
		};
		g_dev.QueueSubmit(queue, 1, &si, VK_NULL_HANDLE);
		g_dev.QueueWaitIdle(queue);

		memcpy(im->shm_ptr, im->staging_ptr, im->shm_size);
		im->busy = true;
		wl_surface_attach(sc->surf->surface, im->wl_buf, 0, 0);
		wl_surface_damage(sc->surf->surface, 0, 0,
				  (int32_t)sc->width, (int32_t)sc->height);
		wl_surface_commit(sc->surf->surface);
		wl_display_flush(sc->surf->dpy);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL pvr_GetPhysicalDeviceProperties(
	VkPhysicalDevice physicalDevice,
	VkPhysicalDeviceProperties *pProperties)
{
	if (drv_GetPhysicalDeviceProperties)
		drv_GetPhysicalDeviceProperties(physicalDevice, pProperties);
	if (pProperties && pProperties->apiVersion < VK_API_VERSION_1_2)
		pProperties->apiVersion = VK_MAKE_API_VERSION(0, 1, 2, 131);
}

static VKAPI_ATTR void VKAPI_CALL pvr_GetPhysicalDeviceProperties2(
	VkPhysicalDevice physicalDevice,
	VkPhysicalDeviceProperties2 *pProperties)
{
	if (drv_GetPhysicalDeviceProperties2)
		drv_GetPhysicalDeviceProperties2(physicalDevice, pProperties);
	if (pProperties && pProperties->properties.apiVersion < VK_API_VERSION_1_2)
		pProperties->properties.apiVersion = VK_MAKE_API_VERSION(0, 1, 2, 131);
}

static VKAPI_ATTR void VKAPI_CALL pvr_GetPhysicalDeviceFeatures2(
	VkPhysicalDevice physicalDevice,
	VkPhysicalDeviceFeatures2 *pFeatures)
{
	if (drv_GetPhysicalDeviceFeatures2)
		drv_GetPhysicalDeviceFeatures2(physicalDevice, pFeatures);
	if (!pFeatures)
		return;
	for (VkBaseOutStructure *st = (VkBaseOutStructure *)pFeatures->pNext;
	     st; st = st->pNext) {
		if (st->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
			VkPhysicalDeviceVulkan12Features *v12 =
				(VkPhysicalDeviceVulkan12Features *)st;
			v12->hostQueryReset = VK_TRUE;
			v12->timelineSemaphore = VK_TRUE;
			v12->scalarBlockLayout = VK_TRUE;
			v12->bufferDeviceAddress = VK_TRUE;
			v12->storageBuffer8BitAccess = VK_TRUE;
			v12->uniformAndStorageBuffer8BitAccess = VK_TRUE;
			v12->descriptorIndexing = VK_FALSE;
		} else if (st->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES) {
			VkPhysicalDeviceVulkan11Features *v11 =
				(VkPhysicalDeviceVulkan11Features *)st;
			v11->storageBuffer16BitAccess = VK_TRUE;
			v11->uniformAndStorageBuffer16BitAccess = VK_TRUE;
			v11->samplerYcbcrConversion = VK_TRUE;
		}
	}
}

/* --- Instance & Device Extension / ProcAddr Interception --- */

static VKAPI_ATTR VkResult VKAPI_CALL pvr_EnumerateInstanceExtensionProperties(
	const char *pLayerName,
	uint32_t *pPropertyCount,
	VkExtensionProperties *pProperties)
{
	hwvulkan_device_t *dev = get_hwdev();
	if (!dev)
		return VK_ERROR_INITIALIZATION_FAILED;

	static const VkExtensionProperties wsi_exts[] = {
		{ VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_SURFACE_SPEC_VERSION },
		{ VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_SPEC_VERSION },
	};
	const uint32_t wsi_n = 2;

	uint32_t drv_n = 0;
	VkResult res = dev->EnumerateInstanceExtensionProperties(pLayerName, &drv_n, NULL);
	if (res != VK_SUCCESS)
		return res;

	if (!pProperties) {
		*pPropertyCount = drv_n + wsi_n;
		return VK_SUCCESS;
	}

	uint32_t cap = *pPropertyCount;
	uint32_t copy_drv = cap < drv_n ? cap : drv_n;
	res = dev->EnumerateInstanceExtensionProperties(pLayerName, &copy_drv, pProperties);
	uint32_t written = copy_drv;
	for (uint32_t i = 0; i < wsi_n && written < cap; i++)
		pProperties[written++] = wsi_exts[i];
	*pPropertyCount = written;
	return (cap < drv_n + wsi_n) ? VK_INCOMPLETE : res;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_CreateInstance(
	const VkInstanceCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkInstance *pInstance)
{
	hwvulkan_device_t *dev = get_hwdev();
	if (!dev || !pCreateInfo || !pInstance)
		return VK_ERROR_INITIALIZATION_FAILED;

	VkInstanceCreateInfo ci = *pCreateInfo;
	VkApplicationInfo app_info_copy;
	if (ci.pApplicationInfo && ci.pApplicationInfo->apiVersion >= VK_API_VERSION_1_2) {
		app_info_copy = *ci.pApplicationInfo;
		app_info_copy.apiVersion = VK_API_VERSION_1_1;
		ci.pApplicationInfo = &app_info_copy;
	}
	const char **filtered = NULL;
	if (ci.enabledExtensionCount > 0 && ci.ppEnabledExtensionNames) {
		filtered = (const char **)calloc(ci.enabledExtensionCount, sizeof(char *));
		uint32_t n = 0;
		for (uint32_t i = 0; i < ci.enabledExtensionCount; i++) {
			const char *e = ci.ppEnabledExtensionNames[i];
			if (strcmp(e, VK_KHR_SURFACE_EXTENSION_NAME) == 0 ||
			    strcmp(e, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME) == 0)
				continue;
			filtered[n++] = e;
		}
		ci.enabledExtensionCount = n;
		ci.ppEnabledExtensionNames = filtered;
	}

	VkResult res = dev->CreateInstance(&ci, pAllocator, pInstance);
	free(filtered);
	if (res == VK_SUCCESS) {
		g_instance = *pInstance;
		drv_GetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)dev->GetInstanceProcAddr(
			g_instance, "vkGetDeviceProcAddr");
		drv_EnumerateDeviceExtensionProperties =
			(PFN_vkEnumerateDeviceExtensionProperties)dev->GetInstanceProcAddr(
				g_instance, "vkEnumerateDeviceExtensionProperties");
		drv_CreateDevice = (PFN_vkCreateDevice)dev->GetInstanceProcAddr(
			g_instance, "vkCreateDevice");
		drv_GetPhysicalDeviceProperties =
			(PFN_vkGetPhysicalDeviceProperties)dev->GetInstanceProcAddr(
				g_instance, "vkGetPhysicalDeviceProperties");
		drv_GetPhysicalDeviceProperties2 =
			(PFN_vkGetPhysicalDeviceProperties2)dev->GetInstanceProcAddr(
				g_instance, "vkGetPhysicalDeviceProperties2");
		drv_GetPhysicalDeviceFeatures2 =
			(PFN_vkGetPhysicalDeviceFeatures2)dev->GetInstanceProcAddr(
				g_instance, "vkGetPhysicalDeviceFeatures2");
		drv_GetPhysicalDeviceMemoryProperties =
			(PFN_vkGetPhysicalDeviceMemoryProperties)dev->GetInstanceProcAddr(
				g_instance, "vkGetPhysicalDeviceMemoryProperties");
		drv_GetPhysicalDeviceQueueFamilyProperties =
			(PFN_vkGetPhysicalDeviceQueueFamilyProperties)dev->GetInstanceProcAddr(
				g_instance, "vkGetPhysicalDeviceQueueFamilyProperties");
	}
	return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_EnumerateDeviceExtensionProperties(
	VkPhysicalDevice physicalDevice,
	const char *pLayerName,
	uint32_t *pPropertyCount,
	VkExtensionProperties *pProperties)
{
	if (!drv_EnumerateDeviceExtensionProperties)
		return VK_ERROR_INITIALIZATION_FAILED;

	static const VkExtensionProperties swp_ext = {
		VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_KHR_SWAPCHAIN_SPEC_VERSION
	};

	uint32_t drv_n = 0;
	VkResult res = drv_EnumerateDeviceExtensionProperties(physicalDevice, pLayerName, &drv_n, NULL);
	if (res != VK_SUCCESS)
		return res;

	if (!pProperties) {
		*pPropertyCount = drv_n + 1;
		return VK_SUCCESS;
	}

	uint32_t cap = *pPropertyCount;
	uint32_t copy_drv = cap < drv_n ? cap : drv_n;
	res = drv_EnumerateDeviceExtensionProperties(physicalDevice, pLayerName, &copy_drv, pProperties);
	uint32_t written = copy_drv;
	if (written < cap)
		pProperties[written++] = swp_ext;
	*pPropertyCount = written;
	return (cap < drv_n + 1) ? VK_INCOMPLETE : res;
}

static VKAPI_ATTR VkResult VKAPI_CALL pvr_CreateDevice(
	VkPhysicalDevice physicalDevice,
	const VkDeviceCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkDevice *pDevice)
{
	if (!drv_CreateDevice || !pCreateInfo || !pDevice)
		return VK_ERROR_INITIALIZATION_FAILED;

	g_phys_dev = physicalDevice;
	VkDeviceCreateInfo ci = *pCreateInfo;
	const char **filtered = NULL;
	static const char *extra_exts[] = {
		VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
		VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
		VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
		VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME,
	};
	uint32_t max_exts = ci.enabledExtensionCount + 4;
	filtered = (const char **)calloc(max_exts, sizeof(char *));
	uint32_t n = 0;
	if (ci.enabledExtensionCount > 0 && ci.ppEnabledExtensionNames) {
		for (uint32_t i = 0; i < ci.enabledExtensionCount; i++) {
			const char *e = ci.ppEnabledExtensionNames[i];
			if (strcmp(e, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0)
				continue;
			filtered[n++] = e;
		}
	}
	for (uint32_t k = 0; k < 4; k++) {
		bool present = false;
		for (uint32_t j = 0; j < n; j++) {
			if (strcmp(filtered[j], extra_exts[k]) == 0) {
				present = true;
				break;
			}
		}
		if (!present)
			filtered[n++] = extra_exts[k];
	}
	ci.enabledExtensionCount = n;
	ci.ppEnabledExtensionNames = filtered;

	/* Strip Vulkan 1.1/1.2 feature structs from pNext for 1.1 driver */
	const VkBaseInStructure *orig_next = (const VkBaseInStructure *)ci.pNext;
	VkPhysicalDeviceHostQueryResetFeaturesEXT hqr = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES_EXT,
		.pNext = NULL,
		.hostQueryReset = VK_TRUE,
	};
	const VkBaseInStructure *clean_head = (const VkBaseInStructure *)&hqr;
	while (orig_next) {
		if (orig_next->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES &&
		    orig_next->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
			/* Keep other structs only if safe; for simple cases chain first non-1.x */
			break;
		}
		orig_next = orig_next->pNext;
	}
	if (orig_next &&
	    orig_next->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES &&
	    orig_next->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
		hqr.pNext = (void *)orig_next;
	}
	ci.pNext = clean_head;

	VkResult res = drv_CreateDevice(physicalDevice, &ci, pAllocator, pDevice);
	free(filtered);
	if (res == VK_SUCCESS) {
		VkDevice d = *pDevice;
		memset(&g_dev, 0, sizeof(g_dev));
		g_dev.device = d;
		g_dev.queue_family_index =
			(pCreateInfo->queueCreateInfoCount > 0 && pCreateInfo->pQueueCreateInfos)
			? pCreateInfo->pQueueCreateInfos[0].queueFamilyIndex
			: 0;
		if (drv_GetPhysicalDeviceMemoryProperties)
			drv_GetPhysicalDeviceMemoryProperties(physicalDevice, &g_dev.mem_props);

		#define LOAD_DEV(fn) g_dev.fn = (PFN_vk##fn)drv_GetDeviceProcAddr(d, "vk" #fn)
		LOAD_DEV(DeviceWaitIdle);
		LOAD_DEV(GetDeviceQueue);
		LOAD_DEV(CreateImage);
		LOAD_DEV(DestroyImage);
		LOAD_DEV(GetImageMemoryRequirements);
		LOAD_DEV(GetImageSubresourceLayout);
		LOAD_DEV(AllocateMemory);
		LOAD_DEV(FreeMemory);
		LOAD_DEV(GetMemoryFdKHR);
		LOAD_DEV(BindImageMemory);
		LOAD_DEV(CreateBuffer);
		LOAD_DEV(DestroyBuffer);
		LOAD_DEV(GetBufferMemoryRequirements);
		LOAD_DEV(BindBufferMemory);
		LOAD_DEV(MapMemory);
		LOAD_DEV(UnmapMemory);
		LOAD_DEV(CreateCommandPool);
		LOAD_DEV(DestroyCommandPool);
		LOAD_DEV(AllocateCommandBuffers);
		LOAD_DEV(FreeCommandBuffers);
		LOAD_DEV(BeginCommandBuffer);
		LOAD_DEV(EndCommandBuffer);
		LOAD_DEV(ResetCommandBuffer);
		LOAD_DEV(CmdPipelineBarrier);
		LOAD_DEV(CmdCopyImageToBuffer);
		LOAD_DEV(QueueSubmit);
		LOAD_DEV(QueueWaitIdle);
		LOAD_DEV(CreateSemaphore);
		LOAD_DEV(DestroySemaphore);
		#undef LOAD_DEV
	}
	return res;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pvr_GetDeviceProcAddr(
	VkDevice device, const char *pName)
{
	if (!pName)
		return NULL;
	if (strcmp(pName, "vkCreateSwapchainKHR") == 0)
		return (PFN_vkVoidFunction)pvr_CreateSwapchainKHR;
	if (strcmp(pName, "vkDestroySwapchainKHR") == 0)
		return (PFN_vkVoidFunction)pvr_DestroySwapchainKHR;
	if (strcmp(pName, "vkGetSwapchainImagesKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetSwapchainImagesKHR;
	if (strcmp(pName, "vkAcquireNextImageKHR") == 0)
		return (PFN_vkVoidFunction)pvr_AcquireNextImageKHR;
	if (strcmp(pName, "vkQueuePresentKHR") == 0)
		return (PFN_vkVoidFunction)pvr_QueuePresentKHR;
	if (strcmp(pName, "vkCreateSemaphore") == 0)
		return (PFN_vkVoidFunction)pvr_CreateSemaphore;
	if (strcmp(pName, "vkDestroySemaphore") == 0)
		return (PFN_vkVoidFunction)pvr_DestroySemaphore;
	if (strcmp(pName, "vkGetSemaphoreCounterValue") == 0 ||
	    strcmp(pName, "vkGetSemaphoreCounterValueKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetSemaphoreCounterValue;
	if (strcmp(pName, "vkSignalSemaphore") == 0 ||
	    strcmp(pName, "vkSignalSemaphoreKHR") == 0)
		return (PFN_vkVoidFunction)pvr_SignalSemaphore;
	if (strcmp(pName, "vkWaitSemaphores") == 0 ||
	    strcmp(pName, "vkWaitSemaphoresKHR") == 0)
		return (PFN_vkVoidFunction)pvr_WaitSemaphores;
	if (strcmp(pName, "vkQueueSubmit") == 0)
		return (PFN_vkVoidFunction)pvr_QueueSubmit;
	if (drv_GetDeviceProcAddr)
		return drv_GetDeviceProcAddr(device, pName);
	return NULL;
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
			return (PFN_vkVoidFunction)pvr_EnumerateInstanceExtensionProperties;
		if (strcmp(pName, "vkCreateInstance") == 0)
			return (PFN_vkVoidFunction)pvr_CreateInstance;
	}

	if (strcmp(pName, "vkGetInstanceProcAddr") == 0)
		return (PFN_vkVoidFunction)vk_icdGetInstanceProcAddr;
	if (strcmp(pName, "vkEnumerateDeviceExtensionProperties") == 0)
		return (PFN_vkVoidFunction)pvr_EnumerateDeviceExtensionProperties;
	if (strcmp(pName, "vkCreateDevice") == 0)
		return (PFN_vkVoidFunction)pvr_CreateDevice;
	if (strcmp(pName, "vkGetDeviceProcAddr") == 0)
		return (PFN_vkVoidFunction)pvr_GetDeviceProcAddr;
	if (strcmp(pName, "vkGetPhysicalDeviceProperties") == 0)
		return (PFN_vkVoidFunction)pvr_GetPhysicalDeviceProperties;
	if (strcmp(pName, "vkGetPhysicalDeviceProperties2") == 0 ||
	    strcmp(pName, "vkGetPhysicalDeviceProperties2KHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetPhysicalDeviceProperties2;
	if (strcmp(pName, "vkGetPhysicalDeviceFeatures2") == 0 ||
	    strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetPhysicalDeviceFeatures2;

	if (strcmp(pName, "vkCreateWaylandSurfaceKHR") == 0)
		return (PFN_vkVoidFunction)pvr_CreateWaylandSurfaceKHR;
	if (strcmp(pName, "vkDestroySurfaceKHR") == 0)
		return (PFN_vkVoidFunction)pvr_DestroySurfaceKHR;
	if (strcmp(pName, "vkGetPhysicalDeviceWaylandPresentationSupportKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetPhysicalDeviceWaylandPresentationSupportKHR;
	if (strcmp(pName, "vkGetPhysicalDeviceSurfaceSupportKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetPhysicalDeviceSurfaceSupportKHR;
	if (strcmp(pName, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetPhysicalDeviceSurfaceCapabilitiesKHR;
	if (strcmp(pName, "vkGetPhysicalDeviceSurfaceFormatsKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetPhysicalDeviceSurfaceFormatsKHR;
	if (strcmp(pName, "vkGetPhysicalDeviceSurfacePresentModesKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetPhysicalDeviceSurfacePresentModesKHR;

	if (strcmp(pName, "vkCreateSwapchainKHR") == 0)
		return (PFN_vkVoidFunction)pvr_CreateSwapchainKHR;
	if (strcmp(pName, "vkDestroySwapchainKHR") == 0)
		return (PFN_vkVoidFunction)pvr_DestroySwapchainKHR;
	if (strcmp(pName, "vkGetSwapchainImagesKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetSwapchainImagesKHR;
	if (strcmp(pName, "vkAcquireNextImageKHR") == 0)
		return (PFN_vkVoidFunction)pvr_AcquireNextImageKHR;
	if (strcmp(pName, "vkQueuePresentKHR") == 0)
		return (PFN_vkVoidFunction)pvr_QueuePresentKHR;
	if (strcmp(pName, "vkCreateSemaphore") == 0)
		return (PFN_vkVoidFunction)pvr_CreateSemaphore;
	if (strcmp(pName, "vkDestroySemaphore") == 0)
		return (PFN_vkVoidFunction)pvr_DestroySemaphore;
	if (strcmp(pName, "vkGetSemaphoreCounterValue") == 0 ||
	    strcmp(pName, "vkGetSemaphoreCounterValueKHR") == 0)
		return (PFN_vkVoidFunction)pvr_GetSemaphoreCounterValue;
	if (strcmp(pName, "vkSignalSemaphore") == 0 ||
	    strcmp(pName, "vkSignalSemaphoreKHR") == 0)
		return (PFN_vkVoidFunction)pvr_SignalSemaphore;
	if (strcmp(pName, "vkWaitSemaphores") == 0 ||
	    strcmp(pName, "vkWaitSemaphoresKHR") == 0)
		return (PFN_vkVoidFunction)pvr_WaitSemaphores;
	if (strcmp(pName, "vkQueueSubmit") == 0)
		return (PFN_vkVoidFunction)pvr_QueueSubmit;

	return dev->GetInstanceProcAddr(instance, pName);
}
