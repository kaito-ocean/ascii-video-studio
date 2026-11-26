// Engine.swift - runs the C preview engine (session.c) on a private serial
// queue: decoding, playback timing, conversion and rendering never touch the
// main thread. Results are delivered as EngineUpdate values.

import CoreGraphics
import Foundation
import QuartzCore

struct SourceInfo: Equatable {
    var filename: String
    var path: String
    var codec: String
    var width: Int
    var height: Int
    var fps: Double
    var duration: Double
    var frameCount: Int64
    var hasAudio: Bool
    var isLive: Bool
}

struct EngineUpdate {
    var image: CGImage?          // nil = unchanged
    var time: Double
    var frameIndex: Int64
    var isPlaying: Bool
    var rows: Int
    var cellWidth: Int
    var cellHeight: Int
}

/// Everything that changes how frames look; applied together.
struct Look {
    var settings: AsciiSettings
    var style: RenderStyle
    var fontSpec: String
    var fontSize: Int
    var lockAspect: Bool
}

final class Engine: @unchecked Sendable {
    private let queue = DispatchQueue(label: "ascii-video-studio.engine", qos: .userInteractive)
    private let session: OpaquePointer
    private var timer: DispatchSourceTimer?

    // Playback state (engine queue only)
    private var playing = false
    private var loop = false
    private var live = false
    private var fps = 25.0
    private var clockStart = 0.0
    private var mediaStart = 0.0
    private var pendingSeek: Double?
    private var look: Look?
    private var rows = 0

    /// Called on the main queue.
    var onUpdate: ((EngineUpdate) -> Void)?

    init() {
        session = session_create()
    }

    deinit {
        timer?.cancel()
        session_destroy(session)
    }

    // MARK: Sources

    func open(path: String, completion: @escaping (Result<SourceInfo, EngineError>) -> Void) {
        queue.async {
            var err = [CChar](repeating: 0, count: 256)
            let ok = session_open(self.session, path, &err, err.count)
            self.finishOpen(ok: ok, err: err, completion: completion)
        }
    }

    func openCamera(completion: @escaping (Result<SourceInfo, EngineError>) -> Void) {
        queue.async {
            var err = [CChar](repeating: 0, count: 256)
            let ok = session_open_camera(self.session, &err, err.count)
            self.finishOpen(ok: ok, err: err, completion: completion)
        }
    }

    private func finishOpen(ok: Bool, err: [CChar],
                            completion: @escaping (Result<SourceInfo, EngineError>) -> Void) {
        guard ok, let infoPtr = session_info(session) else {
            let message = String(cString: err)
            DispatchQueue.main.async { completion(.failure(EngineError(message: message))) }
            return
        }
        let i = infoPtr.pointee
        let info = SourceInfo(
            filename: String(cString: session_filename(session)),
            path: String(cString: session_path(session)),
            codec: String(cString: session_codec(session)),
            width: Int(i.width), height: Int(i.height), fps: i.fps,
            duration: i.duration, frameCount: i.frame_count,
            hasAudio: i.has_audio, isLive: i.is_live)
        live = i.is_live
        fps = i.fps > 0 ? i.fps : 25
        playing = false
        stopTimer()
        applyLook()
        publish(forceImage: true)
        DispatchQueue.main.async { completion(.success(info)) }
    }

    func close() {
        queue.async {
            self.playing = false
            self.stopTimer()
            session_close(self.session)
        }
    }

    // MARK: Look

    func setLook(_ newLook: Look, completion: ((String?) -> Void)? = nil) {
        queue.async {
            var error: String?
            var err = [CChar](repeating: 0, count: 256)
            if !session_set_font(self.session, newLook.fontSpec, Int32(newLook.fontSize), &err, err.count) {
                error = String(cString: err)
            }
            self.look = newLook
            self.applyLook()
            self.publish(forceImage: false)
            if let completion {
                DispatchQueue.main.async { completion(error) }
            }
        }
    }

    /// Sends the current look to the session, fixing rows when the aspect is locked.
    private func applyLook() {
        guard var look else { return }
        if look.lockAspect && session_has_frame(session) {
            let r = Int(session_rows_for_cols(session, look.settings.cols))
            look.settings.rows = Int32(min(max(r, 4), 250))
        }
        rows = Int(look.settings.rows)
        session_set_look(session, &look.settings, &look.style)
    }

    // MARK: Playback

