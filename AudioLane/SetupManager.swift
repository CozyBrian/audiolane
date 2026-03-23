import Foundation
import CoreAudio
import AppKit
import Combine

enum SetupState: Equatable {
    case checking
    case ready
    case installing
    case failed(String)
}

enum SetupInstallPath {
    case bundledDriver
    case blackHole
}

@MainActor
class SetupManager: NSObject, ObservableObject {
    static let shared = SetupManager()
    @Published var state: SetupState = .checking
    @Published var logLines: [LogLine] = []
    @Published private(set) var installPath: SetupInstallPath?
    private var pollingTimer: Timer?
    private var pollingStartedAt: Date?

    struct LogLine: Identifiable {
        let id = UUID()
        let text: String
        let type: LineType
        enum LineType { case info, success, error, muted }
    }

    override init() {
        super.init()
        Task { await checkSetup() }
    }

    func checkSetup() async {
        state = .checking
        try? await Task.sleep(nanoseconds: 500_000_000)
        if activeSink() != nil {
            state = .ready
        } else {
            await startInstall()
        }
    }

    // MARK: - Auto Install

    func startInstall() async {
        pollingTimer?.invalidate()
        pollingStartedAt = nil
        logLines = []
        state = .installing
        if let bundledDriverURL = VirtualAudioSinkManager.bundledDriverURL() {
            if isAdHocSignedBundle(at: bundledDriverURL) {
                log("This build's bundled driver is ad-hoc signed, so macOS will not load it as a HAL plugin.", .error)
                log("Falling back to the BlackHole installer for local development.", .info)
            } else {
            installPath = .bundledDriver
            log("Installing AudioLane audio driver...", .info)
            log("Please enter your password when prompted.", .info)
            let success = await installBundledDriver(from: bundledDriverURL)
            if success {
                log("AudioLane driver installed successfully", .success)
                startPolling()
            } else {
                state = .failed("Could not install the AudioLane audio driver.")
            }
            return
            }
        }

        installPath = .blackHole
        log("Opening Terminal to install BlackHole...", .info)
        log("Please enter your password when Terminal asks.", .info)
        
        let brewPath = getBrewPath() ?? "/opt/homebrew/bin/brew"
        let command: String
        
        if isHomebrewInstalled() {
            command = "\(brewPath) install blackhole-2ch && echo '✅ BlackHole installed successfully'"
        } else {
            command = "/bin/bash -c \"$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)\" && \(brewPath) install blackhole-2ch && echo '✅ Done'"
        }
        
        openTerminalWithCommand(command)
        
        // Start polling — auto-detect when BlackHole appears
        log("Waiting for installation to complete...", .info)
        log("Keep the Terminal window open until it finishes.", .muted)
        startPolling()
    }

    private func installBundledDriver(from url: URL) async -> Bool {
        let destination = "/Library/Audio/Plug-Ins/HAL/AudioLaneDriver.driver"
        let escapedSource = url.path.replacingOccurrences(of: "\"", with: "\\\"")
        let command = "rm -rf \"\(destination)\" && cp -R \"\(escapedSource)\" \"\(destination)\" && killall -9 coreaudiod"

        return await runInstaller(command: command)
    }

