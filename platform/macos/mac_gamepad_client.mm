#import "mac_gamepad_client.hpp"
#include "../../core/dualsense_hid.hpp"

#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreFoundation/CoreFoundation.h>
#import <CoreHaptics/CoreHaptics.h>
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#import <IOKit/IOReturn.h>
#import <IOKit/hid/IOHIDDevice.h>
#import <IOKit/hid/IOHIDKeys.h>
#import <IOKit/hid/IOHIDManager.h>
#import <IOKit/hid/IOHIDUsageTables.h>
#include <dispatch/dispatch.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

#if defined(__MAC_12_0) && __MAC_OS_X_VERSION_MAX_ALLOWED >= __MAC_12_0
constexpr AudioObjectPropertyElement kAudioElementMain = kAudioObjectPropertyElementMain;
#else
constexpr AudioObjectPropertyElement kAudioElementMain = 0;
#endif

enum class NDHapticLocalityKind : int {
    Default = 0,
    Handles = 1,
    LeftHandle = 2,
    RightHandle = 3,
    LeftTrigger = 4,
    RightTrigger = 5,
};

std::string toLowerAscii(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string nsStringToStd(NSString* s) {
    if (!s || s.length == 0) return {};
    const char* utf8 = [s UTF8String];
    return utf8 ? std::string(utf8) : std::string{};
}

int32_t getHidIntProperty(IOHIDDeviceRef dev, CFStringRef key, int32_t fallback) {
    if (!dev || !key) return fallback;
    CFTypeRef val = IOHIDDeviceGetProperty(dev, key);
    if (val && CFGetTypeID(val) == CFNumberGetTypeID()) {
        int32_t out = fallback;
        if (CFNumberGetValue(static_cast<CFNumberRef>(val), kCFNumberSInt32Type, &out)) {
            return out;
        }
    }
    return fallback;
}

std::string getHidStringProperty(IOHIDDeviceRef dev, CFStringRef key) {
    if (!dev || !key) return {};
    CFTypeRef val = IOHIDDeviceGetProperty(dev, key);
    if (val && CFGetTypeID(val) == CFStringGetTypeID()) {
        return nsStringToStd((__bridge NSString*)static_cast<CFStringRef>(val));
    }
    return {};
}

bool readHidFeatureReport(IOHIDDeviceRef dev, uint8_t reportId,
                          uint8_t* outBuf, size_t expectedLen) {
    if (!dev || !outBuf || expectedLen == 0 || expectedLen > 128) return false;
    uint8_t tmp[128]{};
    tmp[0] = reportId;
    CFIndex len = static_cast<CFIndex>(expectedLen);
    IOReturn kr = IOHIDDeviceGetReport(dev, kIOHIDReportTypeFeature,
                                       static_cast<CFIndex>(reportId), tmp, &len);
    if (kr != kIOReturnSuccess) {
        // Retry with full 128-byte buffer in case Bluetooth HID stack adds padding/CRC
        std::memset(tmp, 0, sizeof(tmp));
        tmp[0] = reportId;
        len = static_cast<CFIndex>(sizeof(tmp));
        kr = IOHIDDeviceGetReport(dev, kIOHIDReportTypeFeature,
                                  static_cast<CFIndex>(reportId), tmp, &len);
        if (kr != kIOReturnSuccess) return false;
    }
    if (len >= static_cast<CFIndex>(expectedLen) && tmp[0] == reportId) {
        std::memcpy(outBuf, tmp, expectedLen);
        return true;
    }
    if (len >= static_cast<CFIndex>(expectedLen - 1) && tmp[0] != reportId) {
        outBuf[0] = reportId;
        std::memcpy(outBuf + 1, tmp, expectedLen - 1);
        return true;
    }
    return false;
}

bool isValidPsCalibReport(const uint8_t* cal, size_t len) {
    if (!cal || len < 35) return false;
    int32_t speed2x = static_cast<int32_t>(novadesk::detail::get_le16s(cal + 19)) +
                      static_cast<int32_t>(novadesk::detail::get_le16s(cal + 21));
    if (speed2x <= 0) return false;
    for (int axis = 0; axis < 3; ++axis) {
        int32_t bias = novadesk::detail::get_le16s(cal + 1 + axis * 2);
        int32_t plus = novadesk::detail::get_le16s(cal + 7 + axis * 4);
        int32_t minus = novadesk::detail::get_le16s(cal + 9 + axis * 4);
        int32_t denom = (plus - bias) + (bias - minus);
        if (denom <= 0) return false;
    }
    for (int axis = 0; axis < 3; ++axis) {
        int32_t plus = novadesk::detail::get_le16s(cal + 23 + axis * 4);
        int32_t minus = novadesk::detail::get_le16s(cal + 25 + axis * 4);
        if (plus - minus <= 0) return false;
    }
    return true;
}

void appendRgf1Tlv(std::vector<uint8_t>& out, uint8_t reportId,
                   const uint8_t* data, size_t len) {
    if (!data || len == 0 || len > 0xFFFFu) return;
    out.push_back(reportId);
    uint16_t l16 = static_cast<uint16_t>(len);
    out.push_back(static_cast<uint8_t>(l16 & 0xFFu));
    out.push_back(static_cast<uint8_t>((l16 >> 8) & 0xFFu));
    out.insert(out.end(), data, data + len);
}

int16_t floatAxisToI16(float v) {
    float clamped = std::clamp(v, -1.0f, 1.0f);
    if (std::fabs(clamped) < 0.0001f) return 0;
    if (clamped >= 1.0f) return 32767;
    if (clamped <= -1.0f) return -32768;
    double scaled = (clamped >= 0.0f) ? (static_cast<double>(clamped) * 32767.0)
                                      : (static_cast<double>(clamped) * 32768.0);
    return static_cast<int16_t>(std::clamp<long long>(std::llround(scaled), -32768, 32767));
}

uint16_t floatTriggerToU16(float v) {
    float clamped = std::clamp(v, 0.0f, 1.0f);
    long long scaled = std::llround(static_cast<double>(clamped) * 65535.0);
    return static_cast<uint16_t>(std::clamp<long long>(scaled, 0, 65535));
}

bool isSonyPlayStationGCController(GCController* controller) {
    if (!controller) return false;
    if (controller.extendedGamepad) {
        Class dsCls = NSClassFromString(@"GCDualSenseGamepad");
        if (dsCls && [controller.extendedGamepad isKindOfClass:dsCls]) {
            return true;
        }
        Class ds4Cls = NSClassFromString(@"GCDualShockGamepad");
        if (ds4Cls && [controller.extendedGamepad isKindOfClass:ds4Cls]) {
            return true;
        }
    }
    std::string cat = toLowerAscii(nsStringToStd(controller.productCategory));
    std::string vendor = toLowerAscii(nsStringToStd(controller.vendorName));
    auto isPsName = [](const std::string& s) -> bool {
        if (s.empty()) return false;
        if (s.find("dualsense") != std::string::npos) return true;
        if (s.find("dualshock") != std::string::npos) return true;
        if (s.find("playstation") != std::string::npos) return true;
        if (s.find("sony") != std::string::npos) return true;
        if (s.find("wireless controller") != std::string::npos &&
            s.find("xbox") == std::string::npos) {
            return true;
        }
        if ((s.find("control inalambrico") != std::string::npos ||
             s.find("control inal\xc3\xa1mbrico") != std::string::npos) &&
            s.find("xbox") == std::string::npos) {
            return true;
        }
        return false;
    };
    return isPsName(cat) || isPsName(vendor);
}

// ============================================================================
// CoreAudio AUHAL 4-Channel DualSense HD Voice-Coil Haptics + Speaker Output
// ============================================================================
class MacDualSenseHapticAudio {
public:
    MacDualSenseHapticAudio() = default;
    ~MacDualSenseHapticAudio() { close(); }

    MacDualSenseHapticAudio(const MacDualSenseHapticAudio&) = delete;
    MacDualSenseHapticAudio& operator=(const MacDualSenseHapticAudio&) = delete;

    bool open() {
        std::lock_guard<std::mutex> lk(ctrl_mu_);
        if (unit_ && device_id_ != kAudioObjectUnknown && isDeviceAlive(device_id_)) {
            return true;
        }
        closeLocked();

        AudioDeviceID devId = kAudioObjectUnknown;
        UInt32 hwChannels = 0;
        std::string matchedName;
        if (!findDualSenseDevice(devId, hwChannels, matchedName)) {
            return false;
        }

        AudioComponentDescription desc{};
        desc.componentType = kAudioUnitType_Output;
        desc.componentSubType = kAudioUnitSubType_HALOutput;
        desc.componentManufacturer = kAudioUnitManufacturer_Apple;

        AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
        if (!comp) return false;

        OSStatus st = AudioComponentInstanceNew(comp, &unit_);
        if (st != noErr || !unit_) {
            unit_ = nullptr;
            return false;
        }

        // Output-only AUHAL: enable output on bus 0, disable input on bus 1
        UInt32 enableOutput = 1;
        UInt32 enableInput = 0;
        (void)AudioUnitSetProperty(unit_,
                                   kAudioOutputUnitProperty_EnableIO,
                                   kAudioUnitScope_Output,
                                   0,
                                   &enableOutput,
                                   sizeof(enableOutput));
        (void)AudioUnitSetProperty(unit_,
                                   kAudioOutputUnitProperty_EnableIO,
                                   kAudioUnitScope_Input,
                                   1,
                                   &enableInput,
                                   sizeof(enableInput));

        st = AudioUnitSetProperty(unit_,
                                  kAudioOutputUnitProperty_CurrentDevice,
                                  kAudioUnitScope_Global,
                                  0,
                                  &devId,
                                  sizeof(devId));
        if (st != noErr) {
            closeLocked();
            return false;
        }

        if (hwChannels > kChannels) {
            std::vector<SInt32> chMap(hwChannels, -1);
            for (UInt32 c = 0; c < kChannels; ++c) {
                chMap[c] = static_cast<SInt32>(c);
            }
            (void)AudioUnitSetProperty(unit_,
                                       kAudioOutputUnitProperty_ChannelMap,
                                       kAudioUnitScope_Output,
                                       0,
                                       chMap.data(),
                                       static_cast<UInt32>(chMap.size() * sizeof(SInt32)));
        }

        // Prefer 4-channel interleaved 48 kHz Float32 on input scope of output bus 0;
        // fall back to non-interleaved Float32 if AUHAL prefers planar buffers.
        AudioStreamBasicDescription fmt{};
        fmt.mSampleRate = static_cast<Float64>(kSampleRate);
        fmt.mFormatID = kAudioFormatLinearPCM;
        fmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        fmt.mBitsPerChannel = 32;
        fmt.mChannelsPerFrame = kChannels;
        fmt.mFramesPerPacket = 1;
        fmt.mBytesPerFrame = kChannels * sizeof(float);
        fmt.mBytesPerPacket = fmt.mBytesPerFrame;

        st = AudioUnitSetProperty(unit_,
                                  kAudioUnitProperty_StreamFormat,
                                  kAudioUnitScope_Input,
                                  0,
                                  &fmt,
                                  sizeof(fmt));
        if (st != noErr) {
            fmt.mFormatFlags = kAudioFormatFlagIsFloat |
                               kAudioFormatFlagIsPacked |
                               kAudioFormatFlagIsNonInterleaved;
            fmt.mBytesPerFrame = sizeof(float);
            fmt.mBytesPerPacket = sizeof(float);
            st = AudioUnitSetProperty(unit_,
                                      kAudioUnitProperty_StreamFormat,
                                      kAudioUnitScope_Input,
                                      0,
                                      &fmt,
                                      sizeof(fmt));
            if (st != noErr) {
                closeLocked();
                return false;
            }
        }

        AURenderCallbackStruct cb{};
        cb.inputProc = &MacDualSenseHapticAudio::renderCb;
        cb.inputProcRefCon = this;
        st = AudioUnitSetProperty(unit_,
                                  kAudioUnitProperty_SetRenderCallback,
                                  kAudioUnitScope_Input,
                                  0,
                                  &cb,
                                  sizeof(cb));
        if (st != noErr) {
            closeLocked();
            return false;
        }

        {
            std::lock_guard<std::mutex> rlk(ring_mu_);
            ring_.assign(kMaxBufferedFrames * kChannels, 0);
            read_pos_ = 0;
            write_pos_ = 0;
            count_ = 0;
        }

        device_id_ = devId;
        active_.store(true, std::memory_order_release);

        st = AudioUnitInitialize(unit_);
        if (st != noErr) {
            closeLocked();
            return false;
        }
        st = AudioOutputUnitStart(unit_);
        if (st != noErr) {
            closeLocked();
            return false;
        }
        std::fprintf(stderr,
                     "[MacGamepadClient] CoreAudio 4ch DualSense haptic device opened (id=%u, ch=%u, name=\"%s\")\n",
                     static_cast<unsigned>(devId),
                     static_cast<unsigned>(hwChannels),
                     matchedName.c_str());
        return true;
    }

    bool isOpen() const {
        return active_.load(std::memory_order_acquire);
    }

    void push(const int16_t* pcm_4ch, size_t frames) {
        if (!pcm_4ch || frames == 0) return;

        if (!active_.load(std::memory_order_acquire)) {
            auto now = std::chrono::steady_clock::now();
            bool shouldProbe = false;
            {
                std::lock_guard<std::mutex> lk(probe_mu_);
                if (!has_probed_ || now - last_probe_ts_ >= std::chrono::seconds(2)) {
                    has_probed_ = true;
                    last_probe_ts_ = now;
                    shouldProbe = true;
                }
            }
            if (!shouldProbe || !open()) return;
        }

        std::lock_guard<std::mutex> lk(ring_mu_);
        if (!active_.load(std::memory_order_relaxed) || ring_.empty()) return;

        const size_t cap = ring_.size(); // Always kMaxBufferedFrames * 4
        size_t samples = frames * kChannels;
        if (samples > cap) {
            pcm_4ch += (samples - cap);
            samples = cap;
        }
        if (count_ + samples > cap) {
            size_t overflow = count_ + samples - cap;
            size_t dropFrames = (overflow + kChannels - 1u) / kChannels;
            size_t dropSamples = std::min(count_, dropFrames * kChannels);
            read_pos_ = (read_pos_ + dropSamples) % cap;
            count_ -= dropSamples;
        }

        size_t first = std::min(samples, cap - write_pos_);
        std::memcpy(ring_.data() + write_pos_, pcm_4ch, first * sizeof(int16_t));
        if (samples > first) {
            std::memcpy(ring_.data(), pcm_4ch + first, (samples - first) * sizeof(int16_t));
        }
        write_pos_ = (write_pos_ + samples) % cap;
        count_ += samples;
    }

    void close() {
        std::lock_guard<std::mutex> lk(ctrl_mu_);
        closeLocked();
    }

private:
    static constexpr UInt32 kSampleRate = 48000;
    static constexpr UInt32 kChannels = 4;
    static constexpr size_t kMaxBufferedFrames = 2880; // 60ms cap @ 48kHz to prevent latency drift

    static bool isDeviceAlive(AudioDeviceID devId) {
        if (devId == kAudioObjectUnknown) return false;
        AudioObjectPropertyAddress addr{
            kAudioDevicePropertyDeviceIsAlive,
            kAudioObjectPropertyScopeGlobal,
            kAudioElementMain,
        };
        UInt32 alive = 1;
        UInt32 sz = sizeof(alive);
        OSStatus st = AudioObjectGetPropertyData(devId, &addr, 0, nullptr, &sz, &alive);
        return (st == noErr && alive != 0);
    }

    static std::string getAudioStringProperty(AudioDeviceID devId,
                                              AudioObjectPropertySelector selector) {
        AudioObjectPropertyAddress addr{
            selector,
            kAudioObjectPropertyScopeGlobal,
            kAudioElementMain,
        };
        CFStringRef cfStr = nullptr;
        UInt32 sz = sizeof(cfStr);
        if (AudioObjectGetPropertyData(devId, &addr, 0, nullptr, &sz, &cfStr) != noErr || !cfStr) {
            return {};
        }
        std::string out = nsStringToStd((__bridge NSString*)cfStr);
        CFRelease(cfStr);
        return out;
    }

    static bool findDualSenseDevice(AudioDeviceID& outDev,
                                    UInt32& outChannels,
                                    std::string& outName) {
        outDev = kAudioObjectUnknown;
        outChannels = 0;
        outName.clear();

        AudioObjectPropertyAddress devListAddr{
            kAudioHardwarePropertyDevices,
            kAudioObjectPropertyScopeGlobal,
            kAudioElementMain,
        };
        UInt32 dataSize = 0;
        if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &devListAddr, 0, nullptr,
                                           &dataSize) != noErr ||
            dataSize < sizeof(AudioDeviceID)) {
            return false;
        }

        size_t numDevices = dataSize / sizeof(AudioDeviceID);
        std::vector<AudioDeviceID> devices(numDevices, kAudioObjectUnknown);
        if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &devListAddr, 0, nullptr,
                                       &dataSize, devices.data()) != noErr) {
            return false;
        }

        auto uidMatchesSony = [](const std::string& lowerUid) -> bool {
            if (lowerUid.empty()) return false;
            return lowerUid.find("054c") != std::string::npos ||
                   lowerUid.find("0ce6") != std::string::npos ||
                   lowerUid.find("0df2") != std::string::npos ||
                   lowerUid.find("dualsense") != std::string::npos ||
                   lowerUid.find("playstation") != std::string::npos ||
                   lowerUid.find("sony") != std::string::npos;
        };

        for (AudioDeviceID devId : devices) {
            if (!isDeviceAlive(devId)) continue;

            // Check output stream channel count (>= 4 channels)
            AudioObjectPropertyAddress cfgAddr{
                kAudioDevicePropertyStreamConfiguration,
                kAudioObjectPropertyScopeOutput,
                kAudioElementMain,
            };
            UInt32 cfgSize = 0;
            if (AudioObjectGetPropertyDataSize(devId, &cfgAddr, 0, nullptr, &cfgSize) != noErr ||
                cfgSize < sizeof(AudioBufferList)) {
                continue;
            }
            std::vector<uint64_t> cfgStorage((cfgSize + sizeof(uint64_t) - 1u) / sizeof(uint64_t));
            auto* bufList = reinterpret_cast<AudioBufferList*>(cfgStorage.data());
            if (AudioObjectGetPropertyData(devId, &cfgAddr, 0, nullptr, &cfgSize, bufList) != noErr) {
                continue;
            }

            UInt32 totalOutCh = 0;
            const size_t maxBuffers =
                (cfgSize >= offsetof(AudioBufferList, mBuffers))
                    ? ((cfgSize - offsetof(AudioBufferList, mBuffers)) / sizeof(AudioBuffer))
                    : 0;
            const UInt32 safeBuffers = static_cast<UInt32>(
                std::min<size_t>(bufList->mNumberBuffers, maxBuffers));
            for (UInt32 i = 0; i < safeBuffers; ++i) {
                totalOutCh += bufList->mBuffers[i].mNumberChannels;
            }
            if (totalOutCh < kChannels) continue;

            // Query device name (kAudioObjectPropertyName == kAudioDevicePropertyDeviceNameCFString),
            // ModelUID, and DeviceUID for locale-independent DualSense USB 4ch audio detection.
            std::string rawName = getAudioStringProperty(devId, kAudioObjectPropertyName);
            std::string lowerName = toLowerAscii(rawName);
            std::string lowerModelUid =
                toLowerAscii(getAudioStringProperty(devId, kAudioDevicePropertyModelUID));
            std::string lowerDeviceUid =
                toLowerAscii(getAudioStringProperty(devId, kAudioDevicePropertyDeviceUID));

            bool isXbox = (lowerName.find("xbox") != std::string::npos ||
                           lowerModelUid.find("xbox") != std::string::npos ||
                           lowerDeviceUid.find("xbox") != std::string::npos);
            if (isXbox) continue;

            bool nameMatches =
                lowerName.find("dualsense") != std::string::npos ||
                lowerName.find("wireless controller") != std::string::npos ||
                lowerName.find("control inalambrico") != std::string::npos ||
                lowerName.find("control inal\xc3\xa1mbrico") != std::string::npos ||
                lowerName.find("playstation") != std::string::npos ||
                lowerName.find("sony") != std::string::npos;

            bool uidMatches = uidMatchesSony(lowerModelUid) || uidMatchesSony(lowerDeviceUid);

            if (nameMatches || uidMatches) {
                outDev = devId;
                outChannels = totalOutCh;
                outName = !rawName.empty() ? rawName : (!lowerModelUid.empty() ? lowerModelUid : lowerDeviceUid);
                return true;
            }
        }
        return false;
    }

    static OSStatus renderCb(void* inRefCon,
                             AudioUnitRenderActionFlags* ioActionFlags,
                             const AudioTimeStamp* inTimeStamp,
                             UInt32 inBusNumber,
                             UInt32 inNumberFrames,
                             AudioBufferList* ioData) {
        (void)ioActionFlags;
        (void)inTimeStamp;
        (void)inBusNumber;

        auto* self = static_cast<MacDualSenseHapticAudio*>(inRefCon);
        if (!ioData || ioData->mNumberBuffers == 0) return noErr;

        auto zeroAllBuffers = [ioData]() {
            for (UInt32 b = 0; b < ioData->mNumberBuffers; ++b) {
                if (ioData->mBuffers[b].mData && ioData->mBuffers[b].mDataByteSize > 0) {
                    std::memset(ioData->mBuffers[b].mData, 0, ioData->mBuffers[b].mDataByteSize);
                }
            }
        };

        if (!self || !self->active_.load(std::memory_order_acquire) || inNumberFrames == 0) {
            zeroAllBuffers();
            return noErr;
        }

        constexpr float kInt16ToFloat = 1.0f / 32768.0f;
        std::lock_guard<std::mutex> lk(self->ring_mu_);
        const size_t cap = self->ring_.size();
        const size_t availFrames = (cap > 0) ? (self->count_ / kChannels) : 0;
        const size_t copyFrames = std::min<size_t>(inNumberFrames, availFrames);

        if (ioData->mNumberBuffers == 1 &&
            ioData->mBuffers[0].mNumberChannels == kChannels &&
            ioData->mBuffers[0].mData != nullptr &&
            ioData->mBuffers[0].mDataByteSize >= inNumberFrames * kChannels * sizeof(float)) {
            auto* out = static_cast<float*>(ioData->mBuffers[0].mData);
            size_t rp = self->read_pos_;
            for (size_t f = 0; f < copyFrames; ++f) {
                for (size_t c = 0; c < kChannels; ++c) {
                    out[f * kChannels + c] = static_cast<float>(self->ring_[rp]) * kInt16ToFloat;
                    rp = (rp + 1u) % cap;
                }
            }
            self->read_pos_ = rp;
            self->count_ -= copyFrames * kChannels;
            if (copyFrames < inNumberFrames) {
                std::memset(out + copyFrames * kChannels, 0,
                            (inNumberFrames - copyFrames) * kChannels * sizeof(float));
            }
        } else if (ioData->mNumberBuffers >= kChannels) {
            bool planarValid = true;
            float* chOut[kChannels]{};
            for (UInt32 c = 0; c < kChannels; ++c) {
                if (!ioData->mBuffers[c].mData ||
                    ioData->mBuffers[c].mDataByteSize < inNumberFrames * sizeof(float)) {
                    planarValid = false;
                    break;
                }
                chOut[c] = static_cast<float*>(ioData->mBuffers[c].mData);
            }
            if (planarValid) {
                size_t rp = self->read_pos_;
                for (size_t f = 0; f < copyFrames; ++f) {
                    for (size_t c = 0; c < kChannels; ++c) {
                        chOut[c][f] = static_cast<float>(self->ring_[rp]) * kInt16ToFloat;
                        rp = (rp + 1u) % cap;
                    }
                }
                self->read_pos_ = rp;
                self->count_ -= copyFrames * kChannels;
                if (copyFrames < inNumberFrames) {
                    for (UInt32 c = 0; c < kChannels; ++c) {
                        std::memset(chOut[c] + copyFrames, 0,
                                    (inNumberFrames - copyFrames) * sizeof(float));
                    }
                }
                for (UInt32 b = kChannels; b < ioData->mNumberBuffers; ++b) {
                    if (ioData->mBuffers[b].mData && ioData->mBuffers[b].mDataByteSize > 0) {
                        std::memset(ioData->mBuffers[b].mData, 0, ioData->mBuffers[b].mDataByteSize);
                    }
                }
            } else {
                zeroAllBuffers();
            }
        } else {
            zeroAllBuffers();
        }
        return noErr;
    }

    void closeLocked() {
        active_.store(false, std::memory_order_release);
        if (unit_) {
            AudioOutputUnitStop(unit_);
            AudioUnitUninitialize(unit_);
            AudioComponentInstanceDispose(unit_);
            unit_ = nullptr;
        }
        device_id_ = kAudioObjectUnknown;
        {
            std::lock_guard<std::mutex> rlk(ring_mu_);
            ring_.clear();
            read_pos_ = 0;
            write_pos_ = 0;
            count_ = 0;
        }
    }

    std::mutex ctrl_mu_;
    AudioComponentInstance unit_ = nullptr;
    AudioDeviceID device_id_ = kAudioObjectUnknown;

    std::mutex probe_mu_;
    bool has_probed_ = false;
    std::chrono::steady_clock::time_point last_probe_ts_{};

    std::mutex ring_mu_;
    std::vector<int16_t> ring_;
    size_t read_pos_ = 0;
    size_t write_pos_ = 0;
    size_t count_ = 0;
    std::atomic<bool> active_{false};
};

} // namespace

