#include "serialcanbackend.hpp"

#include "radapter/can.hpp"
#include "radapter/logs.hpp"
#include "radapter/loop.hpp"
#include "radapter/radapter.hpp"
#include "radapter/serial_port.hpp"
#include "slcan.h"

#include <deque>

#ifndef _WIN32
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace radapter::can {

namespace {

constexpr uint64_t CommandTimeoutMs = 500;

class WeactCanBackend final : public CanBackend, public std::enable_shared_from_this<WeactCanBackend> {
    struct Command {
        std::string text;
        std::string what;
    };

    Loop* loop = nullptr;
    Instance* inst = nullptr;
    string device;
    bool canFd = false;
    vector<FilterSpec> filters;
    FrameFn onFrame;
    ErrorFn onError;

    std::unique_ptr<SerialPort> port;
#ifndef _WIN32
    int lockFd = -1;
#endif
    std::string buffer;
    std::deque<Command> initQueue;
    std::deque<BusFrame> txQueue;
    Command inFlight;
    bool commandInFlight = false;
    bool initInFlight = false;
    bool ready = false;
    bool failed = false;
    bool closed = false;
    bool fdDropWarned = false;
    Loop::Id timeoutId = 0;

public:
    void start() {
        port->Start(
            [self = shared_from_this()](char const* data, size_t len) {
                self->onData(data, len);
            },
            [self = shared_from_this()](string const& err) {
                self->fail("serial port error: " + err);
            });
        pump();
    }

private:
    void addInitCommand(std::string text, std::string what) {
        initQueue.push_back(Command{std::move(text), std::move(what)});
    }

    void pump() {
        if (closed || failed || commandInFlight) return;
        if (!initQueue.empty()) {
            inFlight = std::move(initQueue.front());
            initQueue.pop_front();
            initInFlight = true;
            send(inFlight.text);
            armTimeout();
            return;
        }
        if (!ready || txQueue.empty()) return;
        auto frame = txQueue.front();
        txQueue.pop_front();
        weact::slcan::Frame outgoing;
        outgoing.id = frame.id;
        outgoing.extended = frame.extended;
        outgoing.fd = frame.fd;
        outgoing.brs = frame.brs;
        outgoing.remote = frame.type == CanRxFrameType::request;
        outgoing.payload = frame.payload;
        std::string error;
        auto text = weact::slcan::encode(outgoing, error);
        if (text.empty()) {
            reportError(error);
            return;
        }
        inFlight = Command{text, "frame transmission"};
        initInFlight = false;
        send(inFlight.text);
        armTimeout();
    }

    void armTimeout() {
        timeoutId = loop->StartTimer(CommandTimeoutMs, [self = shared_from_this()] {
            self->timeoutId = 0;
            if (self->initInFlight) {
                self->fail(self->device + " did not answer the " + self->inFlight.what
                    + " - is the WeAct SLCAN firmware running?");
                return;
            }
            self->commandInFlight = false;
            self->reportError(self->device + ": the frame transmission got no reply");
            self->pump();
        });
    }

    void send(std::string const& text) {
        commandInFlight = true;
        port->Write(text);
    }

    void stopTimeout() {
        if (timeoutId) {
            loop->StopTimer(timeoutId);
            timeoutId = 0;
        }
    }

    void onData(char const* data, size_t len) {
        buffer.append(data, len);
        for (;;) {
            while (!buffer.empty() && uint8_t(buffer[0]) == 0x07) {
                buffer.erase(0, 1);
                commandReply(false);
                if (closed || failed) return;
            }
            auto cr = buffer.find('\r');
            if (cr == std::string::npos) return;
            auto line = buffer.substr(0, cr);
            buffer.erase(0, cr + 1);
            if (line.empty()) {
                commandReply(true);
                if (closed || failed) return;
            } else {
                handleLine(line);
            }
        }
    }

    void handleLine(std::string const& line) {
        auto parsed = weact::slcan::parse(line);
        if (!parsed) {
            if (inst) {
                inst->Warn("can", "{}: ignoring unparsable reply '{}'", device, line);
            }
            return;
        }
        if (parsed->fd && !canFd) {
            if (!fdDropWarned) {
                fdDropWarned = true;
                if (inst) {
                    inst->Warn("can", "{}: dropping CAN FD frames - open the worker with can_fd = true", device);
                }
            }
            return;
        }
        BusFrame frame;
        frame.id = parsed->id;
        frame.extended = parsed->extended;
        frame.fd = parsed->fd;
        frame.brs = parsed->brs;
        frame.type = parsed->remote ? CanRxFrameType::request : CanRxFrameType::data;
        frame.payload = parsed->payload;
        if (!MatchFilters(filters, frame)) return;
        auto cb = onFrame;
        if (cb) {
            cb(frame);
        }
    }

    void commandReply(bool ok) {
        if (!commandInFlight) {
            if (inst) {
                inst->Warn("can", "{}: unexpected {} from the SLCAN device",
                    device, ok ? "acknowledgement (a late reply?)" : "failure reply");
            }
            return;
        }
        stopTimeout();
        commandInFlight = false;
        if (!ok) {
            if (initInFlight) {
                fail(device + " rejected the " + inFlight.what);
                return;
            }
            // the firmware answers 0x07 when nobody acknowledged the frame on
            // the bus: report it, keep the port open and take the next frame
            reportError(device + ": frame was not transmitted (no acknowledgement on the bus)");
            pump();
            return;
        }
        initInFlight = false;
        if (!ready && initQueue.empty()) {
            // the open command was the last one: the bus is on
            ready = true;
        }
        pump();
    }

    void reportError(string const& msg) {
        if (inst) {
            inst->Error("can", "{}: {}", device, msg);
        }
        auto cb = onError;
        if (cb) {
            cb(msg);
        }
    }

    void closePort() {
        stopTimeout();
        if (port) {
            port->Close();
            port.reset();
        }
#ifndef _WIN32
        if (lockFd >= 0) {
            ::close(lockFd);
            lockFd = -1;
        }
#endif
    }

    void lockDevice() {
#ifndef _WIN32
        lockFd = ::open(device.c_str(), O_RDONLY | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
        if (lockFd < 0) {
            Raise("could not open '{}': {}", device, std::strerror(errno));
        }
        if (::flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
            std::string err = std::strerror(errno);
            ::close(lockFd);
            lockFd = -1;
            Raise("{} is already in use by another process ({})", device, err);
        }
#endif
    }

    void fail(string const& msg) {
        if (failed || closed) return;
        failed = true;
        initQueue.clear();
        txQueue.clear();
        commandInFlight = false;
        closePort();
        reportError(msg);
    }

public:
    WeactCanBackend(CanConfig const& config, Loop* loop, Instance* inst) :
        loop(loop), inst(inst), device(config.device), canFd(config.can_fd.value)
    {
        filters = FiltersFromConfig(config.filters.value);

        addInitCommand("C\r", "SLCAN close command");
        addInitCommand("H0\r", "ASCII framing command");
        addInitCommand("M0\r", "normal mode command");
        addInitCommand("A0\r", "auto retransmission command");

        if (config.bitrate) {
            const uint32_t bitrate = uint32_t(*config.bitrate);
            std::optional<std::string> code;
            if (auto standard = weact::slcan::nominalCode(bitrate)) {
                code = std::string("S") + *standard;
            } else {
                code = weact::slcan::customNominal(bitrate);
            }
            if (!code) {
                Raise("{} bit/s is not representable on the 60 MHz nominal clock", bitrate);
            }
            addInitCommand(*code + "\r", "nominal bitrate command " + *code);
        }

        if (canFd && config.data_bitrate) {
            const uint32_t bitrate = uint32_t(*config.data_bitrate);
            std::optional<std::string> code;
            if (auto standard = weact::slcan::dataCode(bitrate)) {
                code = std::string("Y") + *standard;
            } else {
                code = weact::slcan::customData(bitrate);
            }
            if (!code) {
                Raise("{} bit/s is not representable in the CAN FD data phase on the 60 MHz clock", bitrate);
            }
            addInitCommand(*code + "\r", "CAN FD data bitrate command " + *code);
        }

        addInitCommand("O\r", "open command - check the bitrate settings");

        lockDevice();
        SerialPort::Options opts;
        opts.path = device;
        opts.baud = 115200;
        opts.read = true;
        opts.write = true;
        try {
            port = std::make_unique<SerialPort>(loop, opts);
        } catch (...) {
            closePort();
            throw;
        }
    }

    ~WeactCanBackend() override {
        Close();
    }

    void Send(BusFrame const& frame) override {
        if (closed) {
            Raise("CAN device is closed");
        }
        if (failed) {
            Raise("{} failed to initialise", device);
        }
        txQueue.push_back(frame);
        pump();
    }

    void SetFilters(vector<FilterSpec> const& newFilters) override {
        filters = newFilters;
    }

    vector<FilterSpec> const& Filters() const override {
        return filters;
    }

    void SetOnFrame(FrameFn fn) override {
        onFrame = std::move(fn);
    }

    void SetOnError(ErrorFn fn) override {
        onError = std::move(fn);
    }

    bool CanFd() const override {
        return canFd;
    }

    void Close() override {
        if (closed) return;
        if (ready && port && !failed) {
            port->Write("C\r");
        }
        closed = true;
        commandInFlight = false;
        initQueue.clear();
        txQueue.clear();
        closePort();
        onFrame = {};
        onError = {};
    }
};

}

}

namespace weact {

std::shared_ptr<radapter::can::CanBackend> openSerialCan(
    radapter::can::CanConfig const& config, radapter::Loop* loop, radapter::Instance* inst) {
    auto backend = std::make_shared<radapter::can::WeactCanBackend>(config, loop, inst);
    backend->start();
    return backend;
}

}
