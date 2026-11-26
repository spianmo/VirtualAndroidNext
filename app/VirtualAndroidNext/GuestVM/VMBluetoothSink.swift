// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Bluetooth bridge's pushes to the guest (van/vm.h,
// van_vm_bluetooth_*; README.md, Host bridges: Bluetooth): the session's
// sink (VMPeripheralSink) builds each C struct for the call alone (every
// pointer valid during it; the runtime copies), under the sink's lock, so
// none reaches a guest that was freed.
import Foundation
#if canImport(VanVM)
import VanVM

extension VMPeripheralSink: GuestBluetoothSink {
    /// CBUUID.data (2, 4 or 16 bytes) as van_vm_bt_uuid
    static func vmUUID(_ data: Data) -> van_vm_bt_uuid {
        var u = van_vm_bt_uuid()
        let bytes = Array(data.prefix(16))
        withUnsafeMutableBytes(of: &u.bytes) { out in
            for (i, b) in bytes.enumerated() { out[i] = b }
        }
        u.size = UInt32(bytes.count)
        return u
    }

    func bluetoothAdvertisement(_ a: GuestBluetoothAdvertisement) {
        let services = a.services.map(Self.vmUUID)
        let solicited = a.solicited.map(Self.vmUUID)
        let name = Array((a.name ?? "").utf8)
        // manufacturer data that is there but empty still has a pointer
        let manufacturer: [UInt8] = a.manufacturer.map { $0.isEmpty ? [0] : Array($0) } ?? []
        // the service data's bytes, each in a buffer of its own for the call
        let data = a.serviceData.map { Array($0.data) }
        let buffers = data.map { bytes -> UnsafeMutableBufferPointer<UInt8> in
            let b = UnsafeMutableBufferPointer<UInt8>.allocate(capacity: max(bytes.count, 1))
            _ = b.initialize(from: bytes)
            return b
        }
        defer { buffers.forEach { $0.deallocate() } }
        var entries = zip(a.serviceData, buffers).map { sd, b -> van_vm_bt_service_data in
            var e = van_vm_bt_service_data()
            e.uuid = Self.vmUUID(sd.uuid)
            e.data = UnsafePointer(b.baseAddress)
            e.len = UInt32(sd.data.count)
            return e
        }
        services.withUnsafeBufferPointer { sv in
            solicited.withUnsafeBufferPointer { so in
                name.withUnsafeBufferPointer { nm in
                    manufacturer.withUnsafeBufferPointer { mf in
                        entries.withUnsafeMutableBufferPointer { sd in
                            var adv = van_vm_bt_advertisement()
                            adv.size = UInt64(MemoryLayout<van_vm_bt_advertisement>.size)
                            adv.peripheral = a.peripheral
                            adv.rssi = a.rssi
                            adv.connectable = a.connectable ? 1 : 0
                            if a.name != nil, let base = nm.baseAddress {
                                adv.name = UnsafeRawPointer(base).assumingMemoryBound(to: CChar.self)
                                adv.name_len = UInt32(nm.count)
                            }
                            adv.tx_power = a.txPower ?? 127
                            adv.services = sv.baseAddress
                            adv.service_count = UInt32(sv.count)
                            adv.solicited = so.baseAddress
                            adv.solicited_count = UInt32(so.count)
                            if let m = a.manufacturer {
                                adv.manufacturer = mf.baseAddress
                                adv.manufacturer_len = UInt32(m.count)
                            }
                            adv.service_data = UnsafePointer(sd.baseAddress)
                            adv.service_data_count = UInt32(sd.count)
                            with { _ = van_vm_bluetooth_advertisement($0, &adv) }
                        }
                    }
                }
            }
        }
    }

    func bluetoothConnected(_ peripheral: UInt64, database: [GuestGattAttribute], mtu: UInt32) {
        let attributes = database.map { a -> van_vm_bt_attribute in
            var v = van_vm_bt_attribute()
            v.kind = a.kind.rawValue
            v.id = a.id
            v.uuid = Self.vmUUID(a.uuid)
            v.properties = a.properties
            v.include = a.include
            return v
        }
        attributes.withUnsafeBufferPointer { b in
            with { _ = van_vm_bluetooth_connected($0, peripheral, b.baseAddress, UInt32(b.count), mtu) }
        }
    }

    func bluetoothDisconnected(_ peripheral: UInt64, reason: GuestBluetoothReason) {
        with { _ = van_vm_bluetooth_disconnected($0, peripheral, reason.rawValue) }
    }

    func bluetoothResult(_ peripheral: UInt64, request: UInt64, attError: Int32, value: Data) {
        let bytes = Array(value)
        bytes.withUnsafeBufferPointer { b in
            with { _ = van_vm_bluetooth_gatt_result($0, peripheral, request, attError, b.baseAddress, b.count) }
        }
    }

    func bluetoothNotification(_ peripheral: UInt64, attribute: UInt32, value: Data) {
        let bytes = Array(value)
        bytes.withUnsafeBufferPointer { b in
            with { _ = van_vm_bluetooth_notification($0, peripheral, attribute, b.baseAddress, b.count) }
        }
    }
}
#endif
