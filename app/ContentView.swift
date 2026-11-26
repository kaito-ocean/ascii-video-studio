// ContentView.swift - main window: preview, toolbar, transport bar, inspector.

import AppKit
import SwiftUI

struct ContentView: View {
    @Environment(Studio.self) private var studio
    @State private var dropTargeted = false

    var body: some View {
        @Bindable var studio = studio
        ZStack {
            if studio.source != nil, let image = studio.preview {
                PreviewView(image: image, background: studio.settings.backgroundColor.color)
                    .padding(16)
                    .contentShape(Rectangle())
                    .onTapGesture { resignTextFocus() }
            } else if studio.isOpening {
                ProgressView("Opening…")
            } else {
                EmptyStateView()
            }
            if dropTargeted {
                RoundedRectangle(cornerRadius: 12)
                    .strokeBorder(Color.accentColor, style: StrokeStyle(lineWidth: 3, dash: [10, 6]))
                    .padding(12)
                    .allowsHitTesting(false)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .background(Color(nsColor: .underPageBackgroundColor))
        .safeAreaInset(edge: .bottom, spacing: 0) {
            if studio.source != nil { TransportBar() }
        }
        .dropDestination(for: URL.self) { urls, _ in
            guard let url = urls.first else { return false }
            if ["ttf", "otf", "ttc"].contains(url.pathExtension.lowercased()) {
                studio.addFont(url: url)
            } else {
                studio.open(url: url)
            }
            return true
        } isTargeted: { dropTargeted = $0 }
        .navigationTitle(studio.source?.filename ?? "ASCII Video Studio")
        .navigationSubtitle(subtitle)
        .toolbar { toolbarContent }
        .inspector(isPresented: $studio.showInspector) {
            InspectorView()
                .inspectorColumnWidth(min: 300, ideal: 340, max: 440)
        }
        .sheet(isPresented: $studio.export.isPresented) { ExportSheet() }
        .alert(item: $studio.alert) { info in
            Alert(title: Text(info.title), message: Text(info.message))
        }
        .frame(minWidth: 860, minHeight: 560)
        .onAppear { DispatchQueue.main.async { resignTextFocus() } }
    }

    private var subtitle: String {
        guard let s = studio.source else { return "" }
        if s.isLive { return "\(s.width) × \(s.height) · \(String(format: "%.0f", s.fps)) fps · Live" }
        var parts = ["\(s.width) × \(s.height)",
                     String(format: "%g fps", (s.fps * 100).rounded() / 100),
                     formatTime(s.duration, hundredths: false),
                     s.codec.uppercased()]
        if s.hasAudio { parts.append("Audio") }
        return parts.joined(separator: " · ")
    }

    @ToolbarContentBuilder
    private var toolbarContent: some ToolbarContent {
        ToolbarItemGroup(placement: .navigation) {
            Button { studio.showOpenPanel() } label: {
                Label("Open", systemImage: "folder")
            }
            .help("Open a video or image (⌘O)")
            Button { studio.openCamera() } label: {
                Label("Camera", systemImage: "web.camera")
            }
            .help("Use the camera as live input")
        }
        ToolbarItemGroup(placement: .primaryAction) {
            Button { studio.copyFrameText() } label: {
                Label("Copy Frame as Text", systemImage: "doc.on.doc")
            }
            .disabled(studio.source == nil)
            .help("Copy the current frame as text (⇧⌘C)")
            Button { studio.showExportPanel() } label: {
                Label("Export", systemImage: "square.and.arrow.up")
            }
            .disabled(!studio.canExport)
            .help("Export as \(studio.settings.exportKind.title) (⌘E)")
            Button { studio.showInspector.toggle() } label: {
                Label("Inspector", systemImage: "sidebar.trailing")
            }
            .help("Show or hide the inspector")
        }
    }
}

/// Takes keyboard focus away from text fields so Space and arrows control playback.
@MainActor
func resignTextFocus() {
    NSApp.keyWindow?.makeFirstResponder(nil)
}

struct EmptyStateView: View {
    @Environment(Studio.self) private var studio

    var body: some View {
        ContentUnavailableView {
            Label("Drop a Video Here", systemImage: "film.stack")
        } description: {
            Text("Drag in a video or image, or open one to turn it into ASCII art.")
        } actions: {
            HStack {
                Button("Open…") { studio.showOpenPanel() }
                    .buttonStyle(.borderedProminent)
                    .keyboardShortcut(.defaultAction)
                Button("Use Camera") { studio.openCamera() }
            }
            .controlSize(.large)
        }
    }
}

/// Shows the rendered frame in a CALayer: cheap to update 30–60 times a second.
struct PreviewView: NSViewRepresentable {
    var image: CGImage
    var background: Color

    func makeNSView(context: Context) -> NSView {
        let view = NSView()
        view.wantsLayer = true
        let layer = CALayer()
        layer.contentsGravity = .resizeAspect
        layer.magnificationFilter = .linear
        layer.minificationFilter = .trilinear
        layer.cornerRadius = 6
        layer.masksToBounds = true
        view.layer = layer
        return view
    }

    func updateNSView(_ view: NSView, context: Context) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)   // no fade between frames
        view.layer?.contents = image
        view.layer?.backgroundColor = NSColor(background).cgColor
        CATransaction.commit()
    }
}

