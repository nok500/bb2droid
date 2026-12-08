// SPDX-License-Identifier: Apache-2.0
// Copyright The bb2droid Authors

/*
 * BlackBerry Classic (Q20): camera.q20, a camera HAL module for the torch only. /vendor/lib/hw/camera.q20.so
 *
 * Why a camera HAL: the flashlight tile of Quick Settings (SystemUI FlashlightControllerImpl) switches the torch
 * through CameraManager.setTorchMode(), which reaches set_torch_mode() of the camera HAL. The tile is offered when
 * the feature android.hardware.camera.flash is declared (q20-camera-flash.xml), and it uses the first camera whose
 * characteristics say "back-facing" and "has a flash unit". A lights HAL cannot provide it.
 *
 * What it offers:
 *   - one camera, id "0", back-facing, with a flash unit, when the kernel offers the torch (/sys/class/leds/torch,
 *     q20_torch=on on a test kernel). Without the node it offers no camera at all, and the tile stays unavailable;
 *   - set_torch_mode(): torch.c writes the node and waits for the kernel's confirmation, and reports every change
 *     (also the kernel's own switch-off) through torch_mode_status_change();
 *   - no image capture: open() switches the torch off (the module API wants that when a camera opens) and fails
 *     with -ENODEV, so an app that opens the camera gets an error. The characteristics declare no capability
 *     (not even BACKWARD_COMPATIBLE), so android.hardware.Camera (API 1) and CameraX list no camera; for apps that
 *     use camera2 directly they hold just enough (one 640x480 output in the stream map with both duration
 *     tables, the array sizes) that reading them does not throw.
 *
 * Loaded by android.hardware.camera.provider@2.4-service (legacy wrapper, instance legacy/0) through
 * hw_get_module("camera"): ro.hardware.camera=q20 (camera.prop). Module API 2.4 (set_torch_mode), device API 3.3:
 * the wrapper derives keys for a 3.2 device from CONTROL_AVAILABLE_SCENE_MODES without checking that it exists.
 *
 * Return values of set_torch_mode() matter: the framework turns -ENOSYS and every value it does not know (also
 * -EIO, -EACCES, -ENODEV) into an IllegalArgumentException, which neither SystemUI nor system_server catches. So
 * the only failures returned are -EINVAL (not camera "0"), -EBUSY (none here) and -EUSERS (the kernel refused or
 * the node could not be written), which become a CameraAccessException.
 *
 * Log tag camera.q20 (logcat -s camera.q20).
 */
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <hardware/camera_common.h>
#include <hardware/hardware.h>
#include <log/log.h>
#include <system/camera_metadata.h>
#include <system/graphics.h>

#include "torch.h"

#define Q20_CAMERA_ID "0"
#define Q20_CAMERA_ORIENTATION 90

/* -------------------------------------------------------------------- static characteristics */

/* Values. A count-0 entry is an empty array to the framework (not a missing key). */
static const uint8_t k_facing[] = {ANDROID_LENS_FACING_BACK};
static const int32_t k_orientation[] = {Q20_CAMERA_ORIENTATION};
static const uint8_t k_flash[] = {ANDROID_FLASH_INFO_AVAILABLE_TRUE};
static const uint8_t k_level[] = {ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED};
static const int32_t k_active_array[] = {0, 0, 640, 480};
static const int32_t k_pixel_array[] = {640, 480};
static const float k_max_zoom[] = {1.0f};
static const int32_t k_streams[] = {
    HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
    HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,
};
static const int64_t k_min_frame_durations[] = {
    HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, 33333333,
    HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, 33333333,
};
static const int64_t k_stall_durations[] = {
    HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, 0,
    HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, 0,
};
/* The keys above, as CameraCharacteristics.getKeys() wants them listed. */
static const int32_t k_characteristics_keys[] = {
    ANDROID_LENS_FACING,
    ANDROID_SENSOR_ORIENTATION,
    ANDROID_FLASH_INFO_AVAILABLE,
    ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL,
    ANDROID_REQUEST_AVAILABLE_CAPABILITIES,
    ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE,
    ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE,
    ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM,
    ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
    ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
    ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,
};

#define Q20_ENTRY(tag, values) {tag, values, sizeof(values) / sizeof((values)[0])}
#define Q20_EMPTY(tag) {tag, NULL, 0}
static const struct {
    uint32_t tag;
    const void *data;
    size_t count;
} k_characteristics[] = {
    Q20_ENTRY(ANDROID_LENS_FACING, k_facing),
    Q20_ENTRY(ANDROID_SENSOR_ORIENTATION, k_orientation),
    Q20_ENTRY(ANDROID_FLASH_INFO_AVAILABLE, k_flash),
    Q20_ENTRY(ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, k_level),
    Q20_EMPTY(ANDROID_REQUEST_AVAILABLE_CAPABILITIES),
    Q20_ENTRY(ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, k_active_array),
    Q20_ENTRY(ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, k_pixel_array),
    Q20_ENTRY(ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, k_max_zoom),
    Q20_ENTRY(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, k_streams),
    Q20_ENTRY(ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, k_min_frame_durations),
    Q20_ENTRY(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, k_stall_durations),
    Q20_ENTRY(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, k_characteristics_keys),
    Q20_EMPTY(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS),
    Q20_EMPTY(ANDROID_REQUEST_AVAILABLE_RESULT_KEYS),
};

