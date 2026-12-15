# Wiring

| Function | XIAO pin | GPIO | Notes |
|---|---|---|---|
| OLED SDA / SCL | D4 / D5 | 5 / 6 | I2C 0x3C, OLED powered from 3V3 |
| BME680 SDA / SCL | D4 / D5 | 5 / 6 | Same I2C bus as the OLED. CS to 3V3 (I2C mode). SDO to 3V3 = address 0x77, to GND = 0x76 (set `BME680_ADDR` in `config.h`) |
| Amp BCLK / LRC / DIN | D3 / D2 / D1 | 4 / 3 / 2 | MAX98357A, I2S1 (verified working) |
| Amp VIN / GND | 3V3 / GND | | powered from 3V3 (verified); 5V gave silence on this build |
| Mic CLK / DATA | onboard | 42 / 41 | PDM mic, I2S0 (Phase 3) |
| Push-to-talk button | D0 | 1 | externally high when idle, low when pressed (internal pull-up also enabled) |
| Camera | onboard | various | OV2640 (Phase 6); runtime resolution, flip and mirror, see [commands.md](commands.md) (`res`) and [web.md](web.md) |
| SD card | onboard slot | 21 (CS), 7 (SCK), 8 (MISO), 9 (MOSI) | FAT32 microSD, see [sd-card.md](sd-card.md) |

Notes:
- BME680: connect its SCL to the **OLED's SCL line (D5)**, never to the SD card's SCK (D8). A wrong or unpowered wire on the bus makes the eyes slow and the sound disappear. If anything misbehaves, set `BME680_ENABLED` to `false` in `config.h` to rule the sensor out.
- Share one ground between XIAO, OLED and amp.
- Put a 100-470 uF capacitor across the amp VIN/GND to avoid brownouts and clicks.
- D8-D10 (GPIO 7-9) and GPIO 21 belong to the Sense board's SD slot: leave them free.
- Amp SD and GAIN are left unconnected; audio is sent on both I2S slots so the amp's floating channel select doesn't matter.
- Keep amp and display wires short: long wires made the amp pick up noise and glitched the I2C bus.
- Camera: OV2640 ribbon on the Sense expansion board (XCLK 10, SIOD 40, SIOC 39, D0-D7 on 15/17/18/16/14/12/11/48, VSYNC 38, HREF 47, PCLK 13). No overlap with the pins above; SCCB uses its own I2C port.
