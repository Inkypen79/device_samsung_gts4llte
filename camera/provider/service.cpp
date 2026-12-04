/*
 * Copyright (C) 2022 The Android Open Source Project
 * Copyright (C) 2024-2025 The LineageOS Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#define LOG_TAG "android.hardware.camera.provider-service.samsung"

#include "CameraProvider.h"
#include "IrisCamera.h"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <dlfcn.h>
#include <log/log.h>

using ::android::hardware::camera::provider::implementation::CameraProvider;
using ::android::hardware::camera::provider::implementation::IrisCamera;

namespace {
// Default recommended RPC thread count for camera provider implementations
const int HWBINDER_THREAD_COUNT = 6;
}  // namespace

int main() {
    ALOGI("CameraProvider: samsung service is starting.");

    // The HAL1 path's JPEG stack dlopen()s libcrypto (BoringSSL) and unloads it
    // in closeCamera() while a BoringSSL pthread_key destructor is still
    // registered for HAL threads, which then crash on exit. Keep it resident.
    if (!dlopen("libcrypto.so", RTLD_NOW | RTLD_NODELETE)) {
        ALOGW("Failed to pin libcrypto.so: %s", dlerror());
    }

    ABinderProcess_setThreadPoolMaxThreadCount(HWBINDER_THREAD_COUNT);
    ABinderProcess_startThreadPool();

    std::shared_ptr<CameraProvider> defaultProvider = ndk::SharedRefBase::make<CameraProvider>();
    const std::string serviceName = std::string(CameraProvider::descriptor) + "/internal/0";

    binder_exception_t ret =
            AServiceManager_addService(defaultProvider->asBinder().get(), serviceName.c_str());
    LOG_ALWAYS_FATAL_IF(ret != EX_NONE, "Error while registering camera provider service: %d", ret);

    // Iris camera (hidden camera 90) for the iris biometrics HAL. Optional:
    // a failure here must not take the regular cameras down.
    std::shared_ptr<IrisCamera> irisCamera = ndk::SharedRefBase::make<IrisCamera>();
    if (irisCamera->isInitFailed()) {
        ALOGE("Iris camera unavailable");
    } else {
        const std::string irisName = std::string(IrisCamera::descriptor) + "/default";
        ret = AServiceManager_addService(irisCamera->asBinder().get(), irisName.c_str());
        if (ret != EX_NONE) {
            ALOGE("Error while registering %s: %d", irisName.c_str(), ret);
        }
    }

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // should not reach
}
