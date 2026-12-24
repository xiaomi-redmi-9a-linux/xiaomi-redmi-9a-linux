/*
 * Minimal HWC2-backed ANativeWindow provider for Vulkan presentation R&D.
 *
 * This is deliberately standalone: it does not replace libhybris or any
 * system Vulkan/HWC library.  It reuses the same virtual-display + layer
 * present flow as xf86-video-hwcomposer.
 */
#include <dlfcn.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <android/android/native_window.h>
#include <hardware/hardware.h>
#include <hardware/hwcomposer2.h>
#include <hardware/gralloc.h>
#include <hybris/gralloc/gralloc.h>
#include <hybris/hwcomposerwindow/hwcomposer.h>
#include <sync/sync.h>

#define RD_LOAD_PFN(field, desc) do { \
	ctx->field = (typeof(ctx->field)) \
		ctx->device->getFunction(ctx->device, (desc)); \
} while (0)

struct rd_ctx {
	int initialized;
	hwc2_device_t *device;
	hwc2_display_t display;
	hwc2_layer_t layer;
	int virtual_display;
	buffer_handle_t output_handle;
	int present_fence;

	HWC2_PFN_CREATE_VIRTUAL_DISPLAY createVirtualDisplay;
	HWC2_PFN_DESTROY_VIRTUAL_DISPLAY destroyVirtualDisplay;
	HWC2_PFN_SET_OUTPUT_BUFFER setOutputBuffer;
	HWC2_PFN_GET_MAX_VIRTUAL_DISPLAY_COUNT getMaxVirtualDisplayCount;
	HWC2_PFN_CREATE_LAYER createLayer;
	HWC2_PFN_DESTROY_LAYER destroyLayer;
	HWC2_PFN_SET_LAYER_COMPOSITION_TYPE setLayerCompositionType;
	HWC2_PFN_SET_LAYER_BLEND_MODE setLayerBlendMode;
	HWC2_PFN_SET_LAYER_PLANE_ALPHA setLayerPlaneAlpha;
	HWC2_PFN_SET_LAYER_Z_ORDER setLayerZOrder;
	HWC2_PFN_SET_LAYER_SOURCE_CROP setLayerSourceCrop;
	HWC2_PFN_SET_LAYER_DISPLAY_FRAME setLayerDisplayFrame;
	HWC2_PFN_SET_LAYER_VISIBLE_REGION setLayerVisibleRegion;
	HWC2_PFN_SET_LAYER_BUFFER setLayerBuffer;
	HWC2_PFN_VALIDATE_DISPLAY validateDisplay;
	HWC2_PFN_ACCEPT_DISPLAY_CHANGES acceptDisplayChanges;
	HWC2_PFN_PRESENT_DISPLAY presentDisplay;
	HWC2_PFN_GET_RELEASE_FENCES getReleaseFences;
};

static struct rd_ctx g_ctx;
static struct ANativeWindow *g_window;

static int env_u32(const char *name, uint32_t fallback)
{
	const char *value = getenv(name);
	unsigned long out;

	if (value == NULL || *value == '\0')
		return (int) fallback;
	errno = 0;
	out = strtoul(value, NULL, 0);
	if (errno != 0 || out == 0 || out > 0x7fffffffL)
		return (int) fallback;
	return (int) out;
}

static void present_callback(void *user_data, struct ANativeWindow *window,
			     struct ANativeWindowBuffer *buffer)
{
	struct rd_ctx *ctx = (struct rd_ctx *) user_data;
	int old_fence = ctx->present_fence;
	int present_fence = -1;
	int release_fd = -1;
	uint32_t num_layers = 1;
	hwc2_layer_t layers[1];
	int fences[1] = { -1 };
	int err;

	(void) window;
	if (!ctx->initialized || ctx->device == NULL || buffer == NULL)
		return;

	layers[0] = ctx->layer;

	err = ctx->setLayerBuffer(ctx->device, ctx->display, ctx->layer,
				  buffer->handle,
				  HWCNativeBufferGetFence(buffer));
	if (err != HWC2_ERROR_NONE)
		fprintf(stderr, "rd-hwc: setLayerBuffer err=%d\n", err);

	/* MediaTek's HAL dereferences a null overlay-engine pointer when
	 * validateDisplay() runs on a virtual display.  The frame is already
	 * rendered, so present the single layer directly. */
	err = ctx->presentDisplay(ctx->device, ctx->display, &present_fence);
	if (err != HWC2_ERROR_NONE && err != HWC2_ERROR_NOT_VALIDATED)
		fprintf(stderr, "rd-hwc: presentDisplay err=%d\n", err);

	if (ctx->getReleaseFences != NULL) {
		err = ctx->getReleaseFences(ctx->device, ctx->display,
					    &num_layers, layers, fences);
		if (err == HWC2_ERROR_NONE && num_layers > 0)
			release_fd = fences[0];
	}

