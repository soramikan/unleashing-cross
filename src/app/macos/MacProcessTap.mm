#import <AppKit/NSRunningApplication.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <CoreAudio/HostTime.h>
#import <Foundation/Foundation.h>

#include "MacProcessTap.h"
#include "../../core/PcInput.h"

#include <array>
#include <libproc.h>
#include <unistd.h>

namespace unleashing {
namespace {

AudioObjectPropertyAddress address(AudioObjectPropertySelector selector)
{
    return {selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
}

template<typename Value>
std::optional<Value> readProperty(AudioObjectID object, AudioObjectPropertySelector selector)
{
    Value value{};
    UInt32 size = sizeof(value);
    const auto property = address(selector);
    if (AudioObjectGetPropertyData(object, &property, 0, nullptr, &size, &value) != noErr || size != sizeof(value))
        return std::nullopt;
    return value;
}

juce::String readStringProperty(AudioObjectID object, AudioObjectPropertySelector selector)
{
    const auto value = readProperty<CFStringRef>(object, selector);
    if (!value || *value == nullptr)
        return {};
    auto text = juce::String::fromCFString(*value);
    CFRelease(*value);
    return text;
}

AudioObjectID currentProcessObject()
{
    const pid_t pid = getpid();
    AudioObjectID object = kAudioObjectUnknown;
    UInt32 size = sizeof(object);
    const auto property = address(kAudioHardwarePropertyTranslatePIDToProcessObject);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &property, sizeof(pid), &pid, &size, &object) != noErr
        || size != sizeof(object))
        return kAudioObjectUnknown;
    return object;
}

double hostTimeSeconds(UInt64 hostTime)
{
    return static_cast<double>(AudioConvertHostTimeToNanos(hostTime)) * 1.0e-9;
}

juce::String string(NSString* value)
{
    return [value isKindOfClass:NSString.class] ? juce::String::fromUTF8(value.UTF8String) : juce::String{};
}

struct AppIdentity {
    juce::String bundleId, path, name;
};

juce::String processKey(const AppIdentity& identity)
{
    const auto bundle = identity.bundleId.toLowerCase();
    if (bundle.isNotEmpty())
        return "mac.bundle." + bundle;
    if (identity.path.isNotEmpty())
        return "mac.exec." + juce::String::toHexString(static_cast<juce::int64>(identity.path.hashCode64()));
    return {};
}

AppIdentity identifyProcess(AudioObjectID object, pid_t pid)
{
    AppIdentity identity;
    std::array<char, PROC_PIDPATHINFO_MAXSIZE> path{};
    if (pid > 0 && proc_pidpath(pid, path.data(), static_cast<uint32_t>(path.size())) > 0) {
        identity.path = juce::String::fromUTF8(path.data());
        NSArray<NSString*>* components = [NSString stringWithUTF8String:path.data()].pathComponents;
        NSUInteger index = 0;
        for (NSString* part in components) {
            ++index;
            if (![part.pathExtension.lowercaseString isEqualToString:@"app"])
                continue;
            NSString* outerAppBundlePath = [NSString pathWithComponents:[components subarrayWithRange:NSMakeRange(0, index)]];
            NSBundle* bundle = [NSBundle bundleWithPath:outerAppBundlePath];
            identity.bundleId = string(bundle.bundleIdentifier);
            if (identity.bundleId.isNotEmpty()) {
                identity.name = string(bundle.localizedInfoDictionary[@"CFBundleDisplayName"]);
                if (identity.name.isEmpty())
                    identity.name = string(bundle.infoDictionary[@"CFBundleDisplayName"]);
                if (identity.name.isEmpty())
                    identity.name = string(part.stringByDeletingPathExtension);
                return identity;
            }
        }
    }
    NSRunningApplication* app = pid > 0 ? [NSRunningApplication runningApplicationWithProcessIdentifier:pid] : nil;
    identity.bundleId = string(app.bundleIdentifier);
    if (identity.bundleId.isEmpty())
        identity.bundleId = readStringProperty(object, kAudioProcessPropertyBundleID);
    identity.name = string(app.localizedName);
    if (identity.name.isEmpty())
        identity.name = identity.path.fromLastOccurrenceOf("/", false, false);
    if (identity.name.isEmpty())
        identity.name = identity.bundleId;
    return identity;
}

bool validRate(double rate)
{
    return std::isfinite(rate) && rate >= 8000.0 && rate <= 768000.0;
}

bool supportedStereoFormat(const AudioStreamBasicDescription& format)
{
    const bool planar = (format.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
    return validRate(format.mSampleRate)
        && format.mFormatID == kAudioFormatLinearPCM
        && (format.mFormatFlags & kAudioFormatFlagIsFloat) != 0
        && (format.mFormatFlags & kAudioFormatFlagIsBigEndian) == kAudioFormatFlagsNativeEndian
        && format.mBitsPerChannel == 32 && format.mChannelsPerFrame == 2
        && format.mBytesPerFrame == (planar ? 1 : 2) * sizeof(float);
}

}

struct MacProcessTap::State {
    ~State()
    {
        if (started)
            AudioDeviceStop(aggregate, proc);
        if (proc != nullptr)
            AudioDeviceDestroyIOProcID(aggregate, proc);
        if (aggregate != kAudioObjectUnknown)
            AudioHardwareDestroyAggregateDevice(aggregate);
        if (@available(macOS 14.2, *)) {
            if (tap != kAudioObjectUnknown)
                AudioHardwareDestroyProcessTap(tap);
        }
    }

