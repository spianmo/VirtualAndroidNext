// SPDX-License-Identifier: GPL-2.0-or-later
//
// The words of a guest's state and failures (GuestVM/GuestStatus.swift)
// and of the images library's errors (Core/ImagesErrorKind.swift) in
// English and in Simplified Chinese, from the String Catalog the test
// bundle carries (Support/Localizable.xcstrings, compiled into its en and
// zh-Hans .lproj): each state's text, the boot's number in the locale's
// numbers and an exit status's digits as they are, the runtime's reasons
// (in the shapes runtime/src gives them) sorted into their kinds
// (each kind's title in both languages, the reason as the detail line, a
// reason of no known kind under the general title), the app's own kinds
// without a detail, the session log's English; the images library's
// errors likewise, and the licences' warnings.
import Foundation
import XCTest

final class GuestStatusTests: XCTestCase {
    private let en = Locale(identifier: "en_US")
    private let zh = Locale(identifier: "zh_Hans_CN")

    /// The test bundle's catalog in one language
    private func lproj(_ language: String) throws -> Bundle {
        let url = try XCTUnwrap(Bundle(for: Self.self).url(forResource: language, withExtension: "lproj"),
                                "\(language).lproj in the test bundle")
        return try XCTUnwrap(Bundle(url: url))
    }

    private func isChinese(_ s: String) -> Bool {
        s.range(of: "\\p{Han}", options: .regularExpression) != nil
    }

    func testStatesInEnglishAndChinese() throws {
        let enB = try lproj("en"), zhB = try lproj("zh-Hans")
        let cases: [(GuestStatus, String, String)] = [
            (.notStarted, "Not started", "未启动"),
            (.preparing, "Preparing the virtual device…", "正在准备虚拟设备…"),
            (.settlingPeripherals, "Checking the permissions…", "正在检查权限…"),
            (.loadingKernel, "Loading the kernel…", "正在加载内核…"),
            (.booting(run: 1), "Booting…", "正在启动…"),
            (.booting(run: 3), "Booting (run 3)…", "正在启动（第 3 次）…"),
            (.running, "Running", "运行中"),
            (.rebooting, "Rebooting…", "正在重新启动…"),
            (.stopping, "Stopping…", "正在停止…"),
            (.stopped, "Stopped", "已停止"),
            (.halted(status: 2), "Android stopped (status 2)", "Android 已停止（状态 2）"),
            (.failed(GuestFailure(.noGuest)), "This build cannot run Android.", "此版本无法运行 Android。"),
        ]
        for (status, english, chinese) in cases {
            XCTAssertEqual(status.text(bundle: enB, locale: en), english, "\(status)")
            XCTAssertEqual(status.text(bundle: zhB, locale: zh), chinese, "\(status)")
        }
        // an exit status is a code: its digits without the locale's grouping
        XCTAssertEqual(GuestStatus.halted(status: 1234).text(bundle: enB, locale: en), "Android stopped (status 1234)")
        XCTAssertEqual(GuestStatus.halted(status: 1234).text(bundle: enB, locale: Locale(identifier: "de_DE")),
                       "Android stopped (status 1234)")
        XCTAssertEqual(GuestStatus.halted(status: 1234).text(bundle: zhB, locale: zh), "Android 已停止（状态 1234）")
        // the UI tests' names of the states, and the session log's English
        XCTAssertEqual(GuestStatus.preparing.id, "preparing")
        XCTAssertEqual(GuestStatus.settlingPeripherals.id, "settlingPeripherals")
        XCTAssertEqual(GuestStatus.booting(run: 2).logText, "booting (run 2)")
        XCTAssertEqual(GuestStatus.failed(GuestFailure(runtime: "the kernel panicked: Oops")).logText,
                       "failed: the kernel panicked: Oops")
        XCTAssertEqual(GuestStatus.failed(GuestFailure(.peripherals, "bad sensors")).logText,
                       "failed: the host's peripherals: bad sensors")
        // a build without a guest: its own reason in the log when it has one (the viewer's)
        XCTAssertEqual(GuestFailure(.noGuest).logText, "this build has no guest (a core without the guest's frameworks)")
        XCTAssertEqual(GuestFailure(.noGuest, "the kernel package is not in the application").logText,
                       "this build has no guest: the kernel package is not in the application")
    }

