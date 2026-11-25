// SPDX-License-Identifier: GPL-2.0-or-later
//
// A device's ADB over the network in the app's settings (README.md, Guest
// screen: the settings sheet's Developer section): its switch and the
// computers it allowed always, kept in its DeviceSettings (settings.json),
// and handed to the running guest's listener (GuestAdbNetwork): at each
// start, when the switch changes, and when a computer is remembered or
// revoked.
import Foundation

extension AppModel {
    /// The ADB over the network settings of an instance (by its installed
    /// image's directory name)
    func adbNetwork(for instance: String) -> AdbNetworkSettings {
        settings.device(instance).adbNetwork
    }

    /// Stores them (and the guest's listener takes them, when `session`
    /// runs this instance)
    func setAdbNetwork(_ value: AdbNetworkSettings, for instance: String, session: GuestSession? = nil) {
        var d = settings.device(instance)
        d.adbNetwork = value
        settings.devices[instance] = d
        if let session, session.configuration?.image == instance { session.adbNetwork.use(value) }
    }

    /// The switch of an instance
    func setAdbNetworkEnabled(_ on: Bool, for instance: String, session: GuestSession? = nil) {
        var a = adbNetwork(for: instance)
        a.enabled = on
        setAdbNetwork(a, for: instance, session: session)
    }

    /// A computer allowed always, remembered for the instance
    func rememberAdbComputer(_ computer: AdbComputer, for instance: String, session: GuestSession? = nil) {
        var a = adbNetwork(for: instance)
        a.remember(computer)
        setAdbNetwork(a, for: instance, session: session)
    }

    /// A remembered computer revoked: the guest's listener no longer trusts
    /// it (and disconnects it)
    func revokeAdbComputer(key: String, for instance: String, session: GuestSession? = nil) {
        var a = adbNetwork(for: instance)
        guard a.forget(key: key) else { return }
        setAdbNetwork(a, for: instance, session: session)
    }

    /// The instance's settings to the session's listener, before its start;
    /// a computer allowed always is remembered for the instance
    func useAdbNetwork(of instance: String, in session: GuestSession) {
        session.adbNetwork.allowThisHost = launchOptions.adbThisHost
        session.adbNetwork.onRemember = { [weak self, weak session] computer in
            self?.rememberAdbComputer(computer, for: instance, session: session)
        }
        session.adbNetwork.use(adbNetwork(for: instance))
    }
}
