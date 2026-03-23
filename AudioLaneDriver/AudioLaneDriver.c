#include <CoreAudio/AudioHardware.h>
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CFPlugInCOM.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdbool.h>
#include <string.h>

#define kAudioLanePlugInObjectID ((AudioObjectID)1)
#define kAudioLaneDeviceObjectID ((AudioObjectID)2)
#define kAudioLaneStreamObjectID ((AudioObjectID)3)

#define kAudioLaneChannelCount 2U
#define kAudioLaneBytesPerChannel 4U
#define kAudioLaneSupportedRateCount 3U
#define kAudioLaneZeroTimeStampPeriod 512U

#define kAudioLaneBoxAcquired ((UInt32)1)
#define kAudioLaneNoLatency ((UInt32)0)

static CFStringRef kAudioLanePlugInName = CFSTR("AudioLane Driver");
static CFStringRef kAudioLaneManufacturerName = CFSTR("AudioLane");
static CFStringRef kAudioLaneDeviceName = CFSTR("AudioLane Virtual Device");
static CFStringRef kAudioLaneStreamName = CFSTR("AudioLane Output Stream");
static CFStringRef kAudioLaneBundleID = CFSTR("winner-code.AudioLaneDriver");
static CFStringRef kAudioLaneDeviceUID = CFSTR("AudioLaneDriver_UID");
static CFStringRef kAudioLaneModelUID = CFSTR("AudioLaneDriver_ModelUID");

enum
{
    kAudioLaneChangeActionSampleRate = 1
};

typedef struct AudioLaneDriverPlugIn AudioLaneDriverPlugIn;

struct AudioLaneDriverPlugIn
{
    AudioServerPlugInDriverInterface *mInterface;
    UInt32 mRefCount;
};

typedef struct AudioLaneDriverState AudioLaneDriverState;

struct AudioLaneDriverState
{
    pthread_mutex_t mMutex;
    AudioServerPlugInHostRef mHost;
    AudioLaneDriverPlugIn mPlugIn;
    UInt32 mIOClientCount;
    UInt32 mClockSeed;
    Float64 mSampleRate;
    Float64 mAnchorSampleTime;
    UInt64 mAnchorHostTime;
    UInt64 mPendingSampleRateBits;
    Float32 mVolumeScalar;
    Boolean mIsRunning;
    Boolean mIsMuted;
    mach_timebase_info_data_t mTimebase;
};

static HRESULT STDMETHODCALLTYPE AudioLaneDriver_QueryInterface(void *inDriver, REFIID inUUID, LPVOID *outInterface);
static ULONG STDMETHODCALLTYPE AudioLaneDriver_AddRef(void *inDriver);
static ULONG STDMETHODCALLTYPE AudioLaneDriver_Release(void *inDriver);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo *inClientInfo, AudioObjectID *outDeviceObjectID);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo *inClientInfo);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo *inClientInfo);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void *inChangeInfo);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void *inChangeInfo);
static Boolean STDMETHODCALLTYPE AudioLaneDriver_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress, Boolean *outIsSettable);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress, UInt32 inQualifierDataSize, const void *inQualifierData, UInt32 *outDataSize);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress, UInt32 inQualifierDataSize, const void *inQualifierData, UInt32 inDataSize, UInt32 *outDataSize, void *outData);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress, UInt32 inQualifierDataSize, const void *inQualifierData, UInt32 inDataSize, const void *inData);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64 *outSampleTime, UInt64 *outHostTime, UInt64 *outSeed);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean *outWillDo, Boolean *outWillDoInPlace);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo *inIOCycleInfo);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo *inIOCycleInfo, void *ioMainBuffer, void *ioSecondaryBuffer);
static OSStatus STDMETHODCALLTYPE AudioLaneDriver_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo *inIOCycleInfo);

void *AudioLaneDriver_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID);

static AudioServerPlugInDriverInterface gAudioLaneDriverInterface = {
    NULL,
    AudioLaneDriver_QueryInterface,
    AudioLaneDriver_AddRef,
    AudioLaneDriver_Release,
    AudioLaneDriver_Initialize,
    AudioLaneDriver_CreateDevice,
    AudioLaneDriver_DestroyDevice,
    AudioLaneDriver_AddDeviceClient,
    AudioLaneDriver_RemoveDeviceClient,
    AudioLaneDriver_PerformDeviceConfigurationChange,
    AudioLaneDriver_AbortDeviceConfigurationChange,
    AudioLaneDriver_HasProperty,
    AudioLaneDriver_IsPropertySettable,
    AudioLaneDriver_GetPropertyDataSize,
    AudioLaneDriver_GetPropertyData,
    AudioLaneDriver_SetPropertyData,
    AudioLaneDriver_StartIO,
    AudioLaneDriver_StopIO,
    AudioLaneDriver_GetZeroTimeStamp,
    AudioLaneDriver_WillDoIOOperation,
    AudioLaneDriver_BeginIOOperation,
    AudioLaneDriver_DoIOOperation,
    AudioLaneDriver_EndIOOperation
};

static AudioLaneDriverState gAudioLaneState = {
    PTHREAD_MUTEX_INITIALIZER,
    NULL,
    { &gAudioLaneDriverInterface, 1 },
    0,
    1,
    48000.0,
    0.0,
    0,
    0,
    1.0f,
    false,
    false,
    { 0, 0 }
};

static const Float64 kAudioLaneSupportedSampleRates[kAudioLaneSupportedRateCount] = {
    44100.0,
    48000.0,
    96000.0
};

static bool AudioLaneObjectIsValid(AudioObjectID inObjectID)
{
    return (inObjectID == kAudioLanePlugInObjectID) || (inObjectID == kAudioLaneDeviceObjectID) || (inObjectID == kAudioLaneStreamObjectID);
}

