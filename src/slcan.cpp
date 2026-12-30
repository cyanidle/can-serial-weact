#include "slcan.h"

#include <algorithm>
#include <cmath>

namespace weact::slcan {
namespace {

struct CodeTable {
    const char* codes;
    uint32_t bitrates[16];
    int count;
};

const CodeTable nominalCodes = {
    "0123456789ABCD",
    {10000, 20000, 50000, 100000, 125000, 250000, 500000, 800000,
        1000000, 83333, 75000, 62500, 33333, 5000},
    14,
};

const CodeTable dataCodes = {
    "12345",
    {1000000, 2000000, 3000000, 4000000, 5000000},
    5,
};

bool sameBitrate(uint32_t requested, uint32_t candidate) {
    const uint32_t tolerance = std::max<uint32_t>(1, candidate / 500);
    return requested >= candidate - tolerance && requested <= candidate + tolerance;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

std::optional<uint32_t> hexValue(std::string_view text) {
    if (text.empty()) return std::nullopt;
    uint32_t value = 0;
    for (char c: text) {
        const int digit = hexValue(c);
        if (digit < 0) return std::nullopt;
        value = (value << 4) | uint32_t(digit);
    }
    return value;
}

char dlcChar(uint8_t dlc) {
    return dlc < 10 ? char('0' + dlc) : char('A' + dlc - 10);
}

std::string hexDigits(uint32_t value, int digits) {
    static char const digits_[] = "0123456789ABCDEF";
    std::string out(size_t(digits), '0');
    for (int i = digits - 1; i >= 0; --i) {
        out[size_t(i)] = digits_[value & 0xF];
        value >>= 4;
    }
    return out;
}

std::string toHex(std::vector<uint8_t> const& data) {
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b: data) {
        out += hexDigits(b >> 4, 1);
        out += hexDigits(b & 0xF, 1);
    }
    return out;
}

std::optional<std::string> customTiming(uint32_t bitrate, int seg1Min, int seg1Max,
    int seg2Min, int seg2Max, char prefix) {
    if (bitrate == 0) return std::nullopt;
    const uint32_t clock = ClockHz / FixedDiv;
    const double total = double(clock) / double(bitrate);
    const uint32_t totalTq = uint32_t(std::llround(total));
    if (totalTq < 3 || double(totalTq) != total) return std::nullopt;
    const int segments = int(totalTq) - 1;
    int seg2 = int(std::lround(totalTq * 0.25));
    seg2 = std::clamp(seg2, seg2Min, seg2Max);
    int seg1 = segments - seg2;
    if (seg1 < seg1Min || seg1 > seg1Max) {
        seg1 = std::clamp(seg1, seg1Min, seg1Max);
        seg2 = segments - seg1;
        if (seg2 < seg2Min || seg2 > seg2Max) return std::nullopt;
    }
    return std::string(1, prefix) + hexDigits(uint32_t(seg1), 2) + hexDigits(uint32_t(seg2), 2);
}

std::optional<char> codeFor(CodeTable const& table, uint32_t bitrate) {
    for (int i = 0; i < table.count; ++i) {
        if (sameBitrate(bitrate, table.bitrates[i])) {
            return table.codes[i];
        }
    }
    return std::nullopt;
}

}

bool isHexDigit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
}

std::string hexText(uint32_t value, int digits) {
    return hexDigits(value, digits);
}

