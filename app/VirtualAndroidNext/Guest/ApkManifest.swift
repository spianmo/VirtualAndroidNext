// SPDX-License-Identifier: GPL-2.0-or-later
//
// What an APK says about itself, read as far as it is cheap (README.md,
// Open in): its zip directory, the compiled AndroidManifest.xml (Android's
// binary XML: a string pool, the resource ids of the attribute names,
// elements with typed attributes), and of that the manifest's package and
// versionName and the application's label when it is a plain string (a
// label from the app's resources is not read: that needs resources.arsc).
// Foundation and Compression only.
import Compression
import Foundation

struct ApkManifest: Equatable, Sendable {
    var package = ""
    var versionName = ""
    /// The application's label when the manifest holds it as text
    var label = ""

    /// The file's manifest; nil when it is no zip archive, has no manifest
    /// or one that is not Android's binary XML. It reads the file: call it
    /// off the main actor.
    static func read(_ url: URL) -> ApkManifest? {
        guard let h = try? FileHandle(forReadingFrom: url) else { return nil }
        defer { try? h.close() }
        guard let entries = ZipDirectory.entries(h),
              let e = entries.first(where: { $0.name == "AndroidManifest.xml" }),
              let data = ZipDirectory.data(h, e, limit: 4 << 20) else { return nil }
        return parse(data)
    }

    /// The binary XML's manifest and application elements; nil, never a
    /// trap, for a damaged one (each chunk's header within the chunk, each
    /// read within the chunk it belongs to)
    static func parse(_ data: Data) -> ApkManifest? {
        let b = [UInt8](data)
        guard b.count >= 8, le16(b, 0) == 0x0003 else { return nil }
        var strings: [String] = []
        var ids: [UInt32] = []
        var out = ApkManifest()
        var seenManifest = false
        var at = Int(le16(b, 2))
        while at + 8 <= b.count {
            let type = le16(b, at), header = Int(le16(b, at + 2)), size = Int(le32(b, at + 4))
            guard size >= 8, header >= 8, header <= size, at + size <= b.count else { break }
            switch type {
            case 0x0001:
                strings = stringPool(b, at, header, size) ?? []
            case 0x0180:
                ids = stride(from: at + header, to: at + size - 3, by: 4).map { le32(b, $0) }
            // the node's header (16 bytes), then the element's 20
            case 0x0102 where header >= 16 && header + 20 <= size:
                let ext = at + header
                let name = string(strings, le32(b, ext + 4))
                let attrStart = Int(le16(b, ext + 8)), attrSize = Int(le16(b, ext + 10)), count = Int(le16(b, ext + 12))
                guard attrSize >= 20 else { break }
                for i in 0..<count {
                    let a = ext + attrStart + i * attrSize
                    guard a + 20 <= at + size else { break }
                    let attr = le32(b, a + 4)
                    let attrName = string(strings, attr)
                    let id = Int(attr) < ids.count ? ids[Int(attr)] : 0
                    let raw = le32(b, a + 8), dataType = b[a + 15], value = le32(b, a + 16)
                    let text = raw != 0xffff_ffff ? string(strings, raw) : (dataType == 0x03 ? string(strings, value) : "")
                    if name == "manifest" {
                        if attrName == "package" { out.package = text }
                        if id == 0x0101_021c || (id == 0 && attrName == "versionName") { out.versionName = text }
                    } else if name == "application", id == 0x0101_0001 || (id == 0 && attrName == "label") {
                        out.label = text
                    }
                }
                if name == "manifest" { seenManifest = true }
                if name == "application" { return out }
            default:
                break
            }
            at += size
        }
        return seenManifest ? out : nil
    }

    private static func stringPool(_ b: [UInt8], _ at: Int, _ header: Int, _ size: Int) -> [String]? {
        // the pool's header: 28 bytes, within the chunk
        guard header >= 28, header <= size else { return nil }
        let count = Int(le32(b, at + 8)), utf8 = le32(b, at + 16) & 0x100 != 0, start = Int(le32(b, at + 20))
        guard count < 1 << 20, at + header + count * 4 <= at + size else { return nil }
        var out: [String] = []
        out.reserveCapacity(count)
        for i in 0..<count {
            var p = at + start + Int(le32(b, at + header + i * 4))
            guard p < at + size else { return nil }
            if utf8 {
                // its UTF-16 length, then its UTF-8 length, each 1 or 2 bytes
                func length() -> Int {
                    guard p < b.count else { return 0 }
                    var n = Int(b[p])
                    p += 1
                    if n & 0x80 != 0, p < b.count {
                        n = (n & 0x7f) << 8 | Int(b[p])
                        p += 1
                    }
                    return n
                }
                _ = length()
                let n = length()
                guard p + n <= at + size else { return nil }
                out.append(String(decoding: b[p..<(p + n)], as: UTF8.self))
            } else {
                guard p + 2 <= at + size else { return nil }
                var n = Int(le16(b, p))
                p += 2
                if n & 0x8000 != 0, p + 2 <= at + size {
                    n = (n & 0x7fff) << 16 | Int(le16(b, p))
                    p += 2
                }
                guard p + 2 * n <= at + size else { return nil }
                let units = (0..<n).map { le16(b, p + 2 * $0) }
                out.append(String(decoding: units, as: UTF16.self))
            }
        }
        return out
    }

    private static func string(_ strings: [String], _ index: UInt32) -> String {
        Int(index) < strings.count ? strings[Int(index)] : ""
    }

