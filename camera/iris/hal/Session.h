/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/biometrics/common/BnCancellationSignal.h>
#include <aidl/android/hardware/biometrics/face/BnSession.h>
#include <aidl/android/hardware/biometrics/face/ISessionCallback.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

#include "IrisDevice.h"

namespace aidl::android::hardware::biometrics::face {

namespace common = aidl::android::hardware::biometrics::common;
namespace keymaster = aidl::android::hardware::keymaster;
namespace hwcommon = aidl::android::hardware::common;

/* Serialises all work for a session on one thread. */
class WorkerThread {
  public:
    WorkerThread();
    ~WorkerThread();
    void post(std::function<void()> task);

  private:
    // Shared with the thread so it stays valid if the thread has to be
    // detached (session destroyed from one of its own tasks).
    struct State {
        std::mutex lock;
        std::condition_variable cv;
        std::deque<std::function<void()>> queue;
        bool exit = false;
    };
    std::shared_ptr<State> mState;
    std::thread mThread;
};

/*
 * Failed-attempt lockout. AIDL biometric HALs own lockout: 5 consecutive
 * failures lock for 30 s, 20 lock until resetLockout() (credential confirm).
 */
class LockoutTracker {
  public:
    enum class Mode { NONE, TIMED, PERMANENT };
    void reset();
    void addFailure();
    Mode mode();
    int64_t remainingMs();

  private:
    static constexpr int kTimedThreshold = 5;
    static constexpr int kPermanentThreshold = 20;
    static constexpr int64_t kTimedDurationMs = 30000;
    int mFailures = 0;
    std::chrono::steady_clock::time_point mTimedUntil{};
};

class Session : public BnSession {
  public:
    Session(int sensorId, int userId, std::shared_ptr<ISessionCallback> cb);
    ~Session() override;

    // Must be called right after construction (needs shared_from_this).
    void init();

    ndk::ScopedAStatus generateChallenge() override;
    ndk::ScopedAStatus revokeChallenge(int64_t challenge) override;
    ndk::ScopedAStatus getEnrollmentConfig(EnrollmentType enrollmentType,
                                           std::vector<EnrollmentStageConfig>* _aidl_return) override;
    ndk::ScopedAStatus enroll(const keymaster::HardwareAuthToken& hat, EnrollmentType enrollmentType,
                              const std::vector<Feature>& features,
                              const std::optional<hwcommon::NativeHandle>& previewSurface,
                              std::shared_ptr<common::ICancellationSignal>* _aidl_return) override;
    ndk::ScopedAStatus authenticate(int64_t operationId,
                                    std::shared_ptr<common::ICancellationSignal>* _aidl_return) override;
    ndk::ScopedAStatus detectInteraction(
            std::shared_ptr<common::ICancellationSignal>* _aidl_return) override;
    ndk::ScopedAStatus enumerateEnrollments() override;
    ndk::ScopedAStatus removeEnrollments(const std::vector<int32_t>& enrollmentIds) override;
    ndk::ScopedAStatus getFeatures() override;
    ndk::ScopedAStatus setFeature(const keymaster::HardwareAuthToken& hat, Feature feature,
                                  bool enabled) override;
    ndk::ScopedAStatus getAuthenticatorId() override;
    ndk::ScopedAStatus invalidateAuthenticatorId() override;
    ndk::ScopedAStatus resetLockout(const keymaster::HardwareAuthToken& hat) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus authenticateWithContext(
            int64_t operationId, const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* _aidl_return) override;
    ndk::ScopedAStatus enrollWithContext(
            const keymaster::HardwareAuthToken& hat, EnrollmentType enrollmentType,
            const std::vector<Feature>& features,
            const std::optional<hwcommon::NativeHandle>& previewSurface,
            const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* _aidl_return) override;
    ndk::ScopedAStatus detectInteractionWithContext(
            const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* _aidl_return) override;
    ndk::ScopedAStatus onContextChanged(const common::OperationContext& context) override;
    ndk::ScopedAStatus enrollWithOptions(
            const FaceEnrollOptions& options,
            std::shared_ptr<common::ICancellationSignal>* _aidl_return) override;

  private:
    enum class State { IDLE, ENROLLING, AUTHENTICATING, CLOSED };

    const int mSensorId;
    const int mUserId;
    const std::shared_ptr<ISessionCallback> mCb;
    const std::string mStorePath;

    // libIrisService's setStorePath() also creates "the parent" by dropping
    // the last three characters, which only works for stock's "<dir>/<n>/"
    // form. Without the trailing slash it creates /data/vendor/iri.
    std::string activeGroupPath() const { return mStorePath + "/"; }

    WorkerThread mWorker;
    // Only touched on the worker thread.
    State mState = State::IDLE;
    std::chrono::steady_clock::time_point mOperationStart;
    uint64_t mOperationId = 0;
    int64_t mChallenge = 0;
    LockoutTracker mLockout;

    std::shared_ptr<common::ICancellationSignal> makeCancellationSignal();

    // Worker-thread implementations
    void doEnroll(const keymaster::HardwareAuthToken& hat,
                  std::shared_ptr<ANativeWindow> preview);
    void doAuthenticate(int64_t operationId);
    void doCancel();
    void finishOperation();
    void onIrisEvent(const IrisEvent& ev);
    void onCameraError(int32_t error);
    std::vector<int32_t> listEnrollments();
    void saveEnrollmentId(int32_t id);
    bool ensureLockoutAllows();
};

}  // namespace aidl::android::hardware::biometrics::face
