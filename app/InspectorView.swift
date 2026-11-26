// InspectorView.swift - right-hand inspector: ASCII, Effects, Style, Export.

import SwiftUI

struct InspectorView: View {
    @Environment(Studio.self) private var studio

    var body: some View {
        @Bindable var studio = studio
        VStack(spacing: 0) {
            Picker("Section", selection: $studio.inspectorTab) {
                ForEach(InspectorTab.allCases) { Text($0.rawValue).tag($0) }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .padding(.horizontal, 12)
            .padding(.vertical, 10)

            Form {
                switch studio.inspectorTab {
                case .ascii: AsciiTab()
                case .effects: EffectsTab()
                case .style: StyleTab()
                case .export: ExportTab()
                }
            }
            .formStyle(.grouped)
        }
    }
}

/// Slider with its label and current value.
struct ValueSlider: View {
    var title: String
    @Binding var value: Double
    var range: ClosedRange<Double>
    var format: String = "%.2f"
    var step: Double? = nil

    var body: some View {
        LabeledContent(title) {
            HStack(spacing: 8) {
                if let step {
                    Slider(value: $value, in: range, step: step)
                } else {
                    Slider(value: $value, in: range)
                }
                Text(String(format: format, value))
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
                    .frame(width: 44, alignment: .trailing)
            }
        }
    }
}

extension Binding where Value == Int {
    /// Int setting exposed as Double for sliders.
    var asDouble: Binding<Double> {
        Binding<Double>(get: { Double(wrappedValue) },
                        set: { wrappedValue = Int($0.rounded()) })
    }
}

struct AsciiTab: View {
    @Environment(Studio.self) private var studio

    var body: some View {
        @Bindable var studio = studio
        Section("Characters") {
            Picker("Preset", selection: presetBinding) {
                ForEach(0..<Int(ascii_preset_count), id: \.self) { i in
                    Text(String(cString: ascii_preset_name(Int32(i)))).tag(i)
                }
                Divider()
                Text("Custom").tag(-1)
            }
            VStack(alignment: .leading, spacing: 4) {
                LabeledContent("Characters") {
                    TextField("Characters", text: $studio.settings.charset)
                        .labelsHidden()
                        .font(.system(.body, design: .monospaced))
                        .textFieldStyle(.roundedBorder)
                }
                Text(studio.charsetIsValid ? "Ordered from darkest to lightest."
                                           : "Enter at least one printable character.")
                    .font(.caption)
                    .foregroundStyle(studio.charsetIsValid ? Color.secondary : Color.red)
            }
        }
        Section("Grid") {
            ValueSlider(title: "Columns", value: $studio.settings.columns.asDouble,
                        range: 10...400, format: "%.0f", step: 1)
            ValueSlider(title: "Rows", value: $studio.settings.rows.asDouble,
                        range: 4...250, format: "%.0f", step: 1)
                .disabled(studio.settings.lockAspect)
            Toggle("Lock Aspect Ratio", isOn: $studio.settings.lockAspect)
            LabeledContent("Cells", value: "\(studio.settings.columns) × \(studio.settings.rows)")
        }
        Section("Tone") {
            ValueSlider(title: "Brightness", value: $studio.settings.brightness, range: -1...1, format: "%+.2f")
            ValueSlider(title: "Contrast", value: $studio.settings.contrast, range: 0...3)
            ValueSlider(title: "Gamma", value: $studio.settings.gamma, range: 0.1...5)
            Toggle("Invert Brightness", isOn: $studio.settings.invert)
            Button("Reset Tone") { studio.settings.resetTone() }
        }
    }

    private var presetBinding: Binding<Int> {
        Binding(
            get: {
                (0..<Int(ascii_preset_count)).first {
                    String(cString: ascii_preset_charset(Int32($0))) == studio.settings.charset
                } ?? -1
            },
            set: { i in
                if i >= 0 { studio.settings.charset = String(cString: ascii_preset_charset(Int32(i))) }
            })
    }
}

struct EffectsTab: View {
    @Environment(Studio.self) private var studio

    var body: some View {
        @Bindable var studio = studio
        Section {
            Toggle("Color ASCII", isOn: $studio.settings.color)
        } footer: {
            Text("Each character takes the color of the area it covers.")
        }
        Section {
            Toggle("Dithering", isOn: $studio.settings.dither)
        } footer: {
            Text("Floyd–Steinberg error diffusion: smoother gradients with few characters.")
        }
        Section("Edges") {
            ValueSlider(title: "Amount", value: $studio.settings.edges, range: 0...1)
            Toggle("Directional Characters  / \\ | –", isOn: $studio.settings.edgeGlyphs)
        }
        Section("Filters") {
            ValueSlider(title: "Sharpen", value: $studio.settings.sharpen, range: 0...2)
            Picker("Posterize", selection: $studio.settings.posterize) {
                Text("Off").tag(0)
                ForEach([2, 3, 4, 6, 8, 12, 16], id: \.self) { Text("\($0) levels").tag($0) }
            }
        }
        Section {
            Button("Reset Effects") { studio.settings.resetEffects() }
        }
    }
}

struct StyleTab: View {
    @Environment(Studio.self) private var studio