    /// The runtime's reasons as runtime/src words them, each in its kind
    func testTheRuntimesReasonsInTheirKinds() throws {
        let enB = try lproj("en"), zhB = try lproj("zh-Hans")
        // the kernel package's path, as the kernel host puts it before its image's words
        let kernel = "/app/Frameworks/VanKernel.framework/VanKernel"
        let reasons: [(String, GuestFailure.Kind)] = [
            ("the process may use 900 MiB: too little for a guest (1024 MiB and 600 MiB for the renderer, the engine "
             + "and the host)", .memory),
            ("cannot reserve the window: Cannot allocate memory", .memory),
            ("the display 1440x3120 cannot start: the renderer's surface is too large", .display),
            ("a guest exists in this process", .busy),
            ("the guest runs", .busy),
            ("too many vCPUs", .vcpus),
            ("at most 8 vCPUs", .vcpus),
            ("no boot.json in /data/instance (run vanimg prepare)", .instance),
            ("boot.json: format 2 with ram_mib and kernel_cmdline expected", .instance),
            (kernel + ": not an aarch64 image", .kernelLoad),
            (kernel + ": not a position-independent image (ET_DYN)", .kernelLoad),
            (kernel + ": the image has no bridge ABI note (not a freestanding kernel)", .kernelLoad),
            (kernel + ": bridge ABI 3, this host's is 4", .kernelLoad),
            (kernel + ": not a kernel package (no van_kernel_package_anchor)", .kernelLoad),
            (kernel + ": no section __TEXT,__van_kernel", .kernelLoad),
            (kernel + ": the kernel section is not host-page aligned", .kernelLoad),
            ("loading the kernel package: dlopen(" + kernel + ", 0x0002): image not found", .kernelLoad),
            ("the runtime's device ABI does not match", .kernelLoad),
            ("the kernel refused the bridge table", .kernelLoad),
            ("the kernel panicked: VFS: Unable to mount root fs", .kernelPanic),
            ("the kernel's fatal end: out of memory", .kernelEnded),
            // a vCPU that did not stop, alone or after a panic's or a fatal
            // end's words, and the next start in the process
            ("a vCPU did not leave the kernel on the stop request", .stuck),
            ("the kernel panicked: Oops; a vCPU did not leave the kernel on the stop request", .stuck),
            ("the kernel's fatal end: x; a vCPU did not leave the kernel on the stop request", .stuck),
            ("a kernel runs in this process", .stuck),
            // the run a lost GPU context ended, and a later start in the process
            ("the renderer's GPU context was lost (the probe's context reports a reset: glGetGraphicsResetStatusEXT "
             + "0x8255 (unknown)); Android cannot draw again in this process: open the app again", .gpuLost),
            ("network: this build has no network (libslirp)", .network),
            ("/data/instance/options: the kernel's command line cannot carry this path", .other),
            ("console port x has an endpoint", .other),
            ("", .other),
        ]
        var titles: [GuestFailure.Kind: String] = [:]
        for (reason, kind) in reasons {
            let f = GuestFailure(runtime: reason)
            XCTAssertEqual(f.kind, kind, reason)
            XCTAssertEqual(f.detail, reason.isEmpty ? nil : reason, "the runtime's words under the title")
            let english = f.title(bundle: enB, locale: en), chinese = f.title(bundle: zhB, locale: zh)
            XCTAssertFalse(isChinese(english), english)
            XCTAssertTrue(isChinese(chinese), "\(kind): \(chinese)")
            XCTAssertNotEqual(english, chinese)
            if let other = titles[kind] { XCTAssertEqual(other, english) }
            titles[kind] = english
            XCTAssertEqual(f.fullText(bundle: zhB, locale: zh), reason.isEmpty ? chinese : chinese + "\n" + reason)
        }
        XCTAssertEqual(Set(titles.values).count, titles.count, "a title of its own for each kind")
        XCTAssertEqual(GuestFailure(runtime: "console port x has an endpoint").title(bundle: zhB, locale: zh),
                       "Android 出错了。", "a reason of no known kind: the general title")
        XCTAssertEqual(GuestFailure(runtime: "the display 1440x3120 cannot start: x").title(bundle: zhB, locale: zh),
                       "Android 无法以此分辨率启动。请在“分辨率”中选择其他分辨率。")
        // a start after a vCPU that did not stop: the advice to reopen the app
        XCTAssertEqual(GuestFailure(runtime: "a kernel runs in this process").title(bundle: enB, locale: en),
                       "Android did not stop. Close the app and open it again before the next start.")
        // a lost GPU context: the advice to reopen the app, in both languages
        let lost = GuestFailure(runtime: "the renderer's GPU context was lost (x); Android cannot draw again")
        XCTAssertEqual(lost.title(bundle: enB, locale: en),
                       "Android's graphics stopped working. Close the app and open it again to start Android.")
        XCTAssertEqual(lost.title(bundle: zhB, locale: zh), "Android 的图形功能已停止工作。请关闭 App 并重新打开，以启动 Android。")
        XCTAssertEqual(GuestFailure(runtime: kernel + ": bridge ABI 3, this host's is 4").title(bundle: zhB, locale: zh),
                       GuestFailure(.kernelLoad).title(bundle: zhB, locale: zh))
        // van_vm_set_host's refusals: a build without a network is its own kind
        XCTAssertEqual(GuestFailure(peripherals: "network: this build has no network (libslirp)").kind, .network)
        XCTAssertEqual(GuestFailure(peripherals: "camera 0: facing is 0 (back) or 1 (front)").kind, .peripherals)
        XCTAssertEqual(GuestFailure(peripherals: "camera 0: facing is 0 (back) or 1 (front)").logText,
                       "the host's peripherals: camera 0: facing is 0 (back) or 1 (front)")
    }