struct TransportBar: View {
    @Environment(Studio.self) private var studio
    @State private var scrubbing: Double?

    var body: some View {
        @Bindable var studio = studio
        let source = studio.source
        let duration = max(source?.duration ?? 0, 0.001)

        VStack(spacing: 6) {
            HStack(spacing: 10) {
                Text(formatTime(scrubbing ?? studio.currentTime))
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
                    .frame(width: 70, alignment: .trailing)
                Slider(value: Binding(get: { scrubbing ?? studio.currentTime },
                                      set: { scrubbing = $0; studio.seek(to: $0) }),
                       in: 0...duration) { editing in
                    if !editing { scrubbing = nil }
                }
                .disabled(!studio.canSeek)
                .controlSize(.small)
                Text(source?.isLive == true ? "LIVE" : formatTime(duration))
                    .monospacedDigit()
                    .foregroundStyle(source?.isLive == true ? Color.red : .secondary)
                    .frame(width: 70, alignment: .leading)
            }
            HStack(spacing: 18) {
                Toggle(isOn: $studio.settings.loop) {
                    Image(systemName: "repeat")
                }
                .toggleStyle(.button)
                .buttonStyle(.borderless)
                .help("Loop")
                .disabled(source?.isLive == true)

                Spacer()

                Button { studio.step(-1) } label: { Image(systemName: "backward.frame.fill") }
                    .help("Previous frame (←)")
                    .disabled(!studio.canSeek)
                Button { studio.togglePlay() } label: {
                    Image(systemName: studio.isPlaying ? "pause.fill" : "play.fill")
                        .font(.title2)
                        .frame(width: 28)
                }
                .help("Play / Pause (Space)")
                Button { studio.step(1) } label: { Image(systemName: "forward.frame.fill") }
                    .help("Next frame (→)")
                    .disabled(!studio.canSeek)
                Button { studio.stop() } label: { Image(systemName: "stop.fill") }
                    .help("Stop")
                    .disabled(!studio.canSeek)

                Spacer()

                Text(frameText)
                    .monospacedDigit()
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .frame(width: 150, alignment: .trailing)
            }
            .buttonStyle(.borderless)
            .font(.title3)
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
        .background(.bar)
        .overlay(alignment: .top) { Divider() }
    }

    private var frameText: String {
        guard let s = studio.source else { return "" }
        if s.isLive || s.frameCount <= 0 { return "Frame \(studio.frameIndex + 1)" }
        return "Frame \(studio.frameIndex + 1) of \(s.frameCount)"
    }
}
