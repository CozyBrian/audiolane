import CoreAudio
import Foundation

struct VirtualAudioSinkDescriptor: Equatable {
    let identifier: String
    let displayName: String
    let nameMatchers: [String]
    let driverBundleName: String?

    func matches(deviceName: String) -> Bool {
        nameMatchers.contains { matcher in
            deviceName.hasPrefix(matcher) || deviceName.contains(matcher)
        }
    }
}

enum VirtualAudioSinkManager {
    static let blackHole = VirtualAudioSinkDescriptor(
        identifier: "blackhole",
        displayName: "BlackHole",
        nameMatchers: ["BlackHole"],
        driverBundleName: nil
    )

    static let audioLane = VirtualAudioSinkDescriptor(
        identifier: "audiolane-driver",
        displayName: "AudioLane Virtual Device",
        nameMatchers: ["AudioLane Virtual Device", "AudioLane"],
        driverBundleName: "AudioLaneDriver.driver"
    )

    static let preferredSinks = [blackHole, audioLane]

    static func activeSink() -> VirtualAudioSinkDescriptor? {
        preferredSinks.first { sink in
            isInstalled(sink)
        }
    }

    static func isInstalled(_ sink: VirtualAudioSinkDescriptor) -> Bool {
        findDeviceID(for: sink) != nil
    }

    static func findDeviceID(for sink: VirtualAudioSinkDescriptor) -> AudioDeviceID? {
        CoreAudioShared.findDeviceID(matching: sink.nameMatchers)
    }

    static func hiddenDeviceMatchers() -> [String] {
        preferredSinks.flatMap(\.nameMatchers)
    }

    static func bundledDriverURL() -> URL? {
        Bundle.main.url(forResource: "AudioLaneDriver", withExtension: "driver")
    }

    static func installedDriverURL(for sink: VirtualAudioSinkDescriptor) -> URL? {
        guard let driverBundleName = sink.driverBundleName else { return nil }
        return URL(fileURLWithPath: "/Library/Audio/Plug-Ins/HAL").appendingPathComponent(driverBundleName)
    }
}

enum CoreAudioShared {
    static func getSystemOutputDevice() -> AudioDeviceID {
        var deviceID = AudioDeviceID(0)
        var dataSize = UInt32(MemoryLayout<AudioDeviceID>.size)
        var propertyAddress = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultOutputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )

        AudioObjectGetPropertyData(
            AudioObjectID(kAudioObjectSystemObject),
            &propertyAddress,
            0,
            nil,
            &dataSize,
            &deviceID
        )

        return deviceID
    }

    static func setSystemOutputDevice(_ deviceID: AudioDeviceID) {
        var id = deviceID
        var propertyAddress = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDefaultOutputDevice,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )

        AudioObjectSetPropertyData(
            AudioObjectID(kAudioObjectSystemObject),
            &propertyAddress,
            0,
            nil,
            UInt32(MemoryLayout<AudioDeviceID>.size),
            &id
        )
    }

    static func getAllDeviceIDs() -> [AudioDeviceID] {
        var propertyAddress = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )

        var dataSize: UInt32 = 0
        AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject), &propertyAddress, 0, nil, &dataSize)

        let count = Int(dataSize) / MemoryLayout<AudioDeviceID>.size
        var deviceIDs = [AudioDeviceID](repeating: 0, count: count)
        AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &propertyAddress, 0, nil, &dataSize, &deviceIDs)
        return deviceIDs
    }

    static func getDeviceName(_ deviceID: AudioDeviceID) -> String {
        var nameRef: CFString = "" as CFString
        var nameSize = UInt32(MemoryLayout<CFString>.size)
        var nameAddress = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyDeviceNameCFString,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )

        AudioObjectGetPropertyData(deviceID, &nameAddress, 0, nil, &nameSize, &nameRef)
        return nameRef as String
    }

    static func findDeviceID(matching substrings: [String]) -> AudioDeviceID? {
        getAllDeviceIDs().first { deviceID in
            let name = getDeviceName(deviceID)
            return substrings.contains { matcher in
                name.hasPrefix(matcher) || name.contains(matcher)
            }
        }
    }

    static func isDeviceConnected(_ deviceID: AudioDeviceID) -> Bool {
        getAllDeviceIDs().contains(deviceID)
    }

    static func hasOutputChannels(_ deviceID: AudioDeviceID) -> Bool {
        var propertyAddress = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyStreamConfiguration,
            mScope: kAudioDevicePropertyScopeOutput,
            mElement: kAudioObjectPropertyElementMain
        )

        var dataSize: UInt32 = 0
        AudioObjectGetPropertyDataSize(deviceID, &propertyAddress, 0, nil, &dataSize)
        guard dataSize > 0 else { return false }

        let bufferList = UnsafeMutablePointer<AudioBufferList>.allocate(capacity: Int(dataSize))
        defer { bufferList.deallocate() }

        AudioObjectGetPropertyData(deviceID, &propertyAddress, 0, nil, &dataSize, bufferList)
        let buffers = UnsafeMutableAudioBufferListPointer(bufferList)
        return buffers.contains { $0.mNumberChannels > 0 }
    }

    static func findBuiltInSpeaker() -> AudioDeviceID? {
        getAllDeviceIDs().first { deviceID in
            let name = getDeviceName(deviceID)
            let isSpeaker = name.contains("Speakers") && !name.contains("Microphone")
            return isSpeaker && hasOutputChannels(deviceID)
        }
    }

    static func findDefaultSpeaker() -> AudioDeviceID {
        if let speakerID = getAllDeviceIDs().first(where: { deviceID in
            let name = getDeviceName(deviceID)
            return name.contains("MacBook") || name.contains("Built-in") || name.contains("Speakers")
        }) {
            return speakerID
        }

        return getSystemOutputDevice()
    }

    static func sharedDeviceFilePath() -> String {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first!
        let folder = dir.appendingPathComponent("AudioLane")

        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        } catch {
            print("❌ Failed to create folder: \(error)")
        }

        return folder.appendingPathComponent("lastdevice").path
    }

    static func saveSavedDeviceID(_ deviceID: AudioDeviceID) {
        let path = sharedDeviceFilePath()
        do {
            try "\(deviceID)".write(toFile: path, atomically: true, encoding: .utf8)
        } catch {
            print("❌ Failed to save device ID: \(error)")
        }
    }

    static func readSavedDeviceID() -> AudioDeviceID {
        let path = sharedDeviceFilePath()
        guard let value = try? String(contentsOfFile: path, encoding: .utf8),
              let id = UInt32(value.trimmingCharacters(in: .whitespacesAndNewlines)) else {
            return 0
        }

        return AudioDeviceID(id)
    }
}
