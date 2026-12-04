/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "IrisFaceHal"

#include "Session.h"

#include <optional>

#include <arpa/inet.h>
#include <dirent.h>
#include <endian.h>
#include <log/log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace aidl::android::hardware::biometrics::face {

namespace {

// Overall enroll time limit, enforced by libIrisService. The camera provider
// closes the IR camera after IIrisCamera::MAX_OPEN_SECONDS, so it is re-opened
// (see onCameraError) until this runs out.
constexpr uint32_t kEnrollTimeoutSec = 60;
constexpr int kEnrollComplete = 100;        // iris "remaining" is really progress in percent
constexpr const char* kEnrollmentIdFile = "enrollment_id";

hw_auth_token_t toLegacy(const keymaster::HardwareAuthToken& hat) {
    hw_auth_token_t out{};
    out.version = HW_AUTH_TOKEN_VERSION;
    out.challenge = hat.challenge;
    out.user_id = hat.userId;
    out.authenticator_id = hat.authenticatorId;
    out.authenticator_type = htonl(static_cast<uint32_t>(hat.authenticatorType));
    out.timestamp = htobe64(hat.timestamp.milliSeconds);
    std::copy_n(hat.mac.begin(), std::min(hat.mac.size(), sizeof(out.hmac)), out.hmac);
    return out;
}

keymaster::HardwareAuthToken toAidl(const hw_auth_token_t& in) {
    keymaster::HardwareAuthToken out;
    out.challenge = in.challenge;
    out.userId = in.user_id;
    out.authenticatorId = in.authenticator_id;
    out.authenticatorType =
            static_cast<keymaster::HardwareAuthenticatorType>(ntohl(in.authenticator_type));
    out.timestamp.milliSeconds = be64toh(in.timestamp);
    out.mac.assign(in.hmac, in.hmac + sizeof(in.hmac));
    return out;
}

Error toAidlError(int32_t legacy) {
    switch (legacy) {
        case 1: return Error::HW_UNAVAILABLE;
        case 2: return Error::UNABLE_TO_PROCESS;
        case 3: return Error::TIMEOUT;
        case 4: return Error::NO_SPACE;
        case 5: return Error::CANCELED;
        case 6: return Error::UNABLE_TO_REMOVE;
        default: return Error::VENDOR;
    }
}

// Samsung's acquired codes are not mapped to AOSP ones yet. They are passed
// as VENDOR codes, which FaceManager uses as an index into
// config face_acquired_vendor without checking for negatives, so a negative
// code (libIrisService sends -1) crashes system_server. Those are dropped.
std::optional<BaseFrame> toFrame(int32_t acquired) {
    if (acquired < 0) return std::nullopt;
    BaseFrame frame;
    if (acquired == 0) {
        frame.acquiredInfo = AcquiredInfo::GOOD;
    } else {
        frame.acquiredInfo = AcquiredInfo::VENDOR;
        frame.vendorCode = acquired;
    }
    return frame;
}

class CancellationSignal : public common::BnCancellationSignal {
  public:
    explicit CancellationSignal(std::function<void()> cancel) : mCancel(std::move(cancel)) {}
    ndk::ScopedAStatus cancel() override {
        mCancel();
        return ndk::ScopedAStatus::ok();
    }

  private:
    std::function<void()> mCancel;
};

}  // namespace

/* ------------------------- WorkerThread ------------------------- */

WorkerThread::WorkerThread() : mState(std::make_shared<State>()) {
    mThread = std::thread([state = mState] {
        std::unique_lock<std::mutex> l(state->lock);
        while (true) {
            state->cv.wait(l, [&] { return state->exit || !state->queue.empty(); });
            // Pending tasks may reference the destroyed session: drop them.
            if (state->exit) return;
            auto task = std::move(state->queue.front());
            state->queue.pop_front();
            l.unlock();
            task();
            l.lock();
        }
    });
}

