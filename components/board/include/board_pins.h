#pragma once
// Pin maps taken from the schematic netlists. Keep one table per board revision
// and never fall back to positional defaults: the new board moved GPIO14/15/21
// from the encoder to the SD bus, the amplifier and the wake key, so a wrong
// table silently drives the wrong peripheral (a stale GPIO38 enable now pulls
// SD DAT2 low instead of muting the amplifier).
//
// Source: docs/hardware/rev20261126-pinmap.md
//         (Netlist_Schematic1_2_2026-12-01.enet, U1 pin map)
namespace Board {

struct Pins {
    const char* name;

    // ST7789 over SPI (write-only panel, no MISO)
    int tft_sck;
    int tft_mosi;
    int tft_dc;
    int tft_rst;
    int tft_cs;
    int tft_bl;

    // SDMMC. DAT1/DAT2 only exist on the new board; -1 means "not wired".
    int sd_clk;
    int sd_cmd;
    int sd_d0;
    int sd_d1;
    int sd_d2;
    int sd_d3;

    // I2S: MAX98357A (TX) and ICS-43434 (RX) share BCLK and WS.
    int i2s_bclk;
    int i2s_ws;
    int i2s_dout;
    int i2s_din;
    int amp_sd_mode;

    // Shared I2C bus (FRAM, EEPROM, RTC, PN532, TCA8418, INA226, BH1750).
    int i2c_sda;
    int i2c_scl;

    // PN532: IRQ is not used by the polling driver, RSTPD is driven low to reset.
    int nfc_irq;
    int nfc_rstpd;

    // Power domain: U10 TLV75733 EN (3V3 for panel, SD, mic and all I2C parts).
    // Active high, pulled down on the board, so it must be raised at boot.
    int peripheral_power_en;

    // SW8 wake key, active low, RTC capable (ext1 / deep-sleep wake).
    int wake_key;

    // Encoder pins on the old boards; -1 when the board has none. Kept here so
    // deep sleep does not have to hardcode 14/15 a second time.
    int encoder_a;
    int encoder_b;
    int encoder_sw;

    // Hall sensor and USB presence are legacy-board only; -1 = not fitted.
    int hall;
    int usb_present;
};

// 2026-10-08 board: EC11 encoder on 14/15/21, discrete keys 47/48/39,
// 1-bit SDMMC, amplifier enable on 38, USB presence on 42.
constexpr Pins legacyPins{
    "legacy",
    5, 4, 6, 7, 8, 9,
    12, 11, 13, -1, -1, 10,
    16, 17, 18, -1, -1,
    1, 2,
    -1, -1,
    -1, 21, 14, 15, 21, 40, -1,
};

// 2026-10-28 "V2" board: same display/SD/I2S/I2C wiring as the legacy board,
// amplifier enable moved to 38 and USB presence to 42. Keys were moved to the
// TCA8418 on paper but the firmware never switched input backends, so it still
// drives the legacy GPIO keys; treat this profile as unverified.
constexpr Pins rev20261028Pins{
    "rev_20261028",
    5, 4, 6, 7, 8, 9,
    12, 11, 13, -1, -1, 10,
    16, 17, 18, -1, 38,
    1, 2,
    39, 48,
    -1, 21, 14, 15, 21, -1, 42,
};

// 2026-11-26 board, netlist Netlist_Schematic1_2_2026-12-01.enet.
// 4-bit SDMMC is wired (DAT1 14, DAT2 38, DAT3 10); DAT3 is not a card-detect
// switch, so the slot is configured without CD. GPIO40/41 are unconnected.
constexpr Pins rev20261126Pins{
    "rev_20261126",
    5, 4, 6, 7, 8, 9,          // SCL_SCREEN, SDA_SCREEN, D/C, RESET, CS, BL
    12, 11, 13, 14, 38, 10,    // CLK, CMD, DAT0, DAT1, DAT2, DAT3
    16, 17, 18, 47, 15,        // BCLK, LRCLK, DIN, MIC_DATA, MAX_SD
    1, 2,
    39, 48,
    42, 21, -1, -1, -1, -1, -1,
};

}  // namespace Board
