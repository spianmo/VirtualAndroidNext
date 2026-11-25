// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 The VirtualAndroid Authors
//
// Ported from VirtualAndroid's app/VirtualAndroid/Bridges/CameraBridge.swift
// (Apache-2.0; LICENSES/README.md). Changed for VirtualAndroidNext: frames
// are pushed into the runtime's latest-frame buffer (van/vm.h,
// van_vm_camera_frame(): NV21 in full range) instead of being read by the
// engine; the camera list is settled before the boot; the synthetic camera
// shows colour bars; capture pauses in the background.
//
// AVCaptureSession -> the guest's camera (NV21 frames).
//
// Frames are captured as 420f (NV12, full range) in the sensor's native
// landscape orientation, scaled and cropped to the size the guest started
// the camera at with VTPixelTransferSession, then the chroma plane is
// byte-swapped to NV21 (VU). The buffers are passed unrotated and
// unmirrored, so the sensor orientation Android gets says how they lie:
// 90 for both cameras, as the iPhone's front camera delivers its buffers
// turned like the back camera's (an Android phone's front camera is
// usually 270, which showed the front preview upside down); Android
// mirrors a front camera's preview itself. Without camera hardware (the
// Simulator, macOS) one synthetic back camera is listed instead (also
// 90): colour bars at 30 frames a
// second (white, yellow, cyan, green, magenta, red, blue, black, left to
// right; 100 % bars, which show as 0 and 255 only), a black and white
// 16-pixel checker in the top-left quarter and a blue square moving
// across the middle (runtime/tests/bridges/test_host.cpp draws the same).
// A capture that does not start (the camera busy in another app) or stops
// with a runtime error (a media services reset among them) is made again
// 2 s later while the guest keeps the camera on.
import AVFoundation
import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

final class CameraBridge: NSObject, AVCaptureVideoDataOutputSampleBufferDelegate, @unchecked Sendable {
    /// The sizes every camera lists (each side at most 1280: van/vm.h)
    static let sizes: [GuestCameraSize] = [
        GuestCameraSize(width: 1280, height: 720), GuestCameraSize(width: 640, height: 480),
        GuestCameraSize(width: 320, height: 240),
    ]

    private struct Camera {
        let info: GuestCameraInfo
        let device: AVCaptureDevice?
    }

    private let output: GuestSinkBox
    private let cameras: [Camera]
    private let sessionQueue = DispatchQueue(label: "van.bridges.camera.session")
    private let frameQueue = DispatchQueue(label: "van.bridges.camera.frames")
    private let lock = NSLock()

    // what the guest started (lock): the camera, its size
    private var active: (index: Int, width: Int, height: Int)?
    private var foreground = true
    private var pushed: UInt64 = 0
    // the capture (sessionQueue; the delegate's state on frameQueue)
    private var session: AVCaptureSession?
    private var transfer: VTPixelTransferSession?
    private var pool: CVPixelBufferPool?
    private var synthTimer: DispatchSourceTimer?
    private var configured: (index: Int, width: Int, height: Int)?
    private var nv21 = [UInt8]()
    private var synthBase: (width: Int, height: Int, frame: [UInt8])?
    private var synthTick = 0
    private var runtimeErrors: NSObjectProtocol?
    private var retry: DispatchWorkItem?
    static let retrySeconds = 2.0

    init(output: GuestSinkBox) {
        self.output = output
        cameras = Self.discover()
        super.init()
    }

    /// What this host has: the iPhone's back and front cameras, else one
    /// synthetic back camera
    var available: [GuestCameraInfo] { cameras.map(\.info) }

    private static func discover() -> [Camera] {
        var result: [Camera] = []
#if os(iOS) && !targetEnvironment(simulator)
        let discovery = AVCaptureDevice.DiscoverySession(deviceTypes: [.builtInWideAngleCamera], mediaType: .video,
                                                         position: .unspecified)
        if let back = discovery.devices.first(where: { $0.position == .back }) {
            result.append(Camera(info: info(.back), device: back))
        }
        if let front = discovery.devices.first(where: { $0.position == .front }) {
            result.append(Camera(info: info(.front), device: front))
        }
#endif
        if result.isEmpty {
            result.append(Camera(info: info(.synthetic), device: nil))
        }
        return result
    }

    /// The cameras the list can hold
    enum Kind: CaseIterable {
        case back, front, synthetic
    }