// ============================================================================
// CoreHaptics Motor Helper for Xbox / MFi Controllers (ARC-managed)
// ============================================================================
@interface NDHapticMotor : NSObject
- (instancetype)initWithController:(GCController*)controller
                      localityKind:(NDHapticLocalityKind)kind
                         sharpness:(float)sharpness;
- (void)setIntensity:(float)intensity durationSeconds:(double)durationSec;
- (void)stopMotor;
@end

@implementation NDHapticMotor {
    CHHapticEngine* _engine;
    id<CHHapticPatternPlayer> _player;
    float _sharpness;
    std::atomic<bool> _started;
    std::atomic<bool> _stopped;
}

- (instancetype)initWithController:(GCController*)controller
                      localityKind:(NDHapticLocalityKind)kind
                         sharpness:(float)sharpness {
    self = [super init];
    if (self) {
        _sharpness = sharpness;
        _started.store(false, std::memory_order_relaxed);
        _stopped.store(false, std::memory_order_relaxed);

        if (@available(macOS 11.0, *)) {
            if (controller && controller.haptics) {
                GCHapticsLocality locality = GCHapticsLocalityDefault;
                switch (kind) {
                    case NDHapticLocalityKind::Default:
                        locality = GCHapticsLocalityDefault;
                        break;
                    case NDHapticLocalityKind::Handles:
                        locality = GCHapticsLocalityHandles;
                        break;
                    case NDHapticLocalityKind::LeftHandle:
                        locality = GCHapticsLocalityLeftHandle;
                        break;
                    case NDHapticLocalityKind::RightHandle:
                        locality = GCHapticsLocalityRightHandle;
                        break;
                    case NDHapticLocalityKind::LeftTrigger:
                        locality = GCHapticsLocalityLeftTrigger;
                        break;
                    case NDHapticLocalityKind::RightTrigger:
                        locality = GCHapticsLocalityRightTrigger;
                        break;
                }
                if ([controller.haptics.supportedLocalities containsObject:locality]) {
                    _engine = [controller.haptics createEngineWithLocality:locality];
                    if (_engine) {
                        __weak NDHapticMotor* weakSelf = self;
                        _engine.stoppedHandler = ^(CHHapticEngineStoppedReason reason) {
                            (void)reason;
                            __strong NDHapticMotor* s = weakSelf;
                            if (s) s->_started.store(false, std::memory_order_release);
                        };
                        _engine.resetHandler = ^{
                            __strong NDHapticMotor* s = weakSelf;
                            if (s) s->_started.store(false, std::memory_order_release);
                        };
                    }
                }
            }
        }
    }
    return self;
}

