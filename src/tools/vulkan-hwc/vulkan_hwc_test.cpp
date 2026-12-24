/*
 * Minimal Vulkan presentation probe using an HWC2-backed ANativeWindow.
 *
 * Creates a swapchain on VK_KHR_android_surface and presents alternating
 * clear colors.  This is an R&D probe only; it does not install anything.
 */
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>

#include <dlfcn.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

/* musl does not support the STT_GNU_IFUNC symbols exported by the staged
 * libhybris bridge.  vulkaninfo avoids this by loading through dlsym(), so do
 * the same here: resolve the loader at runtime and dispatch via proc addresses.
 */
#define RD_VK_GLOBAL(name) PFN_##name p_##name = nullptr

RD_VK_GLOBAL(vkCreateInstance);
RD_VK_GLOBAL(vkGetInstanceProcAddr);
RD_VK_GLOBAL(vkEnumeratePhysicalDevices);
RD_VK_GLOBAL(vkGetPhysicalDeviceQueueFamilyProperties);
RD_VK_GLOBAL(vkGetPhysicalDeviceSurfaceSupportKHR);
RD_VK_GLOBAL(vkCreateDevice);
RD_VK_GLOBAL(vkGetDeviceQueue);
RD_VK_GLOBAL(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
RD_VK_GLOBAL(vkGetPhysicalDeviceSurfaceFormatsKHR);
RD_VK_GLOBAL(vkGetPhysicalDeviceSurfacePresentModesKHR);
RD_VK_GLOBAL(vkCreateSwapchainKHR);
RD_VK_GLOBAL(vkGetSwapchainImagesKHR);
RD_VK_GLOBAL(vkCreateCommandPool);
RD_VK_GLOBAL(vkAllocateCommandBuffers);
RD_VK_GLOBAL(vkCreateSemaphore);
RD_VK_GLOBAL(vkAcquireNextImageKHR);
RD_VK_GLOBAL(vkBeginCommandBuffer);
RD_VK_GLOBAL(vkCmdPipelineBarrier);
RD_VK_GLOBAL(vkCmdClearColorImage);
RD_VK_GLOBAL(vkEndCommandBuffer);
RD_VK_GLOBAL(vkQueueSubmit);
RD_VK_GLOBAL(vkQueuePresentKHR);
RD_VK_GLOBAL(vkQueueWaitIdle);
RD_VK_GLOBAL(vkDestroySemaphore);
RD_VK_GLOBAL(vkDestroyCommandPool);
RD_VK_GLOBAL(vkDestroySwapchainKHR);
RD_VK_GLOBAL(vkDestroyDevice);
RD_VK_GLOBAL(vkDestroyInstance);

#define vkCreateInstance (*p_vkCreateInstance)
#define vkGetInstanceProcAddr (*p_vkGetInstanceProcAddr)
#define vkEnumeratePhysicalDevices (*p_vkEnumeratePhysicalDevices)
#define vkGetPhysicalDeviceQueueFamilyProperties (*p_vkGetPhysicalDeviceQueueFamilyProperties)
#define vkGetPhysicalDeviceSurfaceSupportKHR (*p_vkGetPhysicalDeviceSurfaceSupportKHR)
#define vkCreateDevice (*p_vkCreateDevice)
#define vkGetDeviceQueue (*p_vkGetDeviceQueue)
#define vkGetPhysicalDeviceSurfaceCapabilitiesKHR (*p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
#define vkGetPhysicalDeviceSurfaceFormatsKHR (*p_vkGetPhysicalDeviceSurfaceFormatsKHR)
#define vkGetPhysicalDeviceSurfacePresentModesKHR (*p_vkGetPhysicalDeviceSurfacePresentModesKHR)
#define vkCreateSwapchainKHR (*p_vkCreateSwapchainKHR)
#define vkGetSwapchainImagesKHR (*p_vkGetSwapchainImagesKHR)
#define vkCreateCommandPool (*p_vkCreateCommandPool)
#define vkAllocateCommandBuffers (*p_vkAllocateCommandBuffers)
#define vkCreateSemaphore (*p_vkCreateSemaphore)
#define vkAcquireNextImageKHR (*p_vkAcquireNextImageKHR)
#define vkBeginCommandBuffer (*p_vkBeginCommandBuffer)
#define vkCmdPipelineBarrier (*p_vkCmdPipelineBarrier)
#define vkCmdClearColorImage (*p_vkCmdClearColorImage)
#define vkEndCommandBuffer (*p_vkEndCommandBuffer)
#define vkQueueSubmit (*p_vkQueueSubmit)
#define vkQueuePresentKHR (*p_vkQueuePresentKHR)
#define vkQueueWaitIdle (*p_vkQueueWaitIdle)
#define vkDestroySemaphore (*p_vkDestroySemaphore)
#define vkDestroyCommandPool (*p_vkDestroyCommandPool)
#define vkDestroySwapchainKHR (*p_vkDestroySwapchainKHR)
#define vkDestroyDevice (*p_vkDestroyDevice)
#define vkDestroyInstance (*p_vkDestroyInstance)

#define RD_LOAD_GLOBAL(name) do { \
	p_##name = reinterpret_cast<PFN_##name>(dlsym(vklib, #name)); \
	if (p_##name == nullptr) { \
		fprintf(stderr, "vulkan-hwc-test: dlsym(%s) failed: %s\\n", \
			#name, dlerror()); \
		return 1; \
	} \
} while (0)

#define RD_LOAD_INSTANCE(name) do { \
	p_##name = reinterpret_cast<PFN_##name>( \
		vkGetInstanceProcAddr(instance, #name)); \
	if (p_##name == nullptr) { \
		fprintf(stderr, "vulkan-hwc-test: proc %s unavailable\\n", #name); \
		return 1; \
	} \
} while (0)

struct ANativeWindow;
extern "C" ANativeWindow *rd_hwc_window_create(int width, int height);
extern "C" void rd_hwc_window_destroy(ANativeWindow *window);

#define STEP(msg) fprintf(stderr, "vulkan-hwc-test: step: %s\n", msg)

static void fail(const char *what, VkResult result)
{
	fprintf(stderr, "vulkan-hwc-test: %s failed: %d\n", what, (int) result);
	exit(1);
}

static uint32_t pick_queue_family(VkPhysicalDevice device, VkSurfaceKHR surface)
{
	uint32_t count = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
	std::vector<VkQueueFamilyProperties> props(count);
	vkGetPhysicalDeviceQueueFamilyProperties(device, &count, props.data());

	for (uint32_t i = 0; i < count; ++i) {
		if (!(props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
			continue;
		VkBool32 supported = VK_FALSE;
		vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface,
						     &supported);
		if (supported == VK_TRUE)
			return i;
	}
	return UINT32_MAX;
}

static VkCompositeAlphaFlagBitsKHR pick_composite_alpha(VkCompositeAlphaFlagsKHR flags)
{
	const VkCompositeAlphaFlagBitsKHR candidates[] = {
		VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
		VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
		VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
		VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
	};
	for (VkCompositeAlphaFlagBitsKHR flag : candidates)
		if (flags & flag)
			return flag;
	return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
}

int main(int argc, char **argv)
{
	int width = 720;
	int height = 1600;
	int frames = 120;

	void *vklib = dlopen("libvulkan.so.1", RTLD_LAZY);
	if (vklib == nullptr) {
		fprintf(stderr, "vulkan-hwc-test: dlopen libvulkan: %s\\n", dlerror());
		return 1;
	}
	RD_LOAD_GLOBAL(vkCreateInstance);
	RD_LOAD_GLOBAL(vkGetInstanceProcAddr);

	if (argc > 1)
		frames = atoi(argv[1]);
	if (frames < 1)
		frames = 1;

	const char *env = getenv("RD_HWC_WIDTH");
	if (env != nullptr && atoi(env) > 0)
		width = atoi(env);
	env = getenv("RD_HWC_HEIGHT");
	if (env != nullptr && atoi(env) > 0)
		height = atoi(env);

	ANativeWindow *window = rd_hwc_window_create(width, height);
	if (window == nullptr) {
		fprintf(stderr, "vulkan-hwc-test: no HWC native window\n");
		return 1;
	}
	fprintf(stderr, "vulkan-hwc-test: native window %dx%d\n", width, height);

	VkApplicationInfo app{};
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.pApplicationName = "vulkan-hwc-test";
	app.applicationVersion = 1;
	app.pEngineName = "vulkan-hwc-test";
	app.engineVersion = 1;
	app.apiVersion = VK_API_VERSION_1_1;

	const char *instance_extensions[] = {
		VK_KHR_SURFACE_EXTENSION_NAME,
		VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,
	};
	VkInstanceCreateInfo ici{};
	ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	ici.pApplicationInfo = &app;
	ici.enabledExtensionCount = 2;
	ici.ppEnabledExtensionNames = instance_extensions;

	VkInstance instance = VK_NULL_HANDLE;
	VkResult result = vkCreateInstance(&ici, nullptr, &instance);
	if (result != VK_SUCCESS)
		fail("vkCreateInstance", result);

	RD_LOAD_INSTANCE(vkEnumeratePhysicalDevices);
	RD_LOAD_INSTANCE(vkGetPhysicalDeviceQueueFamilyProperties);
	RD_LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceSupportKHR);
	RD_LOAD_INSTANCE(vkCreateDevice);
	RD_LOAD_INSTANCE(vkGetDeviceQueue);
	RD_LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
	RD_LOAD_INSTANCE(vkGetPhysicalDeviceSurfaceFormatsKHR);
	RD_LOAD_INSTANCE(vkGetPhysicalDeviceSurfacePresentModesKHR);
	RD_LOAD_INSTANCE(vkCreateSwapchainKHR);
	RD_LOAD_INSTANCE(vkGetSwapchainImagesKHR);
	RD_LOAD_INSTANCE(vkCreateCommandPool);
	RD_LOAD_INSTANCE(vkAllocateCommandBuffers);
	RD_LOAD_INSTANCE(vkCreateSemaphore);
	RD_LOAD_INSTANCE(vkAcquireNextImageKHR);
	RD_LOAD_INSTANCE(vkBeginCommandBuffer);
	RD_LOAD_INSTANCE(vkCmdPipelineBarrier);
	RD_LOAD_INSTANCE(vkCmdClearColorImage);
	RD_LOAD_INSTANCE(vkEndCommandBuffer);
	RD_LOAD_INSTANCE(vkQueueSubmit);
	RD_LOAD_INSTANCE(vkQueuePresentKHR);
	RD_LOAD_INSTANCE(vkQueueWaitIdle);
	RD_LOAD_INSTANCE(vkDestroySemaphore);
	RD_LOAD_INSTANCE(vkDestroyCommandPool);
	RD_LOAD_INSTANCE(vkDestroySwapchainKHR);
	RD_LOAD_INSTANCE(vkDestroyDevice);
	RD_LOAD_INSTANCE(vkDestroyInstance);

	uint32_t device_count = 0;
	vkEnumeratePhysicalDevices(instance, &device_count, nullptr);
	if (device_count == 0) {
		fprintf(stderr, "vulkan-hwc-test: no Vulkan devices\n");
		return 1;
	}
	std::vector<VkPhysicalDevice> devices(device_count);
	vkEnumeratePhysicalDevices(instance, &device_count, devices.data());
	VkPhysicalDevice phys = devices[0];

	PFN_vkCreateAndroidSurfaceKHR create_android_surface =
		reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
			vkGetInstanceProcAddr(instance, "vkCreateAndroidSurfaceKHR"));
	if (create_android_surface == nullptr) {
		fprintf(stderr, "vulkan-hwc-test: vkCreateAndroidSurfaceKHR unavailable\n");
		return 1;
	}
	VkAndroidSurfaceCreateInfoKHR sci{};
	sci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
	sci.window = window;
	VkSurfaceKHR surface = VK_NULL_HANDLE;
	result = create_android_surface(instance, &sci, nullptr, &surface);
	if (result != VK_SUCCESS)
		fail("vkCreateAndroidSurfaceKHR", result);

	uint32_t queue_family = pick_queue_family(phys, surface);
	if (queue_family == UINT32_MAX) {
		fprintf(stderr, "vulkan-hwc-test: no graphics+present queue\n");
		return 1;
	}
	fprintf(stderr, "vulkan-hwc-test: present queue family %u\n", queue_family);

	const char *device_extensions[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
	float priority = 1.0f;
	VkDeviceQueueCreateInfo qci{};
	qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	qci.queueFamilyIndex = queue_family;
	qci.queueCount = 1;
	qci.pQueuePriorities = &priority;

	VkDeviceCreateInfo dci{};
	dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	dci.queueCreateInfoCount = 1;
	dci.pQueueCreateInfos = &qci;
	dci.enabledExtensionCount = 1;
	dci.ppEnabledExtensionNames = device_extensions;

	VkDevice device = VK_NULL_HANDLE;
	result = vkCreateDevice(phys, &dci, nullptr, &device);
	if (result != VK_SUCCESS)
		fail("vkCreateDevice", result);

	VkQueue queue = VK_NULL_HANDLE;
	vkGetDeviceQueue(device, queue_family, 0, &queue);

	STEP("surface capabilities");
	VkSurfaceCapabilitiesKHR caps{};
	result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &caps);
	if (result != VK_SUCCESS)
		fail("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", result);

	STEP("surface formats");
	uint32_t format_count = 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &format_count, nullptr);
	if (format_count == 0) {
		fprintf(stderr, "vulkan-hwc-test: no surface formats\n");
		return 1;
	}
	std::vector<VkSurfaceFormatKHR> formats(format_count);
	vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &format_count,
					     formats.data());
	VkSurfaceFormatKHR format = formats[0];
	for (const auto &candidate : formats) {
		if (candidate.format == VK_FORMAT_R8G8B8A8_UNORM) {
			format = candidate;
			break;
		}
	}

	STEP("surface present modes");
	uint32_t mode_count = 0;
	vkGetPhysicalDeviceSurfacePresentModesKHR(phys, surface, &mode_count,
						  nullptr);
	if (mode_count == 0) {
		fprintf(stderr, "vulkan-hwc-test: no present modes\n");
		return 1;
	}
	std::vector<VkPresentModeKHR> modes(mode_count);
	vkGetPhysicalDeviceSurfacePresentModesKHR(phys, surface, &mode_count,
						  modes.data());
	VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
	for (auto candidate : modes) {
		if (candidate == VK_PRESENT_MODE_FIFO_KHR) {
			mode = candidate;
			break;
		}
	}
	mode = modes[0];

	VkExtent2D extent = caps.currentExtent;
	if (extent.width == UINT32_MAX || extent.height == UINT32_MAX) {
		extent.width = (uint32_t) width;
		extent.height = (uint32_t) height;
		if (extent.width < caps.minImageExtent.width)
			extent.width = caps.minImageExtent.width;
		if (extent.width > caps.maxImageExtent.width)
			extent.width = caps.maxImageExtent.width;
		if (extent.height < caps.minImageExtent.height)
			extent.height = caps.minImageExtent.height;
		if (extent.height > caps.maxImageExtent.height)
			extent.height = caps.maxImageExtent.height;
	}

	uint32_t image_count = caps.minImageCount;
	if (caps.maxImageCount != 0 && image_count + 1 <= caps.maxImageCount)
		++image_count;

	VkSwapchainCreateInfoKHR swap{};
	swap.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	swap.surface = surface;
	swap.minImageCount = image_count;
	swap.imageFormat = format.format;
	swap.imageColorSpace = format.colorSpace;
	swap.imageExtent = extent;
	swap.imageArrayLayers = 1;
	swap.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	swap.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	swap.preTransform = caps.currentTransform;
	swap.compositeAlpha = pick_composite_alpha(caps.supportedCompositeAlpha);
	swap.presentMode = mode;
	swap.clipped = VK_TRUE;
	swap.oldSwapchain = VK_NULL_HANDLE;

	STEP("create swapchain");
	VkSwapchainKHR swapchain = VK_NULL_HANDLE;
	result = vkCreateSwapchainKHR(device, &swap, nullptr, &swapchain);
	if (result != VK_SUCCESS)
		fail("vkCreateSwapchainKHR", result);

	STEP("swapchain images");
	vkGetSwapchainImagesKHR(device, swapchain, &image_count, nullptr);
	std::vector<VkImage> images(image_count);
	vkGetSwapchainImagesKHR(device, swapchain, &image_count, images.data());
	fprintf(stderr, "vulkan-hwc-test: swapchain %ux%u images=%u format=%d mode=%d\n",
		extent.width, extent.height, image_count, (int) format.format,
		(int) mode);

	VkCommandPoolCreateInfo cp{};
	cp.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	cp.queueFamilyIndex = queue_family;
	VkCommandPool pool = VK_NULL_HANDLE;
	result = vkCreateCommandPool(device, &cp, nullptr, &pool);
	if (result != VK_SUCCESS)
		fail("vkCreateCommandPool", result);

	VkCommandBufferAllocateInfo ai{};
	ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	ai.commandPool = pool;
	ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	ai.commandBufferCount = 1;
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	result = vkAllocateCommandBuffers(device, &ai, &cmd);
	if (result != VK_SUCCESS)
		fail("vkAllocateCommandBuffers", result);

	VkSemaphoreCreateInfo si{};
	si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	VkSemaphore acquired = VK_NULL_HANDLE;
	VkSemaphore presented = VK_NULL_HANDLE;
	result = vkCreateSemaphore(device, &si, nullptr, &acquired);
	if (result != VK_SUCCESS)
		fail("vkCreateSemaphore(acquired)", result);
	result = vkCreateSemaphore(device, &si, nullptr, &presented);
	if (result != VK_SUCCESS)
		fail("vkCreateSemaphore(presented)", result);

	for (int frame = 0; frame < frames; ++frame) {
		uint32_t index = 0;
		fprintf(stderr, "vulkan-hwc-test: frame %d acquire\n", frame);
		result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
					       acquired, VK_NULL_HANDLE, &index);
		if (result != VK_SUCCESS)
			fail("vkAcquireNextImageKHR", result);

		VkImageMemoryBarrier barrier{};
		barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.srcAccessMask = 0;
		barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.image = images[index];
		barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		barrier.subresourceRange.levelCount = 1;
		barrier.subresourceRange.layerCount = 1;

		VkCommandBufferBeginInfo bi{};
		bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		result = vkBeginCommandBuffer(cmd, &bi);
		if (result != VK_SUCCESS)
			fail("vkBeginCommandBuffer", result);

		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
				     VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
				     0, nullptr, 0, nullptr, 1, &barrier);

		VkClearColorValue color{};
		switch (frame % 3) {
		case 0: color.float32[0] = 1.0f; break;
		case 1: color.float32[1] = 1.0f; break;
		default: color.float32[2] = 1.0f; break;
		}
		VkImageSubresourceRange range{};
		range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		range.levelCount = 1;
		range.layerCount = 1;
		vkCmdClearColorImage(cmd, images[index],
				     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
				     &color, 1, &range);

		barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		barrier.dstAccessMask = 0;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
				     VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
				     0, nullptr, 0, nullptr, 1, &barrier);

		result = vkEndCommandBuffer(cmd);
		if (result != VK_SUCCESS)
			fail("vkEndCommandBuffer", result);

		VkSubmitInfo submit{};
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.waitSemaphoreCount = 1;
		submit.pWaitSemaphores = &acquired;
		VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
		submit.pWaitDstStageMask = &wait_stage;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &cmd;
		submit.signalSemaphoreCount = 1;
		submit.pSignalSemaphores = &presented;
		result = vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
		if (result != VK_SUCCESS)
			fail("vkQueueSubmit", result);

		VkPresentInfoKHR present{};
		present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
		present.waitSemaphoreCount = 1;
		present.pWaitSemaphores = &presented;
		present.swapchainCount = 1;
		present.pSwapchains = &swapchain;
		present.pImageIndices = &index;
		result = vkQueuePresentKHR(queue, &present);
		if (result != VK_SUCCESS)
			fail("vkQueuePresentKHR", result);

		result = vkQueueWaitIdle(queue);
		if (result != VK_SUCCESS)
			fail("vkQueueWaitIdle", result);
	}

	fprintf(stderr, "vulkan-hwc-test: presented %d frames\n", frames);

	vkDestroySemaphore(device, acquired, nullptr);
	vkDestroySemaphore(device, presented, nullptr);
	vkDestroyCommandPool(device, pool, nullptr);
	vkDestroySwapchainKHR(device, swapchain, nullptr);
	vkDestroyDevice(device, nullptr);
	PFN_vkDestroySurfaceKHR destroy_surface =
		reinterpret_cast<PFN_vkDestroySurfaceKHR>(
			vkGetInstanceProcAddr(instance, "vkDestroySurfaceKHR"));
	if (destroy_surface != nullptr)
		destroy_surface(instance, surface, nullptr);
	vkDestroyInstance(instance, nullptr);
	rd_hwc_window_destroy(window);
	fflush(stderr);
	_exit(0);
}
