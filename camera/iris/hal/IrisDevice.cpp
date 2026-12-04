/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "IrisFaceHal"

#include "IrisDevice.h"

#include <android-base/properties.h>
#include <android-base/strings.h>
#include <android/binder_manager.h>
#include <hardware/hardware.h>
#include <log/log.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace aidl::android::hardware::biometrics::face {

using ::aidl::vendor::samsung::hardware::camera::iris::BnIrisCameraCallback;

namespace {

constexpr int kFrameWidth = 2400;   // s5k5f1sx output on gts4 (stock getIRPreviewSize)
constexpr int kFrameHeight = 2400;

// IR property rows SecIrisService sent after opening the camera:
// sendIRProperty(name, value, min, max).
constexpr const char* kIrPropertyRows[][3] = {
        {"gain", "min-gain", "max-gain"},
        {"shutterspeed", "min-shutterspeed", "max-shutterspeed"},
        {"dac", "min-dac", "max-dac"},
        {"pulse-delay", "min-pulse-delay", "max-pulse-delay"},
        {"pulse-width", "min-pulse-width", "max-pulse-width"},
};

std::string paramValue(const std::string& flat, const std::string& key) {
    for (const auto& item : ::android::base::Split(flat, ";")) {
        size_t eq = item.find('=');
        if (eq != std::string::npos && item.compare(0, eq, key) == 0) {
            return item.substr(eq + 1);
        }
    }
    return "";
}

}  // namespace

/* ---------------------- IR camera callback ---------------------- */

class IrisDevice::CameraCallback : public BnIrisCameraCallback {
  public:
    explicit CameraCallback(IrisDevice* dev) : mDev(dev) {}
    ndk::ScopedAStatus onFrame(const ndk::ScopedFileDescriptor& fd, int64_t sequence) override {
        mDev->onFrame(fd.get(), sequence);
        return ndk::ScopedAStatus::ok();
    }
    ndk::ScopedAStatus onError(int32_t error) override {
        mDev->onCameraError(error);
        return ndk::ScopedAStatus::ok();
    }

  private:
    IrisDevice* mDev;
};

/* ---------------------------- setup ---------------------------- */

IrisDevice& IrisDevice::get() {
    static IrisDevice instance;
    return instance;
}

bool IrisDevice::init() {
    std::lock_guard<std::mutex> l(mLock);
    if (mDevice != nullptr) return true;

    const hw_module_t* module = nullptr;
    int err = hw_get_module(SEC_IRIS_HARDWARE_MODULE_ID, &module);
    if (err != 0 || module == nullptr) {
        ALOGE("hw_get_module(%s) failed: %d", SEC_IRIS_HARDWARE_MODULE_ID, err);
        return false;
    }
    if (module->module_api_version < SEC_IRIS_MODULE_API_VERSION) {
        ALOGE("Unexpected iris module API version 0x%x", module->module_api_version);
        return false;
    }

    hw_device_t* device = nullptr;
    err = module->methods->open(module, SEC_IRIS_DEVICE_NAME_IRIS, &device);
    if (err != 0 || device == nullptr) {
        ALOGE("Opening %s failed: %d", SEC_IRIS_DEVICE_NAME_IRIS, err);
        return false;
    }
    if (device->version != SEC_IRIS_DEVICE_API_VERSION) {
        ALOGE("Unexpected iris device version 0x%x", device->version);
        device->close(device);
        return false;
    }
    mDevice = reinterpret_cast<iris_device_t*>(device);

    err = mDevice->set_notify(mDevice, SEC_IRIS_TYPE_IRIS, sNotify);
    if (err != 0) {
        ALOGE("set_notify failed: %d", err);
        mDevice->common.close(&mDevice->common);
        mDevice = nullptr;
        return false;
    }
    mCameraCallback = ndk::SharedRefBase::make<CameraCallback>(this);
    ALOGI("Iris HAL module opened");
    return true;
}

void IrisDevice::setListeners(EventListener events, CameraErrorListener cameraErrors) {
    std::lock_guard<std::mutex> l(mLock);
    mEventListener = std::move(events);
    mCameraErrorListener = std::move(cameraErrors);
}

/* ------------------------ device wrappers ----------------------- */

uint64_t IrisDevice::preEnroll() {
    std::lock_guard<std::mutex> lib(mLibLock);
    return mDevice->pre_enroll(mDevice, SEC_IRIS_TYPE_IRIS);
}

int IrisDevice::postEnroll() {
    std::lock_guard<std::mutex> lib(mLibLock);
    return mDevice->post_enroll(mDevice, SEC_IRIS_TYPE_IRIS);
}

int IrisDevice::enroll(const hw_auth_token_t& hat, uint32_t gid, uint32_t timeoutSec) {
    std::lock_guard<std::mutex> lib(mLibLock);
    return mDevice->enroll(mDevice, SEC_IRIS_TYPE_IRIS, &hat, gid, timeoutSec);
}

