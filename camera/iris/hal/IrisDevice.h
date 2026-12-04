/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/vendor/samsung/hardware/camera/iris/BnIrisCameraCallback.h>
#include <aidl/vendor/samsung/hardware/camera/iris/IIrisCamera.h>

#include <android/native_window.h>

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "samsung_iris_hal.h"

namespace aidl::android::hardware::biometrics::face {

using ::aidl::vendor::samsung::hardware::camera::iris::IIrisCamera;

/* Copy of an iris_msg_t that is safe to keep after the notify callback returns. */
struct IrisEvent {
    int32_t type = 0;
    int32_t arg1 = 0;  // error / acquired_info / gid / broadcast event
    int32_t arg2 = 0;  // fid
    int32_t arg3 = 0;  // samples_remaining (enroll progress) / remaining
    hw_auth_token_t hat{};
    std::string params;  // IR property "key=value;..." string
};

/*
 * Owns Samsung's legacy iris HAL module (iris.default.so -> libIrisService ->
 * libIrisTlc -> sec_iris TA) and the IR camera stream from the camera
 * provider. One instance per process.
 */
class IrisDevice {
  public:
    using EventListener = std::function<void(const IrisEvent&)>;
    using CameraErrorListener = std::function<void(int32_t)>;

    static IrisDevice& get();

    bool init();
    bool isReady() {
        std::lock_guard<std::mutex> l(mLock);
        return mDevice != nullptr;
    }
    void setListeners(EventListener events, CameraErrorListener cameraErrors);

    // Thin wrappers around iris_device_t (type is always SEC_IRIS_TYPE_IRIS).
    uint64_t preEnroll();
    int postEnroll();
    int enroll(const hw_auth_token_t& hat, uint32_t gid, uint32_t timeoutSec);
    int authenticate(uint64_t operationId, uint32_t gid);
    int cancel();
    int remove(uint32_t gid, uint32_t fid);
    int setActiveGroup(uint32_t gid, const std::string& path);
    uint64_t getAuthenticatorId();
    std::string getVersion();

    // Brings up the IR capture path in the order SecIrisService used:
    // IR preview request, camera open + IR properties, secure-sensor enable.
    // Frames are forwarded to the matcher only between startCapture() and
    // stopCapture().
    bool startCapture();
    void stopCapture();
    void applyCameraParameters(const std::string& params);

    // Re-opens the IR camera after the provider's MAX_OPEN_SECONDS watchdog
    // closed it, re-applying the exposure the matcher asked for so far. The
    // matcher session (enroll/authenticate) is left running.
    bool reopenCamera();

    // Window the enrollment preview is drawn into (from FaceEnrollOptions,
    // provided by Settings when config_face_enroll_hal_owns_camera is set).
    // Takes its own reference; nullptr stops drawing and drops it.
    void setPreviewWindow(ANativeWindow* window);

  private:
    // Held around every call into the iris library, frames included; see
    // onFrame. Never taken by the library's callbacks (sNotify).
    std::mutex mLibLock;

    // Draws one IRIS_MSG_IMAGE_PROCESSED frame: the sec_iris TA's sanitised,
    // downscaled preview (240x135 NV21 with neutral chroma, so luma only).
    void renderPreview(const uint8_t* luma, int width, int height);

    std::mutex mPreviewLock;  // guards everything below, held while drawing
    ANativeWindow* mPreviewWindow = nullptr;
    int mPreviewWidth = 0;
    int mPreviewHeight = 0;
    bool mPreviewLockFailed = false;

    IrisDevice() = default;

    class CameraCallback;

    std::mutex mLock;
    iris_device_t* mDevice = nullptr;
    EventListener mEventListener;
    CameraErrorListener mCameraErrorListener;

    std::shared_ptr<IIrisCamera> mCamera;
    std::shared_ptr<CameraCallback> mCameraCallback;
    bool mCapturing = false;
    // Frame rotation handed to the matcher. Stock passed the display rotation;
    // the HAL cannot see it, so it alternates between the two landscape
    // rotations the matcher accepts (0 and 180).
    // It stays on a rotation while the matcher keeps reporting eyes (the
    // wrong rotation also finds them now and then, so one report is not
    // enough), and locks it once a match or enroll progress confirms it. The
    // confirmed rotation is where the next session starts.
    int mRotation = 0;
    bool mRotationLocked = false;
    int mLastGoodRotation = 0;
    std::chrono::steady_clock::time_point mRotationSince;
    std::chrono::steady_clock::time_point mLastEyes;
    // Latest value of every camera parameter libIrisService asked for.
    std::map<std::string, std::string> mIrParams;

    std::shared_ptr<IIrisCamera> getCamera();
    int request(uint32_t cmd, const uint8_t* in = nullptr, uint32_t inLen = 0,
                uint8_t* out = nullptr, uint32_t outLen = 0, uint32_t param = 0);
    void sendInitialIrProperties(const std::string& cameraParams);
    void onFrame(int fd, int64_t sequence);
    void onCameraError(int32_t error);
    void resetRotation();
    void onEyesFound();
    void onRotationConfirmed();

    static void sNotify(const iris_msg_t* msg);
};

}  // namespace aidl::android::hardware::biometrics::face