static bool AudioLaneSelectorMatchesScope(const AudioObjectPropertyAddress *inAddress, AudioObjectPropertyScope inExpectedScope)
{
    return (inAddress->mScope == kAudioObjectPropertyScopeGlobal) || (inAddress->mScope == inExpectedScope) || (inAddress->mScope == kAudioObjectPropertyScopeWildcard);
}

static Float64 AudioLaneCurrentSampleRate(void)
{
    Float64 sampleRate = 0.0;
    pthread_mutex_lock(&gAudioLaneState.mMutex);
    sampleRate = gAudioLaneState.mSampleRate;
    pthread_mutex_unlock(&gAudioLaneState.mMutex);
    return sampleRate;
}

static UInt64 AudioLaneNanosecondsToHostTicks(UInt64 inNanoseconds)
{
    if ((gAudioLaneState.mTimebase.numer == 0) || (gAudioLaneState.mTimebase.denom == 0)) {
        mach_timebase_info(&gAudioLaneState.mTimebase);
    }

    long double hostTicks = ((long double)inNanoseconds * (long double)gAudioLaneState.mTimebase.denom) / (long double)gAudioLaneState.mTimebase.numer;
    return (UInt64)hostTicks;
}

static UInt64 AudioLaneHostTicksToNanoseconds(UInt64 inHostTicks)
{
    if ((gAudioLaneState.mTimebase.numer == 0) || (gAudioLaneState.mTimebase.denom == 0)) {
        mach_timebase_info(&gAudioLaneState.mTimebase);
    }

    long double nanoseconds = ((long double)inHostTicks * (long double)gAudioLaneState.mTimebase.numer) / (long double)gAudioLaneState.mTimebase.denom;
    return (UInt64)nanoseconds;
}

static AudioStreamBasicDescription AudioLaneBuildStreamFormat(Float64 inSampleRate)
{
    AudioStreamBasicDescription format;
    memset(&format, 0, sizeof(format));
    format.mSampleRate = inSampleRate;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagsNativeEndian;
    format.mBytesPerPacket = kAudioLaneChannelCount * kAudioLaneBytesPerChannel;
    format.mFramesPerPacket = 1;
    format.mBytesPerFrame = kAudioLaneChannelCount * kAudioLaneBytesPerChannel;
    format.mChannelsPerFrame = kAudioLaneChannelCount;
    format.mBitsPerChannel = 8 * kAudioLaneBytesPerChannel;
    return format;
}

static bool AudioLaneIsSupportedSampleRate(Float64 inSampleRate)
{
    for (UInt32 index = 0; index < kAudioLaneSupportedRateCount; ++index) {
        if (kAudioLaneSupportedSampleRates[index] == inSampleRate) {
            return true;
        }
    }
    return false;
}

static void AudioLaneStorePendingSampleRate(Float64 inSampleRate)
{
    union {
        Float64 mRate;
        UInt64 mBits;
    } storage;
    storage.mRate = inSampleRate;
    gAudioLaneState.mPendingSampleRateBits = storage.mBits;
}

static Float64 AudioLaneReadPendingSampleRate(void)
{
    union {
        Float64 mRate;
        UInt64 mBits;
    } storage;
    storage.mBits = gAudioLaneState.mPendingSampleRateBits;
    return storage.mRate;
}

static void AudioLaneRetainCFObjectToData(CFTypeRef inObject, void *outData)
{
    CFRetain(inObject);
    *((CFTypeRef *)outData) = inObject;
}

static OSStatus AudioLaneNotifyPropertiesChanged(AudioObjectID inObjectID, UInt32 inAddressCount, const AudioObjectPropertyAddress *inAddresses)
{
    OSStatus status = kAudioHardwareNoError;
    pthread_mutex_lock(&gAudioLaneState.mMutex);
    if ((gAudioLaneState.mHost != NULL) && (gAudioLaneState.mHost->PropertiesChanged != NULL)) {
        status = gAudioLaneState.mHost->PropertiesChanged(gAudioLaneState.mHost, inObjectID, inAddressCount, inAddresses);
    }
    pthread_mutex_unlock(&gAudioLaneState.mMutex);
    return status;
}

static void AudioLaneSnapshotClock(Float64 *outSampleTime, UInt64 *outHostTime, UInt64 *outSeed)
{
    UInt64 currentHostTime = mach_absolute_time();
    pthread_mutex_lock(&gAudioLaneState.mMutex);

    if (!gAudioLaneState.mIsRunning) {
        if (outSampleTime != NULL) {
            *outSampleTime = gAudioLaneState.mAnchorSampleTime;
        }
        if (outHostTime != NULL) {
            *outHostTime = currentHostTime;
        }
        if (outSeed != NULL) {
            *outSeed = gAudioLaneState.mClockSeed;
        }
        pthread_mutex_unlock(&gAudioLaneState.mMutex);
        return;
    }

    UInt64 elapsedHostTicks = currentHostTime - gAudioLaneState.mAnchorHostTime;
    UInt64 elapsedNanoseconds = AudioLaneHostTicksToNanoseconds(elapsedHostTicks);
    long double elapsedSamplesExact = ((long double)elapsedNanoseconds * gAudioLaneState.mSampleRate) / 1000000000.0L;
    UInt64 elapsedSamples = (UInt64)elapsedSamplesExact;
    UInt64 zeroTimeStampPeriods = elapsedSamples / kAudioLaneZeroTimeStampPeriod;
    UInt64 snappedSamples = zeroTimeStampPeriods * kAudioLaneZeroTimeStampPeriod;
    UInt64 snappedNanoseconds = (UInt64)(((long double)snappedSamples * 1000000000.0L) / gAudioLaneState.mSampleRate);
    UInt64 snappedHostTime = gAudioLaneState.mAnchorHostTime + AudioLaneNanosecondsToHostTicks(snappedNanoseconds);

    if (outSampleTime != NULL) {
        *outSampleTime = gAudioLaneState.mAnchorSampleTime + (Float64)snappedSamples;
    }
    if (outHostTime != NULL) {
        *outHostTime = snappedHostTime;
    }
    if (outSeed != NULL) {
        *outSeed = gAudioLaneState.mClockSeed;
    }

    pthread_mutex_unlock(&gAudioLaneState.mMutex);
}

