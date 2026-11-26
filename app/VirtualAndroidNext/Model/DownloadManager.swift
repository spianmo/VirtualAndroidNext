// SPDX-License-Identifier: GPL-2.0-or-later
//
// Downloads image archives with URLSession (pause and resume through resume
// data), then verifies the SHA-1 and installs through the images library on
// a serial background queue. Files of a job, below <store>/downloads/:
//
//   <store-id>-r<rev>.zip        the finished archive until it is installed
//   <store-id>-r<rev>.resume     URLSession resume data of a paused download
//   <store-id>-r<rev>.job.json   the package and the accepted licence, so a
//                                paused job survives a relaunch
//
// The paths depend only on the package, so a cancelled job and a new job of
// the same image share them. Only the job that owns them deletes them, on the
// main actor (an install run owns its job while its CancelFlag is the job's
// current one), and cancel() stops the delegate from moving a finishing
// transfer into place.
import Foundation

enum DownloadRetry: Equatable, Sendable {
    /// Start the download again from the beginning.
    case download
    /// Continue from the saved resume data.
    case resume
    /// The archive is on disk; verify and install it again.
    case install
}

enum DownloadPhase: Equatable, Sendable {
    case downloading(received: Int64, expected: Int64)
    case paused(received: Int64, expected: Int64)
    case verifying(Double)
    case installing(Double)
    case failed(message: String, retry: DownloadRetry)

    var isActive: Bool {
        switch self {
        case .downloading, .verifying, .installing: return true
        case .paused, .failed: return false
        }
    }
}

struct DownloadJob: Identifiable, Equatable, Sendable {
    var id: CatalogImage.ID { image.id }
    var image: CatalogImage
    var licenseSHA1: String
    var phase: DownloadPhase

    /// 0...1 for a progress bar; nil when unknown.
    var fraction: Double? {
        switch phase {
        case .downloading(let r, let e), .paused(let r, let e):
            let total = e > 0 ? e : Int64(clamping: image.size)
            return total > 0 ? min(1, Double(r) / Double(total)) : nil
        case .verifying(let f), .installing(let f):
            return f
        case .failed:
            return nil
        }
    }
}

/// A flag the install queue polls through the progress callback; its
/// identity also names one install run.
final class CancelFlag: @unchecked Sendable {
    private let lock = NSLock()
    private var value = false

    var isSet: Bool {
        lock.lock()
        defer { lock.unlock() }
        return value
    }

    func set() {
        lock.lock()
        value = true
        lock.unlock()
    }
}

/// <store-id>-r<rev>.job.json
struct JobRecord: Codable {
    var image: CatalogImage
    var licenseSHA1: String
}

@MainActor
final class DownloadManager: ObservableObject {
    @Published private(set) var jobs: [CatalogImage.ID: DownloadJob] = [:]

    /// Called after an image was installed (the store changed).
    var onInstalled: ((URL) -> Void)?

    private let paths: AppPaths
    private let profiles: ProfileSet?
    private let delegate: DownloadDelegate
    private let session: URLSession
    private var tasks: [CatalogImage.ID: URLSessionDownloadTask] = [:]
    private var taskOwners: [Int: CatalogImage.ID] = [:]
    private var pausing: Set<CatalogImage.ID> = []
    private var catalogs: [CatalogImage.ID: ImageCatalog] = [:]
    private var cancelFlags: [CatalogImage.ID: CancelFlag] = [:]
    /// Serial: one verify and install at a time.
    let installQueue = DispatchQueue(label: "VirtualAndroidNext.install", qos: .userInitiated)
    private var lastProgressPost: [CatalogImage.ID: Date] = [:]

    init(paths: AppPaths, profiles: ProfileSet?) {
        self.paths = paths
        self.profiles = profiles
        let config = URLSessionConfiguration.default
        // No data for 60 s fails the transfer (with resume data); a whole
        // archive must arrive within 6 hours.
        config.timeoutIntervalForRequest = 60
        config.timeoutIntervalForResource = 6 * 3600
        config.waitsForConnectivity = false
        config.httpMaximumConnectionsPerHost = 2
        config.requestCachePolicy = .reloadIgnoringLocalCacheData
        let delegate = DownloadDelegate()
        let queue = OperationQueue()
        queue.maxConcurrentOperationCount = 1
        queue.name = "VirtualAndroidNext.downloads"
        self.delegate = delegate
        session = URLSession(configuration: config, delegate: delegate, delegateQueue: queue)
        delegate.owner = self
    }