    /// What the guest lists for a camera: the iPhone's buffers of either
    /// camera lie as a sensor at 90 does (the header)
    static func info(_ kind: Kind) -> GuestCameraInfo {
        switch kind {
        case .back:
            GuestCameraInfo(facing: .back, orientation: 90, sizes: sizes, synthetic: false, name: "back")
        case .front:
            GuestCameraInfo(facing: .front, orientation: 90, sizes: sizes, synthetic: false, name: "front")
        case .synthetic:
            GuestCameraInfo(facing: .back, orientation: 90, sizes: sizes, synthetic: true, name: "synthetic")
        }
    }

    // ---- the guest's start and stop (the pipe services' thread: return at once) ----

    /// The guest opened camera `index` at one of its sizes; false fails the
    /// guest's open
    func start(index: Int, width: Int, height: Int) -> Bool {
        guard cameras.indices.contains(index), width > 0, height > 0, width % 2 == 0, height % 2 == 0 else {
            return false
        }
        lock.lock()
        active = (index, width, height)
        lock.unlock()
        sessionQueue.async { self.reconfigure() }
        return true
    }

    func stop(index: Int) {
        lock.lock()
        guard active?.index == index else {
            lock.unlock()
            return
        }
        active = nil
        lock.unlock()
        sessionQueue.async { self.reconfigure() }
    }

    /// The run ended: nothing stays on
    func stopAll() {
        lock.lock()
        active = nil
        lock.unlock()
        sessionQueue.async { self.reconfigure() }
    }

    /// In the background no capture runs; what the guest started comes back
    func setForeground(_ on: Bool) {
        lock.lock()
        foreground = on
        lock.unlock()
        sessionQueue.async { self.reconfigure() }
    }

    /// The camera the guest has on and the frames pushed for it
    var state: (active: (index: Int, width: Int, height: Int)?, pushed: UInt64) {
        lock.lock()
        defer { lock.unlock() }
        return (active, pushed)
    }

    // ---- the capture (sessionQueue) ----

    private func reconfigure() {
        lock.lock()
        let want = foreground ? active : nil
        lock.unlock()
        if let want, let c = configured, c == want { return }
        teardown()
        guard let want else { return }
        configured = want
        let cam = cameras[want.index]
        guard let device = cam.device else {
            startSynthetic(index: want.index, width: want.width, height: want.height)
            return
        }
        // the permission was settled before the boot (GuestBridges.settle): without it nothing captures
        guard AVCaptureDevice.authorizationStatus(for: .video) == .authorized else { return }
        if !startCapture(device, width: want.width, height: want.height) { again() }
    }

    /// The capture made again in a while (sessionQueue): what the guest
    /// has on then
    private func again() {
        teardown()
        let w = DispatchWorkItem { [weak self] in self?.reconfigure() }
        retry = w
        sessionQueue.asyncAfter(deadline: .now() + Self.retrySeconds, execute: w)
    }

    private func teardown() {
        retry?.cancel()
        retry = nil
        if let o = runtimeErrors { NotificationCenter.default.removeObserver(o) }
        runtimeErrors = nil
        synthTimer?.cancel()
        synthTimer = nil
        session?.stopRunning()
        session = nil
        frameQueue.sync {
            transfer = nil
            pool = nil
        }
        configured = nil
    }

    /// false when the capture could not start
    private func startCapture(_ device: AVCaptureDevice, width w: Int, height h: Int) -> Bool {
        let session = AVCaptureSession()
        session.beginConfiguration()
        if w <= 640 && h <= 480, session.canSetSessionPreset(.vga640x480) {
            session.sessionPreset = .vga640x480
        } else if session.canSetSessionPreset(.hd1280x720) {
            session.sessionPreset = .hd1280x720
        }
        guard let input = try? AVCaptureDeviceInput(device: device), session.canAddInput(input) else {
            session.commitConfiguration()
            NSLog("VirtualAndroidNext: the camera's input could not be added (busy?); trying again")
            return false
        }
        session.addInput(input)
        let videoOutput = AVCaptureVideoDataOutput()
        videoOutput.videoSettings = [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
        ]
        videoOutput.alwaysDiscardsLateVideoFrames = true
        videoOutput.setSampleBufferDelegate(self, queue: frameQueue)
        guard session.canAddOutput(videoOutput) else {
            session.commitConfiguration()
            return false
        }
        session.addOutput(videoOutput)
        session.commitConfiguration()

        var t: VTPixelTransferSession?
        VTPixelTransferSessionCreate(allocator: nil, pixelTransferSessionOut: &t)
        if let t {
            // the source cropped to the guest's aspect, then scaled
            VTSessionSetProperty(t, key: kVTPixelTransferPropertyKey_ScalingMode, value: kVTScalingMode_Trim)
        }
        let attrs: [String: Any] = [
            kCVPixelBufferPixelFormatTypeKey as String: kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
            kCVPixelBufferWidthKey as String: w,
            kCVPixelBufferHeightKey as String: h,
            kCVPixelBufferIOSurfacePropertiesKey as String: [String: Any](),
        ]
        var p: CVPixelBufferPool?
        CVPixelBufferPoolCreate(nil, nil, attrs as CFDictionary, &p)
        frameQueue.sync {
            transfer = t
            pool = p
        }
        self.session = session
        let id = ObjectIdentifier(session)
        runtimeErrors = NotificationCenter.default.addObserver(forName: AVCaptureSession.runtimeErrorNotification,
                                                               object: session, queue: nil) { [weak self] note in
            NSLog("VirtualAndroidNext: the camera's capture failed: \(String(describing: note.userInfo?[AVCaptureSessionErrorKey]))")
            guard let self else { return }
            self.sessionQueue.async {
                guard let s = self.session, ObjectIdentifier(s) == id else { return }
                self.again()
            }
        }
        session.startRunning()
        return true
    }

