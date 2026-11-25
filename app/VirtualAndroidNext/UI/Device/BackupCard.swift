// SPDX-License-Identifier: GPL-2.0-or-later
//
// The Device tab's Backup card: whether the device's data (its instance
// directory) goes into this iPhone's iCloud and computer backups
// (DeviceSettings.includeInBackup, BackupExclusion), a ToggleRow with its
// footnote. The image store never does: an image can be downloaded again.
import SwiftUI

struct BackupCard: View {
    @EnvironmentObject private var model: AppModel
    let image: InstalledImage

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            SectionHeader("Backup")
            Card {
                ToggleRow(systemImage: "icloud.fill", title: "Back up device data", isOn: Binding(
                    get: { model.device(for: image).includeInBackup },
                    set: { on in
                        var d = model.device(for: image)
                        d.includeInBackup = on
                        model.setDevice(d, for: image)
                    }), footnoteText: footnote, identifier: "device.backup")
            }
        }
    }

    private var footnote: Text {
        let host = UIDevice.current.localizedModel
        if let usage = model.storage?.perInstance[image.dir.lastPathComponent] {
            return Text("""
                When on, backups of this \(host) to iCloud or a computer also hold this device's apps and data \
                (\(ByteFormat.binaryBytes(usage.allocated))). The Android image is left out: it can be downloaded \
                again.
                """, comment: "Backup card; the host device's model, the size of the device's data")
        }
        return Text("""
            When on, backups of this \(host) to iCloud or a computer also hold this device's apps and data. \
            The Android image is left out: it can be downloaded again.
            """, comment: "Backup card; the host device's model")
    }
}