void *AudioLaneDriver_Create(CFAllocatorRef inAllocator, CFUUIDRef inRequestedTypeUUID)
{
    (void)inAllocator;
    if ((inRequestedTypeUUID == NULL) || !CFEqual(inRequestedTypeUUID, kAudioServerPlugInTypeUUID)) {
        return NULL;
    }

    AudioLaneDriver_AddRef(&gAudioLaneState.mPlugIn);
    return &gAudioLaneState.mPlugIn;
}

static HRESULT STDMETHODCALLTYPE AudioLaneDriver_QueryInterface(void *inDriver, REFIID inUUID, LPVOID *outInterface)
{
    if ((inDriver == NULL) || (outInterface == NULL)) {
        return E_POINTER;
    }

    *outInterface = NULL;

    CFUUIDRef requestedUUID = CFUUIDCreateFromUUIDBytes(kCFAllocatorDefault, inUUID);
    if (requestedUUID == NULL) {
        return E_OUTOFMEMORY;
    }

    HRESULT result = E_NOINTERFACE;
    if (CFEqual(requestedUUID, IUnknownUUID) || CFEqual(requestedUUID, kAudioServerPlugInDriverInterfaceUUID)) {
        AudioLaneDriver_AddRef(inDriver);
        *outInterface = inDriver;
        result = S_OK;
    }

    CFRelease(requestedUUID);
    return result;
}

static ULONG STDMETHODCALLTYPE AudioLaneDriver_AddRef(void *inDriver)
{
    (void)inDriver;
    pthread_mutex_lock(&gAudioLaneState.mMutex);
    ++gAudioLaneState.mPlugIn.mRefCount;
    UInt32 refCount = gAudioLaneState.mPlugIn.mRefCount;
    pthread_mutex_unlock(&gAudioLaneState.mMutex);
    return refCount;
}

