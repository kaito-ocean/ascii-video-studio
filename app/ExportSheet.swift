// ExportSheet.swift - progress and result of an export.

import SwiftUI

struct ExportSheet: View {
    @Environment(Studio.self) private var studio

    var body: some View {
        let e = studio.export
        VStack(spacing: 16) {
            if e.isRunning {
                Image(systemName: "square.and.arrow.up")
                    .font(.system(size: 34))
                    .foregroundStyle(.tint)
                Text("Exporting \(e.outputURL?.lastPathComponent ?? "")")
                    .font(.headline)
                    .lineLimit(1)
                    .truncationMode(.middle)
                ProgressView(value: e.fraction)
                HStack {
                    Text("\(e.framesDone) of \(e.framesTotal) frames")
                    Spacer()
                    Text(remainingText(e.remaining))
                }
                .font(.callout)
                .monospacedDigit()
                .foregroundStyle(.secondary)
                HStack {
                    Spacer()
                    Button("Cancel", role: .cancel) { studio.cancelExport() }
                        .keyboardShortcut(.cancelAction)
                }
            } else {
                Image(systemName: e.succeeded ? "checkmark.circle.fill"
                                  : (e.cancelled ? "xmark.circle.fill" : "exclamationmark.triangle.fill"))
                    .font(.system(size: 40))
                    .foregroundStyle(e.succeeded ? Color.green : (e.cancelled ? Color.secondary : Color.orange))
                Text(e.succeeded ? "Export Complete" : (e.cancelled ? "Export Cancelled" : "Export Failed"))
                    .font(.headline)
                Text(e.resultMessage)
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    if e.succeeded {
                        Button("Show in Finder") {
                            studio.revealExport()
                            studio.export.isPresented = false
                        }
                    }
                    Spacer()
                    Button("Done") { studio.export.isPresented = false }
                        .keyboardShortcut(.defaultAction)
                }
            }
        }
        .padding(24)
        .frame(width: 420)
        .interactiveDismissDisabled(e.isRunning)
    }

    private func remainingText(_ t: TimeInterval?) -> String {
        guard let t else { return "Estimating time…" }
        if t < 60 { return "About \(Int(t.rounded(.up))) s remaining" }
        return "About \(formatTime(t, hundredths: false)) remaining"
    }
}
