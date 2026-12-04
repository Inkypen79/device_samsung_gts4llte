/*
 * samsung_iris_hal.h
 *
 * Reconstructed ABI of Samsung's legacy iris HAL module (iris.default.so,
 * "Demo Iris HAL", module api 2.0 / device version 2.0) and the iris_msg
 * notify structure produced by libIrisService.so.
 *
 * Recovered by disassembly of the stock blobs:
 *   iris.default.so   BuildID bf2123fa1768ec8ab4cdc629fc3fa732
 *   libIrisService.so BuildID 7e6d823d9790362f4c81ae419740d570  (version "18.02.06.HAL1")
 *   irisd             BuildID bedc0c3d4c56786036b20db1a94a8e77
 *
 * Everything here is aarch64 / LP64. Offsets are verified against the
 * stores in iris_open() and the loads in IrisDaemonProxy::hal_notify_callback().
 * Names are ours unless they appear in Samsung log strings or symbols.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <hardware/hardware.h>   /* hw_module_t, hw_device_t */
#include <hardware/hw_auth_token.h> /* hw_auth_token_t (69 bytes, packed) */

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Module                                                              */
/* ------------------------------------------------------------------ */

#define SEC_IRIS_HARDWARE_MODULE_ID   "iris"      /* HMI.id                */
#define SEC_IRIS_DEVICE_NAME_IRIS     "iris_id"   /* open(): iris only     */
#define SEC_IRIS_DEVICE_NAME_IB       "ib_id"     /* open(): iris + face   */
#define SEC_IRIS_MODULE_API_VERSION   HARDWARE_MODULE_API_VERSION(2, 0)
#define SEC_IRIS_DEVICE_API_VERSION   HARDWARE_DEVICE_API_VERSION(2, 0)

/*
 * Every device method takes a "bio type" right after the device pointer.
 * It is forwarded unchanged as the first argument of the ss_iris_* call
 * in libIrisService and selects which IrisService instance is used.
 */
typedef enum {
    SEC_IRIS_TYPE_IRIS = 0,   /* "iris_id" device                       */
    SEC_IRIS_TYPE_IB   = 1,   /* "ib_id" device (intelligent biometrics) */
} sec_iris_type_t;

/* ------------------------------------------------------------------ */
/* Notify messages                                                     */
/* ------------------------------------------------------------------ */

typedef enum {
    IRIS_MSG_ERROR               = -1,
    IRIS_MSG_ACQUIRED            = 1,
    IRIS_MSG_TEMPLATE_ENROLLING  = 3,
    IRIS_MSG_TEMPLATE_REMOVED    = 4,
    IRIS_MSG_AUTHENTICATED       = 5,
    IRIS_MSG_IR_PROPERTY_CHANGED = 6,   /* AE feedback for the IR camera   */
    IRIS_MSG_BROADCAST_EVENT     = 7,   /* SSRM perf hints, see below     */
    IRIS_MSG_TEMPLATE_ENUMERATING= 8,
    IRIS_MSG_IMAGE_PROCESSED     = 9,   /* preview image for the UI       */
} iris_msg_type_t;

/* IRIS_MSG_BROADCAST_EVENT payload values */
#define IRIS_BROADCAST_AUTH_START  2001  /* -> BIOMETRIC_AUTHENTICATION_START */
#define IRIS_BROADCAST_AUTH_STOP   2002  /* -> BIOMETRIC_AUTHENTICATION_STOP  */

typedef struct {
    uint32_t gid;   /* +0 */
    uint32_t fid;   /* +4 */
} iris_id_t;

#define IRIS_ACQUIRED_EXTRA_SIZE 0x80C   /* 0x810 copied from msg+8, minus the int */

