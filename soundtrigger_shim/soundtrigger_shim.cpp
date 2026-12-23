/*
 * The Android 10 SoundTriggerHalImpl (android.hardware.soundtrigger@2.0-core)
 * only fills sampleRateHz/channelMask/format of RecognitionEvent::audioConfig.
 * offloadInfo and frameCount are left as whatever was on the caller's stack.
 * The Android 16 soundtrigger middleware converts offloadInfo as well and
 * throws on the garbage channel mask, the HIDL callback fails and the audio
 * HAL aborts ("Failed HIDL return status not checked").
 *
 * Wrap the two converters the 2.1-impl blob imports, call the originals and
 * give offloadInfo/frameCount sane values.
 */
#define LOG_TAG "soundtrigger_shim"

#include <dlfcn.h>
#include <log/log.h>

#include <android/hardware/soundtrigger/2.0/ISoundTriggerHwCallback.h>

using ::android::hardware::soundtrigger::V2_0::ISoundTriggerHwCallback;

struct sound_trigger_recognition_event;
struct sound_trigger_phrase_recognition_event;

namespace {

using RecognitionEvent = ISoundTriggerHwCallback::RecognitionEvent;
using PhraseRecognitionEvent = ISoundTriggerHwCallback::PhraseRecognitionEvent;

using ConvertRecognitionFn = void (*)(RecognitionEvent*, const sound_trigger_recognition_event*);
using ConvertPhraseFn = void (*)(PhraseRecognitionEvent*,
                                 const sound_trigger_phrase_recognition_event*);

#define SYM_CONVERT_RECOGNITION                                                       \
    "_ZN7android8hardware12soundtrigger4V2_014implementation19SoundTriggerHalImpl30" \
    "convertRecognitionEventFromHalEPNS2_23ISoundTriggerHwCallback16RecognitionEventE" \
    "PK31sound_trigger_recognition_event"
#define SYM_CONVERT_PHRASE                                                            \
    "_ZN7android8hardware12soundtrigger4V2_014implementation19SoundTriggerHalImpl35" \
    "convertPhaseRecognitionEventFromHalEPNS2_23ISoundTriggerHwCallback22PhraseRecognit" \
    "ionEventEPK38sound_trigger_phrase_recognition_event"

template <typename Fn>
Fn lookupNext(const char* sym) {
    void* p = dlsym(RTLD_NEXT, sym);
    if (p == nullptr) {
        ALOGE("dlsym(RTLD_NEXT, %s) failed: %s", sym, dlerror());
    }
    return reinterpret_cast<Fn>(p);
}

void fixAudioConfig(RecognitionEvent* event) {
    if (event == nullptr) return;
    auto& config = event->audioConfig;
    config.offloadInfo = {};
    config.offloadInfo.sampleRateHz = config.sampleRateHz;
    config.offloadInfo.channelMask = config.channelMask;
    config.offloadInfo.format = config.format;
    config.frameCount = 0;
}

}  // namespace

extern "C" void shim_convertRecognitionEventFromHal(RecognitionEvent* event,
                                                   const sound_trigger_recognition_event* halEvent)
        __asm__(SYM_CONVERT_RECOGNITION);
extern "C" void shim_convertPhraseRecognitionEventFromHal(
        PhraseRecognitionEvent* event, const sound_trigger_phrase_recognition_event* halEvent)
        __asm__(SYM_CONVERT_PHRASE);

extern "C" __attribute__((visibility("default"))) void shim_convertRecognitionEventFromHal(
        RecognitionEvent* event, const sound_trigger_recognition_event* halEvent) {
    static ConvertRecognitionFn real = lookupNext<ConvertRecognitionFn>(SYM_CONVERT_RECOGNITION);
    if (event != nullptr) *event = {};
    if (real != nullptr) real(event, halEvent);
    fixAudioConfig(event);
}

extern "C" __attribute__((visibility("default"))) void shim_convertPhraseRecognitionEventFromHal(
        PhraseRecognitionEvent* event, const sound_trigger_phrase_recognition_event* halEvent) {
    static ConvertPhraseFn real = lookupNext<ConvertPhraseFn>(SYM_CONVERT_PHRASE);
    if (event != nullptr) event->common = {};
    if (real != nullptr) real(event, halEvent);
    if (event != nullptr) fixAudioConfig(&event->common);
}
