// SPDX-License-Identifier: GPL-2.0-or-later
//
// The virtual SIM card of the host modem (at_modem.h): a USIM whose
// elementary files the radio HAL reads with AT+CRSM (3GPP TS 27.007
// restricted SIM access). Its own code; the files' formats are TS
// 31.102's (USIM) and TS 51.011's (the GET RESPONSE form the HAL passes
// on to Android unchanged); the HAL's use of AT+CRSM was read in AOSP
// device/generic/goldfish hals/radio for the protocol only.
//
//  - Identity (fixed, every instance the same; none is a real
//    subscriber's): IMSI 310260000000000, the stock emulator's (its home
//    network 310 260 with an all-zero MSIN: the network whose data APN
//    the stock images' own APN list has, which they copy over the
//    system's list at each boot; the 3GPP test network, MCC 001, has
//    none there, so it would have no mobile data), ICCID
//    89001010000000000018 (89, the telecom industry, then 0 where an
//    E.164 country code would begin: no real issuer, since no country
//    code starts with 0; a serial and the Luhn digit), MSISDN
//    +15555550100 (a number of the North American 555-0100..0199 block,
//    reserved for fiction), and the service provider name "Virtual SIM".
//  - Files: EF_ICCID (2FE2), EF_IMSI (6F07), EF_AD (6FAD: normal
//    operation, a 3-digit MNC), EF_SPN (6F46: the name, shown in the home
//    network), EF_MSISDN (6F40: one record of 28 bytes, the number
//    international). Every other file is not found (6A82), so Android's
//    SIM records load with what is there: no phonebook, no voicemail, no
//    SMS storage, no operator lists, no SIM toolkit.
//  - Commands: GET RESPONSE (192) answers the 15-byte TS 51.011 form (an
//    EF, its size, structure and record length; never the USIM FCP
//    template, which the HAL would convert), READ BINARY (176) the bytes
//    from the offset P1 P2 (at most P3 of them, all with P3 0), READ RECORD
//    (178) a record by number (P2 4, absolute; P1 1..count), STATUS (242)
//    9000; an update (214, 220) of a file is refused (6982: the card is
//    read only), any other command 6D00.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace van::devices::modem {

class SimCard {
public:
    static constexpr std::string_view kImsi = "310260000000000";
    static constexpr std::string_view kIccid = "89001010000000000018";
    static constexpr std::string_view kMsisdn = "+15555550100";
    static constexpr std::string_view kServiceProvider = "Virtual SIM";
    // The home network of the IMSI (MCC and the 3-digit MNC of EF_AD)
    static constexpr std::string_view kHomeNetwork = "310260";

    // TS 27.007 +CRSM commands
    static constexpr int kReadBinary = 176;
    static constexpr int kReadRecord = 178;
    static constexpr int kGetResponse = 192;
    static constexpr int kUpdateBinary = 214;
    static constexpr int kUpdateRecord = 220;
    static constexpr int kStatus = 242;

    SimCard();

    // AT+CRSM's answer to a command on a file: "<sw1>,<sw2>" or
    // "<sw1>,<sw2>,<hex>" (upper-case hex, the "+CRSM: " line's value)
    std::string io(int command, int file_id, int p1, int p2, int p3) const;

    // TS 31.102 encodings (used for the files; tested on their own)
    static std::vector<uint8_t> iccid_bytes(std::string_view digits);
    static std::vector<uint8_t> imsi_bytes(std::string_view digits);
    // An EF_MSISDN / EF_ADN record: alpha_len bytes of alpha identifier
    // (unused: FF), then the 14 bytes of the number (TON/NPI 0x91 for a
    // leading '+', else 0x81)
    static std::vector<uint8_t> dialling_record(std::string_view number, size_t alpha_len);
    static bool luhn_valid(std::string_view digits);

private:
    enum class Structure : uint8_t { Transparent = 0, LinearFixed = 1 };
    struct File {
        int id;
        Structure structure;
        size_t record_len;           // LinearFixed
        std::vector<uint8_t> bytes;  // all records, in order
    };

    const File* find(int id) const;

    std::vector<File> files_;
};

}  // namespace van::devices::modem
