// SPDX-License-Identifier: GPL-2.0-or-later
//
// Host video decoding (runtime/README.md, Host video decoding): the image's
// c2.goldfish H.264 and HEVC decoders decode with this device's
// VideoToolbox. A device's switch (DeviceSettings.hostVideoDecoding, on by
// default) asks prepare for the profile's `host_codecs` launch option
// (images/README.md, Launch options) where this device decodes both in
// hardware and the image's profile has the option.
import CoreMedia
import VideoToolbox

enum HostVideoDecoding {
    /// The launch option of the image profiles
    static let option = "host_codecs"

    /// This device decodes H.264 and HEVC in hardware
    static let hardware: Bool =
        VTIsHardwareDecodeSupported(kCMVideoCodecType_H264) && VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC)
}
