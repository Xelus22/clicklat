# clicklat

Mouse click latency meter for a CH32V307 dev board, bare metal. It measures the time from the switch closing to the USB
report that says so, and prints every click to the PC over a USB serial port. Same idea as Finalmouse's XLAT, written
from scratch, without the screen.

**Status: first bring-up on hardware, 2026-12-23**, on a CH32V307VCT6. The serial port works on Windows, and an 8 kHz
high-speed dongle on P6 is polled 7,998 to 8,000 times a second with no USB errors in 225,810 reports. No latency has been
measured on hardware yet: PA0 was not wired to a mouse. The rest has only run in the emulated CH32V307 (see Tests).

## Wiring (WCH CH32V307V-EVT-R1)

| Board | Connect to |
|---|---|
| P7 "USBFS" | PC, with a USB-A to C cable. It also powers the board and the mouse. |
| P6 "USBHS" | Mouse or dongle, with a USB-C to A adapter |
| PA0 (A0) | Signal side of the mouse's left switch, or the sensor's MOTION pin to time movement |
| GND | Mouse ground (always needed, also for a wireless mouse) |
| PA1 (A1) | Optional auto-trigger: same point as PA0 |
| PB0 (B0) | Optional, optical switches: the line that switches their infrared lamp on (see Optical switches) |

- **Measure the switch voltage first.** Released, it must not exceed 3.3 V. Below about 2 V the board may not see it as
  high and you need a level shifter.
- P6 and P7 share one 5 V rail. Turn switch S3 off while P7 is plugged in, so the WCH-Link port's 5 V is not tied to it.
- C-to-C cables will probably not power the board: the USB-C ID resistors are not fitted.

## Build and flash

    make            # build/clicklat.bin, .hex, .elf
    make check      # all tests
    make flash      # needs wlink and the board's WCH-Link (P9), in RISC-V mode (blue LED off)

    make SELFTEST=1   # the board times itself with nothing plugged into P6 and PA0 (src/selftest.c, tools/selftest.py)
    make PROFILE=1    # the same with a real mouse, printed with `s`; not for measuring mice
    make HOT_RAM=1    # hot code in RAM instead of flash (run make clean when changing a switch)

Measured on the board, 2026-12-27, in cycles of 1/144 us (USB answers made up, `old` is the version of 2026-12-23):

| | old | now | hot code in RAM |
|---|---|---|---|
| USB interrupt, start of frame | 79 | 72 | 77 |
| USB interrupt, moving mouse | 217 | 103 | 112 |
| USB interrupt, no data | 125 | 75 | 85 |
| Click interrupt | 60 | 61 | 72 |
| Main loop pass, idle | 209 | 103 | 126 |
| Everything a movement report costs beyond an empty poll | about 2,000 | under 50 | |

The RAM column was measured just before the last changes; the same code in flash took 68, 98, 75, 60 and 117. Flash wins because it has no wait states here and a bus of its own, while RAM shares one with data.

From Windows, WCH-LinkUtility can write `build/clicklat.hex` too.

## Live page

Open `web/index.html` in Chrome or Edge on the computer P7 is plugged into, and press **Connect board**. It is one file:
no install, no server, nothing leaves the computer. It shows the connected mouse (name, USB ID, speed, polling rate, buttons,
reports per second), each click as it happens, the distribution, the statistics and the USB counters, and has buttons for the
keys below. **Save CSV** writes every run since the page was opened.
**Try demo** shows it with simulated data.

- From WSL, copy the file to Windows, or run `make web` and open http://localhost:8765 in the Windows browser.
- Only one program can use the serial port: close the terminal first.
- After the first time it connects by itself where the browser remembers the permission (reliably with `make web`).

## Serial port

Open it with any terminal (the speed does not matter). Lines are CSV; lines starting with `#` are messages.

    n,latency_us,avg_us,stdev_us,min_us,max_us,hidden_us
    1,1234.5,1234.5,0.0,1234.5,1234.5,139.0

`hidden_us` is empty unless PB0 is in use (see Optical switches).

Results wait in a 16 KB buffer while no terminal is open.

