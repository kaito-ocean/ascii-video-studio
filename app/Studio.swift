// Studio.swift - the app's state, shared by all views. UI actions call into
// Engine (preview) and the C export job.

import AppKit
import Observation
import SwiftUI
import UniformTypeIdentifiers

@MainActor
@Observable
final class Studio {
    // Source
    var source: SourceInfo?
    var preview: CGImage?
    var currentTime = 0.0
    var frameIndex: Int64 = 0
    var isPlaying = false
    var isOpening = false
    var cellSize = (width: 0, height: 0)

    // Settings (saved on every change)
    var settings = StudioSettings.load() {
        didSet { settingsChanged(from: oldValue) }
    }
    private(set) var validCharset: String
    var fonts: [FontOption] = []

    // UI
    var alert: AlertInfo?
    var showInspector = true
    var inspectorTab = InspectorTab.ascii

    // Export
    var export = ExportState()
    private var exportJob: OpaquePointer?
    private var exportTimer: Timer?

    let engine = Engine()

    init() {
        validCharset = "@%#*+=-:. "
        if StudioSettings.isValidCharset(settings.charset) { validCharset = settings.charset }
        reloadFonts()
        engine.onUpdate = { [weak self] update in self?.apply(update) }
        engine.setLoop(settings.loop)
        pushLook()
    }

    // MARK: Fonts

    func reloadFonts() {
        var list = FontLibrary.bundled()
        list.append(FontLibrary.systemMono)
        for path in settings.customFontPaths where FileManager.default.fileExists(atPath: path) {
            let name = URL(fileURLWithPath: path).deletingPathExtension().lastPathComponent
            list.append(FontOption(id: "file:\(path)", name: name, spec: path))
        }
        let known = Set(list.map(\.name))
        list += FontLibrary.installed().filter { !known.contains($0.name) }
        fonts = list
        if !fonts.contains(where: { $0.id == settings.fontID }) {
            settings.fontID = fonts.first?.id ?? FontLibrary.systemMono.id
        }
    }

    var currentFont: FontOption {
        fonts.first { $0.id == settings.fontID } ?? FontLibrary.systemMono
    }

    func addFont(url: URL) {
        let path = url.path
        if !settings.customFontPaths.contains(path) { settings.customFontPaths.append(path) }
        reloadFonts()
        settings.fontID = "file:\(path)"
    }

    // MARK: Settings → engine

    private func settingsChanged(from old: StudioSettings) {
        guard settings != old else { return }
        settings.save()
        if StudioSettings.isValidCharset(settings.charset) { validCharset = settings.charset }
        if settings.loop != old.loop { engine.setLoop(settings.loop) }
        pushLook()
    }

    var charsetIsValid: Bool { StudioSettings.isValidCharset(settings.charset) }

    private func pushLook() {
        let look = Look(settings: settings.asciiSettings(validCharset: validCharset),
                        style: settings.renderStyle,
                        fontSpec: currentFont.spec,
                        fontSize: settings.fontSize,
                        lockAspect: settings.lockAspect)
        engine.setLook(look) { [weak self] error in
            if let error { self?.alert = AlertInfo(title: "Cannot load font", message: error) }
        }
    }

    private func apply(_ u: EngineUpdate) {
        if let image = u.image { preview = image }
        currentTime = u.time
        frameIndex = u.frameIndex
        isPlaying = u.isPlaying
        cellSize = (u.cellWidth, u.cellHeight)
        // The engine computes rows when the aspect ratio is locked.
        if settings.lockAspect && u.rows > 0 && u.rows != settings.rows {
            settings.rows = u.rows
        }
    }

    // MARK: Sources

    func open(url: URL) {
        isOpening = true
        engine.open(path: url.path) { [weak self] result in self?.opened(result) }
    }

    func openCamera() {
        isOpening = true
        engine.openCamera { [weak self] result in self?.opened(result) }
    }

    private func opened(_ result: Result<SourceInfo, EngineError>) {
        isOpening = false
        switch result {
        case .success(let info):
            source = info
            pushLook()
            if info.isLive || info.frameCount > 1 { engine.setPlaying(true) }
            if !info.isLive { NSDocumentController.shared.noteNewRecentDocumentURL(URL(fileURLWithPath: info.path)) }
        case .failure(let error):
            alert = AlertInfo(title: "Cannot open file", message: error.message)
        }
    }