	ctx->present_fence = present_fence;
	HWCNativeBufferSetFence(buffer, release_fd);

	if (old_fence != -1) {
		if (getenv("HWC_SKIP_PRESENT_FENCE_WAIT") == NULL)
			sync_wait(old_fence, -1);
		close(old_fence);
	}
}

static int rd_hwc_init(struct rd_ctx *ctx, int width, int height)
{
	hw_module_t const *module = NULL;
	int32_t format = HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED;
	int usage = GRALLOC_USAGE_HW_COMPOSER;
	hwc2_display_t display = 0;
	buffer_handle_t handle = NULL;
	int stride = 0;
	int err;

	if (hw_get_module(HWC_HARDWARE_MODULE_ID, &module) != 0 || module == NULL) {
		fprintf(stderr, "rd-hwc: hw_get_module failed\n");
		return -1;
	}
	err = module->methods->open(module, HWC_HARDWARE_COMPOSER,
				    (hw_device_t **) &ctx->device);
	if (err != 0 || ctx->device == NULL) {
		fprintf(stderr, "rd-hwc: HWC open err=%d\n", err);
		return -1;
	}
	if (ctx->device->getFunction == NULL) {
		fprintf(stderr, "rd-hwc: HWC2 getFunction unavailable\n");
		return -1;
	}

	RD_LOAD_PFN(createVirtualDisplay, HWC2_FUNCTION_CREATE_VIRTUAL_DISPLAY);
	RD_LOAD_PFN(destroyVirtualDisplay, HWC2_FUNCTION_DESTROY_VIRTUAL_DISPLAY);
	RD_LOAD_PFN(setOutputBuffer, HWC2_FUNCTION_SET_OUTPUT_BUFFER);
	RD_LOAD_PFN(getMaxVirtualDisplayCount,
		    HWC2_FUNCTION_GET_MAX_VIRTUAL_DISPLAY_COUNT);
	RD_LOAD_PFN(createLayer, HWC2_FUNCTION_CREATE_LAYER);
	RD_LOAD_PFN(destroyLayer, HWC2_FUNCTION_DESTROY_LAYER);
	RD_LOAD_PFN(setLayerCompositionType,
		    HWC2_FUNCTION_SET_LAYER_COMPOSITION_TYPE);
	RD_LOAD_PFN(setLayerBlendMode, HWC2_FUNCTION_SET_LAYER_BLEND_MODE);
	RD_LOAD_PFN(setLayerPlaneAlpha, HWC2_FUNCTION_SET_LAYER_PLANE_ALPHA);
	RD_LOAD_PFN(setLayerZOrder, HWC2_FUNCTION_SET_LAYER_Z_ORDER);
	RD_LOAD_PFN(setLayerSourceCrop, HWC2_FUNCTION_SET_LAYER_SOURCE_CROP);
	RD_LOAD_PFN(setLayerDisplayFrame, HWC2_FUNCTION_SET_LAYER_DISPLAY_FRAME);
	RD_LOAD_PFN(setLayerVisibleRegion,
		    HWC2_FUNCTION_SET_LAYER_VISIBLE_REGION);
	RD_LOAD_PFN(setLayerBuffer, HWC2_FUNCTION_SET_LAYER_BUFFER);
	RD_LOAD_PFN(validateDisplay, HWC2_FUNCTION_VALIDATE_DISPLAY);
	RD_LOAD_PFN(acceptDisplayChanges, HWC2_FUNCTION_ACCEPT_DISPLAY_CHANGES);
	RD_LOAD_PFN(presentDisplay, HWC2_FUNCTION_PRESENT_DISPLAY);
	RD_LOAD_PFN(getReleaseFences, HWC2_FUNCTION_GET_RELEASE_FENCES);

	if (ctx->createVirtualDisplay == NULL || ctx->setOutputBuffer == NULL ||
	    ctx->createLayer == NULL || ctx->setLayerBuffer == NULL ||
	    ctx->presentDisplay == NULL) {
		fprintf(stderr, "rd-hwc: required HWC2 functions missing\n");
		return -1;
	}

	hybris_gralloc_initialize(0);

	if (ctx->getMaxVirtualDisplayCount != NULL &&
	    ctx->getMaxVirtualDisplayCount(ctx->device) == 0) {
		fprintf(stderr, "rd-hwc: no virtual displays available\n");
		return -1;
	}

	err = ctx->createVirtualDisplay(ctx->device, (uint32_t) width,
					(uint32_t) height, &format, &display);
	if (err != HWC2_ERROR_NONE) {
		fprintf(stderr, "rd-hwc: createVirtualDisplay err=%d\n", err);
		return -1;
	}

	err = hybris_gralloc_allocate((uint32_t) width, (uint32_t) height,
				      format, usage, &handle,
				      (uint32_t *) &stride);
	if (err != 0 || handle == NULL) {
		fprintf(stderr, "rd-hwc: output alloc err=%d\n", err);
		if (handle != NULL)
			hybris_gralloc_release(handle, 1);
		ctx->destroyVirtualDisplay(ctx->device, display);
		return -1;
	}

	err = ctx->setOutputBuffer(ctx->device, display, handle, -1);
	if (err != HWC2_ERROR_NONE) {
		fprintf(stderr, "rd-hwc: setOutputBuffer err=%d\n", err);
		hybris_gralloc_release(handle, 1);
		ctx->destroyVirtualDisplay(ctx->device, display);
		return -1;
	}

	ctx->display = display;
	ctx->output_handle = handle;
	ctx->virtual_display = 1;

	err = ctx->createLayer(ctx->device, display, &ctx->layer);
	if (err != HWC2_ERROR_NONE) {
		fprintf(stderr, "rd-hwc: createLayer err=%d\n", err);
		return -1;
	}

	if (ctx->setLayerCompositionType != NULL)
		ctx->setLayerCompositionType(ctx->device, display, ctx->layer,
					     HWC2_COMPOSITION_DEVICE);
	if (ctx->setLayerBlendMode != NULL)
		ctx->setLayerBlendMode(ctx->device, display, ctx->layer,
				       HWC2_BLEND_MODE_PREMULTIPLIED);
	if (ctx->setLayerPlaneAlpha != NULL)
		ctx->setLayerPlaneAlpha(ctx->device, display, ctx->layer, 1.0f);
	if (ctx->setLayerZOrder != NULL)
		ctx->setLayerZOrder(ctx->device, display, ctx->layer, 0);

	{
		hwc_rect_t frame;
		hwc_frect_t crop;
		hwc_region_t region;

		memset(&frame, 0, sizeof(frame));
		memset(&crop, 0, sizeof(crop));
		frame.right = width;
		frame.bottom = height;
		crop.right = (float) width;
		crop.bottom = (float) height;
		region.numRects = 1;
		region.rects = &frame;

		if (ctx->setLayerDisplayFrame != NULL)
			ctx->setLayerDisplayFrame(ctx->device, display,
						  ctx->layer, frame);
		if (ctx->setLayerSourceCrop != NULL)
			ctx->setLayerSourceCrop(ctx->device, display,
						ctx->layer, crop);
		if (ctx->setLayerVisibleRegion != NULL)
			ctx->setLayerVisibleRegion(ctx->device, display,
						   ctx->layer, region);
	}

	ctx->present_fence = -1;
	ctx->initialized = 1;
	fprintf(stderr, "rd-hwc: virtual display %dx%d ready\n", width, height);
	return 0;
}

