/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/biometrics/face/BnFace.h>

namespace aidl::android::hardware::biometrics::face {

/* Iris recognition (Samsung sec_iris TA) exposed as a Class 3 IR face sensor. */
class Face : public BnFace {
  public:
    static constexpr int kSensorId = 0;

    ndk::ScopedAStatus getSensorProps(std::vector<SensorProps>* _aidl_return) override;
    ndk::ScopedAStatus createSession(int32_t sensorId, int32_t userId,
                                     const std::shared_ptr<ISessionCallback>& cb,
                                     std::shared_ptr<ISession>* _aidl_return) override;
};

}  // namespace aidl::android::hardware::biometrics::face
