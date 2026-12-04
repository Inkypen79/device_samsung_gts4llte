/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * libIrisService.so (Android 9 era) lists libgui as a dependency but only
 * needs android::ConsumerListener's destructors (D0/D1/D2 and the virtual
 * thunks of its construction vtables). Declaring the class with the same
 * shape and defining its key function makes the compiler emit exactly those
 * symbols, so libgui can be dropped from the blob's dependencies.
 */

#include <utils/RefBase.h>

namespace android {

class BufferItem;
struct NewFrameEventsEntry;
class FrameEventHistoryDelta;

class ConsumerListener : public virtual RefBase {
  public:
    ConsumerListener() {}
    virtual ~ConsumerListener();

    virtual void onDisconnect() {}
    virtual void onFrameAvailable(const BufferItem& item) = 0;
    virtual void onFrameReplaced(const BufferItem& /*item*/) {}
    virtual void onBuffersReleased() = 0;
    virtual void onSidebandStreamChanged() = 0;
    virtual void addAndGetFrameTimestamps(const NewFrameEventsEntry* /*newTimestamps*/,
                                          FrameEventHistoryDelta* /*outDelta*/) {}
};

ConsumerListener::~ConsumerListener() {}

}  // namespace android