| Key | |
|---|---|
| `s` | status: device, input, statistics, USB counters |
| `c` | clear statistics |
| `t` | auto-trigger on/off: 60 ms press about every 200 ms, with random jitter |
| `e` | press is a falling (default) or rising edge |
| `p` | PA0 pull: none (default), up, down |
| `o` | switch lamp on PB0: not used (default), lit when high, lit when low |
| `m` | time clicks or motion (see below); also stops the auto-trigger |
| `d` | dump the next 16 raw reports |
| `r` | reset and re-enumerate the mouse |

## Motion latency

Time from the sensor saying "I moved" to the first USB report with X/Y in it.

1. Wire PA0 to the sensor's MOTION pin (active low on PixArt sensors, so keep the falling edge) and connect ground.
   Take PA1 off that point: the sensor drives it.
2. Press `m`, or choose "motion" on the page.
3. Nudge the mouse, let it rest, repeat. A movement counts when the pin and the reports have been still for 50 ms.

Only the start of a movement can be timed: while the mouse moves, the pin toggles with every sensor read and nothing
tells which report belongs to which edge. The sensor's own delay before it raises MOTION is not included, and after a
longer rest its power-saving modes make that delay larger. For automatic runs, `t` can drive something that moves the
mouse or the surface from PA1 (through a transistor).

X2N CrazyLight Mini, from its firmware: MOTION is P0.07, left switch P0.30, right switch P0.29. The switches are
optical and only show a press while the emitter is on, so a click is timed from the first emitter pulse that sees it.

**Including the sensor's delay:** the MOTION pin moves only after the sensor has seen and processed the movement, so timing
from it always reads too low, by an amount this board cannot see. To start the clock at the movement itself, make the
thing that hits the mouse close a contact: copper tape on the mouse's side, low down, wired to PA0 through 1 kOhm (press
`p` for the pull-up), and a metal striker wired to ground. Then press `m`. This reads too **high** instead: after the first touch the
mouse still has to speed up and travel one count, by calculation about 1.1 ms at 800 DPI and 5 g, less at higher DPI.

- Use the highest DPI, a hard pad, and the same striker and speed for every mouse. Compare only results taken this way.
- The sensor has been at rest before each hit, so a mouse in a power-saving mode adds its wake-up time.
- The true value lies between the MOTION pin result and the striker result.

## Optical switches

Many mice do not keep the lamp in an optical switch lit: they pulse it to save power. The switch's output, which is what this tool and
XLAT are wired to, shows a press only when a pulse sees it. The finger was earlier, so **the latency reads too low**, by
anything from the receiver's delay up to about one pulse period, half of that on average. The error is not the same for
every mouse, so it also distorts comparisons. For the X2N CrazyLight Mini, using the timing in its firmware notes (24 us
pulse, receiver answers after about 14 us):

| Lamp pulsed every | Reads too low by, on average | At most |
|---|---|---|
| 125 us (awake, 8 kHz) | about 0.07 ms | 0.13 ms |
| 1 ms (1 kHz) | about 0.5 ms | 1 ms |
| 128 ms (light sleep, first click) | about 64 ms | 128 ms |

Wire PB0 to the lamp's drive line at the mouse's chip, not at the lamp itself (high must be 2.4 to 3.3 V; X2N: P1.07, lit
when high) and press `o`. The board then knows when the
lamp was lit, and every click gets `hidden_us`: the press happened at some moment in that long before the edge on PA0.

- True latency is between `latency_us` and `latency_us + hidden_us`.
- Over many clicks by hand, `latency_us + hidden_us / 2` averages to the true value, because a finger does not know
  when the lamp is lit. The page shows this as the corrected average, next to the raw one.
- 0 means the lamp was lit all along: nothing is hidden. Empty means unknown.
- The latency column itself is never corrected, so it stays comparable with XLAT.
- Not covered: switches whose output pulses while *released* and goes quiet when pressed. PA0 never rests there, and no
  clicks appear.

## Clicking by hand or with the auto-trigger

They measure different things, so never compare one with the other.

- **By hand** includes the bounce of a mechanical switch. A mouse that waits for the contact to be stable reports later.
- **Auto-trigger** is a clean edge, so it shows the electronics and firmware only.
- **Optical switches:** the auto-trigger holds the line down whether the lamp is lit or not, so the wait for the next
  pulse is included and `hidden_us` stays empty. It skips the optics, and some optical mice may reject it.