    // MARK: Files

    private func baseName(_ image: CatalogImage) -> String { "\(image.storeID)-r\(image.revision)" }

    private static let fileSuffixes = [".job.json", ".zip", ".resume"]

    /// The job base name of a file in downloads/; nil for a foreign file.
    private static func jobBaseName(of file: URL) -> String? {
        let name = file.lastPathComponent
        guard let suffix = fileSuffixes.first(where: { name.hasSuffix($0) }) else { return nil }
        return String(name.dropLast(suffix.count))
    }

    func archiveURL(for image: CatalogImage) -> URL {
        paths.downloads.appendingPathComponent(baseName(image) + ".zip")
    }

    func resumeDataURL(for image: CatalogImage) -> URL {
        paths.downloads.appendingPathComponent(baseName(image) + ".resume")
    }

    private func recordURL(for image: CatalogImage) -> URL {
        paths.downloads.appendingPathComponent(baseName(image) + ".job.json")
    }

    private func removeFiles(of image: CatalogImage) {
        let fm = FileManager.default
        for url in [archiveURL(for: image), resumeDataURL(for: image), recordURL(for: image)] {
            try? fm.removeItem(at: url)
        }
    }

    // MARK: Actions

    /// Starts (or restarts) the download of `image`; `catalog` is the
    /// catalog the package came from (identity and SHA-1 for the install).
    func start(_ image: CatalogImage, catalog: ImageCatalog, licenseSHA1: String) {
        if let job = jobs[image.id], job.phase.isActive { return }
        guard let url = URL(string: image.url) else {
            jobs[image.id] = DownloadJob(image: image, licenseSHA1: licenseSHA1,
                                         phase: .failed(message: String(localized: "bad archive URL \(image.url)",
                                                                           comment: "Download error; the URL"),
                                                       retry: .download))
            return
        }
        catalogs[image.id] = catalog
        try? FileManager.default.createDirectory(at: paths.downloads, withIntermediateDirectories: true)
        if let data = try? JSONEncoder().encode(JobRecord(image: image, licenseSHA1: licenseSHA1)) {
            try? data.write(to: recordURL(for: image), options: .atomic)
        }
        try? FileManager.default.removeItem(at: resumeDataURL(for: image))
        try? FileManager.default.removeItem(at: archiveURL(for: image))
        jobs[image.id] = DownloadJob(image: image, licenseSHA1: licenseSHA1,
                                     phase: .downloading(received: 0, expected: Int64(clamping: image.size)))
        // dl.google.com gzips archives for clients that accept it; byte
        // ranges of that stream cannot be resumed, so ask for the file as is.
        var request = URLRequest(url: url)
        request.setValue("identity", forHTTPHeaderField: "Accept-Encoding")
        launch(session.downloadTask(with: request), for: image)
    }

    /// Stops the transfer and keeps its resume data; the job shows as
    /// paused once the data is saved. A transfer that finished before the
    /// pause reached it is installed instead (transferCompleted).
    func pause(_ id: CatalogImage.ID) {
        guard let task = tasks[id], let job = jobs[id], case .downloading = job.phase else { return }
        pausing.insert(id)
        let resumeURL = resumeDataURL(for: job.image)
        let taskID = task.taskIdentifier
        task.cancel(byProducingResumeData: { data in
            Task { @MainActor [weak self] in
                // Not if the job was cancelled and started again meanwhile.
                guard let self, self.tasks[id].map({ $0.taskIdentifier == taskID }) ?? true,
                      let current = self.jobs[id], case .downloading(let r, let e) = current.phase else {
                    return
                }
                if let data, (try? data.write(to: resumeURL, options: .atomic)) != nil {
                    self.jobs[id]?.phase = .paused(received: r, expected: e)
                } else {
                    self.jobs[id]?.phase = .failed(message: String(localized: "This download cannot be resumed; start it again.",
                                                                                   comment: "Download error"),
                                                   retry: .download)
                }
            }
        })
    }