    // 0 past the end: a check missed above reads nothing, it does not trap
    fileprivate static func le16(_ b: [UInt8], _ i: Int) -> UInt16 {
        guard i >= 0, i <= b.count - 2 else { return 0 }
        return UInt16(b[i]) | UInt16(b[i + 1]) << 8
    }
    fileprivate static func le32(_ b: [UInt8], _ i: Int) -> UInt32 {
        guard i >= 0, i <= b.count - 4 else { return 0 }
        return UInt32(b[i]) | UInt32(b[i + 1]) << 8 | UInt32(b[i + 2]) << 16 | UInt32(b[i + 3]) << 24
    }
}

/// A zip archive's directory and an entry's bytes (stored or deflated)
enum ZipDirectory {
    struct Entry: Equatable, Sendable {
        var name: String
        var method: UInt16
        var compressed: UInt64
        var size: UInt64
        var header: UInt64
    }

    static func entries(_ h: FileHandle) -> [Entry]? {
        guard let size = try? h.seekToEnd(), size >= 22 else { return nil }
        let tail = min(size, 65_557)
        guard (try? h.seek(toOffset: size - tail)) != nil, let end = try? h.read(upToCount: Int(tail)) else { return nil }
        let e = [UInt8](end)
        guard let eocd = stride(from: e.count - 22, through: 0, by: -1).first(where: { le32(e, $0) == 0x0605_4b50 })
        else { return nil }
        var count = UInt64(ApkManifest.le16(e, eocd + 10))
        var dirSize = UInt64(le32(e, eocd + 12)), dirOffset = UInt64(le32(e, eocd + 16))
        if count == 0xffff || dirSize == 0xffff_ffff || dirOffset == 0xffff_ffff, eocd >= 20,
           le32(e, eocd - 20) == 0x0706_4b50 {
            let at = le64(e, eocd - 12)
            guard size >= 56, at <= size - 56, (try? h.seek(toOffset: at)) != nil,
                  let rec = try? h.read(upToCount: 56), rec.count == 56, le32([UInt8](rec), 0) == 0x0606_4b50
            else { return nil }
            let r = [UInt8](rec)
            count = le64(r, 32)
            dirSize = le64(r, 40)
            dirOffset = le64(r, 48)
        }
        guard dirOffset <= size, dirSize <= size - dirOffset, dirSize < 64 << 20,
              (try? h.seek(toOffset: dirOffset)) != nil, let dirData = try? h.read(upToCount: Int(dirSize)),
              dirData.count == Int(dirSize) else { return nil }
        let d = [UInt8](dirData)
        var out: [Entry] = []
        var at = 0
        for _ in 0..<count {
            guard at + 46 <= d.count, le32(d, at) == 0x0201_4b50 else { return nil }
            let nameLen = Int(ApkManifest.le16(d, at + 28)), extraLen = Int(ApkManifest.le16(d, at + 30))
            let commentLen = Int(ApkManifest.le16(d, at + 32))
            guard at + 46 + nameLen + extraLen + commentLen <= d.count else { return nil }
            var entry = Entry(name: String(decoding: d[(at + 46)..<(at + 46 + nameLen)], as: UTF8.self),
                              method: ApkManifest.le16(d, at + 10), compressed: UInt64(le32(d, at + 20)),
                              size: UInt64(le32(d, at + 24)), header: UInt64(le32(d, at + 42)))
            // ZIP64: the values whose 32-bit fields are all ones, in order
            var x = at + 46 + nameLen
            let xEnd = x + extraLen
            while x + 4 <= xEnd {
                let tag = ApkManifest.le16(d, x), len = Int(ApkManifest.le16(d, x + 2))
                guard x + 4 + len <= xEnd else { break }
                if tag == 1 {
                    var v = x + 4
                    for field in [\Entry.size, \Entry.compressed, \Entry.header] where entry[keyPath: field] == 0xffff_ffff {
                        guard v + 8 <= x + 4 + len else { break }
                        entry[keyPath: field] = le64(d, v)
                        v += 8
                    }
                }
                x += 4 + len
            }
            out.append(entry)
            at += 46 + nameLen + extraLen + commentLen
        }
        return out
    }

    /// An entry's bytes, nil past `limit` or for another method or a
    /// damaged entry
    static func data(_ h: FileHandle, _ e: Entry, limit: Int) -> Data? {
        guard e.size <= UInt64(limit), e.compressed <= UInt64(limit) * 2 + 1024,
              (try? h.seek(toOffset: e.header)) != nil, let local = try? h.read(upToCount: 30), local.count == 30
        else { return nil }
        let l = [UInt8](local)
        guard le32(l, 0) == 0x0403_4b50 else { return nil }
        let start = e.header + 30 + UInt64(ApkManifest.le16(l, 26)) + UInt64(ApkManifest.le16(l, 28))
        guard (try? h.seek(toOffset: start)) != nil, let body = try? h.read(upToCount: Int(e.compressed)),
              body.count == Int(e.compressed) else { return nil }
        switch e.method {
        case 0:
            return body
        case 8:
            guard e.size > 0 else { return Data() }
            guard !body.isEmpty else { return nil }
            var out = Data(count: Int(e.size))
            let n = out.withUnsafeMutableBytes { dst in
                body.withUnsafeBytes { src in
                    // COMPRESSION_ZLIB: raw DEFLATE (RFC 1951), a zip entry's method 8
                    compression_decode_buffer(dst.bindMemory(to: UInt8.self).baseAddress!, Int(e.size),
                                              src.bindMemory(to: UInt8.self).baseAddress!, body.count, nil,
                                              COMPRESSION_ZLIB)
                }
            }
            return n == Int(e.size) ? out : nil
        default:
            return nil
        }
    }

    private static func le32(_ b: [UInt8], _ i: Int) -> UInt32 { ApkManifest.le32(b, i) }
    private static func le64(_ b: [UInt8], _ i: Int) -> UInt64 { UInt64(le32(b, i)) | UInt64(le32(b, i + 4)) << 32 }
}
