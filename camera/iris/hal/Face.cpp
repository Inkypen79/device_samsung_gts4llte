/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "IrisFaceHal"

#include "Face.h"

#include <log/log.h>

#include "IrisDevice.h"
#include "Session.h"

namespace aidl::android::hardware::biometrics::face {

ndk::ScopedAStatus Face::getSensorProps(std::vector<SensorProps>* _aidl_return) {
    if (!IrisDevice::get().isReady()) {
        *_aidl_return = {};
        return ndk::ScopedAStatus::ok();
    }
    common::ComponentInfo info;
    info.componentId = "iris";
    info.hardwareVersion = "s5k5f1sx";
    info.softwareVersion = IrisDevice::get().getVersion();

    common::CommonProps commonProps;
    commonProps.sensorId = kSensorId;
    // Not STRONG: the secure iris app signs its auth tokens with
    // authenticatorType 4 (Samsung's iris type), while keystore only accepts
    // FINGERPRINT (2) for biometric-bound keys. The type is covered by the
    // token's HMAC, so it cannot be fixed here. As STRONG, apps using
    // biometric-bound keys would get a successful prompt and then
    // KEY_USER_NOT_AUTHENTICATED; as WEAK they fall back to PIN/password.
    commonProps.sensorStrength = common::SensorStrength::WEAK;
    commonProps.maxEnrollmentsPerUser = 1;
    commonProps.componentInfo = {info};

    SensorProps props;
    props.commonProps = commonProps;
    props.sensorType = FaceSensorType::IR;
    // No preview is produced (the IR frames are secure); keep Settings from
    // opening the front camera alongside the IR camera during enrollment.
    props.halControlsPreview = true;
    // Size of the preview frames drawn into the enrollment Surface (the TA's
    // downscaled IR preview, see IrisDevice::renderPreview).
    props.enrollPreviewWidth = 240;
    props.enrollPreviewHeight = 135;
    props.supportsDetectInteraction = false;

    *_aidl_return = {props};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Face::createSession(int32_t sensorId, int32_t userId,
                                       const std::shared_ptr<ISessionCallback>& cb,
                                       std::shared_ptr<ISession>* _aidl_return) {
    if (sensorId != kSensorId || cb == nullptr || !IrisDevice::get().isReady()) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    auto session = ndk::SharedRefBase::make<Session>(sensorId, userId, cb);
    session->init();
    *_aidl_return = session;
    ALOGI("Session created for user %d", userId);
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::biometrics::face