static ULONG STDMETHODCALLTYPE AudioLaneDriver_Release(void *inDriver)
{
    (void)inDriver;
    pthread_mutex_lock(&gAudioLaneState.mMutex);
    if (gAudioLaneState.mPlugIn.mRefCount > 1) {
        --gAudioLaneState.mPlugIn.mRefCount;
    }
    UInt32 refCount = gAudioLaneState.mPlugIn.mRefCount;
    pthread_mutex_unlock(&gAudioLaneState.mMutex);
    return refCount;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost)
{
    (void)inDriver;
    pthread_mutex_lock(&gAudioLaneState.mMutex);
    if (gAudioLaneState.mHost != NULL) {
        CFRelease(gAudioLaneState.mHost);
        gAudioLaneState.mHost = NULL;
    }
    if (inHost != NULL) {
        CFRetain(inHost);
        gAudioLaneState.mHost = inHost;
    }
    gAudioLaneState.mIOClientCount = 0;
    gAudioLaneState.mClockSeed = 1;
    gAudioLaneState.mSampleRate = 48000.0;
    gAudioLaneState.mAnchorSampleTime = 0.0;
    gAudioLaneState.mAnchorHostTime = mach_absolute_time();
    gAudioLaneState.mPendingSampleRateBits = 0;
    gAudioLaneState.mIsRunning = false;
    mach_timebase_info(&gAudioLaneState.mTimebase);
    pthread_mutex_unlock(&gAudioLaneState.mMutex);
    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo *inClientInfo, AudioObjectID *outDeviceObjectID)
{
    (void)inDriver;
    (void)inDescription;
    (void)inClientInfo;
    (void)outDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID)
{
    (void)inDriver;
    (void)inDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo *inClientInfo)
{
    (void)inDriver;
    (void)inClientInfo;
    return (inDeviceObjectID == kAudioLaneDeviceObjectID) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo *inClientInfo)
{
    (void)inDriver;
    (void)inClientInfo;
    return (inDeviceObjectID == kAudioLaneDeviceObjectID) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void *inChangeInfo)
{
    (void)inDriver;
    (void)inChangeInfo;
    if (inDeviceObjectID != kAudioLaneDeviceObjectID) {
        return kAudioHardwareBadObjectError;
    }

    if (inChangeAction == kAudioLaneChangeActionSampleRate) {
        pthread_mutex_lock(&gAudioLaneState.mMutex);
        Float64 newSampleRate = AudioLaneReadPendingSampleRate();
        if (AudioLaneIsSupportedSampleRate(newSampleRate)) {
            gAudioLaneState.mSampleRate = newSampleRate;
            gAudioLaneState.mAnchorSampleTime = 0.0;
            gAudioLaneState.mAnchorHostTime = mach_absolute_time();
            ++gAudioLaneState.mClockSeed;
        }
        gAudioLaneState.mPendingSampleRateBits = 0;
        pthread_mutex_unlock(&gAudioLaneState.mMutex);

        AudioObjectPropertyAddress deviceAddresses[2] = {
            { kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
            { kAudioDevicePropertyAvailableNominalSampleRates, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }
        };
        AudioObjectPropertyAddress streamAddresses[2] = {
            { kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
            { kAudioStreamPropertyPhysicalFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }
        };
        AudioLaneNotifyPropertiesChanged(kAudioLaneDeviceObjectID, 2, deviceAddresses);
        AudioLaneNotifyPropertiesChanged(kAudioLaneStreamObjectID, 2, streamAddresses);
    }

    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void *inChangeInfo)
{
    (void)inDriver;
    (void)inDeviceObjectID;
    (void)inChangeAction;
    (void)inChangeInfo;
    pthread_mutex_lock(&gAudioLaneState.mMutex);
    gAudioLaneState.mPendingSampleRateBits = 0;
    pthread_mutex_unlock(&gAudioLaneState.mMutex);
    return kAudioHardwareNoError;
}

static Boolean STDMETHODCALLTYPE AudioLaneDriver_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress)
{
    (void)inDriver;
    (void)inClientProcessID;
    if ((inAddress == NULL) || !AudioLaneObjectIsValid(inObjectID)) {
        return false;
    }

    switch (inObjectID) {
        case kAudioLanePlugInObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                case kAudioObjectPropertyClass:
                case kAudioObjectPropertyOwner:
                case kAudioObjectPropertyName:
                case kAudioObjectPropertyManufacturer:
                case kAudioObjectPropertyOwnedObjects:
                case kAudioPlugInPropertyBundleID:
                case kAudioPlugInPropertyDeviceList:
                case kAudioPlugInPropertyTranslateUIDToDevice:
                    return true;
                default:
                    return false;
            }

        case kAudioLaneDeviceObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                case kAudioObjectPropertyClass:
                case kAudioObjectPropertyOwner:
                case kAudioObjectPropertyName:
                case kAudioObjectPropertyManufacturer:
                case kAudioObjectPropertyOwnedObjects:
                case kAudioDevicePropertyDeviceUID:
                case kAudioDevicePropertyModelUID:
                case kAudioDevicePropertyTransportType:
                case kAudioDevicePropertyRelatedDevices:
                case kAudioDevicePropertyClockDomain:
                case kAudioDevicePropertyDeviceIsAlive:
                case kAudioDevicePropertyDeviceIsRunning:
                case kAudioDevicePropertyDeviceCanBeDefaultDevice:
                case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
                case kAudioDevicePropertyLatency:
                case kAudioDevicePropertyStreams:
                case kAudioObjectPropertyControlList:
                case kAudioDevicePropertySafetyOffset:
                case kAudioDevicePropertyZeroTimeStampPeriod:
                case kAudioDevicePropertyNominalSampleRate:
                case kAudioDevicePropertyAvailableNominalSampleRates:
                case kAudioDevicePropertyIsHidden:
                case kAudioDevicePropertyPreferredChannelsForStereo:
                case kAudioDevicePropertyVolumeScalar:
                case kAudioDevicePropertyMute:
                    return true;
                default:
                    return false;
            }

        case kAudioLaneStreamObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                case kAudioObjectPropertyClass:
                case kAudioObjectPropertyOwner:
                case kAudioObjectPropertyName:
                case kAudioObjectPropertyManufacturer:
                case kAudioStreamPropertyIsActive:
                case kAudioStreamPropertyDirection:
                case kAudioStreamPropertyTerminalType:
                case kAudioStreamPropertyStartingChannel:
                case kAudioStreamPropertyLatency:
                case kAudioStreamPropertyVirtualFormat:
                case kAudioStreamPropertyAvailableVirtualFormats:
                case kAudioStreamPropertyPhysicalFormat:
                case kAudioStreamPropertyAvailablePhysicalFormats:
                    return true;
                default:
                    return false;
            }

        default:
            return false;
    }
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress, Boolean *outIsSettable)
{
    (void)inDriver;
    (void)inClientProcessID;
    if ((inAddress == NULL) || (outIsSettable == NULL)) {
        return kAudioHardwareIllegalOperationError;
    }

    if (!AudioLaneObjectIsValid(inObjectID) || !AudioLaneDriver_HasProperty(inDriver, inObjectID, inClientProcessID, inAddress)) {
        return kAudioHardwareUnknownPropertyError;
    }

    *outIsSettable = false;
    if ((inObjectID == kAudioLaneDeviceObjectID) && (inAddress->mSelector == kAudioDevicePropertyNominalSampleRate)) {
        *outIsSettable = true;
    }
    if ((inObjectID == kAudioLaneDeviceObjectID) && ((inAddress->mSelector == kAudioDevicePropertyVolumeScalar) || (inAddress->mSelector == kAudioDevicePropertyMute))) {
        *outIsSettable = true;
    }
    if ((inObjectID == kAudioLaneStreamObjectID) && ((inAddress->mSelector == kAudioStreamPropertyVirtualFormat) || (inAddress->mSelector == kAudioStreamPropertyPhysicalFormat))) {
        *outIsSettable = true;
    }
    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress, UInt32 inQualifierDataSize, const void *inQualifierData, UInt32 *outDataSize)
{
    (void)inDriver;
    (void)inClientProcessID;
    (void)inQualifierDataSize;
    (void)inQualifierData;
    if ((inAddress == NULL) || (outDataSize == NULL)) {
        return kAudioHardwareIllegalOperationError;
    }
    if (!AudioLaneObjectIsValid(inObjectID) || !AudioLaneDriver_HasProperty(inDriver, inObjectID, inClientProcessID, inAddress)) {
        return kAudioHardwareUnknownPropertyError;
    }

    switch (inObjectID) {
        case kAudioLanePlugInObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                case kAudioObjectPropertyClass:
                case kAudioObjectPropertyOwner:
                    *outDataSize = sizeof(AudioClassID);
                    break;
                case kAudioObjectPropertyName:
                case kAudioObjectPropertyManufacturer:
                case kAudioPlugInPropertyBundleID:
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioObjectPropertyOwnedObjects:
                case kAudioPlugInPropertyDeviceList:
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioPlugInPropertyTranslateUIDToDevice:
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                default:
                    return kAudioHardwareUnknownPropertyError;
            }
            break;

        case kAudioLaneDeviceObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                case kAudioObjectPropertyClass:
                case kAudioObjectPropertyOwner:
                case kAudioDevicePropertyTransportType:
                case kAudioDevicePropertyClockDomain:
                case kAudioDevicePropertyDeviceIsAlive:
                case kAudioDevicePropertyDeviceIsRunning:
                case kAudioDevicePropertyDeviceCanBeDefaultDevice:
                case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
                case kAudioDevicePropertyLatency:
                case kAudioDevicePropertySafetyOffset:
                case kAudioDevicePropertyZeroTimeStampPeriod:
                case kAudioDevicePropertyIsHidden:
                case kAudioDevicePropertyMute:
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioDevicePropertyVolumeScalar:
                    *outDataSize = sizeof(Float32);
                    break;
                case kAudioObjectPropertyName:
                case kAudioObjectPropertyManufacturer:
                case kAudioDevicePropertyDeviceUID:
                case kAudioDevicePropertyModelUID:
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioObjectPropertyOwnedObjects:
                case kAudioDevicePropertyStreams:
                case kAudioDevicePropertyRelatedDevices:
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioObjectPropertyControlList:
                    *outDataSize = 0;
                    break;
                case kAudioDevicePropertyNominalSampleRate:
                    *outDataSize = sizeof(Float64);
                    break;
                case kAudioDevicePropertyAvailableNominalSampleRates:
                    *outDataSize = sizeof(AudioValueRange) * kAudioLaneSupportedRateCount;
                    break;
                case kAudioDevicePropertyPreferredChannelsForStereo:
                    *outDataSize = sizeof(UInt32) * 2;
                    break;
                default:
                    return kAudioHardwareUnknownPropertyError;
            }
            break;

        case kAudioLaneStreamObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                case kAudioObjectPropertyClass:
                case kAudioObjectPropertyOwner:
                case kAudioStreamPropertyIsActive:
                case kAudioStreamPropertyDirection:
                case kAudioStreamPropertyTerminalType:
                case kAudioStreamPropertyStartingChannel:
                case kAudioStreamPropertyLatency:
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioObjectPropertyName:
                case kAudioObjectPropertyManufacturer:
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioStreamPropertyVirtualFormat:
                case kAudioStreamPropertyPhysicalFormat:
                    *outDataSize = sizeof(AudioStreamBasicDescription);
                    break;
                case kAudioStreamPropertyAvailableVirtualFormats:
                case kAudioStreamPropertyAvailablePhysicalFormats:
                    *outDataSize = sizeof(AudioStreamRangedDescription) * kAudioLaneSupportedRateCount;
                    break;
                default:
                    return kAudioHardwareUnknownPropertyError;
            }
            break;

        default:
            return kAudioHardwareBadObjectError;
    }

    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress, UInt32 inQualifierDataSize, const void *inQualifierData, UInt32 inDataSize, UInt32 *outDataSize, void *outData)
{
    (void)inDriver;
    (void)inClientProcessID;
    if ((inAddress == NULL) || (outDataSize == NULL) || (outData == NULL)) {
        return kAudioHardwareIllegalOperationError;
    }
    if (!AudioLaneObjectIsValid(inObjectID) || !AudioLaneDriver_HasProperty(inDriver, inObjectID, inClientProcessID, inAddress)) {
        return kAudioHardwareUnknownPropertyError;
    }

    *outDataSize = 0;

    switch (inObjectID) {
        case kAudioLanePlugInObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                    if (inDataSize < sizeof(AudioClassID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioClassID *)outData) = kAudioObjectClassID;
                    *outDataSize = sizeof(AudioClassID);
                    break;
                case kAudioObjectPropertyClass:
                    if (inDataSize < sizeof(AudioClassID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioClassID *)outData) = kAudioPlugInClassID;
                    *outDataSize = sizeof(AudioClassID);
                    break;
                case kAudioObjectPropertyOwner:
                    if (inDataSize < sizeof(AudioObjectID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioObjectID *)outData) = kAudioObjectPlugInObject;
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioObjectPropertyName:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLanePlugInName, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioObjectPropertyManufacturer:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLaneManufacturerName, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioObjectPropertyOwnedObjects:
                case kAudioPlugInPropertyDeviceList:
                    if (inDataSize < sizeof(AudioObjectID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioObjectID *)outData) = kAudioLaneDeviceObjectID;
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioPlugInPropertyBundleID:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLaneBundleID, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioPlugInPropertyTranslateUIDToDevice:
                    if ((inQualifierDataSize != sizeof(CFStringRef)) || (inQualifierData == NULL) || (inDataSize < sizeof(AudioObjectID))) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioObjectID *)outData) = CFEqual(*((const CFStringRef *)inQualifierData), kAudioLaneDeviceUID) ? kAudioLaneDeviceObjectID : kAudioObjectUnknown;
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                default:
                    return kAudioHardwareUnknownPropertyError;
            }
            break;

        case kAudioLaneDeviceObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                    if (inDataSize < sizeof(AudioClassID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioClassID *)outData) = kAudioObjectClassID;
                    *outDataSize = sizeof(AudioClassID);
                    break;
                case kAudioObjectPropertyClass:
                    if (inDataSize < sizeof(AudioClassID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioClassID *)outData) = kAudioDeviceClassID;
                    *outDataSize = sizeof(AudioClassID);
                    break;
                case kAudioObjectPropertyOwner:
                    if (inDataSize < sizeof(AudioObjectID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioObjectID *)outData) = kAudioLanePlugInObjectID;
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioObjectPropertyName:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLaneDeviceName, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioObjectPropertyManufacturer:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLaneManufacturerName, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioObjectPropertyOwnedObjects:
                case kAudioDevicePropertyStreams:
                    if (!AudioLaneSelectorMatchesScope(inAddress, kAudioObjectPropertyScopeOutput)) {
                        *outDataSize = 0;
                        break;
                    }
                    if (inDataSize < sizeof(AudioObjectID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioObjectID *)outData) = kAudioLaneStreamObjectID;
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioDevicePropertyDeviceUID:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLaneDeviceUID, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioDevicePropertyModelUID:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLaneModelUID, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioDevicePropertyTransportType:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = kAudioDeviceTransportTypeVirtual;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioDevicePropertyRelatedDevices:
                    if (inDataSize < sizeof(AudioObjectID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioObjectID *)outData) = kAudioLaneDeviceObjectID;
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioDevicePropertyClockDomain:
                case kAudioDevicePropertyLatency:
                case kAudioDevicePropertySafetyOffset:
                case kAudioDevicePropertyIsHidden:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = kAudioLaneNoLatency;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioDevicePropertyZeroTimeStampPeriod:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = kAudioLaneZeroTimeStampPeriod;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioDevicePropertyDeviceIsAlive:
                case kAudioDevicePropertyDeviceCanBeDefaultDevice:
                case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = 1;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioDevicePropertyDeviceIsRunning:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    pthread_mutex_lock(&gAudioLaneState.mMutex);
                    *((UInt32 *)outData) = gAudioLaneState.mIsRunning ? 1U : 0U;
                    pthread_mutex_unlock(&gAudioLaneState.mMutex);
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioObjectPropertyControlList:
                    *outDataSize = 0;
                    break;
                case kAudioDevicePropertyNominalSampleRate:
                    if (inDataSize < sizeof(Float64)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((Float64 *)outData) = AudioLaneCurrentSampleRate();
                    *outDataSize = sizeof(Float64);
                    break;
                case kAudioDevicePropertyAvailableNominalSampleRates:
                    if (inDataSize < (sizeof(AudioValueRange) * kAudioLaneSupportedRateCount)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    for (UInt32 index = 0; index < kAudioLaneSupportedRateCount; ++index) {
                        ((AudioValueRange *)outData)[index].mMinimum = kAudioLaneSupportedSampleRates[index];
                        ((AudioValueRange *)outData)[index].mMaximum = kAudioLaneSupportedSampleRates[index];
                    }
                    *outDataSize = sizeof(AudioValueRange) * kAudioLaneSupportedRateCount;
                    break;
                case kAudioDevicePropertyPreferredChannelsForStereo:
                    if (inDataSize < (sizeof(UInt32) * 2)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    ((UInt32 *)outData)[0] = 1;
                    ((UInt32 *)outData)[1] = 2;
                    *outDataSize = sizeof(UInt32) * 2;
                    break;
                case kAudioDevicePropertyVolumeScalar:
                    if (inDataSize < sizeof(Float32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    pthread_mutex_lock(&gAudioLaneState.mMutex);
                    *((Float32 *)outData) = gAudioLaneState.mVolumeScalar;
                    pthread_mutex_unlock(&gAudioLaneState.mMutex);
                    *outDataSize = sizeof(Float32);
                    break;
                case kAudioDevicePropertyMute:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    pthread_mutex_lock(&gAudioLaneState.mMutex);
                    *((UInt32 *)outData) = gAudioLaneState.mIsMuted ? 1U : 0U;
                    pthread_mutex_unlock(&gAudioLaneState.mMutex);
                    *outDataSize = sizeof(UInt32);
                    break;
                default:
                    return kAudioHardwareUnknownPropertyError;
            }
            break;

        case kAudioLaneStreamObjectID:
            switch (inAddress->mSelector) {
                case kAudioObjectPropertyBaseClass:
                    if (inDataSize < sizeof(AudioClassID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioClassID *)outData) = kAudioObjectClassID;
                    *outDataSize = sizeof(AudioClassID);
                    break;
                case kAudioObjectPropertyClass:
                    if (inDataSize < sizeof(AudioClassID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioClassID *)outData) = kAudioStreamClassID;
                    *outDataSize = sizeof(AudioClassID);
                    break;
                case kAudioObjectPropertyOwner:
                    if (inDataSize < sizeof(AudioObjectID)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioObjectID *)outData) = kAudioLaneDeviceObjectID;
                    *outDataSize = sizeof(AudioObjectID);
                    break;
                case kAudioObjectPropertyName:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLaneStreamName, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioObjectPropertyManufacturer:
                    if (inDataSize < sizeof(CFStringRef)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    AudioLaneRetainCFObjectToData(kAudioLaneManufacturerName, outData);
                    *outDataSize = sizeof(CFStringRef);
                    break;
                case kAudioStreamPropertyIsActive:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = 1;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioStreamPropertyDirection:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = 0;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioStreamPropertyTerminalType:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = kAudioStreamTerminalTypeSpeaker;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioStreamPropertyStartingChannel:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = 1;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioStreamPropertyLatency:
                    if (inDataSize < sizeof(UInt32)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((UInt32 *)outData) = kAudioLaneNoLatency;
                    *outDataSize = sizeof(UInt32);
                    break;
                case kAudioStreamPropertyVirtualFormat:
                case kAudioStreamPropertyPhysicalFormat:
                    if (inDataSize < sizeof(AudioStreamBasicDescription)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    *((AudioStreamBasicDescription *)outData) = AudioLaneBuildStreamFormat(AudioLaneCurrentSampleRate());
                    *outDataSize = sizeof(AudioStreamBasicDescription);
                    break;
                case kAudioStreamPropertyAvailableVirtualFormats:
                case kAudioStreamPropertyAvailablePhysicalFormats:
                    if (inDataSize < (sizeof(AudioStreamRangedDescription) * kAudioLaneSupportedRateCount)) {
                        return kAudioHardwareBadPropertySizeError;
                    }
                    for (UInt32 index = 0; index < kAudioLaneSupportedRateCount; ++index) {
                        ((AudioStreamRangedDescription *)outData)[index].mFormat = AudioLaneBuildStreamFormat(kAudioLaneSupportedSampleRates[index]);
                        ((AudioStreamRangedDescription *)outData)[index].mSampleRateRange.mMinimum = kAudioLaneSupportedSampleRates[index];
                        ((AudioStreamRangedDescription *)outData)[index].mSampleRateRange.mMaximum = kAudioLaneSupportedSampleRates[index];
                    }
                    *outDataSize = sizeof(AudioStreamRangedDescription) * kAudioLaneSupportedRateCount;
                    break;
                default:
                    return kAudioHardwareUnknownPropertyError;
            }
            break;

        default:
            return kAudioHardwareBadObjectError;
    }

    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress *inAddress, UInt32 inQualifierDataSize, const void *inQualifierData, UInt32 inDataSize, const void *inData)
{
    (void)inDriver;
    (void)inClientProcessID;
    (void)inQualifierDataSize;
    (void)inQualifierData;
    if ((inAddress == NULL) || (inData == NULL)) {
        return kAudioHardwareIllegalOperationError;
    }
    if (!AudioLaneObjectIsValid(inObjectID) || !AudioLaneDriver_HasProperty(inDriver, inObjectID, inClientProcessID, inAddress)) {
        return kAudioHardwareUnknownPropertyError;
    }

    if (inObjectID == kAudioLaneDeviceObjectID) {
        if (inAddress->mSelector == kAudioDevicePropertyVolumeScalar) {
            if (inDataSize != sizeof(Float32)) {
                return kAudioHardwareBadPropertySizeError;
            }

            Float32 newVolume = *((const Float32 *)inData);
            if (newVolume < 0.0f) {
                newVolume = 0.0f;
            } else if (newVolume > 1.0f) {
                newVolume = 1.0f;
            }

            pthread_mutex_lock(&gAudioLaneState.mMutex);
            gAudioLaneState.mVolumeScalar = newVolume;
            pthread_mutex_unlock(&gAudioLaneState.mMutex);

            AudioObjectPropertyAddress addresses[3] = {
                { kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain },
                { kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, 1 },
                { kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, 2 }
            };
            AudioLaneNotifyPropertiesChanged(kAudioLaneDeviceObjectID, 3, addresses);
            return kAudioHardwareNoError;
        }

        if (inAddress->mSelector == kAudioDevicePropertyMute) {
            if (inDataSize != sizeof(UInt32)) {
                return kAudioHardwareBadPropertySizeError;
            }

            UInt32 newMute = *((const UInt32 *)inData);
            pthread_mutex_lock(&gAudioLaneState.mMutex);
            gAudioLaneState.mIsMuted = (newMute != 0U);
            pthread_mutex_unlock(&gAudioLaneState.mMutex);

            AudioObjectPropertyAddress addresses[3] = {
                { kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain },
                { kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 1 },
                { kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 2 }
            };
            AudioLaneNotifyPropertiesChanged(kAudioLaneDeviceObjectID, 3, addresses);
            return kAudioHardwareNoError;
        }

        if (inAddress->mSelector != kAudioDevicePropertyNominalSampleRate) {
            return kAudioHardwareUnknownPropertyError;
        }
        if (inDataSize != sizeof(Float64)) {
            return kAudioHardwareBadPropertySizeError;
        }

        Float64 newSampleRate = *((const Float64 *)inData);
        if (!AudioLaneIsSupportedSampleRate(newSampleRate)) {
            return kAudioHardwareIllegalOperationError;
        }

        pthread_mutex_lock(&gAudioLaneState.mMutex);
        if (gAudioLaneState.mHost == NULL) {
            gAudioLaneState.mSampleRate = newSampleRate;
            gAudioLaneState.mAnchorSampleTime = 0.0;
            gAudioLaneState.mAnchorHostTime = mach_absolute_time();
            ++gAudioLaneState.mClockSeed;
            pthread_mutex_unlock(&gAudioLaneState.mMutex);
        } else {
            AudioLaneStorePendingSampleRate(newSampleRate);
            AudioServerPlugInHostRef host = gAudioLaneState.mHost;
            CFRetain(host);
            pthread_mutex_unlock(&gAudioLaneState.mMutex);
            OSStatus status = host->RequestDeviceConfigurationChange(host, kAudioLaneDeviceObjectID, kAudioLaneChangeActionSampleRate, NULL);
            CFRelease(host);
            return status;
        }

        AudioObjectPropertyAddress deviceAddresses[2] = {
            { kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
            { kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }
        };
        AudioObjectPropertyAddress streamAddresses[2] = {
            { kAudioStreamPropertyVirtualFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
            { kAudioStreamPropertyPhysicalFormat, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }
        };
        AudioLaneNotifyPropertiesChanged(kAudioLaneDeviceObjectID, 2, deviceAddresses);
        AudioLaneNotifyPropertiesChanged(kAudioLaneStreamObjectID, 2, streamAddresses);
        return kAudioHardwareNoError;
    }

    if (inObjectID == kAudioLaneStreamObjectID) {
        if ((inAddress->mSelector != kAudioStreamPropertyVirtualFormat) && (inAddress->mSelector != kAudioStreamPropertyPhysicalFormat)) {
            return kAudioHardwareUnknownPropertyError;
        }
        if (inDataSize != sizeof(AudioStreamBasicDescription)) {
            return kAudioHardwareBadPropertySizeError;
        }

        const AudioStreamBasicDescription *newFormat = (const AudioStreamBasicDescription *)inData;
        if ((newFormat->mFormatID != kAudioFormatLinearPCM) || (newFormat->mChannelsPerFrame != kAudioLaneChannelCount) || (newFormat->mBitsPerChannel != (8 * kAudioLaneBytesPerChannel)) || !AudioLaneIsSupportedSampleRate(newFormat->mSampleRate)) {
            return kAudioHardwareIllegalOperationError;
        }

        AudioObjectPropertyAddress nominalSampleRateAddress = {
            kAudioDevicePropertyNominalSampleRate,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        return AudioLaneDriver_SetPropertyData(inDriver, kAudioLaneDeviceObjectID, inClientProcessID, &nominalSampleRateAddress, 0, NULL, sizeof(Float64), &newFormat->mSampleRate);
    }

    return kAudioHardwareUnknownPropertyError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    (void)inDriver;
    (void)inClientID;
    if (inDeviceObjectID != kAudioLaneDeviceObjectID) {
        return kAudioHardwareBadObjectError;
    }

    bool didTransition = false;
    pthread_mutex_lock(&gAudioLaneState.mMutex);
    ++gAudioLaneState.mIOClientCount;
    if (!gAudioLaneState.mIsRunning) {
        gAudioLaneState.mIsRunning = true;
        gAudioLaneState.mAnchorSampleTime = 0.0;
        gAudioLaneState.mAnchorHostTime = mach_absolute_time();
        ++gAudioLaneState.mClockSeed;
        didTransition = true;
    }
    pthread_mutex_unlock(&gAudioLaneState.mMutex);

    if (didTransition) {
        AudioObjectPropertyAddress addresses[2] = {
            { kAudioDevicePropertyDeviceIsRunning, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain },
            { kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }
        };
        AudioLaneNotifyPropertiesChanged(kAudioLaneDeviceObjectID, 2, addresses);
    }

    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID)
{
    (void)inDriver;
    (void)inClientID;
    if (inDeviceObjectID != kAudioLaneDeviceObjectID) {
        return kAudioHardwareBadObjectError;
    }

    bool didTransition = false;
    pthread_mutex_lock(&gAudioLaneState.mMutex);
    if (gAudioLaneState.mIOClientCount > 0) {
        --gAudioLaneState.mIOClientCount;
    }
    if (gAudioLaneState.mIOClientCount == 0 && gAudioLaneState.mIsRunning) {
        Float64 sampleTime = 0.0;
        UInt64 hostTime = 0;
        UInt64 seed = 0;
        pthread_mutex_unlock(&gAudioLaneState.mMutex);
        AudioLaneSnapshotClock(&sampleTime, &hostTime, &seed);
        pthread_mutex_lock(&gAudioLaneState.mMutex);
        gAudioLaneState.mAnchorSampleTime = sampleTime;
        gAudioLaneState.mAnchorHostTime = mach_absolute_time();
        gAudioLaneState.mIsRunning = false;
        ++gAudioLaneState.mClockSeed;
        didTransition = true;
    }
    pthread_mutex_unlock(&gAudioLaneState.mMutex);

    if (didTransition) {
        AudioObjectPropertyAddress address = {
            kAudioDevicePropertyDeviceIsRunning,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        AudioLaneNotifyPropertiesChanged(kAudioLaneDeviceObjectID, 1, &address);
    }

    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64 *outSampleTime, UInt64 *outHostTime, UInt64 *outSeed)
{
    (void)inDriver;
    (void)inClientID;
    if ((inDeviceObjectID != kAudioLaneDeviceObjectID) || (outSampleTime == NULL) || (outHostTime == NULL) || (outSeed == NULL)) {
        return kAudioHardwareIllegalOperationError;
    }

    AudioLaneSnapshotClock(outSampleTime, outHostTime, outSeed);
    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean *outWillDo, Boolean *outWillDoInPlace)
{
    (void)inDriver;
    (void)inClientID;
    if ((inDeviceObjectID != kAudioLaneDeviceObjectID) || (outWillDo == NULL) || (outWillDoInPlace == NULL)) {
        return kAudioHardwareIllegalOperationError;
    }

    switch (inOperationID) {
        case kAudioServerPlugInIOOperationWriteMix:
            *outWillDo = true;
            *outWillDoInPlace = true;
            break;
        default:
            *outWillDo = false;
            *outWillDoInPlace = true;
            break;
    }

    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo *inIOCycleInfo)
{
    (void)inDriver;
    (void)inClientID;
    (void)inOperationID;
    (void)inIOBufferFrameSize;
    (void)inIOCycleInfo;
    return (inDeviceObjectID == kAudioLaneDeviceObjectID) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo *inIOCycleInfo, void *ioMainBuffer, void *ioSecondaryBuffer)
{
    (void)inDriver;
    (void)inClientID;
    (void)inIOCycleInfo;
    (void)ioSecondaryBuffer;
    if ((inDeviceObjectID != kAudioLaneDeviceObjectID) || (inStreamObjectID != kAudioLaneStreamObjectID)) {
        return kAudioHardwareBadObjectError;
    }

    if ((inOperationID == kAudioServerPlugInIOOperationWriteMix) && (ioMainBuffer != NULL)) {
        memset(ioMainBuffer, 0, (size_t)inIOBufferFrameSize * kAudioLaneChannelCount * kAudioLaneBytesPerChannel);
    }
    return kAudioHardwareNoError;
}

static OSStatus STDMETHODCALLTYPE AudioLaneDriver_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo *inIOCycleInfo)
{
    (void)inDriver;
    (void)inClientID;
    (void)inOperationID;
    (void)inIOBufferFrameSize;
    (void)inIOCycleInfo;
    return (inDeviceObjectID == kAudioLaneDeviceObjectID) ? kAudioHardwareNoError : kAudioHardwareBadObjectError;
}
