// AsciiStudioApp.swift - app entry point, menus, keyboard shortcuts.

import AppKit
import SwiftUI

@main
struct AsciiStudioApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate

    var body: some Scene {
        Window("ASCII Video Studio", id: "main") {
            ContentView()
                .environment(delegate.studio)
        }
        .defaultSize(width: 1280, height: 800)
        .defaultLaunchBehavior(.presented)      // always open the window at launch
        .restorationBehavior(.disabled)
        .commands { StudioCommands(studio: delegate.studio) }
    }
}

struct StudioCommands: Commands {
    let studio: Studio

    var body: some Commands {
        CommandGroup(replacing: .newItem) {
            Button("Open…") { studio.showOpenPanel() }
                .keyboardShortcut("o")
            Button("Use Camera") { studio.openCamera() }
                .keyboardShortcut("o", modifiers: [.command, .option])
            Divider()
            Button("Export…") { studio.showExportPanel() }
                .keyboardShortcut("e")
                .disabled(!studio.canExport)
            Button("Close Video") { studio.closeSource() }
                .disabled(studio.source == nil)
        }
        CommandGroup(after: .pasteboard) {
            Divider()
            Button("Copy Frame as Text") { studio.copyFrameText() }
                .keyboardShortcut("c", modifiers: [.command, .shift])
                .disabled(studio.source == nil)
        }
        CommandMenu("Playback") {
            Button(studio.isPlaying ? "Pause" : "Play") { studio.togglePlay() }
                .keyboardShortcut(.return, modifiers: [.command])
                .disabled(studio.source == nil)
            Button("Stop") { studio.stop() }
                .keyboardShortcut(".", modifiers: [.command])
                .disabled(!studio.canSeek)
            Divider()
            Button("Next Frame") { studio.step(1) }
                .keyboardShortcut(.rightArrow, modifiers: [.command])
                .disabled(!studio.canSeek)
            Button("Previous Frame") { studio.step(-1) }
                .keyboardShortcut(.leftArrow, modifiers: [.command])
                .disabled(!studio.canSeek)
            Divider()
            Toggle("Loop", isOn: Binding(get: { studio.settings.loop },
                                         set: { studio.settings.loop = $0 }))
                .keyboardShortcut("l", modifiers: [.command])
        }
        CommandGroup(after: .sidebar) {
            Button(studio.showInspector ? "Hide Inspector" : "Show Inspector") {
                studio.showInspector.toggle()
            }
            .keyboardShortcut("i", modifiers: [.command, .option])
        }
    }
}

@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    let studio = Studio()
    private var keyMonitor: Any?

    func applicationDidFinishLaunching(_ notification: Notification) {
        // Needed when started from Terminal (outside an .app bundle).
        NSApp.setActivationPolicy(.regular)
        NSApp.activate()

        // Space / arrows / Home control playback unless a text field is being edited.
        keyMonitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { [weak self] event in
            guard let self else { return event }
            return self.handleKey(event) ? nil : event
        }

        DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) { resignTextFocus() }

        let args = CommandLine.arguments
        if args.count == 4 && args[1] == "--selftest" {
            runSelfTest(file: args[2], prefix: args[3])
        } else if args.count > 1, !args[1].hasPrefix("-") {
            studio.open(url: URL(fileURLWithPath: args[1]))
        }
    }

    func application(_ application: NSApplication, open urls: [URL]) {
        if let url = urls.first { studio.open(url: url) }
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        true
    }

    private func handleKey(_ event: NSEvent) -> Bool {
        if !event.modifierFlags.intersection([.command, .control, .option]).isEmpty { return false }
        if NSApp.keyWindow?.firstResponder is NSText { return false }   // typing in a field
        if NSApp.keyWindow?.attachedSheet != nil { return false }
        switch event.keyCode {
        case 49: studio.togglePlay()          // Space
        case 123: studio.step(-1)             // Left arrow
        case 124: studio.step(1)              // Right arrow
        case 115: studio.stop()               // Home
        default: return false
        }
        return true
    }

    // MARK: Self-test: open a file, screenshot each inspector tab, quit.

    private func runSelfTest(file: String, prefix: String) {
        studio.settings.color = true
        studio.open(url: URL(fileURLWithPath: file))
        for t in [0.2, 0.6, 1.2] {
            DispatchQueue.main.asyncAfter(deadline: .now() + t) {
                print("selftest debug t=\(t): windows=\(NSApp.windows.map { "\(type(of: $0)) visible=\($0.isVisible)" }) active=\(NSApp.isActive)")
            }
        }
        let tabs = InspectorTab.allCases
        for (i, tab) in tabs.enumerated() {
            DispatchQueue.main.asyncAfter(deadline: .now() + 1.5 + Double(i)) {
                self.studio.inspectorTab = tab
            }
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.2 + Double(i)) {
                self.snapshot(to: "\(prefix)_\(tab.rawValue.lowercased()).png")
            }
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 2.6 + Double(tabs.count)) {
            let ok = self.studio.preview != nil
            print("selftest: \(ok ? "ok" : "FAILED (no frame rendered)")")
            NSApp.terminate(nil)
        }
    }

    private func snapshot(to path: String) {
        guard let window = NSApp.windows.first(where: { $0.isVisible && $0.contentView != nil }),
              let view = window.contentView?.superview else {
            print("selftest: no visible window (\(NSApp.windows.count) windows)")
            return
        }
        window.effectiveAppearance.performAsCurrentDrawingAppearance {
            guard let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { return }
            view.cacheDisplay(in: view.bounds, to: rep)
            do {
                try rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: path))
            } catch {
                print("selftest: cannot write \(path): \(error.localizedDescription)")
            }
        }
    }
}