/* -------------------------------------------------------------------- state */

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static struct q20_torch *g_torch;            /* NULL: no torch node, no camera */
static camera_metadata_t *g_characteristics; /* built once, kept for the life of the process */
static pthread_mutex_t g_callbacks_lock = PTHREAD_MUTEX_INITIALIZER;
static const camera_module_callbacks_t *g_callbacks;

static void report(void *ctx, int on)
{
    const camera_module_callbacks_t *callbacks;

    pthread_mutex_lock(&g_callbacks_lock);
    callbacks = g_callbacks;
    pthread_mutex_unlock(&g_callbacks_lock);
    if (callbacks == NULL || callbacks->torch_mode_status_change == NULL) {
        ALOGW("torch %s with no framework callback to tell", on ? "on" : "off");
        return;
    }
    callbacks->torch_mode_status_change(callbacks, Q20_CAMERA_ID,
                                        on ? TORCH_MODE_STATUS_AVAILABLE_ON : TORCH_MODE_STATUS_AVAILABLE_OFF);
}

static camera_metadata_t *build_characteristics(void)
{
    size_t entries = sizeof(k_characteristics) / sizeof(k_characteristics[0]);
    size_t data = 0, i;
    camera_metadata_t *meta;

    for (i = 0; i < entries; i++)
        data += calculate_camera_metadata_entry_data_size(get_camera_metadata_tag_type(k_characteristics[i].tag),
                                                          k_characteristics[i].count);
    meta = allocate_camera_metadata(entries, data);
    if (meta == NULL)
        return NULL;
    for (i = 0; i < entries; i++) {
        if (add_camera_metadata_entry(meta, k_characteristics[i].tag, k_characteristics[i].data,
                                      k_characteristics[i].count) != 0) {
            ALOGE("cannot add characteristic %s", get_camera_metadata_tag_name(k_characteristics[i].tag));
            free_camera_metadata(meta);
            return NULL;
        }
    }
    sort_camera_metadata(meta);
    return meta;
}

static void setup(void)
{
    int rc;

    g_characteristics = build_characteristics();
    if (g_characteristics == NULL) {
        ALOGE("no characteristics: no camera");
        return;
    }
    rc = q20_torch_open(&g_torch, Q20_TORCH_NODE, report, NULL);
    if (rc == -ENOENT) {
        ALOGI("no torch node %s (a kernel without q20_torch=on): no camera", Q20_TORCH_NODE);
    } else if (rc < 0) {
        ALOGE("torch node %s: %s: no camera", Q20_TORCH_NODE, strerror(-rc));
    } else {
        ALOGI("camera " Q20_CAMERA_ID ": back-facing, flash unit = the torch at %s; no image capture", Q20_TORCH_NODE);
    }
}

static int have_camera(void)
{
    pthread_once(&g_once, setup);
    return g_torch != NULL;
}

/* -------------------------------------------------------------------- module methods */

static int q20_get_number_of_cameras(void)
{
    return have_camera() ? 1 : 0;
}

static int q20_get_camera_info(int camera_id, struct camera_info *info)
{
    if (!have_camera() || camera_id != 0 || info == NULL)
        return -EINVAL;
    memset(info, 0, sizeof(*info));
    info->facing = CAMERA_FACING_BACK;
    info->orientation = Q20_CAMERA_ORIENTATION;
    info->device_version = CAMERA_DEVICE_API_VERSION_3_3;
    info->static_camera_characteristics = g_characteristics;
    info->resource_cost = 100;
    info->conflicting_devices = NULL;
    info->conflicting_devices_length = 0;
    return 0;
}

static int q20_set_callbacks(const camera_module_callbacks_t *callbacks)
{
    pthread_mutex_lock(&g_callbacks_lock);
    g_callbacks = callbacks;
    pthread_mutex_unlock(&g_callbacks_lock);
    return 0;
}

static int q20_set_torch_mode(const char *camera_id, bool enabled)
{
    if (!have_camera() || camera_id == NULL || strcmp(camera_id, Q20_CAMERA_ID) != 0)
        return -EINVAL;
    return q20_torch_set(g_torch, enabled) == 0 ? 0 : -EUSERS;
}

static int q20_init(void)
{
    have_camera();
    return 0;
}

static int q20_open(const hw_module_t *module, const char *id, hw_device_t **device)
{
    if (device != NULL)
        *device = NULL;
    if (have_camera() && q20_torch_is_on(g_torch)) {
        /* A camera that opens takes over its flash unit, so the torch goes off first; the report thread tells
         * the framework. */
        q20_torch_set(g_torch, 0);
    }
    ALOGI("camera %s: open refused, this phone has no image capture yet", id ? id : "(none)");
    return -ENODEV;
}

static struct hw_module_methods_t q20_module_methods = {
    .open = q20_open,
};

camera_module_t HAL_MODULE_INFO_SYM __attribute__((visibility("default"))) = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = CAMERA_MODULE_API_VERSION_2_4,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = CAMERA_HARDWARE_MODULE_ID,
        .name = "BlackBerry Classic torch (no image capture)",
        .author = "The bb2droid Authors",
        .methods = &q20_module_methods,
    },
    .get_number_of_cameras = q20_get_number_of_cameras,
    .get_camera_info = q20_get_camera_info,
    .set_callbacks = q20_set_callbacks,
    .get_vendor_tag_ops = NULL,
    .open_legacy = NULL,
    .set_torch_mode = q20_set_torch_mode,
    .init = q20_init,
};
