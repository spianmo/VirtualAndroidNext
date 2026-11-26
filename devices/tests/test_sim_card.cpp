// SPDX-License-Identifier: GPL-2.0-or-later
//
// The virtual SIM's card (van/devices/modem/sim_card.h): its identity
// (a Luhn-valid ICCID, the IMSI of the test network), the TS 31.102
// encodings of its files byte for byte, GET RESPONSE in the TS 51.011 form
// Android's IccFileHandler reads (type, size, structure, record length),
// READ BINARY with offsets and lengths, READ RECORD by number, and the
// status words of a missing file, a missing record, a wrong mode, an
// update and an unknown command.
#include <string>
#include <vector>

#include "check.h"
#include "van/devices/modem/sim_card.h"

using van::devices::modem::SimCard;

namespace {

std::string hex(const std::vector<uint8_t>& b)
{
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string s;
    for (uint8_t x : b) {
        s += kHex[x >> 4];
        s += kHex[x & 0xf];
    }
    return s;
}

// AT+CRSM's file ids are decimal
constexpr int kIccid = 0x2fe2, kImsi = 0x6f07, kAd = 0x6fad, kSpn = 0x6f46, kMsisdn = 0x6f40;

}  // namespace

TEST(identity)
{
    CHECK(SimCard::luhn_valid(SimCard::kIccid));
    CHECK_EQ(SimCard::kIccid.size(), size_t{20});
    CHECK(SimCard::kIccid.substr(0, 7) == "8900101");
    CHECK_EQ(SimCard::kImsi.size(), size_t{15});
    CHECK(SimCard::kImsi.substr(0, 5) == SimCard::kHomeNetwork);
    CHECK(SimCard::kHomeNetwork == "00101");
    // the Luhn check itself
    CHECK(SimCard::luhn_valid("79927398713"));
    CHECK(!SimCard::luhn_valid("79927398710"));
    CHECK(!SimCard::luhn_valid("8900101000000000001x"));
    CHECK(!SimCard::luhn_valid(""));
}

TEST(encodings)
{
    // swapped-nibble BCD, F after an odd last digit
    CHECK_STR(hex(SimCard::iccid_bytes(SimCard::kIccid)), std::string("98000101000000000081"));
    CHECK_STR(hex(SimCard::iccid_bytes("123")), std::string("21F3"));
    // length 8, digit 1 over the odd-parity IMSI type (9), then BCD
    CHECK_STR(hex(SimCard::imsi_bytes(SimCard::kImsi)), std::string("080910101032547698"));
    CHECK_STR(hex(SimCard::imsi_bytes("12")), std::string("0211F2"));
    // 14 bytes of alpha (unused), 7 bytes of TON/NPI and number, an
    // international number, 10 bytes BCD, no capability or extension
    CHECK_STR(hex(SimCard::dialling_record(SimCard::kMsisdn, 14)),
              std::string("FFFFFFFFFFFFFFFFFFFFFFFFFFFF") + "0791" + "51555505" + "01F0FFFFFFFF" + "FFFF");
    CHECK_STR(hex(SimCard::dialling_record("1234", 0)), std::string("0381") + "2143FFFFFFFFFFFFFFFF" + "FFFF");
}

TEST(get_response_in_the_2g_form)
{
    const SimCard card;
    // RFU, size, id, EF (04), RFU, access, status, 2 more bytes: structure, record length
    CHECK_STR(card.io(SimCard::kGetResponse, kIccid, 0, 0, 15), std::string("144,0,0000000A2FE204000AFFAA01020000"));
    CHECK_STR(card.io(SimCard::kGetResponse, kImsi, 0, 0, 15), std::string("144,0,000000096F0704000AFFAA01020000"));
    CHECK_STR(card.io(SimCard::kGetResponse, kAd, 0, 0, 15), std::string("144,0,000000046FAD04000AFFAA01020000"));
    CHECK_STR(card.io(SimCard::kGetResponse, kSpn, 0, 0, 15), std::string("144,0,000000116F4604000AFFAA01020000"));
    CHECK_STR(card.io(SimCard::kGetResponse, kMsisdn, 0, 0, 15),
              std::string("144,0,0000001C6F4004000AFFAA0102011C"));
    // never the USIM FCP template (62...), which the HAL would convert
    CHECK(card.io(SimCard::kGetResponse, kMsisdn, 0, 0, 0).substr(6, 2) != "62");
}