    // frameQueue
    func captureOutput(_ output: AVCaptureOutput, didOutput sampleBuffer: CMSampleBuffer,
                       from connection: AVCaptureConnection) {
        guard let src = CMSampleBufferGetImageBuffer(sampleBuffer), let transfer, let pool else { return }
        var dstOut: CVPixelBuffer?
        CVPixelBufferPoolCreatePixelBuffer(nil, pool, &dstOut)
        guard let dst = dstOut, VTPixelTransferSessionTransferImage(transfer, from: src, to: dst) == noErr else {
            return
        }
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        push(dst, timestampNs: pts.isValid ? Int64(pts.seconds * 1e9) : 0)
    }

    private func push(_ pb: CVPixelBuffer, timestampNs: Int64) {
        CVPixelBufferLockBaseAddress(pb, .readOnly)
        defer { CVPixelBufferUnlockBaseAddress(pb, .readOnly) }
        let w = CVPixelBufferGetWidth(pb), h = CVPixelBufferGetHeight(pb)
        guard let y = CVPixelBufferGetBaseAddressOfPlane(pb, 0)?.assumingMemoryBound(to: UInt8.self),
              let uv = CVPixelBufferGetBaseAddressOfPlane(pb, 1)?.assumingMemoryBound(to: UInt8.self) else { return }
        if nv21.count != w * h * 3 / 2 { nv21 = [UInt8](repeating: 0, count: w * h * 3 / 2) }
        nv21.withUnsafeMutableBufferPointer { out in
            Self.nv12ToNV21(y: y, yStride: CVPixelBufferGetBytesPerRowOfPlane(pb, 0), uv: uv,
                            uvStride: CVPixelBufferGetBytesPerRowOfPlane(pb, 1), width: w, height: h,
                            into: out.baseAddress!)
        }
        publish(width: w, height: h, timestampNs: timestampNs)
    }

    // frameQueue: nv21 holds a frame of width x height
    private func publish(width: Int, height: Int, timestampNs: Int64) {
        lock.lock()
        let a = foreground ? active : nil
        lock.unlock()
        guard let a, a.width == width, a.height == height, let sink = output.sink else { return }
        nv21.withUnsafeBytes {
            sink.cameraFrame(index: UInt32(a.index), nv21: $0, width: UInt32(width), height: UInt32(height),
                             timestampNs: timestampNs)
        }
        lock.lock()
        pushed += 1
        lock.unlock()
    }

    /// NV12 (Y, then interleaved UV) to NV21 (Y, then interleaved VU), both
    /// full range: the rows of the planes without their padding, U and V
    /// swapped; `out` holds width * height * 3 / 2 bytes (width, height even)
    static func nv12ToNV21(y: UnsafePointer<UInt8>, yStride: Int, uv: UnsafePointer<UInt8>, uvStride: Int,
                           width w: Int, height h: Int, into out: UnsafeMutablePointer<UInt8>) {
        for row in 0..<h {
            (out + row * w).update(from: y + row * yStride, count: w)
        }
        let chroma = out + w * h
        for row in 0..<(h / 2) {
            let s = uv + row * uvStride
            let d = chroma + row * w
            var i = 0
            while i < w {
                d[i] = s[i + 1]      // V
                d[i + 1] = s[i]      // U
                i += 2
            }
        }
    }

