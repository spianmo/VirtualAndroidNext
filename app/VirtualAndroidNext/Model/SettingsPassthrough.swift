// SPDX-License-Identifier: GPL-2.0-or-later
//
// The keys of settings.json this build does not know (README.md, Data):
// AppSettings and DeviceSettings decode their own keys into their fields
// and keep every other key's value as it was read (UnknownKeys), and write
// both back, so a build without a setting never erases it.
import Foundation

/// A JSON value as it was read, written back unchanged
enum JSONValue: Codable, Equatable, Sendable {
    case null
    case bool(Bool)
    case integer(Int64)
    case unsigned(UInt64)
    case number(Double)
    case string(String)
    case array([JSONValue])
    case object([String: JSONValue])

    init(from decoder: Decoder) throws {
        let c = try decoder.singleValueContainer()
        if c.decodeNil() {
            self = .null
        } else if let v = try? c.decode(Bool.self) {
            self = .bool(v)
        } else if let v = try? c.decode(Int64.self) {
            self = .integer(v)
        } else if let v = try? c.decode(UInt64.self) {
            self = .unsigned(v)
        } else if let v = try? c.decode(Double.self) {
            self = .number(v)
        } else if let v = try? c.decode(String.self) {
            self = .string(v)
        } else if let v = try? c.decode([JSONValue].self) {
            self = .array(v)
        } else {
            self = .object(try c.decode([String: JSONValue].self))
        }
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.singleValueContainer()
        switch self {
        case .null: try c.encodeNil()
        case let .bool(v): try c.encode(v)
        case let .integer(v): try c.encode(v)
        case let .unsigned(v): try c.encode(v)
        case let .number(v): try c.encode(v)
        case let .string(v): try c.encode(v)
        case let .array(v): try c.encode(v)
        case let .object(v): try c.encode(v)
        }
    }
}

/// Any key of a JSON object
struct AnyJSONKey: CodingKey, Hashable {
    let stringValue: String
    var intValue: Int? { nil }

    init(_ name: String) { stringValue = name }
    init?(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { return nil }
}

/// The keys of a settings object that its type does not read, with their
/// values as read
struct UnknownKeys: Equatable, Sendable {
    var values: [String: JSONValue] = [:]

    init() {}

    /// The keys of the decoder's object outside `known` (the type's keys,
    /// the legacy keys it migrates among them)
    init(from decoder: Decoder, known: Set<String>) {
        guard let c = try? decoder.container(keyedBy: AnyJSONKey.self) else { return }
        for key in c.allKeys where !known.contains(key.stringValue) {
            if let v = try? c.decode(JSONValue.self, forKey: key) { values[key.stringValue] = v }
        }
    }

    /// Writes them into the encoder's object beside the type's own keys
    func encode(to encoder: Encoder) throws {
        guard !values.isEmpty else { return }
        var c = encoder.container(keyedBy: AnyJSONKey.self)
        for (name, value) in values {
            try c.encode(value, forKey: AnyJSONKey(name))
        }
    }
}