- (void)setIntensity:(float)intensity durationSeconds:(double)durationSec {
    if (_stopped.load(std::memory_order_acquire) || !_engine) return;
    if (@available(macOS 11.0, *)) {
        NSError* err = nil;
        if (_player) {
            [_player stopAtTime:CHHapticTimeImmediate error:&err];
            _player = nil;
        }
        float clamped = std::clamp(intensity, 0.0f, 1.0f);
        if (clamped <= 0.002f) {
            return;
        }
        if (!_started.load(std::memory_order_acquire)) {
            err = nil;
            if (![_engine startAndReturnError:&err]) {
                return;
            }
            _started.store(true, std::memory_order_release);
        }

        double dur = (durationSec > 0.001) ? std::clamp(durationSec, 0.02, 30.0) : 10.0;
        CHHapticEventParameter* pInt = [[CHHapticEventParameter alloc]
            initWithParameterID:CHHapticEventParameterIDHapticIntensity
                          value:clamped];
        CHHapticEventParameter* pShp = [[CHHapticEventParameter alloc]
            initWithParameterID:CHHapticEventParameterIDHapticSharpness
                          value:_sharpness];
        CHHapticEvent* ev = [[CHHapticEvent alloc]
            initWithEventType:CHHapticEventTypeHapticContinuous
                   parameters:@[pInt, pShp]
                 relativeTime:0.0
                     duration:dur];
        err = nil;
        CHHapticPattern* pat = [[CHHapticPattern alloc] initWithEvents:@[ev]
                                                            parameters:@[]
                                                                 error:&err];
        if (!pat || err) return;

        err = nil;
        _player = [_engine createPlayerWithPattern:pat error:&err];
        if (!_player || err) {
            _player = nil;
            return;
        }

        err = nil;
        if (![_player startAtTime:CHHapticTimeImmediate error:&err]) {
            err = nil;
            if ([_engine startAndReturnError:&err]) {
                _started.store(true, std::memory_order_release);
                err = nil;
                [_player startAtTime:CHHapticTimeImmediate error:&err];
            }
        }
    }
}

- (void)stopMotor {
    _stopped.store(true, std::memory_order_release);
    if (@available(macOS 11.0, *)) {
        NSError* err = nil;
        if (_player) {
            [_player stopAtTime:CHHapticTimeImmediate error:&err];
            _player = nil;
        }
        if (_engine) {
            _engine.stoppedHandler = ^(CHHapticEngineStoppedReason) {};
            _engine.resetHandler = ^{};
            [_engine stopWithCompletionHandler:nil];
            _engine = nil;
        }
    }
    _started.store(false, std::memory_order_release);
}

- (void)dealloc {
    [self stopMotor];
}

@end

// ============================================================================
// MacGamepadClient::Impl
// ============================================================================
namespace novadesk {

enum class SlotKind : uint8_t {
    NONE = 0,
    IOHID = 1,
    GAME_CONTROLLER = 2,
};

struct MacGamepadClient::Impl {
    struct HidCallbackCtx {
        Impl* impl = nullptr;
        uint8_t slot = 0;
    };

    struct Slot {
        bool active = false;
        SlotKind kind = SlotKind::NONE;
        GamepadInfo info{};