WorkerThread::~WorkerThread() {
    {
        std::lock_guard<std::mutex> l(mState->lock);
        mState->exit = true;
    }
    mState->cv.notify_all();
    if (!mThread.joinable()) return;
    if (mThread.get_id() == std::this_thread::get_id()) {
        // Last reference to the session dropped by one of its own tasks; the
        // thread finishes on its own using the shared state.
        mThread.detach();
    } else {
        mThread.join();
    }
}

void WorkerThread::post(std::function<void()> task) {
    {
        std::lock_guard<std::mutex> l(mState->lock);
        mState->queue.push_back(std::move(task));
    }
    mState->cv.notify_one();
}

/* ------------------------ LockoutTracker ------------------------ */

void LockoutTracker::reset() {
    mFailures = 0;
    mTimedUntil = {};
}

void LockoutTracker::addFailure() {
    mFailures++;
    if (mFailures < kPermanentThreshold && mFailures % kTimedThreshold == 0) {
        mTimedUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(kTimedDurationMs);
    }
}

LockoutTracker::Mode LockoutTracker::mode() {
    if (mFailures >= kPermanentThreshold) return Mode::PERMANENT;
    if (std::chrono::steady_clock::now() < mTimedUntil) return Mode::TIMED;
    return Mode::NONE;
}

int64_t LockoutTracker::remainingMs() {
    auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            mTimedUntil - std::chrono::steady_clock::now());
    return std::max<int64_t>(0, left.count());
}

/* ---------------------------- Session --------------------------- */

Session::Session(int sensorId, int userId, std::shared_ptr<ISessionCallback> cb)
    : mSensorId(sensorId),
      mUserId(userId),
      mCb(std::move(cb)),
      mStorePath("/data/vendor/iris/" + std::to_string(userId)) {}

Session::~Session() {
    IrisDevice::get().setListeners(nullptr, nullptr);
}

void Session::init() {
    std::weak_ptr<Session> weak = ref<Session>();
    IrisDevice::get().setListeners(
            [weak](const IrisEvent& ev) {
                if (auto self = weak.lock()) {
                    self->mWorker.post([self, ev] { self->onIrisEvent(ev); });
                }
            },
            [weak](int32_t error) {
                if (auto self = weak.lock()) {
                    self->mWorker.post([self, error] { self->onCameraError(error); });
                }
            });
    mWorker.post([this] {
        mkdir(mStorePath.c_str(), 0700);
        int rc = IrisDevice::get().setActiveGroup(mUserId, activeGroupPath());
        if (rc != 0) ALOGE("setActiveGroup(%d, %s) failed: %d", mUserId, mStorePath.c_str(), rc);
    });
}

std::shared_ptr<common::ICancellationSignal> Session::makeCancellationSignal() {
    std::weak_ptr<Session> weak = ref<Session>();
    return ndk::SharedRefBase::make<CancellationSignal>([weak] {
        if (auto self = weak.lock()) {
            self->mWorker.post([self] { self->doCancel(); });
        }
    });
}

