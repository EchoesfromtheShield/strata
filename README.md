# STRATA v0.5.2

STRATA is a standalone cellular synthesizer for the Axiometa Genesis Mini. A 5×5 field of cells drives a stereo synth and a NeoPixel matrix. The Photonic Organ LED shines onto a light sensor, feeding the state of the world back into the synth.

## Hardware

<img src="hardware/photos/strata-assembled.jpg" alt="Assembled STRATA on the Genesis Mini with the DAC and headphone cable at left, the matrix lit, and the Photonic Organ LED above the light sensor" width="600">

| AX22 port | Module | Connection |
| --- | --- | --- |
| 1 | Adafruit TLV320DAC3100 (6309) on AX22-0002 perfboard | [Audio wiring](hardware/audio-out.svg) |
| 2 | Axiometa AX22-0028 5×5 NeoPixel matrix | DIN to D1 (GPIO6) |
| 3 | Axiometa AX22-0005 light-dependent resistor module | OUT to A (GPIO9) |
| 4 | 5 mm LED and 220 Ω ±1% resistor on AX22-0002 perfboard | [LED wiring](hardware/photonic-led.svg) |

### Audio output

![Eight connections from slot 1 to the TLV320DAC3100](hardware/audio-out.svg)

Wire the eight pad pairs shown. The perfboard VIN pad carries the nominal 3.3 V AX22 rail. Verify the voltage on your carrier before attaching the DAC and check continuity with power off. Plug stereo headphones into the breakout's onboard 3.5 mm jack. The codec uses I²C address `0x18` and drives 16-bit stereo at 16 kHz. [Genesis Mini schematic](https://www.axiometa.io/cdn/shop/files/SCH_MTX0013.pdf?v=12783903043455767869) · [Adafruit breakout pinout](https://learn.adafruit.com/adafruit-tlv320dac3100-i2s-dac/pinouts)

### Photonic Organ

![Slot 4 pad A drives the LED through a 220 Ω series resistor, and the cathode returns to ground](hardware/photonic-led.svg)

Connect pad A to the LED anode through the 220 Ω ±1% series resistor. Return the cathode to pad G. The original design specifies a standard white 5 mm LED. Aim it directly at the slot 3 sensor. Align the G marking on each perfboard with the carrier ground before installing the modules. [AX22 connector and module orientation](https://www.axiometa.io/pages/how-to-make-custom-ax22-boards-and-modules)

## Build and flash

1. In Arduino IDE, install the Espressif `esp32` board package. Use version `3.3.10`. [Axiometa Arduino setup](https://www.axiometa.io/pages/how-to-use-axiometa-genesis-with-arduino)
2. Install **Adafruit TLV320 I2S 1.0.0**, **Adafruit BusIO 1.17.4** and **Adafruit NeoPixel 1.15.5**. [TLV320 library setup](https://learn.adafruit.com/adafruit-tlv320dac3100-i2s-dac/arduino)
3. Open the [firmware sketch](firmware/STRATA_v0_5_2_Protected_Death_Tails/STRATA_v0_5_2_Protected_Death_Tails.ino). Select **Axiometa Genesis Mini** (`esp32:esp32:axiometa_genesis_mini`) and the port that appears when you connect the board with a USB data cable. Use the board defaults, including **Hardware CDC and JTAG**, **USB CDC On Boot** enabled, **Default 4MB with spiffs** and **Erase All Flash Before Sketch Upload** disabled.
4. Click **Verify**, then **Upload**. Use the normal upload operation so the uploader writes the firmware regions only.
5. Open Serial Monitor at **115200 baud** and reset the board with the light sensor uncovered under normal room lighting. Look for `STRATA v0.5.2`, `LIGHT BASELINE` and `READY`. Turn down the listening level before checking both audio channels.

The original sketch was compiled with Arduino CLI 1.6.1 and flashed to a Genesis Mini. The board reported `STRATA v0.5.2`, completed light calibration and began normal runtime diagnostics.

Source SHA-256 `1402d5534ce0845a19803fe7e3d36321d445fa78102d1873dd0b827486d3dd93`.
