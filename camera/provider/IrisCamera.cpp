/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "IrisCamera"

#include "IrisCamera.h"

#include <cutils/properties.h>
#include <log/log.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>
#include <vector>

namespace android {
namespace hardware {
namespace camera {
namespace provider {
namespace implementation {

namespace {

using KeyValues = std::vector<std::pair<std::string, std::string>>;

KeyValues parseParams(const std::string& flat) {
    KeyValues out;
    size_t pos = 0;
    while (pos < flat.size()) {
        size_t end = flat.find(';', pos);
        if (end == std::string::npos) end = flat.size();
        std::string item = flat.substr(pos, end - pos);
        size_t eq = item.find('=');
        if (eq != std::string::npos && eq > 0) {
            out.emplace_back(item.substr(0, eq), item.substr(eq + 1));
        }
        pos = end + 1;
    }
    return out;
}

std::string mergeParams(const std::string& base, const std::string& updates) {
    KeyValues kv = parseParams(base);
    for (const auto& [key, value] : parseParams(updates)) {
        bool found = false;
        for (auto& entry : kv) {
            if (entry.first == key) {
                entry.second = value;
                found = true;
                break;
            }
        }
        if (!found) kv.emplace_back(key, value);
    }
    std::string flat;
    for (const auto& [key, value] : kv) {
        if (!flat.empty()) flat += ';';
        flat += key + '=' + value;
    }
    return flat;
}

/* camera_memory_t backed by an mmap of the HAL's fd or of anonymous memory. */
struct Mem {
    camera_memory_t cm;
    void* base;
    size_t total;
    int fd;
};

void releaseMem(camera_memory_t* cm) {
    Mem* m = static_cast<Mem*>(cm->handle);
    if (m == nullptr) return;
    if (m->base != nullptr && m->base != MAP_FAILED) munmap(m->base, m->total);
    if (m->fd >= 0) ::close(m->fd);
    delete m;
}

}  // namespace

IrisCamera::IrisCamera()
    : mDeathRecipient(AIBinder_DeathRecipient_new(IrisCamera::sBinderDied)) {
    // Same module the provider already loaded and initialised; hw_get_module
    // returns the existing instance.
    camera_module_t* module = nullptr;
    int err = -1;
#ifdef SEC_CAMERA_HARDWARE_MODULE_ID
    err = hw_get_module(SEC_CAMERA_HARDWARE_MODULE_ID, (const hw_module_t**)&module);
#endif
    if (err < 0) {
        err = hw_get_module(CAMERA_HARDWARE_MODULE_ID, (const hw_module_t**)&module);
    }
    if (err < 0 || module == nullptr) {
        ALOGE("Could not get camera module: %d", err);
        return;
    }
    if (module->common.module_api_version < CAMERA_MODULE_API_VERSION_2_3 ||
        module->open_legacy == nullptr) {
        ALOGE("Camera module has no open_legacy; iris camera unavailable");
        return;
    }
    mModule = module;
    mWatchdog = std::thread(&IrisCamera::watchdogLoop, this);
}

IrisCamera::~IrisCamera() {
    {
        std::lock_guard<std::mutex> l(mDevLock);
        closeLocked();
        mExit = true;
    }
    mWatchdogCv.notify_all();
    if (mWatchdog.joinable()) mWatchdog.join();
}

/* ------------------------------ AIDL ------------------------------ */

ndk::ScopedAStatus IrisCamera::open(const std::shared_ptr<IIrisCameraCallback>& in_callback,
                                    const std::string& in_extraParams) {
    if (in_callback == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    std::lock_guard<std::mutex> l(mDevLock);
    if (mDevice != nullptr) {
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_BUSY);
    }

    // FD mode is the only working iris path (frames are secure buffers).
    char fdMode[PROPERTY_VALUE_MAX];
    property_get("persist.camera.iris.fd", fdMode, "1");
    if (strcmp(fdMode, "1") != 0) {
        ALOGW("persist.camera.iris.fd=%s, forcing 1", fdMode);
        property_set("persist.camera.iris.fd", "1");
    }

    hw_device_t* hwdev = nullptr;
    int rc = mModule->open_legacy(&mModule->common, kCameraId, CAMERA_DEVICE_API_VERSION_1_0,
                                  &hwdev);
    if (rc != 0 || hwdev == nullptr) {
        ALOGE("open_legacy(%s, HAL1) failed: %d", kCameraId, rc);
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_CAMERA);
    }
    if (hwdev->version != CAMERA_DEVICE_API_VERSION_1_0) {
        ALOGE("Camera %s opened with device version 0x%x, expected HAL1", kCameraId,
              hwdev->version);
        hwdev->close(hwdev);
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_CAMERA);
    }
    mDevice = reinterpret_cast<camera_device_t*>(hwdev);
    mDevice->ops->set_callbacks(mDevice, sNotify, sData, sDataTimestamp, sGetMemory, this);

