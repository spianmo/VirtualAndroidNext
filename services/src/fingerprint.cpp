// SPDX-License-Identifier: GPL-2.0-or-later
//
// qemud:fingerprintlisten, ported from the previous VirtualAndroid project's
// fingerprint.c. The guest's fingerprint HAL (device/generic/goldfish
// hals/fingerprint) opens it from its sensor thread (and aborts if it
// cannot), sends "listen" and waits for framed "on:<finger id>" (a finger
// on the sensor) or "off" messages, which carry their NUL as the stock
// emulator's do.
#include <cstdio>

#include "internal.h"

namespace van::services {

struct FingerprintService::Client final : QemudHandler {
    Client(FingerprintService& s, QemudClient& c) : service(s), client(c) { service.clients_.push_back(this); }
    ~Client() override { std::erase(service.clients_, this); }
    void on_message(std::string_view message) override
    {
        if (message == "listen") {
            listening = true;
            return;
        }
        log(LogLevel::GuestError, "qemud:fingerprintlisten", "unknown request '%.*s'",
            static_cast<int>(message.size()), message.data());
    }

    FingerprintService& service;
    QemudClient& client;
    bool listening = false;
};

std::unique_ptr<QemudHandler> FingerprintService::connect(QemudClient& client, const char*)
{
    return std::make_unique<Client>(*this, client);
}

void FingerprintService::touch(int finger_id)
{
    char buf[32];
    const int n = finger_id > 0 ? std::snprintf(buf, sizeof(buf), "on:%d", finger_id)
                                : std::snprintf(buf, sizeof(buf), "off");
    for (Client* c : clients_) c->client.send_message(std::string_view(buf, static_cast<size_t>(n) + 1));
}

}  // namespace van::services
