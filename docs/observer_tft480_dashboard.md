# Observer TFT480 dashboard: wiring and lessons learned

This guide covers wiring a 4" 480 × 320 SPI touch display to a Heltec WiFi LoRa 32 V4.2 and running the observer dashboard on it. It also records what went wrong during the first hardware bring-up, so the next build goes faster.

The firmware lives on the `feat/v4-tft480-observer` branch, not on `observer-firmware-dev`. It is a personal variant: it is not part of the release builds or the web flasher.

## Parts

| Part | Notes |
|---|---|
| Heltec WiFi LoRa 32 V4.2 | V4.2 pinout. The onboard OLED stays undriven. Leave the GNSS connector empty (see below). |
| Hosyond 4" 480 × 320 SPI TFT with XPT2046 resistive touch | Red PCB, 14-pin J2 header. Sold as "ST7796S" or "ILI9488". The unit tested here has an **ST7796** controller (glass marked `HSD-9190J-B5`). |
| 10 cm dupont jumpers | Female-female. |
| Two short insulated wire jumpers | Soldered on the back of the display module (see below). |

## Wiring

Power everything down before wiring. The display's J2 header pins, from pin 1:

| J2 pin | Display signal | V4.2 GPIO | Build flag |
|---|---|---|---|
| 1 | VCC | 5V | Module J1 left open, so its onboard regulator supplies 3.3 V |
| 2 | GND | GND | Common ground |
| 3 | CS | 47 | `PIN_TFT480_CS` |
| 4 | RESET | 6 | `PIN_TFT480_RST` |
| 5 | DC/RS | 48 | `PIN_TFT480_DC` |
| 6 | SDI (MOSI) | 41 | `PIN_TFT480_MOSI` |
| 7 | SCK | 40 | `PIN_TFT480_SCLK` |
| 8 | LED | 33 | `PIN_TFT480_BL`, active-high PWM |
| 9 | SDO (MISO) | **not connected** | The LCD does not tri-state this pin and blocks touch reads |
| 10 | T_CLK | jumper to pin 7 | Shares SCK |
| 11 | T_CS | 3 | `PIN_TOUCH480_CS` |
| 12 | T_DIN | jumper to pin 6 | Shares MOSI |
| 13 | T_DO | 4 | `PIN_TFT480_MISO`, the only MISO source |
| 14 | T_IRQ | not connected | `PIN_TOUCH480_IRQ=-1`; touch is polled |

That is 10 dupont leads: VCC, GND, CS, RESET, DC, SDI, SCK, LED, T_CS and T_DO.

**Shared clock and data.** The LCD and the touch controller share SCK and MOSI. Rather than using Y-splitters, solder two short insulated jumpers on the solder side of J2: pin 7 (SCK) to pin 10 (T_CLK), and pin 6 (SDI) to pin 12 (T_DIN). The loops stand about 10 mm off the PCB, so leave room for them in any enclosure.

**Buses.** The display and touch run on SPI2. The LoRa radio's default Arduino `SPIClass` is HSPI, which is SPI3 on the ESP32-S3, so the two never share a bus.

**Pin conflicts on the V4.2:**

- GPIO 40 and 41 are also routed to the GNSS connector (wake and PPS). Leave GNSS unplugged.
- GPIO 3 (T_CS) is a strapping pin. Check that the board still cold-boots with the display attached.
- Keep GPIO 46 for the front-end module, and the primary I²C bus on 17/18.

## Build and flash

From a checkout of `feat/v4-tft480-observer`, using the ST7796 environment:

```sh
pio run -e heltec_v4_tft480_st7796_repeater_observer_mqtt -t upload --upload-port <port>
pio device monitor -b 115200
```

The plain `heltec_v4_tft480_repeater_observer_mqtt` environment drives an ILI9488. Use it only if your panel really is an ILI9488.

Settings in that environment's `build_flags`:

