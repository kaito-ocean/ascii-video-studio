// Settings.swift - user settings (persisted in UserDefaults) and their
// conversion to the C engine's structs.

import AppKit
import SwiftUI

struct RGB: Codable, Equatable {
    var r: UInt8, g: UInt8, b: UInt8

    var color: Color {
        Color(.sRGB, red: Double(r) / 255, green: Double(g) / 255, blue: Double(b) / 255)
    }

    init(_ r: UInt8, _ g: UInt8, _ b: UInt8) {
        self.r = r; self.g = g; self.b = b
    }

    init(_ color: Color) {
        let c = NSColor(color).usingColorSpace(.sRGB) ?? .white
        r = UInt8((c.redComponent * 255).rounded().clamped(0, 255))
        g = UInt8((c.greenComponent * 255).rounded().clamped(0, 255))
        b = UInt8((c.blueComponent * 255).rounded().clamped(0, 255))
    }
}

extension Comparable {
    func clamped(_ lo: Self, _ hi: Self) -> Self { min(max(self, lo), hi) }
}

enum ExportKind: Int, Codable, CaseIterable, Identifiable {
    case mp4, gif, textFrames, terminal
    var id: Int { rawValue }
    var title: String {
        switch self {
        case .mp4: "MP4 Video"
        case .gif: "Animated GIF"
        case .textFrames: "Text Frames"
        case .terminal: "Terminal Script"
        }
    }
}

struct StudioSettings: Codable, Equatable {
    // Characters & grid
    var columns = 120
    var rows = 34
    var lockAspect = true
    var charset = "@%#*+=-:. "

    // Tone
    var brightness = 0.0
    var contrast = 1.0
    var gamma = 1.0
    var invert = true

    // Effects
    var color = false
    var dither = false
    var edges = 0.0
    var edgeGlyphs = false
    var sharpen = 0.0
    var posterize = 0

    // Style
    var fontID = FontLibrary.defaultID
    var fontSize = 14
    var customFontPaths: [String] = []
    var textColor = RGB(230, 232, 236)
    var backgroundColor = RGB(12, 13, 17)

    // Playback
    var loop = false

    // Export
    var exportKind = ExportKind.mp4
    var useX264 = false
    var quality = 0.75
    var includeAudio = true
    var resolution = 0          // 0 = font size, then 720, 1080, 1440, 2160
    var gifFPS = 15             // 0 = original
    var gifMaxWidth = 640       // 0 = no limit

    static let resolutions = [0, 720, 1080, 1440, 2160]

    // MARK: Persistence

    private static let key = "StudioSettings.v1"

    static func load() -> StudioSettings {
        guard let data = UserDefaults.standard.data(forKey: key),
              let s = try? JSONDecoder().decode(StudioSettings.self, from: data) else {
            return StudioSettings()
        }
        return s
    }

    func save() {
        if let data = try? JSONEncoder().encode(self) {
            UserDefaults.standard.set(data, forKey: Self.key)
        }
    }

    // MARK: C conversion

    static func isValidCharset(_ text: String) -> Bool {
        var s = ascii_default_settings()
        return ascii_set_charset(&s, text)
    }

    /// Engine settings. `charset` falls back to the last valid one.
    func asciiSettings(validCharset: String) -> AsciiSettings {
        var s = ascii_default_settings()
        s.cols = Int32(columns)
        s.rows = Int32(rows)
        _ = ascii_set_charset(&s, validCharset)
        s.brightness = Float(brightness)
        s.contrast = Float(contrast)
        s.gamma = Float(gamma)
        s.invert = invert
        s.color = color
        s.dither = dither
        s.edges = Float(edges)
        s.edge_glyphs = edgeGlyphs
        s.sharpen = Float(sharpen)
        s.posterize = Int32(posterize)
        return s
    }