    /// The app's own failures: its words alone, none of the runtime's
    func testTheAppsOwnFailures() throws {
        let enB = try lproj("en"), zhB = try lproj("zh-Hans")
        for kind: GuestFailure.Kind in [.noGuest, .closing, .imageRemoved] {
            let f = GuestFailure(kind)
            XCTAssertNil(f.detail)
            XCTAssertTrue(isChinese(f.title(bundle: zhB, locale: zh)), "\(kind)")
            XCTAssertFalse(isChinese(f.title(bundle: enB, locale: en)), "\(kind)")
            XCTAssertFalse(f.logText.isEmpty)
            XCTAssertFalse(isChinese(f.logText))
        }
        XCTAssertEqual(GuestFailure(.closing).title(bundle: zhB, locale: zh), "App 正在关闭。")
        // a prepare's: the message shown is the detail, the English the log's
        let prepare = GuestSession.prepareFailure(GuestPrepareError(shown: "无法读取。", english: "cannot read x"))
        XCTAssertEqual(prepare.kind, .prepare)
        XCTAssertEqual(prepare.detail, "无法读取。")
        XCTAssertEqual(prepare.logText, "prepare: cannot read x")
        XCTAssertEqual(prepare.title(bundle: zhB, locale: zh), "无法准备虚拟设备。")
        XCTAssertEqual(GuestSession.prepareFailure(GuestFailure(.imageRemoved)), GuestFailure(.imageRemoved))
    }