static void rd_hwc_cleanup(struct rd_ctx *ctx)
{
	if (!ctx->initialized)
		return;
	if (ctx->present_fence != -1) {
		close(ctx->present_fence);
		ctx->present_fence = -1;
	}
	if (ctx->destroyLayer != NULL)
		ctx->destroyLayer(ctx->device, ctx->display, ctx->layer);
	if (ctx->output_handle != NULL) {
		hybris_gralloc_release(ctx->output_handle, 1);
		ctx->output_handle = NULL;
	}
	if (ctx->destroyVirtualDisplay != NULL && ctx->virtual_display)
		ctx->destroyVirtualDisplay(ctx->device, ctx->display);
	if (ctx->device != NULL)
		ctx->device->common.close(&ctx->device->common);
	ctx->device = NULL;
	ctx->initialized = 0;
}

struct ANativeWindow *rd_hwc_window_create(int width, int height)
{
	if (g_window != NULL || g_ctx.initialized) {
		fprintf(stderr, "rd-hwc: only one window is supported\n");
		return NULL;
	}
	if (width <= 0 || height <= 0) {
		width = env_u32("RD_HWC_WIDTH", 720);
		height = env_u32("RD_HWC_HEIGHT", 1600);
	}
	if (rd_hwc_init(&g_ctx, width, height) != 0)
		return NULL;

	g_window = HWCNativeWindowCreate((unsigned int) width,
					 (unsigned int) height,
					 HAL_PIXEL_FORMAT_RGBA_8888,
					 present_callback, &g_ctx);
	if (g_window == NULL) {
		fprintf(stderr, "rd-hwc: HWCNativeWindowCreate failed\n");
		rd_hwc_cleanup(&g_ctx);
		return NULL;
	}
	return g_window;
}

void rd_hwc_window_destroy(struct ANativeWindow *window)
{
	/* vkDestroySurfaceKHR already decrements the ANativeWindow refcount
	 * to 0 and frees the HWCNativeWindow; calling HWCNativeWindowDestroy()
	 * afterwards would double-free it. */
	(void) window;
	g_window = NULL;
	rd_hwc_cleanup(&g_ctx);
}