    /// Resume, or retry a failed step.
    func resume(_ id: CatalogImage.ID, catalog: ImageCatalog?) {
        guard let job = jobs[id] else { return }
        if let catalog {
            catalogs[id] = catalog
        }
        let retry: DownloadRetry
        switch job.phase {
        case .paused: retry = .resume
        case .failed(_, let r): retry = r
        default: return
        }
        switch retry {
        case .install:
            installArchive(id)
        case .resume:
            if let data = try? Data(contentsOf: resumeDataURL(for: job.image)) {
                let (r, e) = receivedBytes(job.phase)
                jobs[id]?.phase = .downloading(received: r, expected: e)
                launch(session.downloadTask(withResumeData: data), for: job.image)
            } else {
                restart(job)
            }
        case .download:
            restart(job)
        }
    }

    private func restart(_ job: DownloadJob) {
        guard let catalog = catalogs[job.id] else {
            jobs[job.id]?.phase = .failed(message: String(localized: "The catalog is not loaded yet.",
                                                          comment: "Download error"), retry: .download)
            return
        }
        jobs[job.id] = nil
        start(job.image, catalog: catalog, licenseSHA1: job.licenseSHA1)
    }

    /// Stops the job and deletes its files at once. An install run still
    /// working on them stops at its next progress call, and its result is
    /// dropped, so a new job of the same image may start right away.
    func cancel(_ id: CatalogImage.ID) {
        guard let job = jobs[id] else { return }
        cancelFlags.removeValue(forKey: id)?.set()
        if let task = tasks[id] {
            // A transfer that finishes now is not moved into place.
            delegate.clearDestination(for: task.taskIdentifier)
            taskOwners[task.taskIdentifier] = nil
            task.cancel()
        }
        tasks[id] = nil
        pausing.remove(id)
        jobs[id] = nil
        catalogs[id] = nil
        removeFiles(of: job.image)
    }

    /// Jobs a previous run left: paused downloads and archives not yet
    /// installed. They resume with the catalog given to resume(). A job of
    /// an image that `isInstalled` (the app stopped after the install) and
    /// files without a job record are deleted.
    func restore(isInstalled: (CatalogImage) -> Bool = { _ in false }) {
        let fm = FileManager.default
        guard let files = try? fm.contentsOfDirectory(at: paths.downloads, includingPropertiesForKeys: nil) else {
            return
        }
        var kept = Set(jobs.values.map { baseName($0.image) })
        for file in files where file.lastPathComponent.hasSuffix(".job.json") {
            guard let data = try? Data(contentsOf: file),
                  let record = try? JSONDecoder().decode(JobRecord.self, from: data) else {
                try? fm.removeItem(at: file)
                continue
            }
            let image = record.image
            guard jobs[image.id] == nil else { continue }
            if isInstalled(image) {
                removeFiles(of: image)
                continue
            }
            kept.insert(baseName(image))
            let archive = archiveURL(for: image)
            let phase: DownloadPhase
            if let size = (try? fm.attributesOfItem(atPath: archive.path))?[.size] as? UInt64, size == image.size {
                phase = .failed(message: String(localized: "The install did not finish.", comment: "Download error"),
                                retry: .install)
            } else if fm.fileExists(atPath: resumeDataURL(for: image).path) {
                phase = .paused(received: 0, expected: Int64(clamping: image.size))
            } else {
                phase = .failed(message: String(localized: "The download was interrupted.", comment: "Download error"),
                                retry: .download)
            }
            jobs[image.id] = DownloadJob(image: image, licenseSHA1: record.licenseSHA1, phase: phase)
        }
        for file in files where !kept.contains(Self.jobBaseName(of: file) ?? "") {
            try? fm.removeItem(at: file)
        }
    }

    // MARK: Transfer

    private func launch(_ task: URLSessionDownloadTask, for image: CatalogImage) {
        tasks[image.id] = task
        taskOwners[task.taskIdentifier] = image.id
        pausing.remove(image.id)
        delegate.setDestination(archiveURL(for: image), for: task.taskIdentifier)
        task.resume()
    }

    private func receivedBytes(_ phase: DownloadPhase) -> (Int64, Int64) {
        switch phase {
        case .downloading(let r, let e), .paused(let r, let e): return (r, e)
        default: return (0, 0)
        }
    }