    var body: some View {
        @Bindable var studio = studio
        Section("Font") {
            Picker("Font", selection: $studio.settings.fontID) {
                ForEach(studio.fonts) { Text($0.name).tag($0.id) }
            }
            ValueSlider(title: "Size", value: $studio.settings.fontSize.asDouble,
                        range: Double(RENDER_MIN_FONT)...48, format: "%.0f pt", step: 1)
            Button("Add Font File…") { studio.showFontPanel() }
        }
        Section("Colors") {
            ColorPicker("Text", selection: colorBinding(\.textColor), supportsOpacity: false)
            ColorPicker("Background", selection: colorBinding(\.backgroundColor), supportsOpacity: false)
            LabeledContent("Schemes") {
                HStack(spacing: 6) {
                    ForEach(ColorScheme.all) { scheme in
                        Button {
                            studio.settings.textColor = scheme.text
                            studio.settings.backgroundColor = scheme.background
                        } label: {
                            Text("Aa")
                                .font(.system(size: 12, weight: .semibold, design: .monospaced))
                                .foregroundStyle(scheme.text.color)
                                .frame(width: 30, height: 22)
                                .background(scheme.background.color, in: RoundedRectangle(cornerRadius: 5))
                                .overlay(RoundedRectangle(cornerRadius: 5).strokeBorder(.separator))
                        }
                        .buttonStyle(.plain)
                        .help(scheme.name)
                    }
                }
            }
            if studio.settings.color {
                Text("Color ASCII is on: characters use the video's colors.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        }
        Section("Output") {
            LabeledContent("Character Cell", value: "\(studio.cellSize.width) × \(studio.cellSize.height) px")
            LabeledContent("Frame Size",
                           value: "\(studio.settings.columns * studio.cellSize.width) × \(studio.settings.rows * studio.cellSize.height) px")
        }
    }

    private func colorBinding(_ key: WritableKeyPath<StudioSettings, RGB>) -> Binding<Color> {
        Binding(get: { studio.settings[keyPath: key].color },
                set: { studio.settings[keyPath: key] = RGB($0) })
    }
}

struct ExportTab: View {
    @Environment(Studio.self) private var studio

    var body: some View {
        @Bindable var studio = studio
        Section("Format") {
            Picker("Format", selection: $studio.settings.exportKind) {
                ForEach(ExportKind.allCases) { Text($0.title).tag($0) }
            }
        }
        switch studio.settings.exportKind {
        case .mp4:
            Section("Video") {
                Picker("Encoder", selection: $studio.settings.useX264) {
                    Text("Apple VideoToolbox").tag(false)
                    Text("x264").tag(true)
                }
                ValueSlider(title: "Quality", value: $studio.settings.quality, range: 0...1)
                Picker("Resolution", selection: $studio.settings.resolution) {
                    Text("Native (font size)").tag(0)
                    Text("720p").tag(1)
                    Text("1080p").tag(2)
                    Text("1440p").tag(3)
                    Text("4K (2160p)").tag(4)
                }
                Toggle("Include Original Audio", isOn: $studio.settings.includeAudio)
            }
        case .gif:
            Section("GIF") {
                Picker("Frame Rate", selection: $studio.settings.gifFPS) {
                    Text("Original").tag(0)
                    ForEach([30, 24, 15, 10], id: \.self) { Text("\($0) fps").tag($0) }
                }
                Picker("Maximum Width", selection: $studio.settings.gifMaxWidth) {
                    Text("No Limit").tag(0)
                    ForEach([1280, 960, 640, 480, 320], id: \.self) { Text("\($0) px").tag($0) }
                }
            }
        case .textFrames:
            Section {
                Text("Creates a folder with one UTF-8 text file per frame.")
                    .foregroundStyle(.secondary)
            }
        case .terminal:
            Section {
                Text("Creates a shell script that plays the animation in Terminal. Run it with `sh file.sh`. Uses color when Color ASCII is on.")
                    .foregroundStyle(.secondary)
            }
        }
        if studio.settings.exportKind == .mp4 || studio.settings.exportKind == .gif {
            Section {
                let size = studio.exportPixelSize
                LabeledContent("Output Size", value: "\(size.width) × \(size.height) px")
                if let s = studio.source, !s.isLive {
                    LabeledContent("Duration", value: formatTime(s.duration, hundredths: false))
                }
            }
        }
        Section {
            Button {
                studio.showExportPanel()
            } label: {
                Label("Export…", systemImage: "square.and.arrow.up")
                    .frame(maxWidth: .infinity)
            }
            .buttonStyle(.borderedProminent)
            .controlSize(.large)
            .disabled(!studio.canExport)
        } footer: {
            if studio.source == nil {
                Text("Open a video to export.")
            } else if studio.source?.isLive == true {
                Text("Live camera input cannot be exported.")
            }
        }
    }
}