        // IOHIDManager fields (Sony DualSense / DualSense Edge / DualShock 4)
        IOHIDDeviceRef hid_dev = nullptr;
        bool hid_cb_registered = false;
        std::atomic<uint8_t> hid_type{static_cast<uint8_t>(GamepadType::GENERIC)};
        std::atomic<bool> hid_in_logged{false};
        uint8_t input_buf[128]{};
        HidCallbackCtx hid_ctx{};
        std::mutex hid_tx_mu;
        size_t usb_out_len = 0;
        uint8_t bt_seq_tag = 0;
        bool hid_out_logged_ok = false;
        uint64_t hid_out_err_count = 0;
        uint64_t hid_out_err_suppressed = 0;
        std::chrono::steady_clock::time_point hid_out_last_err_ts{};

        // GameController.framework + CoreHaptics fields (Xbox / MFi)
        GCController* gc_controller = nil;
        NDHapticMotor* left_motor = nil;
        NDHapticMotor* right_motor = nil;
        NDHapticMotor* left_trig_motor = nil;
        NDHapticMotor* right_trig_motor = nil;
        bool single_rumble_motor = false;
        uint32_t gc_last_buttons = 0;
        std::chrono::steady_clock::time_point gc_last_emit{};
        bool gc_dirty = false;
        bool gc_flush_scheduled = false;
    };

    std::atomic<bool> running_{false};
    std::mutex gc_q_mu_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(false);

    MacGamepadCallbacks cbs_{};
    std::mutex slots_mu_;
    std::array<Slot, kMaxGamepads> slots_{};

    // Dedicated IOHIDManager background CFRunLoop thread
    std::thread hid_thread_;
    std::mutex hid_rl_mu_;
    CFRunLoopRef hid_runloop_ = nullptr;

    // Dedicated GameController serial queue & NSNotificationCenter observers
    dispatch_queue_t gc_queue_ = nil;
    id<NSObject> gc_connect_obs_ = nil;
    id<NSObject> gc_disconnect_obs_ = nil;

    // DualSense 4-channel CoreAudio AUHAL haptics player
    MacDualSenseHapticAudio haptic_audio_;

    Impl() {
        for (uint8_t i = 0; i < kMaxGamepads; ++i) {
            slots_[i].hid_ctx.impl = this;
            slots_[i].hid_ctx.slot = i;
        }
    }

    ~Impl() {
        stop();
    }

    bool start(MacGamepadCallbacks callbacks) {
        stop();

        cbs_ = std::move(callbacks);
        std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
        dispatch_queue_t q = dispatch_queue_create("com.ragudesk.macos.gamepad.gc", DISPATCH_QUEUE_SERIAL);
        {
            std::lock_guard<std::mutex> qlk(gc_q_mu_);
            alive_ = alive;
            gc_queue_ = q;
        }
        running_.store(true, std::memory_order_release);

        // Start dedicated IOHIDManager CFRunLoop thread for Sony DualSense / Edge / DS4
        hid_thread_ = std::thread([this]() { hidRunLoopThread(); });

        // Observe GameController connect/disconnect notifications for Xbox & MFi controllers
        @autoreleasepool {
            Impl* self = this;
            NSNotificationCenter* nc = [NSNotificationCenter defaultCenter];

            gc_connect_obs_ = [nc addObserverForName:GCControllerDidConnectNotification
                                              object:nil
                                               queue:nil
                                          usingBlock:^(NSNotification* note) {
                if (!alive->load(std::memory_order_acquire)) return;
                id obj = note.object;
                if (!obj || ![obj isKindOfClass:[GCController class]]) return;
                GCController* ctrl = (GCController*)obj;
                dispatch_async(q, ^{
                    @autoreleasepool {
                        if (!alive->load(std::memory_order_acquire)) return;
                        self->attachGcController(ctrl, q, alive);
                    }
                });
            }];

            gc_disconnect_obs_ = [nc addObserverForName:GCControllerDidDisconnectNotification
                                                 object:nil
                                                  queue:nil
                                             usingBlock:^(NSNotification* note) {
                if (!alive->load(std::memory_order_acquire)) return;
                id obj = note.object;
                if (!obj || ![obj isKindOfClass:[GCController class]]) return;
                GCController* ctrl = (GCController*)obj;
                dispatch_async(q, ^{
                    @autoreleasepool {
                        if (!alive->load(std::memory_order_acquire)) return;
                        self->detachGcController(ctrl);
                    }
                });
            }];

            // Enumerate already-connected Xbox / MFi controllers
            NSArray<GCController*>* existing = [[GCController controllers] copy];
            dispatch_async(q, ^{
                @autoreleasepool {
                    if (!alive->load(std::memory_order_acquire)) return;
                    for (GCController* ctrl in existing) {
                        self->attachGcController(ctrl, q, alive);
                    }
                }
            });
        }

        return true;
    }

    void stop() {
        if (!running_.exchange(false, std::memory_order_acq_rel)) {
            haptic_audio_.close();
            return;
        }

        dispatch_queue_t q = nil;
        {
            std::lock_guard<std::mutex> qlk(gc_q_mu_);
            if (alive_) {
                alive_->store(false, std::memory_order_release);
            }
            q = gc_queue_;
            gc_queue_ = nil;
        }

        // 1. Stop GameController notifications and drain gc_queue_ synchronously
        @autoreleasepool {
            NSNotificationCenter* nc = [NSNotificationCenter defaultCenter];
            if (gc_connect_obs_) {
                [nc removeObserver:gc_connect_obs_];
                gc_connect_obs_ = nil;
            }
            if (gc_disconnect_obs_) {
                [nc removeObserver:gc_disconnect_obs_];
                gc_disconnect_obs_ = nil;
            }
            if (q) {
                dispatch_sync(q, ^{
                    @autoreleasepool {
                        for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                            clearGcSlotOnQueue(i);
                        }
                    }
                });
            }
        }

        // 2. Wake and join IOHIDManager CFRunLoop thread
        {
            std::lock_guard<std::mutex> lk(hid_rl_mu_);
            if (hid_runloop_) {
                CFRunLoopStop(hid_runloop_);
            }
        }
        if (hid_thread_.joinable()) {
            hid_thread_.join();
        }

        // 3. Close CoreAudio 4ch haptics
        haptic_audio_.close();