    static OSStatus receive(AudioObjectID, const AudioTimeStamp* now, const AudioBufferList* input,
                            const AudioTimeStamp*, AudioBufferList*, const AudioTimeStamp*, void* userdata) noexcept
    {
        if (input == nullptr)
            return noErr;
        const auto hostTime = now != nullptr && (now->mFlags & kAudioTimeStampHostTimeValid) != 0
            ? now->mHostTime : AudioGetCurrentHostTime();
        auto& state = *static_cast<State*>(userdata);
        if (input->mNumberBuffers == 1 && input->mBuffers[0].mNumberChannels == 2) {
            const auto& stereo = input->mBuffers[0];
            const auto* samples = static_cast<const float*>(stereo.mData);
            state.push(samples, samples != nullptr ? samples + 1 : nullptr,
                       static_cast<int>(stereo.mDataByteSize / (2 * sizeof(float))), 2, hostTimeSeconds(hostTime));
        } else if (input->mNumberBuffers == 2 && input->mBuffers[0].mNumberChannels == 1
                   && input->mBuffers[1].mNumberChannels == 1) {
            const auto& left = input->mBuffers[0];
            const auto& right = input->mBuffers[1];
            state.push(static_cast<const float*>(left.mData), static_cast<const float*>(right.mData),
                       static_cast<int>(std::min(left.mDataByteSize, right.mDataByteSize) / sizeof(float)),
                       1, hostTimeSeconds(hostTime));
        }
        return noErr;
    }

    void push(const float* left, const float* right, int frames, int stride, double hostSeconds) noexcept
    {
        if (left == nullptr || right == nullptr || frames <= 0 || frames > 32768)
            return;
        float level = 0.0f;
        for (int offset = 0; offset < frames;) {
            const int count = std::min(frames - offset, static_cast<int>(scratchLeft.size()));
            for (int i = 0; i < count; ++i) {
                const float l = left[static_cast<size_t>(offset + i) * static_cast<size_t>(stride)];
                const float r = right[static_cast<size_t>(offset + i) * static_cast<size_t>(stride)];
                scratchLeft[static_cast<size_t>(i)] = std::isfinite(l) ? l : 0.0f;
                scratchRight[static_cast<size_t>(i)] = std::isfinite(r) ? r : 0.0f;
                level = std::max(level, std::max(std::abs(scratchLeft[static_cast<size_t>(i)]),
                                                 std::abs(scratchRight[static_cast<size_t>(i)])));
            }
            input.push(scratchLeft.data(), scratchRight.data(), count, hostSeconds);
            offset += count;
        }
        peak.store(level, std::memory_order_relaxed);
        lastCapture.store(hostSeconds, std::memory_order_release);
    }

    AudioObjectID tap = kAudioObjectUnknown;
    AudioObjectID aggregate = kAudioObjectUnknown;
    AudioDeviceIOProcID proc = nullptr;
    bool started = false;
    int mixerBlock = 0;
    PcInput input;
    std::array<float, 2048> scratchLeft{}, scratchRight{};
    std::atomic<float> peak{0.0f};
    std::atomic<double> lastCapture{-1.0};
};

MacProcessTap::MacProcessTap() : state_(std::make_unique<State>()) {}
MacProcessTap::~MacProcessTap() = default;

bool MacProcessTap::supported()
{
    if (@available(macOS 14.2, *))
        return true;
    return false;
}

std::optional<std::vector<MacAudioProcess>> MacProcessTap::processes()
{
    if (!supported())
        return std::nullopt;
    @autoreleasepool {
        const auto property = address(kAudioHardwarePropertyProcessObjectList);
        std::vector<AudioObjectID> objects;
        bool enumerated = false;
        for (int attempt = 0; attempt < 2; ++attempt) {
            UInt32 size = 0;
            if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &property, 0, nullptr, &size) != noErr)
                break;
            objects.resize(size / sizeof(AudioObjectID));
            if (objects.empty() || (AudioObjectGetPropertyData(kAudioObjectSystemObject, &property, 0, nullptr, &size, objects.data()) == noErr
                                    && size <= objects.size() * sizeof(AudioObjectID))) {
                objects.resize(size / sizeof(AudioObjectID));
                enumerated = true;
                break;
            }
        }
        if (!enumerated)
            return std::nullopt;
        const auto self = currentProcessObject();
        if (self != kAudioObjectUnknown && std::find(objects.begin(), objects.end(), self) == objects.end())
            objects.push_back(self);
        const auto mixerBundle = string(NSBundle.mainBundle.bundleIdentifier);
        const auto pid = getpid();
        std::vector<MacAudioProcess> result;
        result.reserve(objects.size());
        for (const auto object : objects) {
            const auto processPid = readProperty<pid_t>(object, kAudioProcessPropertyPID).value_or(-1);
            const auto identity = identifyProcess(object, processPid);
            const bool isSelf = object == self || processPid == pid
                || (mixerBundle.isNotEmpty() && identity.bundleId == mixerBundle);
            auto key = processKey(identity);
            if (key.isEmpty() && !isSelf)
                continue;
            const bool runningOutput = readProperty<UInt32>(object, kAudioProcessPropertyIsRunningOutput).value_or(0) != 0;
            result.push_back({object, std::move(key), identity.name, runningOutput, isSelf});
        }
        return result;
    }
}