    // ---- the synthetic camera ----

    /// JFIF (full-range BT.601) Y, U, V of the bars: white, yellow, cyan,
    /// green, magenta, red, blue, black
    static let bars: [(y: UInt8, u: UInt8, v: UInt8)] = [
        (255, 128, 128), (226, 1, 149), (179, 171, 1), (150, 44, 21),
        (105, 212, 235), (76, 85, 255), (29, 255, 107), (0, 128, 128),
    ]
    /// The bars' RGB as a full-range decode shows them
    static let barColors: [(name: String, rgb: (UInt8, UInt8, UInt8))] = [
        ("white", (255, 255, 255)), ("yellow", (255, 255, 0)), ("cyan", (0, 255, 255)), ("green", (0, 255, 0)),
        ("magenta", (255, 0, 255)), ("red", (255, 0, 0)), ("blue", (0, 0, 255)),
    ]

    private func startSynthetic(index: Int, width w: Int, height h: Int) {
        let timer = DispatchSource.makeTimerSource(queue: frameQueue)
        timer.schedule(deadline: .now(), repeating: .milliseconds(33), leeway: .milliseconds(5))
        timer.setEventHandler { [weak self] in
            guard let self else { return }
            self.synthTick += 1
            let tick = self.synthTick
            if self.synthBase?.width != w || self.synthBase?.height != h {
                self.synthBase = (w, h, Self.syntheticFrame(width: w, height: h, tick: nil))
            }
            if self.nv21.count != w * h * 3 / 2 { self.nv21 = [UInt8](repeating: 0, count: w * h * 3 / 2) }
            self.nv21.withUnsafeMutableBufferPointer { out in
                self.synthBase!.frame.withUnsafeBufferPointer { base in
                    out.baseAddress!.update(from: base.baseAddress!, count: base.count)
                }
                Self.drawSquare(out.baseAddress!, width: w, height: h, tick: tick)
            }
            self.publish(width: w, height: h, timestampNs: Int64(bitPattern: DispatchTime.now().uptimeNanoseconds))
        }
        timer.resume()
        synthTimer = timer
    }

    /// The synthetic camera's frame (NV21, full range): the bars and the
    /// checker, and with a tick the square at that tick's place
    static func syntheticFrame(width w: Int, height h: Int, tick: Int?) -> [UInt8] {
        var out = [UInt8](repeating: 128, count: w * h * 3 / 2)
        out.withUnsafeMutableBufferPointer { o in
            let p = o.baseAddress!
            // one row of the bars, then copies of it
            var yRow = [UInt8](repeating: 0, count: w)
            var vuRow = [UInt8](repeating: 128, count: w)
            for c in 0..<w {
                let b = bars[c * 8 / w]
                yRow[c] = b.y
                if c & 1 == 0 {
                    vuRow[c] = b.v
                    if c + 1 < w { vuRow[c + 1] = b.u }
                }
            }
            for r in 0..<h { (p + r * w).update(from: yRow, count: w) }
            for r in 0..<(h / 2) { (p + w * h + r * w).update(from: vuRow, count: w) }
            // the checker in the top-left quarter
            for r in 0..<(h / 4) {
                for c in 0..<(w / 4) {
                    let b = ((r / 16) ^ (c / 16)) & 1 == 1 ? bars[0] : bars[7]
                    p[r * w + c] = b.y
                    if r & 1 == 0, c & 1 == 0 {
                        p[w * h + (r / 2) * w + c] = b.v
                        p[w * h + (r / 2) * w + c + 1] = b.u
                    }
                }
            }
            if let tick { drawSquare(p, width: w, height: h, tick: tick) }
        }
        return out
    }

    /// The blue square, h / 6 on a side, moving 8 pixels a frame across the middle
    static func drawSquare(_ p: UnsafeMutablePointer<UInt8>, width w: Int, height h: Int, tick: Int) {
        let side = max(2, h / 6) & ~1
        guard w > side else { return }
        let sx = ((tick * 8) % (w - side)) & ~1, sy = (h / 2 - side / 2) & ~1
        let b = bars[6]
        for r in sy..<min(h, sy + side) {
            (p + r * w + sx).update(repeating: b.y, count: side)
            if r & 1 == 0 {
                let vu = p + w * h + (r / 2) * w + sx
                var c = 0
                while c < side {
                    vu[c] = b.v
                    vu[c + 1] = b.u
                    c += 2
                }
            }
        }
    }
}