typedef struct iris_msg {
    int32_t type;                         /* +0x00 iris_msg_type_t */
    int32_t _pad;
    union {                               /* +0x08 */
        struct { int32_t error; } error;  /* IRIS_MSG_ERROR */

        struct {                          /* IRIS_MSG_ACQUIRED: sendAcquired(int, _additional_data*) */
            int32_t acquired_info;
            uint8_t additional_data[IRIS_ACQUIRED_EXTRA_SIZE]; /* eye positions etc. (opaque) */
        } acquired;

        struct {                          /* IRIS_MSG_TEMPLATE_ENROLLING */
            iris_id_t id;                 /* +0x08 gid, +0x0c fid */
            uint32_t  samples_remaining;  /* +0x10 */
            uint32_t  _pad;
            uint64_t  extra;              /* +0x18 4th arg of sendTemplateEnrolling (unknown) */
        } enroll;

        struct {                          /* IRIS_MSG_TEMPLATE_REMOVED */
            iris_id_t id;
        } removed;

        struct {                          /* IRIS_MSG_AUTHENTICATED */
            iris_id_t       id;           /* +0x08; fid == 0 means "not matched" */
            hw_auth_token_t hat;          /* +0x10, 69 bytes, packed */
            uint8_t         _pad[3];
            uint8_t        *wrapped_object;        /* +0x58 (Samsung Pass / FIDO blob) */
            uint32_t        wrapped_object_length; /* +0x60 */
        } authenticated;

        struct {                          /* IRIS_MSG_IR_PROPERTY_CHANGED */
            uint8_t *params;              /* +0x08 "key=value;key=value;" */
            int32_t  params_len;          /* +0x10 */
            int32_t  _pad;
            uint8_t *params2;             /* +0x18 */
            int32_t  params2_len;         /* +0x20 */
        } ir_property;

        struct { int32_t event; } broadcast;   /* IRIS_MSG_BROADCAST_EVENT */

        struct {                          /* IRIS_MSG_TEMPLATE_ENUMERATING */
            iris_id_t id;
            uint32_t  remaining;
        } enumerated;

        struct {                          /* IRIS_MSG_IMAGE_PROCESSED */
            int32_t  status;              /* +0x08 */
            int32_t  _pad;
            uint8_t *data;                /* +0x10 */
            int32_t  width;               /* +0x18 */
            int32_t  height;              /* +0x1c */
        } image;
    } data;
} iris_msg_t;

typedef void (*iris_notify_t)(const iris_msg_t *msg);

/*
 * Keys used in IR property strings. The camera side maps them to camera
 * parameters (HAL1) or vendor tags (HAL3):
 *   "gain"         -> samsung.android.sensor.gain          (int)
 *   "shutterspeed" -> android.sensor.exposureTime          (long)
 *   "dac"          -> samsung.android.led.current          (int)
 *   "pulse-delay"  -> samsung.android.led.pulseDelay       (long)
 *   "pulse-width"  -> samsung.android.led.pulseWidth       (long)
 */

/* ------------------------------------------------------------------ */
/* request() command IDs (IrisService::request)                        */
/* ------------------------------------------------------------------ */
enum {
    IRIS_REQUEST_GET_VERSION          = 4,
    IRIS_REQUEST_GET_UNIQUE_ID        = 7,
    IRIS_REQUEST_UPDATE_SID           = 10,   /* in: hw_auth_token_t */
    IRIS_REQUEST_ENUMERATE            = 11,
    IRIS_REQUEST_TZ_STATUS            = 13,
    IRIS_REQUEST_GET_DVFS_TABLE       = 1004,
    IRIS_REQUEST_MODE_PREVIEW_ONLY    = 2003,
    IRIS_REQUEST_IR_PREVIEW_ENABLE    = 2005, /* param selects color / IR / IB preview */
    IRIS_REQUEST_OPEN_CAMERA_NUMBER   = 2006,
    IRIS_REQUEST_SENSOR_SECURE_ENABLE = 20000,/* opens the TA session ("PreLoading") */
    IRIS_REQUEST_SENSOR_SECURE_DISABLE= 20001,
    IRIS_REQUEST_SENSOR_LED_ON        = 30000,
    IRIS_REQUEST_SENSOR_LED_OFF       = 30001,
    IRIS_REQUEST_ONE_EYE              = 40000,
    IRIS_REQUEST_TWO_EYES             = 40001,
    IRIS_REQUEST_IR_ORIENTATION       = 50001,
    IRIS_REQUEST_FRONT_ORIENTATION    = 50002,
};

