#include "slcan.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace weact::slcan;

static int failures = 0;

static void check(bool condition, char const* what)
{
    if (condition)
        return;
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", what);
}

static void checkEqual(std::string const& actual, std::string const& expected, char const* what)
{
    if (actual == expected)
        return;
    ++failures;
    std::fprintf(stderr, "FAIL: %s (got '%s', expected '%s')\n", what, actual.c_str(), expected.c_str());
}

static Frame frame(uint32_t id, std::vector<uint8_t> payload, bool extended = false)
{
    Frame f;
    f.id = id;
    f.extended = extended;
    f.payload = std::move(payload);
    return f;
}

static void testDlcTable()
{
    check(dlcToLength(8) == 8, "dlc 8 -> 8 bytes");
    check(dlcToLength(9) == 12, "dlc 9 -> 12 bytes");
    check(dlcToLength(15) == 64, "dlc F -> 64 bytes");
    check(lengthToDlc(64) == std::optional<uint8_t>(15), "64 bytes -> dlc F");
    check(!lengthToDlc(9).has_value(), "9 bytes is not a CAN FD length");
}

static void testEncode()
{
    std::string error;

    checkEqual(encode(frame(0x123, {0xDE, 0xAD, 0xBE, 0xEF}), error),
        "t1234DEADBEEF\r", "classic standard frame");
    checkEqual(encode(frame(0x123, {0xDE, 0xAD, 0xBE, 0xEF}, true), error),
        "T000001234DEADBEEF\r", "classic extended frame");

    auto fd = frame(0x123, std::vector<uint8_t>(64, 0xAA));
    fd.fd = true;
    fd.brs = true;
    checkEqual(encode(fd, error), "b123F" + std::string(128, 'A') + "\r",
        "CAN FD frame with BRS");

    fd.brs = false;
    checkEqual(encode(fd, error), "d123F" + std::string(128, 'A') + "\r",
        "CAN FD frame without BRS");

    fd.extended = true;
    checkEqual(encode(fd, error), "D00000123F" + std::string(128, 'A') + "\r",
        "CAN FD extended frame");

    auto remote = frame(0x123, std::vector<uint8_t>(8, 0));
    remote.remote = true;
    checkEqual(encode(remote, error), "r1238\r", "remote request frame");

    check(encode(frame(0x123, std::vector<uint8_t>(9, 0)), error).empty(), "9 bytes do not fit classic CAN");
    check(encode(frame(0x800, std::vector<uint8_t>(1, 0)), error).empty(), "0x800 does not fit a standard id");
    check(encode(frame(0x123, std::vector<uint8_t>(10, 0)), error).empty(), "10 bytes is not a CAN FD length");

    auto fdShort = frame(0x7ff, std::vector<uint8_t>(12, 0x11));
    fdShort.fd = true;
    checkEqual(encode(fdShort, error), "d7FF9" + std::string(24, '1') + "\r",
        "CAN FD 12 byte payload uses dlc 9");
}

static void testParse()
{
    const auto classic = parse("t1234DEADBEEF");
    check(classic.has_value(), "parse classic frame");
    if (classic) {
        check(classic->id == 0x123, "parsed classic id");
        check(classic->payload == std::vector<uint8_t>({0xDE, 0xAD, 0xBE, 0xEF}), "parsed classic payload");
        check(!classic->extended, "parsed classic format");
        check(!classic->fd, "parsed classic is not FD");
    }

    const auto ext = parse("T1F33445581122334455667788");
    check(ext && ext->id == 0x1f334455 && ext->extended, "parse extended frame");
    check(ext && ext->payload.size() == 8, "parsed extended payload length");

    check(!parse("T1F3344558112233445566778").has_value(), "odd payload digit count is rejected");

    const auto fd = parse("b123F" + std::string(128, 'A'));
    check(fd && fd->fd && fd->brs, "parse CAN FD frame with BRS");
    check(fd && fd->payload.size() == 64, "parsed CAN FD payload length");
    check(fd && fd->payload == std::vector<uint8_t>(64, 0xaa), "parsed CAN FD payload bytes");

    const auto fdNoBrs = parse("D00000123A" + std::string(32, '5'));
    check(fdNoBrs && !fdNoBrs->brs && fdNoBrs->payload.size() == 16,
        "parse CAN FD extended frame without BRS");

    const auto remote = parse("r1238");
    check(remote && remote->remote && remote->payload.size() == 8,
        "parse remote request frame");

    check(!parse("t1239DEADBEEF").has_value(), "classic frame with dlc 9 is rejected");
    check(!parse("t1234DEADBE").has_value(), "truncated payload is rejected");
    check(!parse("WeAct Studio V1.0.0.0").has_value(), "text is not a frame");
    check(!parse("t12Z4DEADBEEF").has_value(), "non hex digits are rejected");
}

static void testBitrates()
{
    check(nominalCode(500000) == std::optional<char>('6'), "500 kbit/s is S6");
    check(nominalCode(1000000) == std::optional<char>('8'), "1 Mbit/s is S8");
    check(nominalCode(10000) == std::optional<char>('0'), "10 kbit/s is S0");
    check(nominalCode(83300) == std::optional<char>('9'), "83.3 kbit/s is S9");
    check(!nominalCode(400000).has_value(), "400 kbit/s has no standard code");

    check(dataCode(5000000) == std::optional<char>('5'), "5 Mbit/s is Y5");
    check(dataCode(2000000) == std::optional<char>('2'), "2 Mbit/s is Y2");
    check(!dataCode(6000000).has_value(), "6 Mbit/s has no standard code");

    check(customNominal(1000000) == std::optional<std::string>("S2C0F"),
        "1 Mbit/s custom timing uses a 75% sample point");
    check(customData(5000000) == std::optional<std::string>("Y0803"),
        "5 Mbit/s data phase custom timing");
    check(!customNominal(123456).has_value(), "123.456 kbit/s is not exact on the 60 MHz clock");

    check(customNominal(1000000) && customNominal(1000000)->size() == 5,
        "custom nominal code keeps the Sxxyy shape");
}

int main()
{
    testDlcTable();
    testEncode();
    testParse();
    testBitrates();

    if (failures == 0) {
        std::printf("all slcan codec checks passed\n");
        return 0;
    }
    std::fprintf(stderr, "%d checks failed\n", failures);
    return 1;
}
