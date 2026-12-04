/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "IrisFaceHal"

#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>

#include "Face.h"
#include "IrisDevice.h"

using aidl::android::hardware::biometrics::face::Face;
using aidl::android::hardware::biometrics::face::IrisDevice;

int main() {
    // Camera frames (oneway) and face calls must not share a single thread.
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    // Register even if the iris hardware fails to come up: the service is
    // declared in the VINTF manifest and the framework waits for it. Without
    // hardware getSensorProps() reports no sensors.
    if (!IrisDevice::get().init()) {
        ALOGE("Iris hardware unavailable");
    }

    std::shared_ptr<Face> face = ndk::SharedRefBase::make<Face>();
    const std::string instance = std::string(Face::descriptor) + "/default";
    binder_exception_t err = AServiceManager_addService(face->asBinder().get(), instance.c_str());
    LOG_ALWAYS_FATAL_IF(err != EX_NONE, "Failed to register %s: %d", instance.c_str(), err);

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // should not reach
}