    /// The images library's errors as images/src words them, each in its kind
    func testTheImagesLibrarysErrorsInTheirKinds() throws {
        let enB = try lproj("en"), zhB = try lproj("zh-Hans")
        let failed: Int32 = 1, argument: Int32 = 3
        let errors: [(Int32, String, ImagesError.Kind)] = [
            (failed, "/store/x.zip: SHA-1 0123, expected 4567", .damaged),
            (failed, "/store/x.zip: size 10, expected 20", .damaged),
            (failed, "system.img: CRC-32 mismatch", .damaged),
            (failed, "/store/x.zip: not a zip file (no end of central directory)", .notArchive),
            (failed, "the image has no system.img", .notArchive),
            (failed, "cannot write /store/staging/system.img: No space left on device", .noSpace),
            (failed, "the image is not supported: ABI x86_64 is not arm64-v8a", .unsupported),
            (failed, "/store/android-37 is already installed", .installed),
            (argument, "/downloads/x.zip does not exist", .missing),
            (argument, "no such image", .missing),
            (argument, "/store/y is not an installed image", .missing),
            (failed, "profile api37 is not in /profiles", .profile),
            (failed, "profile directory /app/profiles does not exist", .profile),
            (failed, "bootconfig: checksum mismatch", .damaged),
            (failed, "LCD density must be 72..1280 dpi", .settings),
            (failed, "skin '1080' is not WxH", .settings),
            (failed, "cannot open /store/x: Permission denied", .files),
            (failed, "out of memory", .memory),
            (failed, "JSON: expected an object", .other),
        ]
        var titles: [ImagesError.Kind: String] = [:]
        for (code, message, kind) in errors {
            let e = ImagesError(code: code, message: message)
            XCTAssertEqual(e.kind, kind, message)
            XCTAssertEqual(e.detail, message)
            let english = e.title(bundle: enB, locale: en), chinese = e.title(bundle: zhB, locale: zh)
            XCTAssertFalse(isChinese(english), english)
            XCTAssertTrue(isChinese(chinese), "\(kind): \(chinese)")
            if let other = titles[kind] { XCTAssertEqual(other, english) }
            titles[kind] = english
            XCTAssertEqual(e.text(bundle: zhB, locale: zh), chinese + "\n" + message, "the library's words on a line")
        }
        XCTAssertEqual(Set(titles.values).count, titles.count, "a title of its own for each kind")
        XCTAssertEqual(ImagesError(code: failed, message: "/x.zip: SHA-1 0, expected 1").title(bundle: zhB, locale: zh),
                       "文件已损坏，请重新下载。")
        XCTAssertEqual(ImagesError(code: failed, message: "JSON: expected an object").title(bundle: zhB, locale: zh),
                       "镜像库报告了错误。", "an error of no known kind: the general title")
        // a cancel: no detail
        let cancelled = ImagesError(code: 2, message: "cancelled")
        XCTAssertEqual(cancelled.kind, .cancelled)
        XCTAssertNil(cancelled.detail)
        XCTAssertEqual(cancelled.text(bundle: zhB, locale: zh), "已取消。")
    }

    /// The licences' warnings in the app's words, in the kinds the images
    /// library tells apart (its English the library's own words)
    func testTheLicenceWarningsInTheirKinds() throws {
        let enB = try lproj("en"), zhB = try lproj("zh-Hans")
        XCTAssertNil(LicenseWarning.kind("android-sdk-license"), "the plain SDK licence: no warning")
        XCTAssertNil(LicenseWarning.text("android-sdk-license", bundle: zhB, locale: zh))
        let cases: [(String, LicenseWarning.Kind)] = [
            ("android-sdk-arm-dbt-license", .armDBT),
            ("android-sdk-preview-license", .preview),
            ("intel-android-extra-license", .other),
        ]
        var texts: Set<String> = []
        for (id, kind) in cases {
            XCTAssertNotNil(Images.licenseWarning(id), "the library warns of \(id)")
            XCTAssertEqual(LicenseWarning.kind(id), kind, id)
            let english = try XCTUnwrap(LicenseWarning.text(id, bundle: enB, locale: en))
            let chinese = try XCTUnwrap(LicenseWarning.text(id, bundle: zhB, locale: zh))
            XCTAssertFalse(isChinese(english), english)
            XCTAssertTrue(isChinese(chinese), chinese)
            texts.insert(english)
        }
        XCTAssertEqual(texts.count, cases.count, "a warning of its own for each kind")
        for id in ["android-sdk-arm-dbt-license", "android-sdk-preview-license"] {
            XCTAssertEqual(LicenseWarning.text(id, bundle: enB, locale: en), Images.licenseWarning(id))
        }
        XCTAssertTrue(try XCTUnwrap(LicenseWarning.text("intel-android-extra-license", bundle: zhB, locale: zh))
            .contains("intel-android-extra-license"), "another licence's warning names it")
    }
}