    private func openTerminalWithCommand(_ command: String) {
        // Method 1 — Launch Terminal via NSWorkspace then send command
        let terminalURL = URL(fileURLWithPath: "/System/Applications/Utilities/Terminal.app")
        
        NSWorkspace.shared.openApplication(
            at: terminalURL,
            configuration: NSWorkspace.OpenConfiguration()
        ) { [weak self] _, error in
            if let error = error {
                print("❌ Could not open Terminal: \(error)")
                DispatchQueue.main.async {
                    self?.fallbackToCopyCommand(command)
                }
                return
            }
            
            // Wait for Terminal to launch then send the command
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
                let script = """
                tell application "Terminal"
                    activate
                    do script "\(command)"
                end tell
                """
                var error: NSDictionary?
                NSAppleScript(source: script)?.executeAndReturnError(&error)
                if let error = error {
                    print("❌ AppleScript after launch: \(error)")
                    self?.fallbackToCopyCommand(command)
                }
            }
        }
    }

    private func fallbackToCopyCommand(_ command: String) {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(command, forType: .string)
        
        DispatchQueue.main.async {
            self.log("Command copied to clipboard ✓", .success)
            self.log("Open Terminal and paste with Cmd+V", .info)
            self.log("AudioLane will detect completion automatically.", .muted)
        }
    }

    // MARK: - Process Runner

    private func runInstaller(command: String) async -> Bool {
        print("🚀 Running: \(command)")
        
        return await withCheckedContinuation { continuation in
            var resumed = false
            
            DispatchQueue.global(qos: .userInitiated).async {
                let task = Process()
                task.launchPath = "/usr/bin/osascript"
                let escapedCommand = self.appleScriptEscaped(command)
                task.arguments = ["-e", "do shell script \"\(escapedCommand)\" with administrator privileges"]
                
                let pipe = Pipe()
                let errorPipe = Pipe()
                task.standardOutput = pipe
                task.standardError = errorPipe
                
                task.terminationHandler = { process in
                    let outputData = pipe.fileHandleForReading.readDataToEndOfFile()
                    let errorData = errorPipe.fileHandleForReading.readDataToEndOfFile()
                    let output = String(data: outputData, encoding: .utf8) ?? ""
                    let errorOutput = String(data: errorData, encoding: .utf8) ?? ""
                    
                    print("✅ Exit code: \(process.terminationStatus)")
                    print("📤 Output: \(output)")
                    print("📤 Error: \(errorOutput)")
                    
                    DispatchQueue.main.async {
                        guard !resumed else { return }
                        resumed = true
                        
                        if process.terminationStatus == 0 {
                            if !output.isEmpty {
                                output.components(separatedBy: "\n")
                                    .filter { !$0.isEmpty }
                                    .suffix(5)
                                    .forEach { self.log($0, .muted) }
                            }
                            continuation.resume(returning: true)
                        } else {
                            let normalizedError = errorOutput.lowercased()
                            if normalizedError.contains("cancelled") || normalizedError.contains("canceled") {
                                self.log("Installation cancelled — click Try Again when ready", .error)
                            } else if normalizedError.contains("password") || normalizedError.contains("administrator user name or password was incorrect") || normalizedError.contains("-60005") {
                                self.log("Incorrect password — please try again", .error)
                            } else {
                                self.log("Error: \(errorOutput)", .error)
                            }
                            continuation.resume(returning: false)
                        }
                    }
                }
                
                do {
                    try task.run()
                    print("🚀 osascript launched — waiting...")
                } catch {
                    print("❌ Failed to launch osascript: \(error)")
                    DispatchQueue.main.async {
                        guard !resumed else { return }
                        resumed = true
                        self.log("Failed to launch installer: \(error.localizedDescription)", .error)
                        continuation.resume(returning: false)
                    }
                }
            }
            
            // Timeout after 3 minutes
            DispatchQueue.main.asyncAfter(deadline: .now() + 180) {
                guard !resumed else { return }
                print("⏰ Timed out")
                resumed = true
                continuation.resume(returning: false)
            }
        }
    }

    // MARK: - Helpers

    private func isHomebrewInstalled() -> Bool {
        return getBrewPath() != nil
    }

    private func getBrewPath() -> String? {
        let paths = ["/opt/homebrew/bin/brew", "/usr/local/bin/brew"]
        return paths.first { FileManager.default.fileExists(atPath: $0) }
    }

    nonisolated private func appleScriptEscaped(_ string: String) -> String {
        string
            .replacingOccurrences(of: "\\", with: "\\\\")
            .replacingOccurrences(of: "\"", with: "\\\"")
    }
    
    func activeSink() -> VirtualAudioSinkDescriptor? {
        VirtualAudioSinkManager.activeSink()
    }

    private func log(_ text: String, _ type: LogLine.LineType) {
        logLines.append(LogLine(text: text, type: type))
    }

    func startPolling() {
        pollingTimer?.invalidate()
        pollingStartedAt = Date()
        pollingTimer = Timer.scheduledTimer(withTimeInterval: 3.0, repeats: true) { [weak self] _ in
            guard let self else { return }
            Task { @MainActor in
                if self.activeSink() != nil {
                    self.pollingTimer?.invalidate()
                    self.pollingStartedAt = nil
                    self.state = .ready
                    await AudioRoutingEngine.shared.start()
                    AudioMonitor.shared.startMonitoring()
                    return
                }

                if self.installPath == .bundledDriver,
                   let pollingStartedAt = self.pollingStartedAt,
                   Date().timeIntervalSince(pollingStartedAt) >= 30 {
                    self.pollingTimer?.invalidate()
                    self.pollingStartedAt = nil
                    self.log(self.bundledDriverLoadFailureMessage(), .error)
                    self.state = .failed(self.bundledDriverLoadFailureMessage())
                }
            }
        }
    }

    private func bundledDriverLoadFailureMessage() -> String {
        guard let url = VirtualAudioSinkManager.installedDriverURL(for: VirtualAudioSinkManager.audioLane),
              FileManager.default.fileExists(atPath: url.path) else {
            return "AudioLane copied the driver, but macOS still hasn't registered the virtual device."
        }

        if isAdHocSignedBundle(at: url) {
            return "AudioLane copied the driver, but macOS rejected it because this build is ad-hoc signed. Sign the app and driver with an Apple Development or Developer ID certificate, or install BlackHole instead."
        }

        return "AudioLane copied the driver, but macOS didn't load the virtual device. Try restarting your Mac, then install BlackHole if the problem continues."
    }

    private func isAdHocSignedBundle(at url: URL) -> Bool {
        let task = Process()
        let outputPipe = Pipe()
        let errorPipe = Pipe()

        task.executableURL = URL(fileURLWithPath: "/usr/bin/codesign")
        task.arguments = ["-dv", url.path]
        task.standardOutput = outputPipe
        task.standardError = errorPipe

        do {
            try task.run()
            task.waitUntilExit()
        } catch {
            return false
        }

        let outputData = outputPipe.fileHandleForReading.readDataToEndOfFile()
        let errorData = errorPipe.fileHandleForReading.readDataToEndOfFile()
        let output = String(data: outputData, encoding: .utf8) ?? ""
        let errorOutput = String(data: errorData, encoding: .utf8) ?? ""
        let combinedOutput = output + errorOutput

        return combinedOutput.localizedCaseInsensitiveContains("Signature=adhoc")
    }
}