int IrisDevice::authenticate(uint64_t operationId, uint32_t gid) {
    std::lock_guard<std::mutex> lib(mLibLock);
    return mDevice->authenticate(mDevice, SEC_IRIS_TYPE_IRIS, operationId, gid, nullptr, 0);
}

int IrisDevice::cancel() {
    std::lock_guard<std::mutex> lib(mLibLock);
    return mDevice->cancel(mDevice, SEC_IRIS_TYPE_IRIS);
}

int IrisDevice::remove(uint32_t gid, uint32_t fid) {
    std::lock_guard<std::mutex> lib(mLibLock);
    return mDevice->remove(mDevice, SEC_IRIS_TYPE_IRIS, gid, fid);
}

int IrisDevice::setActiveGroup(uint32_t gid, const std::string& path) {
    std::lock_guard<std::mutex> lib(mLibLock);
    return mDevice->set_active_group(mDevice, SEC_IRIS_TYPE_IRIS, gid, path.c_str());
}

uint64_t IrisDevice::getAuthenticatorId() {
    std::lock_guard<std::mutex> lib(mLibLock);
    return mDevice->get_authenticator_id(mDevice, SEC_IRIS_TYPE_IRIS);
}

std::string IrisDevice::getVersion() {
    char version[128] = {};
    int rc = request(IRIS_REQUEST_GET_VERSION, nullptr, 0, reinterpret_cast<uint8_t*>(version),
                     sizeof(version) - 1);
    if (rc < 0) return "";
    return std::string(version);
}

int IrisDevice::request(uint32_t cmd, const uint8_t* in, uint32_t inLen, uint8_t* out,
                        uint32_t outLen, uint32_t param) {
    std::lock_guard<std::mutex> lib(mLibLock);
    // irisd always passed (possibly empty) buffers, never NULL.
    static uint8_t dummyIn[1], dummyOut[1];
    return mDevice->request(mDevice, SEC_IRIS_TYPE_IRIS, cmd, in ? in : dummyIn, inLen,
                            out ? out : dummyOut, outLen, param);
}

/* -------------------------- IR capture -------------------------- */

std::shared_ptr<IIrisCamera> IrisDevice::getCamera() {
    if (mCamera == nullptr) {
        const std::string name = std::string(IIrisCamera::descriptor) + "/default";
        mCamera = IIrisCamera::fromBinder(
                ndk::SpAIBinder(AServiceManager_waitForService(name.c_str())));
        if (mCamera == nullptr) ALOGE("%s not available", name.c_str());
    }
    return mCamera;
}

bool IrisDevice::startCapture() {
    std::shared_ptr<IIrisCamera> camera = getCamera();
    if (camera == nullptr) return false;

    // 2005 with param 1: IR preview (no RGB preview), as SecIrisService did.
    int rc = request(IRIS_REQUEST_IR_PREVIEW_ENABLE, nullptr, 0, nullptr, 0, 1);
    if (rc < 0) ALOGW("IR preview request failed: %d", rc);

    auto status = camera->open(mCameraCallback, "");
    if (!status.isOk()) {
        ALOGE("Opening IR camera failed: %s", status.getDescription().c_str());
        mCamera = nullptr;  // re-resolve next time (provider may have restarted)
        return false;
    }

    std::string params;
    camera->getParameters(&params);
    sendInitialIrProperties(params);

    rc = request(IRIS_REQUEST_SENSOR_SECURE_ENABLE);
    if (rc < 0) ALOGW("Secure enable request failed: %d", rc);

    std::lock_guard<std::mutex> l(mLock);
    resetRotation();
    mIrParams.clear();
    mCapturing = true;
    return true;
}

bool IrisDevice::reopenCamera() {
    std::string extra;
    {
        std::lock_guard<std::mutex> l(mLock);
        if (!mCapturing) return false;
        for (const auto& [key, value] : mIrParams) extra += key + "=" + value + ";";
    }
    std::shared_ptr<IIrisCamera> camera = getCamera();
    if (camera == nullptr) return false;
    auto status = camera->open(mCameraCallback, extra);
    if (!status.isOk()) {
        ALOGE("Re-opening IR camera failed: %s", status.getDescription().c_str());
        mCamera = nullptr;
        return false;
    }
    ALOGI("IR camera re-opened (%s)", extra.c_str());
    return true;
}

void IrisDevice::stopCapture() {
    {
        std::lock_guard<std::mutex> l(mLock);
        if (!mCapturing) return;
        mCapturing = false;
    }
    if (mCamera != nullptr) mCamera->close();
    request(IRIS_REQUEST_SENSOR_SECURE_DISABLE);
}

