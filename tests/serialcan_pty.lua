-- serialcan-weact CAN backend end to end against a pseudo-terminal that
-- answers like the WeAct SLCAN firmware: the init command stream, a classic
-- frame, a CAN FD frame with BRS, and an unsolicited frame from the device.
--
--   radapter tests/serialcan_pty.lua <path to libradapter_can_weact.so>

local os = require "os"

local plugin = assert(args[1], "usage: serialcan_pty.lua <plugin.so>")

local peer_py = [[
import os, pty, tty

m, s = pty.openpty()
tty.setraw(m)
tty.setraw(s)
print(os.ttyname(s), flush=True)

def out(text):
    print(text, flush=True)

buf = b""
while True:
    try:
        data = os.read(m, 4096)
    except OSError:
        break
    if not data:
        break
    buf += data
    while b"\r" in buf:
        line, buf = buf.split(b"\r", 1)
        text = line.decode("ascii", "replace")
        out("CMD " + text)
        if len(text) >= 5 and text[0] in "tTdDbBrR":
            if text.startswith("t1FF"):
                # the firmware's failure reply: nobody acknowledged the frame
                os.write(m, b"\x07")
            elif text.startswith("t2FF"):
                # the device swallows this frame: no reply of any kind
                pass
            else:
                os.write(m, b"\r")
                out("TX " + text)
                os.write(m, line + b"\r")
        else:
            os.write(m, b"\r")
            if text == "O":
                os.write(m, b"t7FF2BEEF\r")
]]

local peer = Process { program = "python3", arguments = { "-c", peer_py } }

local peer_out = ""
local pending = ""
local started = false

local function check(cond, what)
    if not cond then
        error("FAIL: " .. what .. "\npeer output:\n" .. peer_out, 0)
    end
    log.info("PASS: {}", what)
end

local received = {}
local can_events = {}

local function commands_seen()
    local list = {}
    for line in peer_out:gmatch("[^\n]+") do
        local cmd = line:match("^CMD (.*)$")
        if cmd then list[#list + 1] = cmd end
    end
    return list
end

local function sent_seen(text)
    for line in peer_out:gmatch("[^\n]+") do
        if line == "TX " .. text then return true end
    end
    return false
end

local function find_frame(id)
    for _, frame in ipairs(received) do
        if frame.frame_id == id then
            return frame
        end
    end
    return nil
end

local function wait_for(pred, ms)
    local left = ms
    while left > 0 do
        if pred() then return true end
        sleep(20)
        left = left - 20
    end
    return pred()
end

local done = false
after(12000, function()
    if not done then
        log.error("serialcan_pty timed out\npeer output:\n{}", peer_out)
        os.exit(1)
    end
end)

local function start(port)
    load_plugin(plugin)
    local can = CAN {
        plugin = "serialcan-weact",
        device = port,
        bitrate = 500000,
        can_fd = true,
        data_bitrate = 2000000,
    }
    pipe(can, function(frame) received[#received + 1] = frame end)
    pipe(can.events, function(ev) can_events[#can_events + 1] = ev end)

    check(wait_for(function()
        local cmds = commands_seen()
        return #cmds > 0 and cmds[#cmds] == "O"
    end, 4000), "the device answers the init stream")
    check(table.concat(commands_seen(), ",") == "C,H0,M0,A0,S6,Y2,O",
        "init command sequence, got " .. table.concat(commands_seen(), ","))

    local second_ok, second_err = pcall(function()
        return CAN { plugin = "serialcan-weact", device = port }
    end)
    check(not second_ok, "a second worker on the same port is refused")
    check(tostring(second_err):find("already in use", 1, true) ~= nil,
        "the refusal names the busy port: " .. tostring(second_err))

    check(wait_for(function() return find_frame(0x7FF) ~= nil end, 2000),
        "unsolicited classic frame from the device arrives")
    local beacon = find_frame(0x7FF)
    check(#beacon.payload == 2 and beacon.payload == bytes("\xBE\xEF"),
        "beacon frame payload")

    can { frame_id = 0x123, payload = "\xDE\xAD\xBE\xEF" }
    check(wait_for(function() return find_frame(0x123) ~= nil end, 2000), "classic frame is echoed")
    local classic = find_frame(0x123)
    check(classic.frame_type == "data" and classic.can_fd == false
        and classic.payload == bytes("\xDE\xAD\xBE\xEF"), "classic frame flags and payload")
    check(wait_for(function() return sent_seen("t1234DEADBEEF") end, 1000),
        "device saw the encoded classic frame")

    local fd_payload = string.rep("\x5A", 64)
    can { frame_id = 0x321, payload = fd_payload, can_fd = true, bitrate_switch = true }
    check(wait_for(function() return find_frame(0x321) ~= nil end, 2000), "FD frame is echoed")
    local fd = find_frame(0x321)
    check(fd.can_fd == true and fd.bitrate_switch == true and #fd.payload == 64
        and fd.payload == bytes(fd_payload), "FD frame flags and payload")
    check(wait_for(function() return sent_seen("b321F" .. string.rep("5A", 64)) end, 1000),
        "device saw the encoded FD frame with BRS")

    local function errors()
        local out = {}
        for _, ev in ipairs(can_events) do
            if ev.error then out[#out + 1] = ev.error end
        end
        return out
    end
    check(#errors() == 0, "no CAN worker errors: " .. table.concat(errors(), "; "))

    -- a rejected frame is reported, not fatal: the next frame still goes out
    can { frame_id = 0x1FF, payload = "\x00" }
    check(wait_for(function()
        for _, err in ipairs(errors()) do
            if err:find("no acknowledgement", 1, true) then return true end
        end
        return false
    end, 2000), "a frame the bus did not acknowledge is reported")
    local rejected = 0
    for _, err in ipairs(errors()) do
        if err:find("no acknowledgement", 1, true) then rejected = rejected + 1 end
    end
    check(rejected == 1, "exactly one error per rejected frame, got " .. rejected)
    can { frame_id = 0x1FE, payload = "\x07" }
    check(wait_for(function() return find_frame(0x1FE) ~= nil end, 2000),
        "the connection stays alive after a rejected frame")

    -- a frame the device never answers is reported and does not wedge the queue
    can { frame_id = 0x2FF, payload = "\x01" }
    check(wait_for(function()
        for _, err in ipairs(errors()) do
            if err:find("got no reply", 1, true) then return true end
        end
        return false
    end, 2000), "a frame the device never answers times out")
    can { frame_id = 0x2FE, payload = "\x02" }
    check(wait_for(function() return find_frame(0x2FE) ~= nil end, 2000),
        "the next frame goes out after a timed out one")

    done = true
    log.info("serialcan_pty OK")
    peer:Terminate()
    shutdown()
end

pipe(peer, function(chunk)
    local out = (chunk.stdout or "")
    peer_out = peer_out .. out .. (chunk.stderr or "")
    if started then
        return
    end
    pending = pending .. out
    local path = pending:match("^(/dev/%S+)")
    if path then
        started = true
        start(path)
    end
end)