ndk::ScopedAStatus Session::generateChallenge() {
    mWorker.post([this] {
        mChallenge = static_cast<int64_t>(IrisDevice::get().preEnroll());
        mCb->onChallengeGenerated(mChallenge);
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::revokeChallenge(int64_t challenge) {
    mWorker.post([this, challenge] {
        IrisDevice::get().postEnroll();
        mCb->onChallengeRevoked(challenge);
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getEnrollmentConfig(EnrollmentType /*enrollmentType*/,
                                                std::vector<EnrollmentStageConfig>* _aidl_return) {
    *_aidl_return = {};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enroll(const keymaster::HardwareAuthToken& hat,
                                   EnrollmentType /*enrollmentType*/,
                                   const std::vector<Feature>& /*features*/,
                                   const std::optional<hwcommon::NativeHandle>& /*previewSurface*/,
                                   std::shared_ptr<common::ICancellationSignal>* _aidl_return) {
    mWorker.post([this, hat] { doEnroll(hat, nullptr); });
    *_aidl_return = makeCancellationSignal();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::authenticate(int64_t operationId,
                                         std::shared_ptr<common::ICancellationSignal>* _aidl_return) {
    mWorker.post([this, operationId] { doAuthenticate(operationId); });
    *_aidl_return = makeCancellationSignal();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::detectInteraction(
        std::shared_ptr<common::ICancellationSignal>* _aidl_return) {
    // Not supported (SensorProps.supportsDetectInteraction = false).
    mWorker.post([this] { mCb->onError(Error::UNABLE_TO_PROCESS, 0); });
    *_aidl_return = makeCancellationSignal();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enumerateEnrollments() {
    mWorker.post([this] { mCb->onEnrollmentsEnumerated(listEnrollments()); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::removeEnrollments(const std::vector<int32_t>& enrollmentIds) {
    mWorker.post([this, enrollmentIds] {
        std::vector<int32_t> removed;
        for (int32_t id : enrollmentIds) {
            int rc = IrisDevice::get().remove(mUserId, id);
            if (rc != 0) {
                ALOGE("remove(%d, %d) failed: %d", mUserId, id, rc);
                mCb->onError(Error::UNABLE_TO_REMOVE, rc);
                return;
            }
            removed.push_back(id);
        }
        unlink((mStorePath + "/" + kEnrollmentIdFile).c_str());
        mCb->onEnrollmentsRemoved(removed);
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getFeatures() {
    mWorker.post([this] { mCb->onFeaturesRetrieved({}); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::setFeature(const keymaster::HardwareAuthToken& /*hat*/, Feature feature,
                                       bool /*enabled*/) {
    mWorker.post([this, feature] { mCb->onFeatureSet(feature); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getAuthenticatorId() {
    mWorker.post([this] {
        mCb->onAuthenticatorIdRetrieved(static_cast<int64_t>(IrisDevice::get().getAuthenticatorId()));
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::invalidateAuthenticatorId() {
    // The legacy HAL cannot rotate its authenticator id; report the current one.
    mWorker.post([this] {
        mCb->onAuthenticatorIdInvalidated(
                static_cast<int64_t>(IrisDevice::get().getAuthenticatorId()));
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::resetLockout(const keymaster::HardwareAuthToken& /*hat*/) {
    mWorker.post([this] {
        mLockout.reset();
        mCb->onLockoutCleared();
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::close() {
    mWorker.post([this] {
        if (mState == State::ENROLLING || mState == State::AUTHENTICATING) doCancel();
        mState = State::CLOSED;
        mCb->onSessionClosed();
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::authenticateWithContext(
        int64_t operationId, const common::OperationContext& /*context*/,
        std::shared_ptr<common::ICancellationSignal>* _aidl_return) {
    return authenticate(operationId, _aidl_return);
}

ndk::ScopedAStatus Session::enrollWithContext(
        const keymaster::HardwareAuthToken& hat, EnrollmentType enrollmentType,
        const std::vector<Feature>& features,
        const std::optional<hwcommon::NativeHandle>& previewSurface,
        const common::OperationContext& /*context*/,
        std::shared_ptr<common::ICancellationSignal>* _aidl_return) {
    return enroll(hat, enrollmentType, features, previewSurface, _aidl_return);
}

ndk::ScopedAStatus Session::detectInteractionWithContext(
        const common::OperationContext& /*context*/,
        std::shared_ptr<common::ICancellationSignal>* _aidl_return) {
    return detectInteraction(_aidl_return);
}

ndk::ScopedAStatus Session::onContextChanged(const common::OperationContext& /*context*/) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enrollWithOptions(
        const FaceEnrollOptions& options,
        std::shared_ptr<common::ICancellationSignal>* _aidl_return) {
    // Settings passes the preview TextureView's Surface here when
    // config_face_enroll_hal_owns_camera is set; keep a reference until the
    // worker picks it up.
    std::shared_ptr<ANativeWindow> preview;
    if (options.surfacePreview.has_value() && options.surfacePreview->get() != nullptr) {
        ANativeWindow* window = options.surfacePreview->get();
        ANativeWindow_acquire(window);
        preview = std::shared_ptr<ANativeWindow>(window, ANativeWindow_release);
    }
    mWorker.post([this, hat = options.hardwareAuthToken, preview] { doEnroll(hat, preview); });
    *_aidl_return = makeCancellationSignal();
    return ndk::ScopedAStatus::ok();
}

/* ------------------------ worker-thread ops ---------------------- */

bool Session::ensureLockoutAllows() {
    switch (mLockout.mode()) {
        case LockoutTracker::Mode::PERMANENT:
            mCb->onLockoutPermanent();
            return false;
        case LockoutTracker::Mode::TIMED:
            mCb->onLockoutTimed(mLockout.remainingMs());
            return false;
        case LockoutTracker::Mode::NONE:
            return true;
    }
    return true;
}

void Session::doEnroll(const keymaster::HardwareAuthToken& hat,
                       std::shared_ptr<ANativeWindow> preview) {
    if (mState != State::IDLE) {
        mCb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    if (!listEnrollments().empty()) {
        mCb->onError(Error::NO_SPACE, 0);  // one iris enrollment per user
        return;
    }
    IrisDevice::get().setPreviewWindow(preview.get());
    if (!IrisDevice::get().startCapture()) {
        IrisDevice::get().setPreviewWindow(nullptr);
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    mState = State::ENROLLING;
    mOperationStart = std::chrono::steady_clock::now();
    int rc = IrisDevice::get().enroll(toLegacy(hat), mUserId, kEnrollTimeoutSec);
    if (rc != 0) {
        ALOGE("enroll failed: %d", rc);
        finishOperation();
        mCb->onError(Error::UNABLE_TO_PROCESS, rc);
    }
}

void Session::doAuthenticate(int64_t operationId) {
    if (mState != State::IDLE) {
        mCb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    if (!ensureLockoutAllows()) return;
    if (listEnrollments().empty()) {
        mCb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    if (!IrisDevice::get().startCapture()) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return;
    }
    mState = State::AUTHENTICATING;
    mOperationId = operationId;
    int rc = IrisDevice::get().authenticate(operationId, mUserId);
    if (rc != 0) {
        ALOGE("authenticate failed: %d", rc);
        finishOperation();
        mCb->onError(Error::UNABLE_TO_PROCESS, rc);
    }
}

void Session::doCancel() {
    if (mState != State::ENROLLING && mState != State::AUTHENTICATING) return;
    finishOperation();
    mCb->onError(Error::CANCELED, 0);
}

void Session::finishOperation() {
    // State goes idle first so that callbacks triggered by cancel() are ignored.
    mState = State::IDLE;
    IrisDevice::get().cancel();
    IrisDevice::get().stopCapture();
    IrisDevice::get().setPreviewWindow(nullptr);
}

void Session::onCameraError(int32_t error) {
    if (mState != State::ENROLLING && mState != State::AUTHENTICATING) return;
    if (error == IIrisCamera::ERROR_TIMEOUT && mState == State::ENROLLING) {
        auto elapsed = std::chrono::steady_clock::now() - mOperationStart;
        if (elapsed < std::chrono::seconds(kEnrollTimeoutSec) &&
            IrisDevice::get().reopenCamera()) {
            return;
        }
    }
    ALOGW("IR camera error %d, ending operation", error);
    finishOperation();
    mCb->onError(error == IIrisCamera::ERROR_TIMEOUT ? Error::TIMEOUT : Error::HW_UNAVAILABLE,
                 error);
}

void Session::onIrisEvent(const IrisEvent& ev) {
    switch (ev.type) {
        case IRIS_MSG_IR_PROPERTY_CHANGED:
            if (mState == State::ENROLLING || mState == State::AUTHENTICATING) {
                IrisDevice::get().applyCameraParameters(ev.params);
            }
            break;

        case IRIS_MSG_ACQUIRED: {
            ALOGV("Acquired %d", ev.arg1);
            auto data = toFrame(ev.arg1);
            if (!data) break;
            if (mState == State::AUTHENTICATING) {
                AuthenticationFrame frame;
                frame.data = *data;
                mCb->onAuthenticationFrame(frame);
            } else if (mState == State::ENROLLING) {
                EnrollmentFrame frame;
                frame.data = *data;
                mCb->onEnrollmentFrame(frame);
            }
            break;
        }

        case IRIS_MSG_AUTHENTICATED:
            if (mState != State::AUTHENTICATING) break;
            if (ev.arg2 != 0) {
                ALOGI("Authenticated (fid %d)", ev.arg2);
                finishOperation();
                mLockout.reset();
                mCb->onAuthenticationSucceeded(ev.arg2, toAidl(ev.hat));
            } else {
                ALOGI("Not recognised");
                mCb->onAuthenticationFailed();
                mLockout.addFailure();
                if (mLockout.mode() != LockoutTracker::Mode::NONE) {
                    finishOperation();
                    ensureLockoutAllows();  // reports the lockout
                }
                // otherwise the matcher keeps going, as on stock
            }
            break;

        case IRIS_MSG_TEMPLATE_ENROLLING: {
            if (mState != State::ENROLLING) break;
            int progress = std::clamp(ev.arg3, 0, kEnrollComplete);
            ALOGI("Enroll progress fid=%d %d%%", ev.arg2, progress);
            int32_t id = ev.arg2 != 0 ? ev.arg2 : 1;
            if (progress >= kEnrollComplete) {
                finishOperation();
                saveEnrollmentId(id);
                IrisDevice::get().setActiveGroup(mUserId, activeGroupPath());
            }
            mCb->onEnrollmentProgress(id, kEnrollComplete - progress);
            break;
        }

        case IRIS_MSG_ERROR:
            if (mState != State::ENROLLING && mState != State::AUTHENTICATING) break;
            ALOGE("Iris error %d", ev.arg1);
            finishOperation();
            mCb->onError(toAidlError(ev.arg1), ev.arg1);
            break;

        default:
            // Removal/enumeration are handled synchronously; broadcast and
            // image-processed messages are UI hints for Samsung's service.
            break;
    }
}

std::vector<int32_t> Session::listEnrollments() {
    // libIrisService keeps its template as "<n>tmpl.dat" in the user's store
    // path; whether <n> is the group or the enrollment id is not known, so the
    // enrollment id reported at enroll time is kept in a file of our own.
    bool hasTemplate = false;
    DIR* dir = opendir(mStorePath.c_str());
    if (dir != nullptr) {
        while (struct dirent* e = readdir(dir)) {
            size_t len = strlen(e->d_name);
            if (len > 8 && strcmp(e->d_name + len - 8, "tmpl.dat") == 0) hasTemplate = true;
        }
        closedir(dir);
    }
    if (!hasTemplate) return {};

    int32_t id = 1;
    if (FILE* f = fopen((mStorePath + "/" + kEnrollmentIdFile).c_str(), "re")) {
        if (fscanf(f, "%d", &id) != 1 || id == 0) id = 1;
        fclose(f);
    }
    return {id};
}

void Session::saveEnrollmentId(int32_t id) {
    if (FILE* f = fopen((mStorePath + "/" + kEnrollmentIdFile).c_str(), "we")) {
        fprintf(f, "%d\n", id != 0 ? id : 1);
        fclose(f);
    }
}

}  // namespace aidl::android::hardware::biometrics::face