void IrisDevice::applyCameraParameters(const std::string& params) {
    if (params.empty() || mCamera == nullptr) return;
    {
        std::lock_guard<std::mutex> l(mLock);
        for (const auto& pair : ::android::base::Split(params, ";")) {
            size_t eq = pair.find('=');
            if (eq == std::string::npos || eq == 0) continue;
            mIrParams[pair.substr(0, eq)] = pair.substr(eq + 1);
        }
    }
    auto status = mCamera->setParameters(params);
    if (!status.isOk()) {
        ALOGW("Applying IR camera params failed: %s", status.getDescription().c_str());
    }
}

void IrisDevice::sendInitialIrProperties(const std::string& cameraParams) {
    std::lock_guard<std::mutex> lib(mLibLock);
    for (const auto& row : kIrPropertyRows) {
        std::string value = paramValue(cameraParams, row[0]);
        std::string min = paramValue(cameraParams, row[1]);
        std::string max = paramValue(cameraParams, row[2]);
        mDevice->send_ir_property(mDevice, SEC_IRIS_TYPE_IRIS, row[0], value.c_str(),
                                  min.c_str(), max.c_str());
    }
}

namespace {
// How long a rotation is kept without eyes being reported, and how long after
// a switch a report may still belong to frames sent at the previous rotation.
constexpr auto kRotationDwell = std::chrono::milliseconds(1500);
constexpr auto kRotationSettle = std::chrono::milliseconds(400);
}  // namespace

// Called with mLock held.
void IrisDevice::resetRotation() {
    mRotation = mLastGoodRotation;
    mRotationLocked = false;
    mRotationSince = std::chrono::steady_clock::now();
    mLastEyes = {};
}

void IrisDevice::onEyesFound() {
    std::lock_guard<std::mutex> l(mLock);
    if (!mCapturing || mRotationLocked) return;
    auto now = std::chrono::steady_clock::now();
    if (now - mRotationSince < kRotationSettle) return;
    mLastEyes = now;
}

void IrisDevice::onRotationConfirmed() {
    std::lock_guard<std::mutex> l(mLock);
    if (!mCapturing) return;
    if (!mRotationLocked) ALOGI("Rotation %d confirmed", mRotation);
    mRotationLocked = true;
    mLastGoodRotation = mRotation;
}

void IrisDevice::onFrame(int fd, int64_t /*sequence*/) {
    int rotation;
    {
        std::lock_guard<std::mutex> l(mLock);
        if (!mCapturing) return;
        auto now = std::chrono::steady_clock::now();
        if (!mRotationLocked && now - std::max(mRotationSince, mLastEyes) >= kRotationDwell) {
            mRotation = mRotation == 0 ? 180 : 0;
            mRotationSince = now;
            ALOGV("No eyes yet, trying rotation %d", mRotation);
        }
        rotation = mRotation;
    }
    // The caller keeps ownership of fd: IrisWorkerManager/IrisDisplayManager
    // ::sendEvent dup() it before process_ir_image returns and close only their
    // own copies (stock passed a Java ParcelFileDescriptor and closed it after
    // the call). The binder ScopedFileDescriptor closes it when onFrame
    // returns. Handing over a dup here leaked one fd per frame, which kept the
    // secure camera buffers alive and made the next camera open fail with
    // ION out of memory.
    //
    // libIrisService's processIRImage hands the frame to its IrisWorkerManager
    // through a raw pointer, without a lock or a reference, while cancel,
    // request, enroll/authenticate (createInputSurface) and close release and
    // recreate that worker. Stock only ever called it from one Java thread;
    // here frames and commands arrive on different binder threads, so they
    // are serialised (a frame racing a teardown aborted in sendEvent with
    // "pthread_mutex_lock called on a destroyed mutex").
    std::lock_guard<std::mutex> lib(mLibLock);
    mDevice->process_ir_image(mDevice, SEC_IRIS_TYPE_IRIS, fd, kFrameWidth, kFrameHeight,
                              rotation);
}

void IrisDevice::setPreviewWindow(ANativeWindow* window) {
    if (window != nullptr) ANativeWindow_acquire(window);
    ANativeWindow* old;
    {
        std::lock_guard<std::mutex> l(mPreviewLock);
        old = mPreviewWindow;
        mPreviewWindow = window;
        mPreviewWidth = 0;
        mPreviewHeight = 0;
        mPreviewLockFailed = false;
    }
    // Not under the lock: the last release disconnects from the consumer.
    if (old != nullptr) ANativeWindow_release(old);
}

