/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/vendor/samsung/hardware/camera/iris/BnIrisCamera.h>
#include <aidl/vendor/samsung/hardware/camera/iris/IIrisCameraCallback.h>
#include <android/binder_auto_utils.h>
#include <hardware/camera.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace android {
namespace hardware {
namespace camera {
namespace provider {
namespace implementation {

using ::aidl::vendor::samsung::hardware::camera::iris::BnIrisCamera;
using ::aidl::vendor::samsung::hardware::camera::iris::IIrisCameraCallback;

/*
 * Owns Samsung's hidden IR camera (id 90) on behalf of the iris HAL.
 *
 * camera.msm8998.so reports camera 90 as HAL3, but the iris frame path only
 * exists in its HAL1 implementation, so it is opened with open_legacy(HAL1).
 * With persist.camera.iris.fd=1 the HAL delivers every second IR frame as
 * data callback 0x10000 whose 8-byte payload is {0x00FD42FD, dma-buf fd}.
 * The dma-buf is secure (not CPU-mappable); its fd is forwarded as-is.
 */
class IrisCamera : public BnIrisCamera {
  public:
    static constexpr const char* kCameraId = "90";
    static constexpr int32_t kMsgIrisFrame = 0x10000;
    static constexpr uint32_t kIrisFdMagic = 0x00FD42FD;

    IrisCamera();
    ~IrisCamera() override;

    // Must be checked before registering the service.
    bool isInitFailed() const { return mModule == nullptr; }

    ndk::ScopedAStatus open(const std::shared_ptr<IIrisCameraCallback>& in_callback,
                            const std::string& in_extraParams) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus setParameters(const std::string& in_params) override;
    ndk::ScopedAStatus getParameters(std::string* _aidl_return) override;

  private:
    camera_module_t* mModule = nullptr;

    // Serialises all calls into the HAL1 device. Never held while the HAL
    // calls back into us (callbacks only take mCbLock).
    std::mutex mDevLock;
    camera_device_t* mDevice = nullptr;

    std::mutex mCbLock;
    std::shared_ptr<IIrisCameraCallback> mCallback;
    int64_t mSequence = 0;
    ndk::ScopedAIBinder_DeathRecipient mDeathRecipient;

    // Safety watchdog: closes the camera (and with it the IR LED) if a client
    // keeps it open for longer than MAX_OPEN_SECONDS.
    std::thread mWatchdog;
    std::condition_variable mWatchdogCv;
    std::chrono::steady_clock::time_point mDeadline;
    bool mArmed = false;
    bool mExit = false;

    void closeLocked();  // mDevLock held
    std::string getParametersLocked();
    int setParametersLocked(const std::string& params);
    void watchdogLoop();
    void setCallback(const std::shared_ptr<IIrisCameraCallback>& cb);
    std::shared_ptr<IIrisCameraCallback> getCallback();

    void onIrisFrame(int fd);
    void onCameraError(int32_t ext1, int32_t ext2);

    // HAL1 callbacks
    static void sNotify(int32_t msg, int32_t ext1, int32_t ext2, void* user);
    static void sData(int32_t msg, const camera_memory_t* mem, unsigned int index,
                      camera_frame_metadata_t* meta, void* user);
    static void sDataTimestamp(int64_t ts, int32_t msg, const camera_memory_t* mem,
                               unsigned int index, void* user);
    static camera_memory_t* sGetMemory(int fd, size_t bufSize, unsigned int numBufs, void* user);
    static void sBinderDied(void* cookie);
};

}  // namespace implementation
}  // namespace provider
}  // namespace camera
}  // namespace hardware
}  // namespace android