Keep the mouse on its pad: many mice add debounce time while the sensor sees a lift-off.

## First bring-up

1. Flash, plug in P7, open the port. `s` must answer.
2. Plug in the mouse: a `# device ...` line appears. If it says `not usable`, the reason follows.
3. Press `d` and click the mouse: the reports show up.
4. Jumper PA1 to PA0, press `p` once (pull-up), then `t`: `# click without a report` lines prove the input works.
5. Remove the jumper, press `p` twice (back to no pull), and wire up the mouse.

## How it measures

- **Click:** TIM2 latches the edge in hardware (7 ns steps, 55 ns input filter), so interrupt delay does not matter. The
  line must have rested for 5 ms at the released level; after that the first movement counts and bounce is ignored. The
  interrupt decides this from the latched times, so a busy main loop cannot lose a click.
- **Report:** the clock is read at the start of the USB interrupt, only counted for packets that carry new data.
- **Filter:** while timing clicks, reports that change no button end inside the interrupt, so a moving 8 kHz mouse costs
  the main loop nothing. They are still counted. Motion mode and `d` get every report.
- **Pairing:** a report up to 500 ms after the edge, or up to 5 ms before it (negative latency).
- **Lamp of an optical switch:** TIM3 latches both edges on PB0 (1 us steps) and DMA stores them. No interrupt is involved,
  so watching an 8 kHz lamp cannot disturb the other timestamps.
- The mouse is polled at its own interval, right after the start of the USB frame, so results include the wait for the
  next poll, as on a PC. The device's other HID endpoints are polled after it and their reports thrown away: some
  receivers expect a PC to take them.
- **One press:** edges are ignored while USB says the button is held, and so are further edges within 50 ms of each
  other before the report arrives.

| File | Job |
|---|---|
| `capture.c`, `usbh.c`, `strobe.c` | timestamps, taken by timers and interrupts |
| `measure.c`, `pair.c`, `hid.c` | what counts as a click, matching, statistics; no hardware, tested on the PC |
| `console.c`, `text.c`, `cdc.c` | commands and lines, line builder, USB serial port |
| `trigger.c`, `system.c`, `main.c` | auto-trigger, clocks, the loop that connects them |

## Compared with XLAT

From reading both sources, not from measuring both. Expect clicklat to read a little lower.

| | XLAT 1.5.1 | clicklat |
|---|---|---|
| Edge time | read in an interrupt, 1 us steps | latched by hardware, 7 ns steps |
| Report time | one shared variable, rewritten by later USB interrupts until a task reads it | stored with each packet |
| Endpoint slower than every (micro)frame | polled again in the next one after each report, so a moving mouse can read lower than on a PC | always at its own interval |
| Pulsed lamp of an optical switch | not visible in the result | measured per click with PB0 wired |
| Standard deviation on the device | from whole-microsecond averages, can come out too high | from full-precision values |
| Hubs, keyboards, active-high auto-trigger | yes | no |
| Proven on hardware | yes | **no** |

## Limits

- One mouse directly on P6, no hubs. If a dongle has several mouse interfaces, the first one is used.
- Any button counts as a click. No keyboard mode.
- The auto-trigger can only pull the switch to ground.
- USB ID 1209:0001 is for private testing only.

## Tests

- `tests/test_core.c`: report parser and click matching, with sanitizers and random input.
- `tests/emu.py`: the real binary in Unicorn, with modelled peripherals, a simulated mouse and a simulated PC. The models
  come from WCH's headers and examples, so an error in how I read those would not show up here.
- `tests/web.mjs`: the page's parser and statistics on output recorded from the real binary by `emu.py` (needs Node).
- `tests/bench.py a.elf [b.elf]`: instructions and register accesses of every hot path, in the emulator. Its cycles are estimates.
- `tests/check_regs.sh`: register addresses against WCH's header (needs a checkout of openwch/ch32v307).

## License

Licensed under the [GNU General Public License v3.0](LICENSE) (GPL-3.0), since this project is derived from XLAT.
