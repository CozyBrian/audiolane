import Foundation

func restoreAudioIfNeeded() {
    let currentDevice = CoreAudioShared.getSystemOutputDevice()

    guard let sink = VirtualAudioSinkManager.activeSink(),
          let sinkID = VirtualAudioSinkManager.findDeviceID(for: sink),
          currentDevice == sinkID else {
        print("AudioLaneHelper: audio is clean")
        return
    }

    print("AudioLaneHelper: stuck on \(sink.displayName) — restoring...")
    let savedID = CoreAudioShared.readSavedDeviceID()
    print("AudioLaneHelper: saved device ID = \(savedID)")

    if savedID != 0 && CoreAudioShared.isDeviceConnected(savedID) {
        CoreAudioShared.setSystemOutputDevice(savedID)
        print("AudioLaneHelper: restored to \(savedID)")
        return
    }

    if let speakerID = CoreAudioShared.findBuiltInSpeaker() {
        CoreAudioShared.setSystemOutputDevice(speakerID)
        print("AudioLaneHelper: restored to built-in speakers \(speakerID)")
        return
    }

    print("AudioLaneHelper: could not restore")
}

restoreAudioIfNeeded()
exit(0)