    func showOpenPanel() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.movie, .video, .image, .gif]
        panel.allowsMultipleSelection = false
        panel.message = "Choose a video or image to convert to ASCII"
        if panel.runModal() == .OK, let url = panel.url { open(url: url) }
    }

    func showFontPanel() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.font]
        panel.message = "Choose a TrueType or OpenType font"
        if panel.runModal() == .OK, let url = panel.url { addFont(url: url) }
    }

    func closeSource() {
        engine.close()
        source = nil
        preview = nil
        isPlaying = false
    }

    // MARK: Playback

    var canSeek: Bool { source.map { !$0.isLive && $0.duration > 0 } ?? false }

    func togglePlay() {
        guard let source else { return }
        if !isPlaying && !source.isLive { engine.playFromStartIfAtEnd(duration: source.duration) }
        engine.setPlaying(!isPlaying)
    }

    func stop() {
        guard canSeek else { return }
        engine.setPlaying(false)
        engine.seek(to: 0)
    }

    func step(_ direction: Int) {
        guard canSeek else { return }
        engine.step(direction)
    }

    func seek(to t: Double) {
        guard canSeek else { return }
        currentTime = t
        engine.seek(to: t)
    }

    func copyFrameText() {
        engine.copyFrameText { text in
            guard let text else { return }
            NSPasteboard.general.clearContents()
            NSPasteboard.general.setString(text, forType: .string)
        }
    }

    // MARK: Export

    var exportPixelSize: (width: Int, height: Int) {
        let w = settings.columns * cellSize.width, h = settings.rows * cellSize.height
        switch settings.exportKind {
        case .mp4:
            var ow: Int32 = 0, oh: Int32 = 0
            export_mp4_size(Int32(w), Int32(h), Int32(StudioSettings.resolutions[settings.resolution]), &ow, &oh)
            return (Int(ow), Int(oh))
        case .gif:
            if settings.gifMaxWidth > 0 && w > settings.gifMaxWidth {
                return (settings.gifMaxWidth, Int((Double(h) * Double(settings.gifMaxWidth) / Double(w)).rounded()))
            }
            return (w, h)
        default:
            return (w, h)
        }
    }

    var canExport: Bool { source.map { !$0.isLive } ?? false && !export.isRunning }

    func showExportPanel() {
        guard canExport, let source else { return }
        let stem = URL(fileURLWithPath: source.path).deletingPathExtension().lastPathComponent
        let panel = NSSavePanel()
        panel.canCreateDirectories = true
        switch settings.exportKind {
        case .mp4:
            panel.allowedContentTypes = [.mpeg4Movie]
            panel.nameFieldStringValue = "\(stem) ASCII.mp4"
        case .gif:
            panel.allowedContentTypes = [.gif]
            panel.nameFieldStringValue = "\(stem) ASCII.gif"
        case .textFrames:
            panel.nameFieldStringValue = "\(stem) ASCII Frames"
            panel.message = "A folder with one .txt file per frame will be created."
        case .terminal:
            panel.allowedContentTypes = [.shellScript]
            panel.nameFieldStringValue = "\(stem) ASCII.sh"
        }
        panel.title = "Export \(settings.exportKind.title)"
        if panel.runModal() == .OK, let url = panel.url { startExport(to: url, source: source) }
    }

    func startExport(to chosenURL: URL, source: SourceInfo) {
        // The file extension always matches the format.
        let ext = ["mp4", "gif", "", "sh"][settings.exportKind.rawValue]
        var url = chosenURL
        if !ext.isEmpty && url.pathExtension.lowercased() != ext { url.appendPathExtension(ext) }

        if exportJob == nil { exportJob = export_job_create() }
        guard let job = exportJob else { return }

        var o = ExportOptions()
        export_options_init(&o)
        let formats = [EXPORT_MP4, EXPORT_GIF, EXPORT_TXT_FRAMES, EXPORT_TERMINAL]
        o.format = formats[settings.exportKind.rawValue]
        export_options_set_paths(&o, source.path, url.path, currentFont.spec)
        o.ascii = settings.asciiSettings(validCharset: validCharset)
        o.style = settings.renderStyle
        o.font_size = Int32(settings.fontSize)
        o.encoder = settings.useX264 ? ENCODER_X264 : ENCODER_VIDEOTOOLBOX
        o.quality = Float(settings.quality)
        o.audio = settings.includeAudio
        o.target_height = Int32(StudioSettings.resolutions[settings.resolution])
        o.gif_max_fps = Int32(settings.gifFPS)
        o.gif_max_width = Int32(settings.gifMaxWidth)

        guard export_job_start(job, &o) else {
            alert = AlertInfo(title: "Export failed", message: String(cString: export_job_message(job)))
            return
        }
        export = ExportState(isRunning: true, isPresented: true, outputURL: url, startedAt: Date())
        // .common modes: keeps polling while a sheet is shown or a control is dragged.
        let timer = Timer(timeInterval: 0.1, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.pollExport() }
        }
        RunLoop.main.add(timer, forMode: .common)
        exportTimer = timer
    }

    private func pollExport() {
        guard let job = exportJob else { return }
        export.framesDone = export_job_frames_done(job)
        export.framesTotal = max(export_job_frames_total(job), 1)
        if export_job_running(job) { return }
        exportTimer?.invalidate()
        exportTimer = nil
        export.isRunning = false
        export.resultMessage = String(cString: export_job_message(job))
        let result = export_job_result(job)
        export.succeeded = result == EXPORT_RESULT_OK
        export.cancelled = result == EXPORT_RESULT_CANCELLED
    }

    func cancelExport() {
        if let job = exportJob { export_job_cancel(job) }
    }

    func revealExport() {
        if let url = export.outputURL { NSWorkspace.shared.activateFileViewerSelecting([url]) }
    }
}

struct AlertInfo: Identifiable {
    let id = UUID()
    var title: String
    var message: String
}

enum InspectorTab: String, CaseIterable, Identifiable {
    case ascii = "ASCII", effects = "Effects", style = "Style", export = "Export"
    var id: String { rawValue }
}

struct ExportState {
    var isRunning = false
    var isPresented = false
    var outputURL: URL?
    var startedAt = Date()
    var framesDone: Int64 = 0
    var framesTotal: Int64 = 1
    var resultMessage = ""
    var succeeded = false
    var cancelled = false

    var fraction: Double { min(Double(framesDone) / Double(max(framesTotal, 1)), 1) }

    var remaining: TimeInterval? {
        let f = fraction
        guard f > 0.02 else { return nil }
        let elapsed = Date().timeIntervalSince(startedAt)
        return elapsed / f - elapsed
    }
}

func formatTime(_ seconds: Double, hundredths: Bool = true) -> String {
    let s = max(seconds, 0)
    let total = Int(s)
    let h = total / 3600, m = (total / 60) % 60, sec = total % 60
    if h > 0 { return String(format: "%d:%02d:%02d", h, m, sec) }
    if hundredths { return String(format: "%d:%02d.%02d", m, sec, Int((s - Double(total)) * 100)) }
    return String(format: "%d:%02d", m, sec)
}