    std::string params = mergeParams(getParametersLocked(), "shot-mode=39;no-display-mode=1");
    params = mergeParams(params, in_extraParams);
    rc = setParametersLocked(params);
    if (rc != 0) {
        ALOGE("set_parameters failed: %d", rc);
        closeLocked();
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_CAMERA);
    }

    setCallback(in_callback);
    mDevice->ops->enable_msg_type(mDevice, kMsgIrisFrame | CAMERA_MSG_ERROR);

    rc = mDevice->ops->start_preview(mDevice);
    if (rc != 0) {
        ALOGE("start_preview failed: %d", rc);
        closeLocked();
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_CAMERA);
    }

    mDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(MAX_OPEN_SECONDS);
    mArmed = true;
    mWatchdogCv.notify_all();
    ALOGI("Iris camera streaming");
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus IrisCamera::close() {
    std::lock_guard<std::mutex> l(mDevLock);
    closeLocked();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus IrisCamera::setParameters(const std::string& in_params) {
    std::lock_guard<std::mutex> l(mDevLock);
    if (mDevice == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    int rc = setParametersLocked(mergeParams(getParametersLocked(), in_params));
    if (rc != 0) {
        ALOGE("setParameters(%s) failed: %d", in_params.c_str(), rc);
        return ndk::ScopedAStatus::fromServiceSpecificError(ERROR_CAMERA);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus IrisCamera::getParameters(std::string* _aidl_return) {
    std::lock_guard<std::mutex> l(mDevLock);
    *_aidl_return = mDevice != nullptr ? getParametersLocked() : "";
    return ndk::ScopedAStatus::ok();
}

/* ---------------------------- internals --------------------------- */

void IrisCamera::closeLocked() {
    mArmed = false;
    if (mDevice != nullptr) {
        mDevice->ops->disable_msg_type(mDevice, kMsgIrisFrame | CAMERA_MSG_ERROR);
        mDevice->ops->stop_preview(mDevice);
        mDevice->ops->release(mDevice);
        mDevice->common.close(&mDevice->common);
        mDevice = nullptr;
        ALOGI("Iris camera closed");
    }
    setCallback(nullptr);
}

std::string IrisCamera::getParametersLocked() {
    std::string out;
    char* raw = mDevice->ops->get_parameters(mDevice);
    if (raw != nullptr) {
        out = raw;
        if (mDevice->ops->put_parameters != nullptr) {
            mDevice->ops->put_parameters(mDevice, raw);
        } else {
            free(raw);
        }
    }
    return out;
}

int IrisCamera::setParametersLocked(const std::string& params) {
    return mDevice->ops->set_parameters(mDevice, params.c_str());
}

void IrisCamera::setCallback(const std::shared_ptr<IIrisCameraCallback>& cb) {
    std::lock_guard<std::mutex> l(mCbLock);
    if (mCallback != nullptr) {
        AIBinder_unlinkToDeath(mCallback->asBinder().get(), mDeathRecipient.get(), this);
    }
    mCallback = cb;
    mSequence = 0;
    if (mCallback != nullptr) {
        AIBinder_linkToDeath(mCallback->asBinder().get(), mDeathRecipient.get(), this);
    }
}

std::shared_ptr<IIrisCameraCallback> IrisCamera::getCallback() {
    std::lock_guard<std::mutex> l(mCbLock);
    return mCallback;
}

void IrisCamera::watchdogLoop() {
    std::unique_lock<std::mutex> l(mDevLock);
    while (!mExit) {
        if (!mArmed) {
            mWatchdogCv.wait(l);
            continue;
        }
        if (mWatchdogCv.wait_until(l, mDeadline) == std::cv_status::timeout && mArmed &&
            std::chrono::steady_clock::now() >= mDeadline) {
            ALOGW("Iris camera open for %d s, closing", MAX_OPEN_SECONDS);
            auto cb = getCallback();
            closeLocked();
            if (cb != nullptr) cb->onError(ERROR_TIMEOUT);
        }
    }
}

void IrisCamera::onIrisFrame(int fd) {
    std::shared_ptr<IIrisCameraCallback> cb;
    int64_t seq;
    {
        std::lock_guard<std::mutex> l(mCbLock);
        cb = mCallback;
        seq = mSequence++;
    }
    if (cb == nullptr) return;
    // The binder driver installs its own reference to the dma-buf in the
    // client before this oneway call returns, so the dup can close right away.
    ndk::ScopedFileDescriptor sfd(dup(fd));
    if (sfd.get() < 0) {
        ALOGE("dup(%d) failed: %s", fd, strerror(errno));
        return;
    }
    auto status = cb->onFrame(sfd, seq);
    if (!status.isOk()) {
        ALOGW("onFrame failed: %s", status.getDescription().c_str());
    }
}

void IrisCamera::onCameraError(int32_t ext1, int32_t ext2) {
    ALOGE("Camera error %d/%d while streaming", ext1, ext2);
    // Don't close from the HAL's callback thread; the client gets told and
    // calls close(), and the watchdog is the backstop.
    auto cb = getCallback();
    if (cb != nullptr) cb->onError(ERROR_STREAM);
}

/* ------------------------- static callbacks ----------------------- */

void IrisCamera::sNotify(int32_t msg, int32_t ext1, int32_t ext2, void* user) {
    auto* self = static_cast<IrisCamera*>(user);
    if (msg == CAMERA_MSG_ERROR) {
        self->onCameraError(ext1, ext2);
    } else {
        ALOGV("notify msg=0x%x ext1=%d ext2=%d", msg, ext1, ext2);
    }
}

void IrisCamera::sData(int32_t msg, const camera_memory_t* mem, unsigned int /*index*/,
                       camera_frame_metadata_t* /*meta*/, void* user) {
    auto* self = static_cast<IrisCamera*>(user);
    if (msg != kMsgIrisFrame || mem == nullptr || mem->data == nullptr || mem->size < 8) {
        ALOGV("data msg=0x%x ignored", msg);
        return;
    }
    const uint32_t* hdr = static_cast<const uint32_t*>(mem->data);
    if (hdr[0] != kIrisFdMagic) {
        ALOGW("iris frame with bad magic 0x%08x", hdr[0]);
        return;
    }
    self->onIrisFrame(static_cast<int>(hdr[1]));
}

void IrisCamera::sDataTimestamp(int64_t, int32_t msg, const camera_memory_t*, unsigned int,
                                void*) {
    ALOGV("data_timestamp msg=0x%x ignored", msg);
}

camera_memory_t* IrisCamera::sGetMemory(int fd, size_t bufSize, unsigned int numBufs,
                                        void* /*user*/) {
    Mem* m = new Mem{};
    m->total = bufSize * numBufs;
    m->fd = -1;
    if (fd >= 0) {
        m->fd = dup(fd);
        m->base = mmap(nullptr, m->total, PROT_READ | PROT_WRITE, MAP_SHARED, m->fd, 0);
    } else {
        m->base = mmap(nullptr, m->total, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS,
                       -1, 0);
    }
    if (m->base == MAP_FAILED) {
        ALOGE("get_memory(fd=%d, %zu x %u) failed: %s", fd, bufSize, numBufs, strerror(errno));
        if (m->fd >= 0) ::close(m->fd);
        delete m;
        return nullptr;
    }
    m->cm.data = m->base;
    m->cm.size = bufSize;
    m->cm.handle = m;
    m->cm.release = releaseMem;
    return &m->cm;
}

void IrisCamera::sBinderDied(void* cookie) {
    auto* self = static_cast<IrisCamera*>(cookie);
    ALOGW("Iris camera client died, closing camera");
    std::lock_guard<std::mutex> l(self->mDevLock);
    self->closeLocked();
}

}  // namespace implementation
}  // namespace provider
}  // namespace camera
}  // namespace hardware
}  // namespace android
