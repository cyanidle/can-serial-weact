# qtserialcan-weact

A [radapter](https://github.com/cyanidle/radapter) CAN backend plugin that drives a
**WeAct USB2CANFDV2** stick running the stock **WeAct SLCAN firmware** (USB CDC serial),
including **CAN FD**.

It used to be a Qt `QCanBus` plugin; the radapter CAN worker speaks its own backend API
(`radapter::can::CanBackend`) now, so the plugin only depends on `radapter-sdk` and uses the
SDK's public `radapter::SerialPort` — no Qt, no `QSerialPort`.

```lua
load_plugin("serialcan-weact")

local can = CAN {
    plugin = "serialcan-weact",
    device = "/dev/ttyACM0",
    bitrate = 500000,        -- nominal, standard code (S6) or computed Sxxyy timing
    can_fd = true,
    data_bitrate = 2000000,  -- data phase, standard code (Y2) or computed Yxxyy timing
    -- filters = { ... }     -- applied in software on received frames
}
```

## Why this exists

Qt ships no serial-CAN plugin, and radapter's `socketcan` backend needs a kernel CAN
interface. The kernel `slcan` line discipline is **classic CAN only** — the WeAct firmware's
CAN FD support (`Y*`, `d`/`D`/`b`/`B` frames) is a vendor extension of the LAWICEL/SLCAN
ASCII protocol that nothing in the kernel implements. This plugin speaks that dialect
directly over the serial port, so CAN FD works out of the box, together with the bit rates
the firmware offers.

The WeAct clock is 120 MHz with a fixed /2 divider (the SLCAN `Sxxyy`/`Yxxyy` timings are
expressed in 60 MHz units): the stock firmware supports 1/2/3/4/5 Mbit in the FD data
phase, so an 8 Mbit data phase cannot be programmed.

## Build

Requires a radapter checkout (the SDK is built from it) and CMake ≥ 3.16.

```bash
cmake -B build -G Ninja -D CMAKE_BUILD_TYPE=Release -D RADAPTER_DIR=../radapter
cmake --build build -j $(nproc)
ctest --test-dir build --output-on-failure     # codec test + pty-backed plugin test
```

`RADAPTER_DIR` defaults to a `radapter` checkout next to this one. The plugin lands in
`build/libradapter_can_weact.so`.

The plugin is loaded by its metadata name (`load_plugin("serialcan-weact")`), so dropping
the `.so` into a radapter plugin directory (`<exe dir>/plugins`, `/usr/lib/radapter/plugins`,
`RADAPTER_PLUGIN_DIRS=...`) is enough; the backend name is `serialcan-weact` too.

```bash
sudo cmake --install build   # -> /usr/local/lib/radapter/plugins
```

## Use

`CAN { plugin = "serialcan-weact", device = <port> }` opens the port at 115200 8N1, sends
the SLCAN init stream (`C`, `H0`, `M0`, `A0`, nominal `S…`, FD data `Y…`, `O`) one command
at a time — the firmware answers one command before the next — and closes the controller
(`C`) on shutdown. Frames written to the worker while the init stream is still running are
queued and sent once the bus is open.

Two processes (or two workers) on the same stick would split each other's replies, so the
port is opened exclusively by `radapter::SerialPort` (`Options::exclusive`, on by default
for every serial worker): the second one fails with `<port> is already in use by another
process`. Each command, a frame included, is awaited for at most 500 ms; a frame the device
never answers is reported as an error and the next one is sent.

Received identifier filters (`filters`) are matched in software like the `virtualcan`
backend does; the firmware's single standard/extended filter registers are not programmed.

## Tests

```bash
ctest --test-dir build --output-on-failure
```

- `slcan_codec` — the frame codec (encode/parse, DLC table, bitrate codes) with no
  hardware.
- `serialcan_pty` — the plugin end to end against a pseudo-terminal answering like the
  firmware: the init command stream, a classic frame, a CAN FD frame with BRS, an
  unsolicited frame from the device, a rejected frame, a frame the device never answers
  and the busy-port refusal.