    fileprivate func transferProgress(task: Int, written: Int64, expected: Int64) {
        guard let id = taskOwners[task], tasks[id]?.taskIdentifier == task, !pausing.contains(id),
              let job = jobs[id], case .downloading = job.phase else { return }
        let now = Date()
        if let last = lastProgressPost[id], now.timeIntervalSince(last) < 0.2 && written < expected {
            return
        }
        lastProgressPost[id] = now
        jobs[id]?.phase = .downloading(received: written,
                                       expected: expected > 0 ? expected : Int64(clamping: job.image.size))
    }

    fileprivate func transferCompleted(task: Int, error: Error?, resumeData: Data?, fileReady: Bool) {
        guard let id = taskOwners.removeValue(forKey: task) else { return }
        // A task that was cancelled, or replaced by a resumed one, no longer
        // speaks for the job.
        guard tasks[id]?.taskIdentifier == task else { return }
        tasks[id] = nil
        guard let job = jobs[id] else { return }
        let pauseRequested = pausing.remove(id) != nil
        if error == nil && fileReady {
            // The archive is complete, even if a pause came too late to stop
            // the transfer (its handler then has no resume data).
            try? FileManager.default.removeItem(at: resumeDataURL(for: job.image))
            installArchive(id)
            return
        }
        if pauseRequested {
            return   // pause() owns the state
        }
        if let error {
            if let resumeData {
                try? resumeData.write(to: resumeDataURL(for: job.image), options: .atomic)
                jobs[id]?.phase = .failed(message: error.localizedDescription, retry: .resume)
            } else {
                try? FileManager.default.removeItem(at: resumeDataURL(for: job.image))
                jobs[id]?.phase = .failed(message: error.localizedDescription, retry: .download)
            }
            return
        }
        jobs[id]?.phase = .failed(message: delegate.failure(for: task) ?? String(localized: "The download produced no file.", comment: "Download error"),
                                  retry: .download)
    }

    // MARK: Verify and install

    private func installArchive(_ id: CatalogImage.ID) {
        guard let job = jobs[id] else { return }
        guard let catalog = catalogs[id] else {
            jobs[id]?.phase = .failed(message: String(localized: "The catalog is not loaded yet.",
                                                      comment: "Download error"), retry: .install)
            return
        }
        let image = job.image
        let zip = archiveURL(for: image)
        let store = paths.store
        let profiles = self.profiles
        let flag = CancelFlag()
        cancelFlags[id] = flag
        jobs[id]?.phase = .verifying(0)
        let request = Images.InstallRequest(source: zip, store: store, packagePath: image.path,
                                            revision: image.revision, licenseSHA1: job.licenseSHA1)
        installQueue.async { [weak self] in
            // Cancelled while an earlier install held the queue: cancel()
            // already removed the job and its files.
            guard !flag.isSet else { return }
            let reporter = ProgressReporter { phase in
                Task { @MainActor [weak self] in self?.installProgress(id, flag, phase) }
            }
            let result: Result<URL, InstallFailure>
            var verified = false
            do {
                try Images.verify(file: zip, sha1: image.sha1, size: image.size) { _, done, total in
                    reporter.post(.verifying(total > 0 ? Double(done) / Double(total) : 0))
                    return !flag.isSet
                }
                verified = true
                let dir = try Images.install(request, catalog: catalog, profiles: profiles) { stage, done, total in
                    let f = total > 0 ? Double(done) / Double(total) : 0
                    // The library verifies again before it extracts.
                    reporter.post(stage == "verify" ? .verifying(f) : .installing(f))
                    return !flag.isSet
                }
                result = .success(dir)
            } catch {
                // the app's line, then the library's error (ImagesError:
                // its kind's words, its own on a line under them)
                let what = verified
                    ? String(localized: "Install failed.", comment: "Install error; the library's reason follows")
                    : String(localized: "Verification failed; the download was deleted.",
                             comment: "Verification error; the library's reason follows")
                let message = what + "\n" + error.localizedDescription
                result = .failure(InstallFailure(message: message, verified: verified))
            }
            Task { @MainActor [weak self] in self?.installFinished(id, flag, result) }
        }
    }

    private func installProgress(_ id: CatalogImage.ID, _ flag: CancelFlag, _ phase: DownloadPhase) {
        guard cancelFlags[id] === flag, let job = jobs[id] else { return }
        switch job.phase {
        case .verifying, .installing: jobs[id]?.phase = phase
        default: break
        }
    }