    func setPlaying(_ on: Bool) {
        queue.async {
            guard session_has_video(self.session) else { return }
            self.playing = on
            self.restartClock()
            if on { self.startTimer() } else { self.stopTimer() }
            self.publish(forceImage: false)
        }
    }

    func setLoop(_ on: Bool) {
        queue.async { self.loop = on }
    }

    /// Restarts from the beginning when playback had reached the end.
    func playFromStartIfAtEnd(duration: Double) {
        queue.async {
            if !self.live && session_time(self.session) + 1.5 / self.fps >= duration {
                _ = session_seek(self.session, 0)
            }
        }
    }

    func step(_ direction: Int) {
        queue.async {
            guard session_has_video(self.session), !self.live else { return }
            self.playing = false
            self.stopTimer()
            if direction > 0 {
                _ = session_next(self.session)
            } else {
                let t = session_time(self.session)
                if t > 0 { _ = session_seek(self.session, t - 1 / self.fps) }
            }
            self.applyLook()
            self.publish(forceImage: false)
        }
    }

    /// Seeks to `seconds`. Calls made while a seek is queued are merged, so
    /// dragging the timeline never builds up a backlog.
    func seek(to seconds: Double) {
        queue.async {
            let first = self.pendingSeek == nil
            self.pendingSeek = seconds
            guard first else { return }
            self.queue.async {
                guard let target = self.pendingSeek else { return }
                self.pendingSeek = nil
                _ = session_seek(self.session, target)
                self.restartClock()
                self.applyLook()
                self.publish(forceImage: false)
            }
        }
    }

    private func restartClock() {
        clockStart = CACurrentMediaTime()
        mediaStart = session_time(session)
    }

    private func startTimer() {
        guard timer == nil else { return }
        let t = DispatchSource.makeTimerSource(queue: queue)
        t.schedule(deadline: .now(), repeating: .milliseconds(4), leeway: .milliseconds(1))
        t.setEventHandler { [weak self] in self?.tick() }
        t.resume()
        timer = t
    }

    private func stopTimer() {
        timer?.cancel()
        timer = nil
    }

    private func tick() {
        guard playing else { return }
        if live {
            if session_next(session) != 1 { playing = false; stopTimer() }
            applyLook()
            publish(forceImage: false)
            return
        }
        // Decode until the frame that should be on screen now.
        let target = mediaStart + (CACurrentMediaTime() - clockStart)
        let frameDuration = 1 / fps
        var decoded = 0
        while session_time(session) + frameDuration <= target {
            if decoded == 10 { restartClock(); break }      // far behind: resync
            let r = session_next(session)
            decoded += 1
            if r != 1 {
                if r == 0 && loop {
                    _ = session_seek(session, 0)
                    restartClock()
                } else {
                    playing = false
                    stopTimer()
                }
                break
            }
        }
        if decoded > 0 || !playing {
            if decoded > 0 && look?.lockAspect == true && Int(session_rows_for_cols(session, look!.settings.cols)) != rows {
                applyLook()
            }
            publish(forceImage: false)
        }
    }

    // MARK: Output

    private func publish(forceImage: Bool) {
        var rgb: UnsafePointer<UInt8>?
        var w: Int32 = 0, h: Int32 = 0
        var image: CGImage?
        if session_render(session, &rgb, &w, &h), let rgb {
            image = Engine.makeImage(rgb, width: Int(w), height: Int(h))
        }
        let update = EngineUpdate(
            image: image,
            time: session_time(session),
            frameIndex: session_frame_index(session),
            isPlaying: playing,
            rows: rows,
            cellWidth: Int(session_cell_width(session)),
            cellHeight: Int(session_cell_height(session)))
        DispatchQueue.main.async { self.onUpdate?(update) }
    }

    private static let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!

    private static func makeImage(_ rgb: UnsafePointer<UInt8>, width: Int, height: Int) -> CGImage? {
        let data = Data(bytes: rgb, count: width * height * 3) as CFData
        guard let provider = CGDataProvider(data: data) else { return nil }
        return CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 24,
                       bytesPerRow: width * 3, space: colorSpace,
                       bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
                       provider: provider, decode: nil, shouldInterpolate: true,
                       intent: .defaultIntent)
    }

    func copyFrameText(completion: @escaping (String?) -> Void) {
        queue.async {
            var text: String?
            if let cstr = session_frame_text(self.session) {
                text = String(cString: cstr)
                free(cstr)
            }
            DispatchQueue.main.async { completion(text) }
        }
    }
}

struct EngineError: Error {
    var message: String
}