        // 4. Clean out any remaining slot state
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                if (slots_[i].hid_dev) {
                    CFRelease(slots_[i].hid_dev);
                    slots_[i].hid_dev = nullptr;
                }
                slots_[i].hid_cb_registered = false;
                slots_[i].hid_in_logged.store(false, std::memory_order_release);
                slots_[i].active = false;
                slots_[i].kind = SlotKind::NONE;
                slots_[i].info = GamepadInfo{};
            }
        }
        for (uint8_t i = 0; i < kMaxGamepads; ++i) {
            std::lock_guard<std::mutex> txLk(slots_[i].hid_tx_mu);
            slots_[i].usb_out_len = 0;
            slots_[i].bt_seq_tag = 0;
            slots_[i].hid_out_logged_ok = false;
            slots_[i].hid_out_err_count = 0;
            slots_[i].hid_out_err_suppressed = 0;
            slots_[i].hid_out_last_err_ts = std::chrono::steady_clock::time_point{};
        }

        cbs_ = MacGamepadCallbacks{};
    }

    // ------------------------------------------------------------------------
    // IOHIDManager Thread & Callbacks (Sony DualSense / DualSense Edge / DS4)
    // ------------------------------------------------------------------------
    void hidRunLoopThread() {
        @autoreleasepool {
            IOHIDManagerRef mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
            if (!mgr) return;

            NSString* kVid = (__bridge NSString*)CFSTR(kIOHIDVendorIDKey);
            NSString* kPid = (__bridge NSString*)CFSTR(kIOHIDProductIDKey);
            NSString* kUsagePage = (__bridge NSString*)CFSTR(kIOHIDDeviceUsagePageKey);
            NSString* kUsage = (__bridge NSString*)CFSTR(kIOHIDDeviceUsageKey);

            NSArray<NSDictionary*>* matches = @[
                @{
                    kVid : @(kSonyVendorId),
                    kPid : @(kDualSenseProductId),
                    kUsagePage : @(kHIDPage_GenericDesktop),
                    kUsage : @(kHIDUsage_GD_GamePad),
                },
                @{
                    kVid : @(kSonyVendorId),
                    kPid : @(kDualSenseEdgeProductId),
                    kUsagePage : @(kHIDPage_GenericDesktop),
                    kUsage : @(kHIDUsage_GD_GamePad),
                },
                @{
                    kVid : @(kSonyVendorId),
                    kPid : @(kDualShock4V2ProductId),
                    kUsagePage : @(kHIDPage_GenericDesktop),
                    kUsage : @(kHIDUsage_GD_GamePad),
                },
                @{
                    kVid : @(kSonyVendorId),
                    kPid : @(kDualShock4V1ProductId),
                    kUsagePage : @(kHIDPage_GenericDesktop),
                    kUsage : @(kHIDUsage_GD_GamePad),
                },
            ];
            IOHIDManagerSetDeviceMatchingMultiple(mgr, (__bridge CFArrayRef)matches);
            IOHIDManagerRegisterDeviceMatchingCallback(mgr, &Impl::hidDeviceMatchedCb, this);
            IOHIDManagerRegisterDeviceRemovalCallback(mgr, &Impl::hidDeviceRemovedCb, this);

            CFRunLoopRef rl = CFRunLoopGetCurrent();
            CFRetain(rl);
            {
                std::lock_guard<std::mutex> lk(hid_rl_mu_);
                hid_runloop_ = rl;
            }

            IOHIDManagerScheduleWithRunLoop(mgr, rl, kCFRunLoopDefaultMode);
            (void)IOHIDManagerOpen(mgr, kIOHIDOptionsTypeNone);

            while (running_.load(std::memory_order_acquire)) {
                @autoreleasepool {
                    CFRunLoopRunResult rr = CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.25, false);
                    if (rr == kCFRunLoopRunFinished && running_.load(std::memory_order_acquire)) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    }
                }
            }

            // Unregister all per-device input callbacks before closing manager
            for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                IOHIDDeviceRef dev = nullptr;
                bool wasRegistered = false;
                {
                    std::lock_guard<std::mutex> lk(slots_mu_);
                    if (slots_[i].active && slots_[i].kind == SlotKind::IOHID && slots_[i].hid_dev) {
                        dev = slots_[i].hid_dev;
                        wasRegistered = slots_[i].hid_cb_registered;
                        slots_[i].hid_dev = nullptr;
                        slots_[i].hid_cb_registered = false;
                        slots_[i].active = false;
                        slots_[i].kind = SlotKind::NONE;
                    }
                }
                if (dev) {
                    if (wasRegistered) {
                        IOHIDDeviceRegisterInputReportCallback(
                            dev, slots_[i].input_buf, static_cast<CFIndex>(sizeof(slots_[i].input_buf)),
                            nullptr, nullptr);
                    }
                    CFRelease(dev);
                }
            }

            IOHIDManagerUnscheduleFromRunLoop(mgr, rl, kCFRunLoopDefaultMode);
            IOHIDManagerClose(mgr, kIOHIDOptionsTypeNone);
            CFRelease(mgr);

            {
                std::lock_guard<std::mutex> lk(hid_rl_mu_);
                hid_runloop_ = nullptr;
            }
            CFRelease(rl);
        }
    }

    static void hidDeviceMatchedCb(void* context, IOReturn result, void* sender,
                                   IOHIDDeviceRef device) {
        (void)result;
        (void)sender;
        auto* self = static_cast<Impl*>(context);
        if (!self || !device || !self->running_.load(std::memory_order_acquire)) return;
        @autoreleasepool {
            self->onHidDeviceMatched(device);
        }
    }

    static void hidDeviceRemovedCb(void* context, IOReturn result, void* sender,
                                   IOHIDDeviceRef device) {
        (void)result;
        (void)sender;
        auto* self = static_cast<Impl*>(context);
        if (!self || !device) return;
        @autoreleasepool {
            self->onHidDeviceRemoved(device);
        }
    }

    static void hidInputReportCb(void* context, IOReturn result, void* sender,
                                 IOHIDReportType type, uint32_t reportID,
                                 uint8_t* report, CFIndex reportLength) {
        (void)result;
        (void)sender;
        (void)type;
        auto* ctx = static_cast<HidCallbackCtx*>(context);
        if (!ctx || !ctx->impl || !report || reportLength <= 0) return;
        Impl* self = ctx->impl;
        if (!self->running_.load(std::memory_order_acquire)) return;

        const uint8_t slot = ctx->slot;
        if (slot >= kMaxGamepads) return;

        const uint8_t* src = report;
        size_t srcLen = static_cast<size_t>(reportLength);
        uint8_t prefixed[129];
        if (reportID != 0 && src[0] != static_cast<uint8_t>(reportID) && srcLen <= 128) {
            prefixed[0] = static_cast<uint8_t>(reportID);
            std::memcpy(prefixed + 1, src, srcLen);
            src = prefixed;
            srcLen += 1;
        }

        auto gpType = static_cast<GamepadType>(
            self->slots_[slot].hid_type.load(std::memory_order_acquire));
        uint8_t usb64[kDualSenseUsbInputSize]{};
        bool converted = false;
        if (gpType == GamepadType::DUALSENSE || gpType == GamepadType::DUALSENSE_EDGE) {
            converted = dualsense_bt_input_to_usb(src, srcLen, usb64, false);
        } else if (gpType == GamepadType::DUALSHOCK4) {
            converted = ds4_bt_input_to_usb(src, srcLen, usb64, false);
        }

        if (!self->slots_[slot].hid_in_logged.exchange(true, std::memory_order_acq_rel)) {
            std::fprintf(stderr,
                         "[MacGamepadClient] slot %u first HID input: report_id=0x%02x (cb_id=0x%02x) len=%zu converted=%s\n",
                         static_cast<unsigned>(slot),
                         static_cast<unsigned>(src[0]),
                         static_cast<unsigned>(reportID),
                         srcLen,
                         converted ? "yes" : "no");
        }

        if (converted && self->cbs_.onGamepadRawHidIn) {
            self->cbs_.onGamepadRawHidIn(slot, usb64, sizeof(usb64));
        }
    }

    void onHidDeviceMatched(IOHIDDeviceRef device) {
        const uint16_t vid = static_cast<uint16_t>(
            getHidIntProperty(device, CFSTR(kIOHIDVendorIDKey), 0));
        const uint16_t pid = static_cast<uint16_t>(
            getHidIntProperty(device, CFSTR(kIOHIDProductIDKey), 0));
        const GamepadType gpType = classify_gamepad_type(vid, pid);
        if (gpType != GamepadType::DUALSENSE &&
            gpType != GamepadType::DUALSENSE_EDGE &&
            gpType != GamepadType::DUALSHOCK4) {
            return;
        }

        const uint16_t ver = static_cast<uint16_t>(
            getHidIntProperty(device, CFSTR(kIOHIDVersionNumberKey), 0x0100));
        const std::string transportStr = toLowerAscii(
            getHidStringProperty(device, CFSTR(kIOHIDTransportKey)));
        const GamepadTransport transport =
            (transportStr.find("bluetooth") != std::string::npos)
                ? GamepadTransport::RAW_HID_BT
                : GamepadTransport::RAW_HID_USB;

        std::string prodName = getHidStringProperty(device, CFSTR(kIOHIDProductKey));
        if (prodName.empty()) {
            if (gpType == GamepadType::DUALSENSE) prodName = "DualSense Wireless Controller";
            else if (gpType == GamepadType::DUALSENSE_EDGE) prodName = "DualSense Edge Wireless Controller";
            else prodName = "Wireless Controller";
        }

        // Reserve a slot (skipping if this IOHIDDeviceRef is already claimed)
        uint8_t assignedSlot = kMaxGamepads;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                if (slots_[i].active && slots_[i].kind == SlotKind::IOHID &&
                    slots_[i].hid_dev == device) {
                    return;
                }
            }
            for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                if (!slots_[i].active) {
                    assignedSlot = i;
                    slots_[i].active = true;
                    slots_[i].kind = SlotKind::IOHID;
                    slots_[i].hid_dev = device;
                    CFRetain(device);
                    slots_[i].hid_type.store(static_cast<uint8_t>(gpType),
                                             std::memory_order_release);
                    slots_[i].hid_in_logged.store(false, std::memory_order_release);
                    break;
                }
            }
        }
        if (assignedSlot >= kMaxGamepads) return;

        size_t initUsbOutLen = 0;
        if (transport == GamepadTransport::RAW_HID_USB) {
            const int32_t maxOut =
                getHidIntProperty(device, CFSTR(kIOHIDMaxOutputReportSizeKey), 0);
            const size_t expectedLen =
                (gpType == GamepadType::DUALSHOCK4) ? kDs4UsbOutputSize : kDualSenseUsbOutputSize;
            if (maxOut > 0 && static_cast<size_t>(maxOut) >= expectedLen) {
                initUsbOutLen = expectedLen;
            }
        }

        {
            std::lock_guard<std::mutex> txLk(slots_[assignedSlot].hid_tx_mu);
            slots_[assignedSlot].usb_out_len = initUsbOutLen;
            slots_[assignedSlot].bt_seq_tag = 0;
            slots_[assignedSlot].hid_out_logged_ok = false;
            slots_[assignedSlot].hid_out_err_count = 0;
            slots_[assignedSlot].hid_out_err_suppressed = 0;
            slots_[assignedSlot].hid_out_last_err_ts = std::chrono::steady_clock::time_point{};
        }

        // Read Sony Feature Reports (reading 0x05 on DualSense BT / 0x02 on DS4 BT also unlocks
        // full 78-byte extended 0x31 / 0x11 input mode with IMU + capacitive touchpad!).
        // Pack into the agreed "RGF1" TLV bundle inside GamepadInfo.hid_report_desc.
        std::vector<uint8_t> rgf1;
        rgf1.reserve(160);
        rgf1.push_back('R');
        rgf1.push_back('G');
        rgf1.push_back('F');
        rgf1.push_back('1');

        if (gpType == GamepadType::DUALSENSE || gpType == GamepadType::DUALSENSE_EDGE) {
            uint8_t cal05[kDualSenseCalib05Size]{};
            if (!readHidFeatureReport(device, 0x05, cal05, sizeof(cal05)) ||
                !isValidPsCalibReport(cal05, sizeof(cal05))) {
                dualsense_default_calibration_05(cal05);
            }
            appendRgf1Tlv(rgf1, 0x05, cal05, sizeof(cal05));

            uint8_t pair09[kDualSensePairing09Size]{};
            if (!readHidFeatureReport(device, 0x09, pair09, sizeof(pair09))) {
                dualsense_default_pairing_09(pair09, assignedSlot);
            }
            appendRgf1Tlv(rgf1, 0x09, pair09, sizeof(pair09));

            uint8_t fw20[kDualSenseFirmware20Size]{};
            if (!readHidFeatureReport(device, 0x20, fw20, sizeof(fw20))) {
                dualsense_default_firmware_20(fw20);
            }
            appendRgf1Tlv(rgf1, 0x20, fw20, sizeof(fw20));
        } else {
            uint8_t cal02[kDs4Calib02Size]{};
            uint8_t mac12[kDs4Mac12Size]{};
            uint8_t fwA3[kDs4FirmwareA3Size]{};
            if (transport == GamepadTransport::RAW_HID_USB) {
                if (!readHidFeatureReport(device, 0x02, cal02, sizeof(cal02)) ||
                    !isValidPsCalibReport(cal02, sizeof(cal02))) {
                    ds4_default_calibration_02(cal02);
                }
                if (!readHidFeatureReport(device, 0x12, mac12, sizeof(mac12))) {
                    ds4_default_mac_12(mac12, assignedSlot);
                }
                if (!readHidFeatureReport(device, 0xA3, fwA3, sizeof(fwA3))) {
                    ds4_default_firmware_a3(fwA3);
                }
            } else {
                // Trigger full 78-byte 0x11 BT input reports on DualShock 4, while sending
                // USB-layout fallback calibration/MAC reports for Linux hid-playstation probe.
                uint8_t btKick[64]{};
                if (!readHidFeatureReport(device, 0x02, btKick, kDs4Calib02Size)) {
                    (void)readHidFeatureReport(device, 0x05, btKick, 41);
                }
                ds4_default_calibration_02(cal02);
                ds4_default_mac_12(mac12, assignedSlot);
                if (!readHidFeatureReport(device, 0xA3, fwA3, sizeof(fwA3))) {
                    ds4_default_firmware_a3(fwA3);
                }
            }
            appendRgf1Tlv(rgf1, 0x02, cal02, sizeof(cal02));
            appendRgf1Tlv(rgf1, 0x12, mac12, sizeof(mac12));
            appendRgf1Tlv(rgf1, 0xA3, fwA3, sizeof(fwA3));
        }

        GamepadInfo info{};
        info.slot = assignedSlot;
        info.type = gpType;
        info.transport = transport;
        info.vendor_id = vid;
        info.product_id = pid;
        info.version = ver;
        info.capabilities = default_gamepad_caps(gpType, transport);
        info.name = prodName;
        info.hid_report_desc = std::move(rgf1);

        // Probe 4-channel CoreAudio DualSense USB audio device for HD Voice-Coil Haptics.
        // On USB replugs, macOS CoreAudio may enumerate the 4ch DualSense audio interface
        // 300-800ms after USB HID attaches; retry up to 8 times with 150ms sleep (~1.2s window).
        if ((gpType == GamepadType::DUALSENSE || gpType == GamepadType::DUALSENSE_EDGE) &&
            transport == GamepadTransport::RAW_HID_USB) {
            bool audioReady = haptic_audio_.open();
            for (int attempt = 0;
                 !audioReady && attempt < 8 && running_.load(std::memory_order_acquire);
                 ++attempt) {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                if (!running_.load(std::memory_order_acquire)) break;
                audioReady = haptic_audio_.open();
            }
            if (audioReady) {
                info.capabilities |= GP_CAP_HAPTIC_AUDIO_4CH;
            } else {
                info.capabilities &= static_cast<uint16_t>(~GP_CAP_HAPTIC_AUDIO_4CH);
            }
        }

        if (!running_.load(std::memory_order_acquire)) {
            return;
        }

        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            if (!slots_[assignedSlot].active || slots_[assignedSlot].hid_dev != device) {
                return;
            }
            slots_[assignedSlot].info = info;
            slots_[assignedSlot].hid_cb_registered = true;
        }

        // Register input report callback with stable per-slot 128-byte buffer
        std::memset(slots_[assignedSlot].input_buf, 0, sizeof(slots_[assignedSlot].input_buf));
        IOHIDDeviceRegisterInputReportCallback(
            device,
            slots_[assignedSlot].input_buf,
            static_cast<CFIndex>(sizeof(slots_[assignedSlot].input_buf)),
            &Impl::hidInputReportCb,
            &slots_[assignedSlot].hid_ctx);

        {
            const char* transportLabel =
                (transport == GamepadTransport::RAW_HID_BT) ? "BT" : "USB";
            const bool has4chHaptics = (info.capabilities & GP_CAP_HAPTIC_AUDIO_4CH) != 0;
            std::fprintf(stderr,
                         "[MacGamepadClient] slot %u matched %04x:%04x \"%s\" transport=%s 4ch_haptics=%s\n",
                         static_cast<unsigned>(assignedSlot),
                         static_cast<unsigned>(vid),
                         static_cast<unsigned>(pid),
                         prodName.c_str(),
                         transportLabel,
                         has4chHaptics ? "yes" : "no");
        }

        if (running_.load(std::memory_order_acquire) && cbs_.onGamepadConnect) {
            cbs_.onGamepadConnect(info);
        }
    }

    void onHidDeviceRemoved(IOHIDDeviceRef device) {
        uint8_t removedSlot = kMaxGamepads;
        IOHIDDeviceRef oldDev = nullptr;
        bool wasRegistered = false;
        bool wasUsbDs = false;
        bool anyOtherUsbDs = false;

        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                if (slots_[i].active && slots_[i].kind == SlotKind::IOHID &&
                    slots_[i].hid_dev == device) {
                    removedSlot = i;
                    oldDev = slots_[i].hid_dev;
                    wasRegistered = slots_[i].hid_cb_registered;
                    wasUsbDs = (slots_[i].info.transport == GamepadTransport::RAW_HID_USB &&
                                (slots_[i].info.type == GamepadType::DUALSENSE ||
                                 slots_[i].info.type == GamepadType::DUALSENSE_EDGE));
                    slots_[i].hid_dev = nullptr;
                    slots_[i].hid_cb_registered = false;
                    slots_[i].hid_in_logged.store(false, std::memory_order_release);
                    slots_[i].active = false;
                    slots_[i].kind = SlotKind::NONE;
                    slots_[i].info = GamepadInfo{};
                    break;
                }
            }
            if (removedSlot < kMaxGamepads && wasUsbDs) {
                for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                    if (slots_[i].active && slots_[i].kind == SlotKind::IOHID &&
                        slots_[i].info.transport == GamepadTransport::RAW_HID_USB &&
                        (slots_[i].info.type == GamepadType::DUALSENSE ||
                         slots_[i].info.type == GamepadType::DUALSENSE_EDGE)) {
                        anyOtherUsbDs = true;
                        break;
                    }
                }
            }
        }

        if (removedSlot >= kMaxGamepads) return;

        {
            std::lock_guard<std::mutex> txLk(slots_[removedSlot].hid_tx_mu);
            slots_[removedSlot].usb_out_len = 0;
            slots_[removedSlot].bt_seq_tag = 0;
            slots_[removedSlot].hid_out_logged_ok = false;
            slots_[removedSlot].hid_out_err_count = 0;
            slots_[removedSlot].hid_out_err_suppressed = 0;
            slots_[removedSlot].hid_out_last_err_ts = std::chrono::steady_clock::time_point{};
        }

        if (wasRegistered) {
            IOHIDDeviceRegisterInputReportCallback(
                device,
                slots_[removedSlot].input_buf,
                static_cast<CFIndex>(sizeof(slots_[removedSlot].input_buf)),
                nullptr,
                nullptr);
        }

        if (oldDev) {
            CFRelease(oldDev);
        }
        if (wasUsbDs && !anyOtherUsbDs) {
            haptic_audio_.close();
        }
        if (running_.load(std::memory_order_acquire) && cbs_.onGamepadDisconnect) {
            cbs_.onGamepadDisconnect(removedSlot);
        }
    }

    // ------------------------------------------------------------------------
    // GameController.framework + CoreHaptics (Xbox / MFi Controllers)
    // ------------------------------------------------------------------------
    void attachGcController(GCController* controller,
                            dispatch_queue_t q,
                            const std::shared_ptr<std::atomic<bool>>& alive) {
        if (!running_.load(std::memory_order_acquire) || !q || !alive) return;
        if (!controller || !controller.extendedGamepad) return;

        // Skip Sony DualSense / DualSense Edge / DualShock 4 already handled via IOHIDManager
        if (isSonyPlayStationGCController(controller)) {
            return;
        }

        uint8_t assignedSlot = kMaxGamepads;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                if (slots_[i].active && slots_[i].kind == SlotKind::GAME_CONTROLLER &&
                    slots_[i].gc_controller == controller) {
                    return;
                }
            }
            for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                if (!slots_[i].active) {
                    assignedSlot = i;
                    slots_[i].active = true;
                    slots_[i].kind = SlotKind::GAME_CONTROLLER;
                    slots_[i].gc_controller = controller;
                    slots_[i].gc_last_buttons = 0;
                    slots_[i].gc_last_emit = std::chrono::steady_clock::time_point{};
                    slots_[i].gc_dirty = false;
                    slots_[i].gc_flush_scheduled = false;
                    break;
                }
            }
        }
        if (assignedSlot >= kMaxGamepads) return;

        std::string vendorName = nsStringToStd(controller.vendorName);
        std::string catName = nsStringToStd(controller.productCategory);
        std::string lowerCombined = toLowerAscii(vendorName + " " + catName);

        GamepadInfo info{};
        info.slot = assignedSlot;
        info.transport = GamepadTransport::ABSTRACT;
        info.version = 0x0100;
        if (lowerCombined.find("xbox 360") != std::string::npos ||
            (lowerCombined.find("xbox") != std::string::npos &&
             lowerCombined.find("360") != std::string::npos)) {
            info.type = GamepadType::XBOX360;
            info.vendor_id = kXboxVendorId;
            info.product_id = kXbox360ProductId;
        } else if (lowerCombined.find("xbox") != std::string::npos) {
            info.type = GamepadType::XBOX_ONE;
            info.vendor_id = kXboxVendorId;
            info.product_id = kXboxOneProductId;
        } else {
            info.type = GamepadType::GENERIC;
            info.vendor_id = 0;
            info.product_id = 0;
        }
        info.name = !vendorName.empty() ? vendorName : (!catName.empty() ? catName : "Game Controller");

        uint16_t caps = GP_CAP_NONE;
        Slot& slotRef = slots_[assignedSlot];
        slotRef.left_motor = nil;
        slotRef.right_motor = nil;
        slotRef.left_trig_motor = nil;
        slotRef.right_trig_motor = nil;
        slotRef.single_rumble_motor = false;

        if (@available(macOS 11.0, *)) {
            if (controller.haptics) {
                NSSet<GCHapticsLocality>* locs = controller.haptics.supportedLocalities;
                BOOL hasLeft = [locs containsObject:GCHapticsLocalityLeftHandle];
                BOOL hasRight = [locs containsObject:GCHapticsLocalityRightHandle];
                if (hasLeft) {
                    slotRef.left_motor = [[NDHapticMotor alloc]
                        initWithController:controller
                              localityKind:NDHapticLocalityKind::LeftHandle
                                 sharpness:0.25f];
                    caps |= GP_CAP_RUMBLE;
                }
                if (hasRight) {
                    slotRef.right_motor = [[NDHapticMotor alloc]
                        initWithController:controller
                              localityKind:NDHapticLocalityKind::RightHandle
                                 sharpness:0.85f];
                    caps |= GP_CAP_RUMBLE;
                }
                if (!hasLeft && !hasRight) {
                    if ([locs containsObject:GCHapticsLocalityHandles]) {
                        slotRef.left_motor = [[NDHapticMotor alloc]
                            initWithController:controller
                                  localityKind:NDHapticLocalityKind::Handles
                                     sharpness:0.45f];
                        slotRef.single_rumble_motor = true;
                        caps |= GP_CAP_RUMBLE;
                    } else if ([locs containsObject:GCHapticsLocalityDefault]) {
                        slotRef.left_motor = [[NDHapticMotor alloc]
                            initWithController:controller
                                  localityKind:NDHapticLocalityKind::Default
                                     sharpness:0.45f];
                        slotRef.single_rumble_motor = true;
                        caps |= GP_CAP_RUMBLE;
                    }
                }
                if ([locs containsObject:GCHapticsLocalityLeftTrigger]) {
                    slotRef.left_trig_motor = [[NDHapticMotor alloc]
                        initWithController:controller
                              localityKind:NDHapticLocalityKind::LeftTrigger
                                 sharpness:0.50f];
                    caps |= GP_CAP_TRIGGER_RUMBLE;
                }
                if ([locs containsObject:GCHapticsLocalityRightTrigger]) {
                    slotRef.right_trig_motor = [[NDHapticMotor alloc]
                        initWithController:controller
                              localityKind:NDHapticLocalityKind::RightTrigger
                                 sharpness:0.50f];
                    caps |= GP_CAP_TRIGGER_RUMBLE;
                }
            }
        }
        info.capabilities = caps;

        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            slots_[assignedSlot].info = info;
        }

        controller.handlerQueue = q;

        std::shared_ptr<std::atomic<bool>> aliveCap = alive;
        Impl* self = this;
        controller.extendedGamepad.valueChangedHandler =
            ^(GCExtendedGamepad* gamepad, GCControllerElement* element) {
                (void)element;
                @autoreleasepool {
                    if (!aliveCap->load(std::memory_order_acquire)) return;
                    self->onGcValueChanged(assignedSlot, gamepad, q, aliveCap);
                }
            };

        if (running_.load(std::memory_order_acquire) && cbs_.onGamepadConnect) {
            cbs_.onGamepadConnect(info);
        }
    }

    void detachGcController(GCController* controller) {
        if (!controller) return;
        uint8_t foundSlot = kMaxGamepads;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            for (uint8_t i = 0; i < kMaxGamepads; ++i) {
                if (slots_[i].active && slots_[i].kind == SlotKind::GAME_CONTROLLER &&
                    slots_[i].gc_controller == controller) {
                    foundSlot = i;
                    break;
                }
            }
        }
        if (foundSlot >= kMaxGamepads) return;

        clearGcSlotOnQueue(foundSlot);
        if (running_.load(std::memory_order_acquire) && cbs_.onGamepadDisconnect) {
            cbs_.onGamepadDisconnect(foundSlot);
        }
    }

    void clearGcSlotOnQueue(uint8_t slot) {
        if (slot >= kMaxGamepads) return;
        Slot& s = slots_[slot];
        if (s.gc_controller) {
            if (s.gc_controller.extendedGamepad) {
                s.gc_controller.extendedGamepad.valueChangedHandler = nil;
            }
        }
        if (s.left_motor) {
            [s.left_motor stopMotor];
            s.left_motor = nil;
        }
        if (s.right_motor) {
            [s.right_motor stopMotor];
            s.right_motor = nil;
        }
        if (s.left_trig_motor) {
            [s.left_trig_motor stopMotor];
            s.left_trig_motor = nil;
        }
        if (s.right_trig_motor) {
            [s.right_trig_motor stopMotor];
            s.right_trig_motor = nil;
        }
        s.single_rumble_motor = false;
        s.gc_dirty = false;
        s.gc_flush_scheduled = false;
        s.gc_controller = nil;

        std::lock_guard<std::mutex> lk(slots_mu_);
        if (s.kind == SlotKind::GAME_CONTROLLER) {
            s.active = false;
            s.kind = SlotKind::NONE;
            s.info = GamepadInfo{};
        }
    }

    static GamepadState readGcState(uint8_t slot, GCController* controller,
                                    GCExtendedGamepad* gp) {
        GamepadState st{};
        st.slot = slot;
        st.flags = GP_STATE_NONE;
        if (!gp) return st;

        uint32_t btns = 0;
        if (gp.buttonA.isPressed) btns |= GP_BTN_A;
        if (gp.buttonB.isPressed) btns |= GP_BTN_B;
        if (gp.buttonX.isPressed) btns |= GP_BTN_X;
        if (gp.buttonY.isPressed) btns |= GP_BTN_Y;
        if (gp.leftShoulder.isPressed) btns |= GP_BTN_LB;
        if (gp.rightShoulder.isPressed) btns |= GP_BTN_RB;
        if (gp.dpad.up.isPressed) btns |= GP_BTN_DPAD_UP;
        if (gp.dpad.down.isPressed) btns |= GP_BTN_DPAD_DOWN;
        if (gp.dpad.left.isPressed) btns |= GP_BTN_DPAD_LEFT;
        if (gp.dpad.right.isPressed) btns |= GP_BTN_DPAD_RIGHT;
        if (gp.buttonMenu.isPressed) btns |= GP_BTN_START;
        if (gp.buttonOptions && gp.buttonOptions.isPressed) btns |= GP_BTN_BACK;
        if (gp.buttonHome && gp.buttonHome.isPressed) btns |= GP_BTN_GUIDE;
        if (gp.leftThumbstickButton && gp.leftThumbstickButton.isPressed) btns |= GP_BTN_LS;
        if (gp.rightThumbstickButton && gp.rightThumbstickButton.isPressed) btns |= GP_BTN_RS;

        st.buttons = btns;
        // Note: GameController thumbstick yAxis uses +1.0 = UP, -1.0 = DOWN;
        // novadesk::GamepadState uses -32768 = UP, +32767 = DOWN.
        st.lx = floatAxisToI16(gp.leftThumbstick.xAxis.value);
        st.ly = floatAxisToI16(-gp.leftThumbstick.yAxis.value);
        st.rx = floatAxisToI16(gp.rightThumbstick.xAxis.value);
        st.ry = floatAxisToI16(-gp.rightThumbstick.yAxis.value);
        st.lt = floatTriggerToU16(gp.leftTrigger.value);
        st.rt = floatTriggerToU16(gp.rightTrigger.value);

        st.battery_level = 0xFF;
        st.battery_charging = 0;
        if (@available(macOS 11.0, *)) {
            if (controller && controller.battery) {
                float lvl = controller.battery.batteryLevel;
                if (lvl >= 0.0f) {
                    long long pct = std::llround(static_cast<double>(lvl) * 100.0);
                    st.battery_level = static_cast<uint8_t>(std::clamp<long long>(pct, 0, 100));
                }
                GCDeviceBatteryState bs = controller.battery.batteryState;
                if (bs == GCDeviceBatteryStateCharging) st.battery_charging = 1;
                else if (bs == GCDeviceBatteryStateFull) st.battery_charging = 2;
                else st.battery_charging = 0;
            }
        }
        return st;
    }

    // Runs exclusively on gc_queue_. Emits button changes immediately and caps
    // continuous analog updates to 250 Hz (4ms) with coalesced tail flush.
    void onGcValueChanged(uint8_t slot, GCExtendedGamepad* gp,
                          dispatch_queue_t q,
                          const std::shared_ptr<std::atomic<bool>>& alive) {
        if (!running_.load(std::memory_order_acquire) || slot >= kMaxGamepads || !gp) return;
        Slot& s = slots_[slot];
        if (!s.gc_controller || s.gc_controller.extendedGamepad != gp) return;

        GamepadState st = readGcState(slot, s.gc_controller, gp);
        auto now = std::chrono::steady_clock::now();
        bool buttonsChanged = (st.buttons != s.gc_last_buttons);
        bool intervalElapsed = (s.gc_last_emit.time_since_epoch().count() == 0) ||
                               (now - s.gc_last_emit >= std::chrono::milliseconds(4));

        if (buttonsChanged || intervalElapsed) {
            s.gc_last_buttons = st.buttons;
            s.gc_last_emit = now;
            s.gc_dirty = false;
            if (cbs_.onGamepadState) {
                cbs_.onGamepadState(st);
            }
            return;
        }

        s.gc_dirty = true;
        if (!s.gc_flush_scheduled && q) {
            s.gc_flush_scheduled = true;
            std::shared_ptr<std::atomic<bool>> aliveCap = alive;
            Impl* self = this;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 4 * NSEC_PER_MSEC), q, ^{
                @autoreleasepool {
                    if (!aliveCap->load(std::memory_order_acquire)) return;
                    Slot& slotRef = self->slots_[slot];
                    slotRef.gc_flush_scheduled = false;
                    if (!slotRef.gc_dirty || !slotRef.gc_controller ||
                        !slotRef.gc_controller.extendedGamepad) {
                        return;
                    }
                    GamepadState latest = readGcState(
                        slot, slotRef.gc_controller, slotRef.gc_controller.extendedGamepad);
                    slotRef.gc_last_buttons = latest.buttons;
                    slotRef.gc_last_emit = std::chrono::steady_clock::now();
                    slotRef.gc_dirty = false;
                    if (self->running_.load(std::memory_order_acquire) &&
                        self->cbs_.onGamepadState) {
                        self->cbs_.onGamepadState(latest);
                    }
                }
            });
        }
    }

    // ------------------------------------------------------------------------
    // Host -> Client Feedback, Raw HID Output, and 4ch Haptic Audio
    // ------------------------------------------------------------------------
    void handleFeedback(const GamepadFeedback& fb) {
        if (!running_.load(std::memory_order_acquire) || fb.slot >= kMaxGamepads) return;

        SlotKind kind = SlotKind::NONE;
        GamepadType gpType = GamepadType::GENERIC;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            if (!slots_[fb.slot].active) return;
            kind = slots_[fb.slot].kind;
            gpType = slots_[fb.slot].info.type;
        }

        if (kind == SlotKind::IOHID) {
            // Fallback translation when host sends abstract GamepadFeedback to a DualSense/DS4 slot
            if (gpType == GamepadType::DUALSENSE || gpType == GamepadType::DUALSENSE_EDGE) {
                uint8_t usb48[kDualSenseUsbOutputSize]{};
                build_dualsense_usb_output_from_feedback(fb, usb48);
                handleRawHidOut(fb.slot, usb48, sizeof(usb48));
            } else if (gpType == GamepadType::DUALSHOCK4) {
                uint8_t usb32[kDs4UsbOutputSize]{};
                usb32[0] = 0x05;
                uint8_t ds4Flags = 0;
                if ((fb.flags & GP_FB_RUMBLE) != 0) {
                    ds4Flags |= 0x01u;
                    usb32[4] = static_cast<uint8_t>(fb.high_freq_rumble >> 8);
                    usb32[5] = static_cast<uint8_t>(fb.low_freq_rumble >> 8);
                }
                if ((fb.flags & GP_FB_LIGHTBAR) != 0) {
                    ds4Flags |= 0x02u;
                    usb32[6] = fb.led_r;
                    usb32[7] = fb.led_g;
                    usb32[8] = fb.led_b;
                }
                usb32[1] = ds4Flags;
                handleRawHidOut(fb.slot, usb32, sizeof(usb32));
            }
            return;
        }

        if (kind == SlotKind::GAME_CONTROLLER) {
            dispatch_queue_t q = nil;
            std::shared_ptr<std::atomic<bool>> alive;
            {
                std::lock_guard<std::mutex> qlk(gc_q_mu_);
                q = gc_queue_;
                alive = alive_;
            }
            if (!q || !alive || !alive->load(std::memory_order_acquire)) return;
            Impl* self = this;
            GamepadFeedback fbCopy = fb;
            dispatch_async(q, ^{
                @autoreleasepool {
                    if (!alive->load(std::memory_order_acquire)) return;
                    Slot& s = self->slots_[fbCopy.slot];
                    if (!s.gc_controller) return;
                    double durSec = static_cast<double>(fbCopy.duration_ms) / 1000.0;

                    if ((fbCopy.flags & GP_FB_RUMBLE) != 0) {
                        float low = static_cast<float>(fbCopy.low_freq_rumble) / 65535.0f;
                        float high = static_cast<float>(fbCopy.high_freq_rumble) / 65535.0f;
                        if (s.single_rumble_motor) {
                            if (s.left_motor) {
                                [s.left_motor setIntensity:std::max(low, high)
                                           durationSeconds:durSec];
                            }
                        } else {
                            if (s.left_motor) {
                                [s.left_motor setIntensity:low durationSeconds:durSec];
                            }
                            if (s.right_motor) {
                                [s.right_motor setIntensity:high durationSeconds:durSec];
                            }
                        }
                    }
                    if ((fbCopy.flags & GP_FB_TRIGGER_RUMBLE) != 0) {
                        float lt = static_cast<float>(fbCopy.left_trigger_rumble) / 65535.0f;
                        float rt = static_cast<float>(fbCopy.right_trigger_rumble) / 65535.0f;
                        if (s.left_trig_motor) {
                            [s.left_trig_motor setIntensity:lt durationSeconds:durSec];
                        }
                        if (s.right_trig_motor) {
                            [s.right_trig_motor setIntensity:rt durationSeconds:durSec];
                        }
                    }
                }
            });
        }
    }

    void handleRawHidOut(uint8_t slot, const uint8_t* report, size_t len) {
        if (!running_.load(std::memory_order_acquire) ||
            slot >= kMaxGamepads || !report || len == 0) {
            return;
        }

        IOHIDDeviceRef dev = nullptr;
        GamepadType gpType = GamepadType::GENERIC;
        GamepadTransport transport = GamepadTransport::ABSTRACT;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            Slot& s = slots_[slot];
            if (!s.active || s.kind != SlotKind::IOHID || !s.hid_dev) {
                return;
            }
            dev = s.hid_dev;
            CFRetain(dev);
            gpType = s.info.type;
            transport = s.info.transport;
        }

        {
            std::lock_guard<std::mutex> txLk(slots_[slot].hid_tx_mu);
            Slot& slotRef = slots_[slot];
            const char* transportLabel =
                (transport == GamepadTransport::RAW_HID_BT) ? "BT" : "USB";

            auto logSendResult = [&](CFIndex reportId, size_t dataLen, IOReturn kr,
                                     bool retriedOpen, IOReturn openKr) {
                if (kr == kIOReturnSuccess) {
                    if (!slotRef.hid_out_logged_ok) {
                        slotRef.hid_out_logged_ok = true;
                        std::fprintf(stderr,
                                     "[MacGamepadClient] slot %u first HID output OK (transport=%s, report_id=0x%02lx, len=%zu%s)\n",
                                     static_cast<unsigned>(slot),
                                     transportLabel,
                                     static_cast<unsigned long>(reportId),
                                     dataLen,
                                     retriedOpen ? ", reopened=yes" : "");
                    }
                } else {
                    auto now = std::chrono::steady_clock::now();
                    if (slotRef.hid_out_err_count == 0 ||
                        now - slotRef.hid_out_last_err_ts >= std::chrono::seconds(2)) {
                        uint64_t suppressed = slotRef.hid_out_err_suppressed;
                        slotRef.hid_out_err_suppressed = 0;
                        slotRef.hid_out_last_err_ts = now;
                        if (retriedOpen) {
                            std::fprintf(stderr,
                                         "[MacGamepadClient] slot %u HID output FAILED (transport=%s, report_id=0x%02lx, len=%zu, open_kr=0x%08x, kr=0x%08x, suppressed=%llu)\n",
                                         static_cast<unsigned>(slot),
                                         transportLabel,
                                         static_cast<unsigned long>(reportId),
                                         dataLen,
                                         static_cast<unsigned>(openKr),
                                         static_cast<unsigned>(kr),
                                         static_cast<unsigned long long>(suppressed));
                        } else {
                            std::fprintf(stderr,
                                         "[MacGamepadClient] slot %u HID output FAILED (transport=%s, report_id=0x%02lx, len=%zu, kr=0x%08x, suppressed=%llu)\n",
                                         static_cast<unsigned>(slot),
                                         transportLabel,
                                         static_cast<unsigned long>(reportId),
                                         dataLen,
                                         static_cast<unsigned>(kr),
                                         static_cast<unsigned long long>(suppressed));
                        }
                    } else {
                        ++slotRef.hid_out_err_suppressed;
                    }
                    ++slotRef.hid_out_err_count;
                }
            };

            auto sendReport = [&](CFIndex reportId, const uint8_t* data, size_t dataLen) {
                IOReturn kr = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, reportId,
                                                   data, static_cast<CFIndex>(dataLen));
                bool retriedOpen = false;
                IOReturn openKr = kIOReturnSuccess;
                if (kr == kIOReturnNotOpen) {
                    retriedOpen = true;
                    openKr = IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone);
                    kr = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, reportId,
                                              data, static_cast<CFIndex>(dataLen));
                }
                logSendResult(reportId, dataLen, kr, retriedOpen, openKr);
            };

            auto sendUsbSizedReport = [&](CFIndex reportId,
                                          size_t defaultLen,
                                          const size_t* candidates,
                                          size_t candidateCount) {
                uint8_t buf[64]{};
                const size_t copyLen = std::min<size_t>(len, sizeof(buf));
                std::memcpy(buf, report, copyLen);

                const size_t targetLen =
                    (slotRef.usb_out_len > 0 && slotRef.usb_out_len <= sizeof(buf))
                        ? slotRef.usb_out_len
                        : defaultLen;

                bool retriedOpen = false;
                IOReturn openKr = kIOReturnSuccess;
                auto attemptWrite = [&](size_t writeLen) -> IOReturn {
                    IOReturn kr = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, reportId,
                                                       buf, static_cast<CFIndex>(writeLen));
                    if (kr == kIOReturnNotOpen && !retriedOpen) {
                        retriedOpen = true;
                        openKr = IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone);
                        kr = IOHIDDeviceSetReport(dev, kIOHIDReportTypeOutput, reportId,
                                                  buf, static_cast<CFIndex>(writeLen));
                    }
                    return kr;
                };

                size_t finalLen = targetLen;
                IOReturn kr = attemptWrite(targetLen);
                if (kr == kIOReturnSuccess) {
                    if (slotRef.usb_out_len == 0) {
                        slotRef.usb_out_len = targetLen;
                    }
                } else if (kr == kIOReturnBadArgument ||
                           kr == kIOReturnMessageTooLarge ||
                           kr == kIOReturnUnsupported) {
                    for (size_t i = 0; i < candidateCount; ++i) {
                        const size_t cand = candidates[i];
                        if (cand == targetLen || cand == 0 || cand > sizeof(buf)) continue;
                        IOReturn probeKr = attemptWrite(cand);
                        if (probeKr == kIOReturnSuccess) {
                            slotRef.usb_out_len = cand;
                            finalLen = cand;
                            kr = probeKr;
                            std::fprintf(stderr,
                                         "[MacGamepadClient] Slot %u negotiated USB output 0x%02lx len=%zu\n",
                                         static_cast<unsigned>(slot),
                                         static_cast<unsigned long>(reportId),
                                         cand);
                            break;
                        }
                        kr = probeKr;
                        finalLen = cand;
                    }
                }

                logSendResult(reportId, finalLen, kr, retriedOpen, openKr);
            };

            if (transport == GamepadTransport::RAW_HID_USB) {
                if ((gpType == GamepadType::DUALSENSE || gpType == GamepadType::DUALSENSE_EDGE) &&
                    report[0] == 0x02) {
                    static constexpr size_t kDsUsbCandidates[] = {48, 63, 64};
                    sendUsbSizedReport(0x02, kDualSenseUsbOutputSize, kDsUsbCandidates,
                                       sizeof(kDsUsbCandidates) / sizeof(kDsUsbCandidates[0]));
                } else if (gpType == GamepadType::DUALSHOCK4 && report[0] == 0x05) {
                    static constexpr size_t kDs4UsbCandidates[] = {32, 64};
                    sendUsbSizedReport(0x05, kDs4UsbOutputSize, kDs4UsbCandidates,
                                       sizeof(kDs4UsbCandidates) / sizeof(kDs4UsbCandidates[0]));
                } else {
                    sendReport(static_cast<CFIndex>(report[0]), report, len);
                }
            } else if (transport == GamepadTransport::RAW_HID_BT) {
                if (gpType == GamepadType::DUALSENSE || gpType == GamepadType::DUALSENSE_EDGE) {
                    if (report[0] == 0x02) {
                        uint8_t bt78[kDualSenseBtOutputSize]{};
                        uint8_t seqTag = slotRef.bt_seq_tag++ & 0x0Fu;
                        if (dualsense_usb_output_to_bt(report, len, seqTag, bt78)) {
                            sendReport(0x31, bt78, sizeof(bt78));
                        }
                    } else if (report[0] == 0x31 && len >= kDualSenseBtOutputSize) {
                        sendReport(0x31, report, kDualSenseBtOutputSize);
                    }
                } else if (gpType == GamepadType::DUALSHOCK4) {
                    if (report[0] == 0x05) {
                        uint8_t bt78[kDs4BtOutputSize]{};
                        if (ds4_usb_output_to_bt(report, len, bt78)) {
                            sendReport(0x11, bt78, sizeof(bt78));
                        }
                    } else if (report[0] == 0x11 && len >= kDs4BtOutputSize) {
                        sendReport(0x11, report, kDs4BtOutputSize);
                    }
                }
            }
        }

        CFRelease(dev);
    }

    void pushHapticAudio4ch(uint8_t slot, const int16_t* pcm_4ch, size_t frames) {
        (void)slot;
        if (!running_.load(std::memory_order_acquire) || !pcm_4ch || frames == 0) return;
        haptic_audio_.push(pcm_4ch, frames);
    }
};

MacGamepadClient::MacGamepadClient() : impl_(std::make_unique<Impl>()) {}
MacGamepadClient::~MacGamepadClient() { stop(); }

bool MacGamepadClient::start(MacGamepadCallbacks callbacks) {
    return impl_->start(std::move(callbacks));
}

void MacGamepadClient::stop() {
    if (impl_) impl_->stop();
}

bool MacGamepadClient::isRunning() const {
    return impl_ && impl_->running_.load(std::memory_order_acquire);
}

void MacGamepadClient::handleFeedback(const GamepadFeedback& fb) {
    if (impl_) impl_->handleFeedback(fb);
}

void MacGamepadClient::handleRawHidOut(uint8_t slot, const uint8_t* report, size_t len) {
    if (impl_) impl_->handleRawHidOut(slot, report, len);
}

void MacGamepadClient::pushHapticAudio4ch(uint8_t slot, const int16_t* pcm_4ch, size_t frames) {
    if (impl_) impl_->pushHapticAudio4ch(slot, pcm_4ch, frames);
}

} // namespace novadesk