    /// The end of the install run `flag`. Its job and files are touched only
    /// while the run still owns the job; after cancel() they are gone or
    /// belong to a new job of the same image.
    private func installFinished(_ id: CatalogImage.ID, _ flag: CancelFlag, _ result: Result<URL, InstallFailure>) {
        let owner = cancelFlags[id] === flag
        if owner {
            cancelFlags[id] = nil
        }
        switch result {
        case .success(let dir):
            if owner, let job = jobs[id] {
                removeFiles(of: job.image)
                jobs[id] = nil
                catalogs[id] = nil
            }
            onInstalled?(dir)   // the store changed either way
        case .failure(let f):
            guard owner, let job = jobs[id] else { return }
            if !f.verified {
                removeFiles(of: job.image)   // a corrupt download is useless
            }
            jobs[id]?.phase = .failed(message: f.message, retry: f.verified ? .install : .download)
        }
    }
}

private struct InstallFailure: Error {
    var message: String
    var verified: Bool
}

/// Posts at most one update per 1 % of progress or phase change.
private final class ProgressReporter: @unchecked Sendable {
    private let sink: (DownloadPhase) -> Void
    private var last: DownloadPhase?

    init(_ sink: @escaping (DownloadPhase) -> Void) { self.sink = sink }

    func post(_ phase: DownloadPhase) {
        if let last, Self.close(last, phase) { return }
        last = phase
        sink(phase)
    }

    private static func close(_ a: DownloadPhase, _ b: DownloadPhase) -> Bool {
        switch (a, b) {
        case (.verifying(let x), .verifying(let y)), (.installing(let x), .installing(let y)):
            return abs(x - y) < 0.01 && y < 1
        default:
            return false
        }
    }
}

/// URLSession's delegate. The finished file must be moved inside
/// didFinishDownloadingTo, so destinations are kept here under a lock;
/// everything else is forwarded to the manager on the main actor.
final class DownloadDelegate: NSObject, URLSessionDownloadDelegate, @unchecked Sendable {
    weak var owner: DownloadManager?
    private let lock = NSLock()
    private var destinations: [Int: URL] = [:]
    private var ready: Set<Int> = []
    private var failures: [Int: String] = [:]

    func setDestination(_ url: URL, for task: Int) {
        lock.lock()
        destinations[task] = url
        lock.unlock()
    }

    /// After this returns, the task's file is not moved into place (the
    /// move happens under the same lock).
    func clearDestination(for task: Int) {
        lock.lock()
        destinations[task] = nil
        lock.unlock()
    }

    func failure(for task: Int) -> String? {
        lock.lock()
        defer { lock.unlock() }
        return failures.removeValue(forKey: task)
    }

    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didWriteData bytesWritten: Int64,
                    totalBytesWritten: Int64, totalBytesExpectedToWrite: Int64) {
        let id = downloadTask.taskIdentifier
        Task { @MainActor [weak owner] in
            owner?.transferProgress(task: id, written: totalBytesWritten, expected: totalBytesExpectedToWrite)
        }
    }

    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {
        let id = downloadTask.taskIdentifier
        lock.lock()
        defer { lock.unlock() }
        var problem: String?
        if let http = downloadTask.response as? HTTPURLResponse, !(200..<300).contains(http.statusCode) {
            problem = String(localized: "The server answered HTTP \(http.statusCode).",
                             comment: "Download error; the HTTP status code")
        } else if let dest = destinations[id] {
            do {
                let fm = FileManager.default
                try? fm.removeItem(at: dest)
                try fm.moveItem(at: location, to: dest)
            } catch {
                problem = String(localized: "Cannot keep the download: \(error.localizedDescription)",
                                 comment: "Download error; the system's reason")
            }
        } else {
            problem = String(localized: "The download has no destination.", comment: "Download error")
        }
        if let problem {
            failures[id] = problem
        } else {
            ready.insert(id)
        }
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        let id = task.taskIdentifier
        let resumeData = (error as NSError?)?.userInfo[NSURLSessionDownloadTaskResumeData] as? Data
        lock.lock()
        let fileReady = ready.remove(id) != nil
        destinations[id] = nil
        lock.unlock()
        Task { @MainActor [weak owner] in
            owner?.transferCompleted(task: id, error: error, resumeData: resumeData, fileReady: fileReady)
        }
    }
}