void IrisDevice::renderPreview(const uint8_t* luma, int width, int height) {
    if (luma == nullptr || width <= 0 || height <= 0 || width > 4096 || height > 4096) return;
    std::lock_guard<std::mutex> l(mPreviewLock);
    if (mPreviewWindow == nullptr) return;

    if (width != mPreviewWidth || height != mPreviewHeight) {
        // Grey RGBA keeps this independent of the gralloc YUV layout; the
        // consumer (Settings' TextureView) scales it to the view.
        int rc = ANativeWindow_setBuffersGeometry(mPreviewWindow, width, height,
                                                  WINDOW_FORMAT_RGBA_8888);
        if (rc != 0) {
            ALOGE("Preview window setBuffersGeometry(%dx%d) failed: %d", width, height, rc);
            return;
        }
        mPreviewWidth = width;
        mPreviewHeight = height;
        ALOGI("Drawing %dx%d enrollment preview", width, height);
    }

    ANativeWindow_Buffer buffer;
    int rc = ANativeWindow_lock(mPreviewWindow, &buffer, nullptr);
    if (rc != 0) {
        if (!mPreviewLockFailed) ALOGE("Preview window lock failed: %d", rc);
        mPreviewLockFailed = true;
        return;
    }
    if (buffer.format == WINDOW_FORMAT_RGBA_8888 || buffer.format == WINDOW_FORMAT_RGBX_8888) {
        const int rows = std::min(height, buffer.height);
        const int cols = std::min(width, buffer.width);
        for (int y = 0; y < rows; y++) {
            const uint8_t* src = luma + static_cast<size_t>(y) * width;
            uint32_t* dst = static_cast<uint32_t*>(buffer.bits) + static_cast<size_t>(y) * buffer.stride;
            for (int x = 0; x < cols; x++) {
                uint32_t v = src[x];
                dst[x] = 0xff000000u | (v << 16) | (v << 8) | v;
            }
        }
    }
    ANativeWindow_unlockAndPost(mPreviewWindow);
}

void IrisDevice::onCameraError(int32_t error) {
    CameraErrorListener listener;
    {
        std::lock_guard<std::mutex> l(mLock);
        listener = mCameraErrorListener;
    }
    if (listener) listener(error);
}

/* ---------------------------- notify ---------------------------- */

void IrisDevice::sNotify(const iris_msg_t* msg) {
    if (msg == nullptr) return;
    IrisDevice& self = get();

    IrisEvent ev;
    ev.type = msg->type;
    switch (msg->type) {
        case IRIS_MSG_ERROR:
            ev.arg1 = msg->data.error.error;
            break;
        case IRIS_MSG_ACQUIRED:
            ev.arg1 = msg->data.acquired.acquired_info;
            // libIrisService reports -1 while it cannot find the eyes.
            if (ev.arg1 >= 0) self.onEyesFound();
            break;
        case IRIS_MSG_TEMPLATE_ENROLLING:
            ev.arg1 = msg->data.enroll.id.gid;
            ev.arg2 = msg->data.enroll.id.fid;
            ev.arg3 = msg->data.enroll.samples_remaining;
            if (ev.arg3 > 0) self.onRotationConfirmed();  // progress in percent
            break;
        case IRIS_MSG_TEMPLATE_REMOVED:
            ev.arg1 = msg->data.removed.id.gid;
            ev.arg2 = msg->data.removed.id.fid;
            break;
        case IRIS_MSG_AUTHENTICATED:
            ev.arg1 = msg->data.authenticated.id.gid;
            ev.arg2 = msg->data.authenticated.id.fid;
            ev.hat = msg->data.authenticated.hat;
            if (ev.arg2 != 0) self.onRotationConfirmed();
            break;
        case IRIS_MSG_IR_PROPERTY_CHANGED:
            if (msg->data.ir_property.params != nullptr && msg->data.ir_property.params_len > 0) {
                ev.params.assign(reinterpret_cast<const char*>(msg->data.ir_property.params),
                                 msg->data.ir_property.params_len);
                // drop trailing NULs
                while (!ev.params.empty() && ev.params.back() == '\0') ev.params.pop_back();
            }
            break;
        case IRIS_MSG_BROADCAST_EVENT:
            ev.arg1 = msg->data.broadcast.event;
            break;
        case IRIS_MSG_TEMPLATE_ENUMERATING:
            ev.arg1 = msg->data.enumerated.id.gid;
            ev.arg2 = msg->data.enumerated.id.fid;
            ev.arg3 = msg->data.enumerated.remaining;
            break;
        case IRIS_MSG_IMAGE_PROCESSED:
            // Drawn here, on libIrisService's worker thread: the buffer is only
            // valid during this call, and the session does not need it.
            self.renderPreview(msg->data.image.data, msg->data.image.width,
                               msg->data.image.height);
            return;
        default:
            break;
    }

    EventListener listener;
    {
        std::lock_guard<std::mutex> l(self.mLock);
        listener = self.mEventListener;
    }
    if (listener) listener(ev);
}

}  // namespace aidl::android::hardware::biometrics::face