TEST(read_binary)
{
    const SimCard card;
    CHECK_STR(card.io(SimCard::kReadBinary, kIccid, 0, 0, 10), std::string("144,0,98000101000000000081"));
    CHECK_STR(card.io(SimCard::kReadBinary, kImsi, 0, 0, 9), std::string("144,0,080910101032547698"));
    CHECK_STR(card.io(SimCard::kReadBinary, kAd, 0, 0, 4), std::string("144,0,00000002"));
    CHECK_STR(card.io(SimCard::kReadBinary, kSpn, 0, 0, 17),
              std::string("144,0,00") + "5669727475616C2053494D" + "FFFFFFFFFF");
    // P3 0: to the end; an offset (P1 P2); a length past the end: what is there
    CHECK_STR(card.io(SimCard::kReadBinary, kAd, 0, 0, 0), std::string("144,0,00000002"));
    CHECK_STR(card.io(SimCard::kReadBinary, kIccid, 0, 8, 2), std::string("144,0,0081"));
    CHECK_STR(card.io(SimCard::kReadBinary, kIccid, 0, 8, 200), std::string("144,0,0081"));
    // an offset at or past the end; a linear file
    CHECK_STR(card.io(SimCard::kReadBinary, kIccid, 0, 10, 1), std::string("107,0"));
    CHECK_STR(card.io(SimCard::kReadBinary, kIccid, 1, 0, 1), std::string("107,0"));
    CHECK_STR(card.io(SimCard::kReadBinary, kMsisdn, 0, 0, 28), std::string("105,129"));
}

TEST(read_record)
{
    const SimCard card;
    CHECK_STR(card.io(SimCard::kReadRecord, kMsisdn, 1, 4, 28),
              std::string("144,0,FFFFFFFFFFFFFFFFFFFFFFFFFFFF079151555505") + "01F0FFFFFFFFFFFF");
    CHECK_STR(card.io(SimCard::kReadRecord, kMsisdn, 2, 4, 28), std::string("106,131"));
    CHECK_STR(card.io(SimCard::kReadRecord, kMsisdn, 0, 4, 28), std::string("106,131"));
    CHECK_STR(card.io(SimCard::kReadRecord, kMsisdn, 1, 2, 28), std::string("106,134"));
    CHECK_STR(card.io(SimCard::kReadRecord, kSpn, 1, 4, 17), std::string("105,129"));
}

TEST(missing_files_updates_and_other_commands)
{
    const SimCard card;
    // files the card does not have, as Android's SIM records ask them
    for (int id : {0x2f00, 0x2f05, 0x6f38, 0x6fc9, 0x6fca, 0x6fcb, 0x6f11, 0x6f13, 0x6f14, 0x6f15, 0x6f16, 0x6f17,
                   0x6f18, 0x6fcd, 0x6fc5, 0x6fc6, 0x6f3e, 0x6f3f, 0x6f7b, 0x6fd9, 0x6f60, 0x6f61, 0x6f62, 0x6f3a,
                   0x4f30, 0x6f3b, 0x6f3c, 0x6f42, 0x6fb7, 0x6f02, 0x6f03, 0x6f04, 0x6f09, 0x6f22, 0x6f41}) {
        CHECK_STR(card.io(SimCard::kGetResponse, id, 0, 0, 15), std::string("106,130"));
        CHECK_STR(card.io(SimCard::kReadBinary, id, 0, 0, 1), std::string("106,130"));
        CHECK_STR(card.io(SimCard::kReadRecord, id, 1, 4, 1), std::string("106,130"));
    }
    // the card is read only
    CHECK_STR(card.io(SimCard::kUpdateBinary, kSpn, 0, 0, 1), std::string("105,130"));
    CHECK_STR(card.io(SimCard::kUpdateRecord, kMsisdn, 1, 4, 28), std::string("105,130"));
    CHECK_STR(card.io(SimCard::kUpdateRecord, 0x6fca, 1, 4, 5), std::string("106,130"));
    CHECK_STR(card.io(SimCard::kStatus, 0, 0, 0, 0), std::string("144,0"));
    CHECK_STR(card.io(0xa4, kIccid, 0, 0, 2), std::string("109,0"));
    CHECK_STR(card.io(0, 0, 0, 0, 0), std::string("109,0"));
}