std::unique_ptr<MacProcessTap> MacProcessTap::start(bool exclude, const std::vector<uint32_t>& processObjects,
                                                    double mixerRate, int mixerBlock, juce::String& error)
{
    error.clear();
    if (@available(macOS 14.2, *)) {
        @autoreleasepool {
            const auto fail = [&](const juce::String& operation, OSStatus status = noErr) -> std::unique_ptr<MacProcessTap> {
                error = status == noErr ? operation : operation + " (" + juce::String(static_cast<int>(status)) + ")";
                return {};
            };
            if (!validRate(mixerRate) || mixerBlock <= 0 || mixerBlock > 32768 || processObjects.empty())
                return fail("Invalid system audio route");
            const auto self = currentProcessObject();
            const bool containsSelf = self != kAudioObjectUnknown
                && std::find(processObjects.begin(), processObjects.end(), self) != processObjects.end();
            if (exclude && self == kAudioObjectUnknown)
                return fail("Could not identify the mixer audio process");
            if (!exclude && containsSelf)
                return fail("The mixer cannot capture itself");
            auto* ids = [NSMutableArray<NSNumber*> arrayWithCapacity:processObjects.size() + 1];
            for (const auto object : processObjects)
                if (object != kAudioObjectUnknown)
                    [ids addObject:@(object)];
            if (exclude && !containsSelf)
                [ids addObject:@(self)];
            if (ids.count == 0)
                return fail("No audio processes selected");
            auto* description = exclude ? [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:ids]
                                        : [[CATapDescription alloc] initStereoMixdownOfProcesses:ids];
#if !__has_feature(objc_arc)
            [description autorelease];
#endif
            description.name = @"Unleashing Cross";
            description.privateTap = YES;
            description.muteBehavior = CATapUnmuted;

            std::unique_ptr<MacProcessTap> capture(new MacProcessTap);
            auto& state = *capture->state_;
            auto status = AudioHardwareCreateProcessTap(description, &state.tap);
            if (status != noErr)
                return fail("Core Audio tap creation failed", status);
            const auto format = readProperty<AudioStreamBasicDescription>(state.tap, kAudioTapPropertyFormat);
            const auto uid = readStringProperty(state.tap, kAudioTapPropertyUID);
            if (!format || !supportedStereoFormat(*format) || uid.isEmpty())
                return fail("Unsupported Core Audio tap format");
            NSDictionary* settings = @{
                @kAudioAggregateDeviceNameKey: @"Unleashing Cross Capture",
                @kAudioAggregateDeviceUIDKey: NSUUID.UUID.UUIDString,
                @kAudioAggregateDeviceIsPrivateKey: @YES,
                @kAudioAggregateDeviceTapListKey: @[@{
                    @kAudioSubTapUIDKey: [NSString stringWithUTF8String:uid.toRawUTF8()],
                    @kAudioSubTapDriftCompensationKey: @YES
                }]
            };
            status = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)settings, &state.aggregate);
            if (status != noErr)
                return fail("Core Audio capture device creation failed", status);
            state.mixerBlock = mixerBlock;
            state.input.prepare(format->mSampleRate, mixerRate, mixerBlock);
            status = AudioDeviceCreateIOProcID(state.aggregate, State::receive, &state, &state.proc);
            if (status != noErr)
                return fail("Core Audio capture callback creation failed", status);
            status = AudioDeviceStart(state.aggregate, state.proc);
            if (status != noErr)
                return fail("Core Audio capture start failed", status);
            state.started = true;
            return capture;
        }
    }
    error = "System audio capture requires macOS 14.2 or later";
    return {};
}

void MacProcessTap::pull(float* left, float* right, int frames, double hostSeconds) noexcept
{
    if (frames <= 0)
        return;
    if (frames <= state_->mixerBlock) {
        state_->input.pull(left, right, frames, hostSeconds);
        return;
    }
    std::fill_n(left, frames, 0.0f);
    std::fill_n(right, frames, 0.0f);
}

float MacProcessTap::peak() const
{
    const auto last = state_->lastCapture.load(std::memory_order_acquire);
    return hostTimeSeconds(AudioGetCurrentHostTime()) - last < 0.25
        ? state_->peak.load(std::memory_order_relaxed) : 0.0f;
}

}