/* ------------------------------------------------------------------ */
/* Device                                                              */
/* ------------------------------------------------------------------ */

typedef struct iris_device {
    struct hw_device_t common;                                   /* 0x00..0x77, close @0x70 */

    iris_notify_t notify;                                        /* 0x78 (written by set_notify) */

    int      (*set_notify)(struct iris_device *dev, int type, iris_notify_t notify);          /* 0x80 */
    uint64_t (*pre_enroll)(struct iris_device *dev, int type);                                /* 0x88 */
    int      (*enroll)(struct iris_device *dev, int type, const hw_auth_token_t *hat,
                       uint32_t gid, uint32_t timeout_sec);                                   /* 0x90 */
    int      (*post_enroll)(struct iris_device *dev, int type);                               /* 0x98 */
    uint64_t (*get_authenticator_id)(struct iris_device *dev, int type);                      /* 0xa0 */
    int      (*cancel)(struct iris_device *dev, int type);                                    /* 0xa8 */
    int      (*enumerate)(struct iris_device *dev, int type);                                 /* 0xb0 */
    int      (*cancel_enumeration)(struct iris_device *dev, int type);                        /* 0xb8 */
    int      (*remove)(struct iris_device *dev, int type, uint32_t gid, uint32_t fid);        /* 0xc0 */
    int      (*set_active_group)(struct iris_device *dev, int type, uint32_t gid,
                                 const char *store_path);                                     /* 0xc8 */
    int      (*set_ib_active_group)(struct iris_device *dev, int type, uint32_t gid,
                                    const char *iris_path, const char *face_path);            /* 0xd0 */
    int      (*authenticate_ib)(struct iris_device *dev, int type, uint64_t operation_id,
                                uint32_t gid, uint32_t flags, uint8_t *buf, uint32_t len);    /* 0xd8 */
    int      (*authenticate)(struct iris_device *dev, int type, uint64_t operation_id,
                             uint32_t gid, uint8_t *buf, uint32_t len);                       /* 0xe0 */
    int      (*request)(struct iris_device *dev, int type, uint32_t cmd,
                        const uint8_t *in, uint32_t in_len,
                        uint8_t *out, uint32_t out_len, uint32_t param);                     /* 0xe8 */
    /* fd = ION buffer fd holding one IR frame (Y8, width x height) */
    int      (*process_ir_image)(struct iris_device *dev, int type, int fd,
                                 int width, int height, int rotation);                       /* 0xf0 */
    int      (*process_front_image)(struct iris_device *dev, int type, int fd,
                                    int width, int height, int rotation);                    /* 0xf8 */
    int      (*send_ir_property)(struct iris_device *dev, int type,
                                 const char *p0, const char *p1,
                                 const char *p2, const char *p3);                            /* 0x100 */

    uint8_t  reserved[0x128 - 0x108];                                                        /* 0x108 */
    uint32_t busy_flag;      /* 0x128: zeroed by request/process_*_image/send_ir_property */
    uint32_t _tail;
} iris_device_t;             /* malloc(0x130) in iris_open() */

#ifdef __cplusplus
} /* extern "C" */
static_assert(offsetof(iris_device_t, notify)           == 0x78,  "notify");
static_assert(offsetof(iris_device_t, set_notify)       == 0x80,  "set_notify");
static_assert(offsetof(iris_device_t, authenticate)     == 0xe0,  "authenticate");
static_assert(offsetof(iris_device_t, send_ir_property) == 0x100, "send_ir_property");
static_assert(offsetof(iris_device_t, busy_flag)        == 0x128, "busy_flag");
static_assert(sizeof(iris_device_t)                     == 0x130, "size");
static_assert(offsetof(iris_msg_t, data.authenticated.hat)            == 0x10, "hat");
static_assert(offsetof(iris_msg_t, data.authenticated.wrapped_object) == 0x58, "wrapped");
static_assert(offsetof(iris_msg_t, data.image.width)                  == 0x18, "img w");
#endif
