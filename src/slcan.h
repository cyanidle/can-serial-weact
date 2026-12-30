#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace weact::slcan {

// WeAct USB2CANFDV2 stock firmware: the LAWICEL/SLCAN ASCII protocol extended
// with CAN FD frames (d/D/b/B) and data-phase bitrate codes (Y*). Timings are
// programmed on a 60 MHz clock.
inline constexpr uint32_t ClockHz = 120'000'000;
inline constexpr uint32_t FixedDiv = 2;

inline constexpr int NominalSeg1Min = 0x02;
inline constexpr int NominalSeg1Max = 0xff;
inline constexpr int NominalSeg2Min = 0x02;
inline constexpr int NominalSeg2Max = 0x80;

inline constexpr int DataSeg1Min = 0x01;
inline constexpr int DataSeg1Max = 0x20;
inline constexpr int DataSeg2Min = 0x01;
inline constexpr int DataSeg2Max = 0x10;

inline constexpr int MaxClassicPayload = 8;
inline constexpr int MaxFdPayload = 64;

struct Frame {
    uint32_t id = 0;
    bool extended = false;
    bool fd = false;
    bool brs = false;
    bool remote = false;
    std::vector<uint8_t> payload;
};

bool isHexDigit(char c);

std::string hexText(uint32_t value, int digits);

uint8_t dlcToLength(uint8_t dlc);
std::optional<uint8_t> lengthToDlc(int length);

std::string encode(Frame const& frame, std::string& error);
std::optional<Frame> parse(std::string_view line);

std::optional<char> nominalCode(uint32_t bitrate);
std::optional<char> dataCode(uint32_t bitrate);
std::optional<std::string> customNominal(uint32_t bitrate);
std::optional<std::string> customData(uint32_t bitrate);

}