uint8_t dlcToLength(uint8_t dlc) {
    static const uint8_t lengths[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
    return dlc < 16 ? lengths[dlc] : 0;
}

std::optional<uint8_t> lengthToDlc(int length) {
    for (uint8_t dlc = 0; dlc < 16; ++dlc) {
        if (dlcToLength(dlc) == length) return dlc;
    }
    return std::nullopt;
}

std::string encode(Frame const& frame, std::string& error) {
    error.clear();
    if (frame.remote && frame.fd) {
        error = "CAN FD remote request frames do not exist";
        return {};
    }
    if (frame.id > (frame.extended ? 0x1fffffffU : 0x7ffU)) {
        error = "Frame id 0x" + hexDigits(frame.id, 1)
            + " does not fit the " + (frame.extended ? "extended" : "standard")
            + " identifier format";
        return {};
    }
    if (!frame.remote && frame.payload.size() > size_t(frame.fd ? MaxFdPayload : MaxClassicPayload)) {
        error = std::string(frame.fd ? "CAN FD" : "Classic CAN") + " frames carry at most "
            + std::to_string(frame.fd ? MaxFdPayload : MaxClassicPayload) + " bytes, got "
            + std::to_string(frame.payload.size());
        return {};
    }
    if (frame.remote && frame.payload.size() > size_t(MaxClassicPayload)) {
        error = "Remote request frames carry at most " + std::to_string(MaxClassicPayload)
            + " bytes, got " + std::to_string(frame.payload.size());
        return {};
    }

    char type = 't';
    if (frame.remote) {
        type = 'r';
    } else if (frame.fd) {
        type = frame.brs ? 'b' : 'd';
    }
    if (frame.extended) {
        type = char(type - 'a' + 'A');
    }

    std::string command;
    command.reserve(1 + 8 + 1 + 2 * 64 + 1);
    command += type;
    command += hexDigits(frame.id, frame.extended ? 8 : 3);

    const auto dlc = lengthToDlc(int(frame.payload.size()));
    if (!dlc) {
        error = frame.remote
            ? "Invalid remote request length " + std::to_string(frame.payload.size())
            : "Invalid CAN FD payload length " + std::to_string(frame.payload.size())
                + " (use 0-8, 12, 16, 20, 24, 32, 48 or 64)";
        return {};
    }
    command += dlcChar(*dlc);
    if (!frame.remote) {
        command += toHex(frame.payload);
    }
    command += '\r';
    return command;
}

std::optional<Frame> parse(std::string_view line) {
    if (line.size() < 5) return std::nullopt;

    const char type = line[0];
    const bool fd = type == 'd' || type == 'D' || type == 'b' || type == 'B';
    const bool remote = type == 'r' || type == 'R';
    const bool extended = type == 'T' || type == 'R' || type == 'D' || type == 'B';
    if (!fd && !remote && type != 't' && type != 'T') return std::nullopt;

    const size_t idDigits = extended ? 8 : 3;
    if (line.size() < 1 + idDigits + 1) return std::nullopt;

    const auto id = hexValue(line.substr(1, idDigits));
    if (!id || *id > (extended ? 0x1fffffffU : 0x7ffU)) return std::nullopt;

    const int dlcDigit = hexValue(line[1 + idDigits]);
    if (dlcDigit < 0) return std::nullopt;
    const uint8_t dlc = uint8_t(dlcDigit);
    const int length = dlcToLength(dlc);
    if (!fd && length > MaxClassicPayload) return std::nullopt;

    Frame frame;
    frame.id = *id;
    frame.extended = extended;
    frame.remote = remote;
    frame.fd = fd;
    frame.brs = type == 'b' || type == 'B';

    const std::string_view data = line.substr(2 + idDigits);
    if (remote) {
        if (!data.empty()) return std::nullopt;
        frame.payload.assign(size_t(length), 0);
    } else {
        if (data.size() != size_t(length) * 2) return std::nullopt;
        frame.payload.resize(size_t(length));
        for (int i = 0; i < length; ++i) {
            const int hi = hexValue(data[size_t(i) * 2]);
            const int lo = hexValue(data[size_t(i) * 2 + 1]);
            if (hi < 0 || lo < 0) return std::nullopt;
            frame.payload[size_t(i)] = uint8_t(hi << 4 | lo);
        }
    }
    return frame;
}

std::optional<char> nominalCode(uint32_t bitrate) {
    return codeFor(nominalCodes, bitrate);
}

std::optional<char> dataCode(uint32_t bitrate) {
    return codeFor(dataCodes, bitrate);
}

std::optional<std::string> customNominal(uint32_t bitrate) {
    return customTiming(bitrate, NominalSeg1Min, NominalSeg1Max, NominalSeg2Min, NominalSeg2Max, 'S');
}

std::optional<std::string> customData(uint32_t bitrate) {
    return customTiming(bitrate, DataSeg1Min, DataSeg1Max, DataSeg2Min, DataSeg2Max, 'Y');
}

}