| Flag | Value | Purpose |
|---|---|---|
| `TFT480_SPI_FREQ` | 16000000 | 16 MHz is stable over 10 cm duponts. Try 27–40 MHz with shorter wires. |
| `TFT480_ROTATION` | 1 | Landscape. `set display.rotate 0–3` rotates at run time. |
| `TOUCH480_X_MIN` / `X_MAX` | 200 / 3900 | Raw touch X at the bottom and top edges. |
| `TOUCH480_Y_MIN` / `Y_MAX` | 3900 / 230 | Raw touch Y at the left and right edges. The pair is reversed on purpose. |
| `UI_EMOJI_MONO`, `UI_EMOJI_COLOR` | on | 16 × 16 emoji in names and packet text. |
| `TOUCH480_DEBUG` | commented out | Prints raw and screen touch coordinates for calibration. |
| `TFT480_UI_DEBUG` | commented out | Prints frame, byte and peak-time counters every 60 s. |

## First boot

1. Expect "Please wait", the MeshCore logo, version and role, then setup instructions or the Traffic view after about four seconds.
2. For bench work, run `set display.timeout 0` so the screen stays on.
3. Tap each of the four keys, then the header controls (`< LIST`, `BYTES` and the range buttons). Every control should respond.
4. Watch the left edge of the panel while tapping. Short colored streaks there mean the touch-leak fix is missing (see below).

## Touch calibration

If taps land in the wrong place:

1. Uncomment `-D TOUCH480_DEBUG`, rebuild and flash, and open the serial monitor.
2. Press near each corner and the center. Record the stable `Touch raw x y -> screenX screenY` lines.
3. With rotation 1, touch rotation 0 and flip off, raw Y runs from about 3880 at the left edge to about 250 at the right; raw X falls from top to bottom. Set `TOUCH480_Y_MIN`/`Y_MAX` to the left/right raw Y values and `TOUCH480_X_MIN`/`X_MAX` to the bottom/top raw X values.
4. If X and Y are swapped, change `TOUCH480_ROTATION` by a quarter turn and repeat.
5. Aim for about (240, 160) at the center and (60, 285), (180, 285), (300, 285), (420, 285) on the keys. Comment the debug flag out again when done.

## Lessons learned

**Identify the controller before debugging anything else.** Listings for this module say "ST7796S" or "ILI9488" interchangeably. The ILI9488 environment on an ST7796 panel gives a solid white screen. Try the ST7796 environment first.

**A white screen can be wiring, not firmware.** The first white screen came from one dupont row seated one pin off. Count header pins before changing panel drivers.

**Leave LCD SDO disconnected.** The LCD drives its SDO line even when deselected, which corrupts touch reads on the shared MISO. Wire only T_DO to GPIO 4. The firmware never reads back from the LCD.

**Jumpers on the module beat Y-splitters.** Joining SCK to T_CLK and SDI to T_DIN on the back of J2 keeps it to one dupont lead per signal and avoids splitter contact problems.

**Colored streaks at the left edge were touch bytes, not noise.** One-pixel orange runs appeared at the left edge whenever touch was polled. They were the XPT2046 command bytes (`0x91`, `0xB1`, `0xD1`, `0xC1`) landing in display memory as RGB565 pixels.

- Signal integrity was ruled out: dropping the bus to 8 MHz changed nothing.
- LCD chip select was ruled out: it measured 3.2 V (high, deselected) during touch reads.
- Disabling touch polling made the streaks disappear.

The cause is in LovyanGFX's `Bus_SPI` on the ESP32-S3: after a DMA push it leaves DMA armed until the next `writeCommand`, and a touch read that runs in that window is clocked into the panel. The fix in `TFT480Display::sample()` sends a NOP command before each touch read:

```cpp
display->startWrite();
display->writeCommand(0x00);
display->endWrite();
```

This was verified at 16 MHz with no streaks and touch still working.

**The touch Y axis runs backwards on this module.** Raw Y is highest at the left edge. With the min/max pair in the "natural" order, screen X comes out mirrored: the bottom keys still work because they are wide and centered, but small header buttons such as `< LIST` and `BYTES` miss entirely. If only the header buttons fail, check the axis direction before anything else.

**Start the SPI clock low.** 16 MHz is reliable over 10 cm jumpers. Raise it only after the panel is stable, and with shorter wires.

**Plan the enclosure around the jumpers.** The J2 jumper loops need about 10 mm of clearance off the module, and the dupont housings stand 14 mm proud of both boards. The thickest point of the display stack measured 5.93 mm.

## Related

- `src/helpers/ui/observer-tft480/README.md` on the feature branch: the four views, Wire Inspector, measurement and layout grid.
- `src/helpers/ui/emoji/README.md`: the emoji build flags and glyph source (Microsoft Fluent Emoji, MIT).