    var renderStyle: RenderStyle {
        RenderStyle(fg: (textColor.r, textColor.g, textColor.b),
                    bg: (backgroundColor.r, backgroundColor.g, backgroundColor.b),
                    use_cell_colors: color)
    }

    mutating func resetTone() {
        brightness = 0; contrast = 1; gamma = 1
    }

    mutating func resetEffects() {
        color = false; dither = false; edges = 0; edgeGlyphs = false; sharpen = 0; posterize = 0
    }
}

struct ColorScheme: Identifiable {
    var name: String
    var text: RGB
    var background: RGB
    var id: String { name }

    static let all = [
        ColorScheme(name: "Mono", text: RGB(230, 232, 236), background: RGB(12, 13, 17)),
        ColorScheme(name: "Matrix", text: RGB(80, 255, 120), background: RGB(4, 12, 6)),
        ColorScheme(name: "Amber", text: RGB(255, 176, 0), background: RGB(18, 10, 2)),
        ColorScheme(name: "Paper", text: RGB(28, 28, 32), background: RGB(244, 240, 230)),
        ColorScheme(name: "Ocean", text: RGB(120, 200, 255), background: RGB(6, 18, 36)),
    ]
}

/// A selectable font: `spec` is what the C renderer understands.
struct FontOption: Identifiable, Hashable {
    var id: String          // stable identifier stored in settings
    var name: String
    var spec: String
}

enum FontLibrary {
    static let defaultID = "bundled:JetBrainsMono-Regular.ttf"

    /// Folder with the bundled fonts: inside the .app, or next to build/ in the project.
    static var bundledFontsURL: URL? {
        let fm = FileManager.default
        var candidates: [URL] = []
        if let res = Bundle.main.resourceURL {
            candidates.append(res.appendingPathComponent("assets/fonts"))
        }
        let exeDir = URL(fileURLWithPath: CommandLine.arguments[0]).resolvingSymlinksInPath()
            .deletingLastPathComponent()
        candidates.append(exeDir.appendingPathComponent("../assets/fonts").standardized)
        candidates.append(URL(fileURLWithPath: fm.currentDirectoryPath).appendingPathComponent("assets/fonts"))
        return candidates.first { fm.fileExists(atPath: $0.path) }
    }

    static func bundled() -> [FontOption] {
        let names = [("JetBrains Mono", "JetBrainsMono-Regular.ttf"),
                     ("IBM Plex Mono", "IBMPlexMono-Regular.ttf"),
                     ("VT323", "VT323-Regular.ttf")]
        guard let dir = bundledFontsURL else { return [] }
        return names.compactMap { name, file in
            let url = dir.appendingPathComponent(file)
            guard FileManager.default.fileExists(atPath: url.path) else { return nil }
            return FontOption(id: "bundled:\(file)", name: name, spec: url.path)
        }
    }

    /// Installed monospaced fonts (regular style of each family).
    static func installed() -> [FontOption] {
        let manager = NSFontManager.shared
        var result: [FontOption] = []
        for family in manager.availableFontFamilies where !family.hasPrefix(".") {
            guard let members = manager.availableMembers(ofFontFamily: family) else { continue }
            // Each member: [postScriptName, styleName, weight, traits]
            let regular = members.first { m in
                guard m.count >= 4, let traits = m[3] as? UInt else { return false }
                let italic = traits & NSFontTraitMask.italicFontMask.rawValue != 0
                return !italic && (m[2] as? Int ?? 5) == 5
            } ?? members.first
            guard let ps = regular?.first as? String,
                  let font = NSFont(name: ps, size: 12), font.isFixedPitch else { continue }
            result.append(FontOption(id: "installed:\(ps)", name: family, spec: ps))
        }
        return result.sorted { $0.name.localizedCaseInsensitiveCompare($1.name) == .orderedAscending }
    }

    static let systemMono = FontOption(id: "system-mono", name: "System Monospaced (SF Mono)",
                                       spec: "system-mono")
}
