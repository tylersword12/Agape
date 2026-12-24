#pragma once
// ---------------------------------------------------------------------------
// ES3C35P (Hosyond / LCDWIKI 3.5" ESP32-S3 module) - board pin map.
// All board pins live here; display/touch drivers are in LGFX_ES3C35P.hpp.
// Sources: lcdwiki.com/3.5inch_ESP32-S3_Display and lcdwizard.com/boards/lcdwiki-es3c35p.
// Both agree on everything below except the I2S pins (lcdwiki only) - verify on a clone.
// ---------------------------------------------------------------------------

// ---- Display: ST77922 QSPI (from the working vendor/Launcher port) ------------
#define LCD_QSPI_CS    10
#define LCD_QSPI_SCLK  12
#define LCD_QSPI_D0    11
#define LCD_QSPI_D1    13
#define LCD_QSPI_D2    14
#define LCD_QSPI_D3     9
#define LCD_BL         41   // backlight, PWM
#define LCD_RST        -1   // not wired (tied to EN)

// ---- Touch: controller built into the ST77922 package (I2C) ----------------------
#define TOUCH_I2C_PORT  1   // lgfx I2C driver; port 1 leaves port 0 free for Arduino Wire
#define TOUCH_I2C_ADDR 0x55
#define TOUCH_SDA      38   // shared I2C bus: touch + ES8311 + P4 header
#define TOUCH_SCL      39
#define TOUCH_RST      48
#define TOUCH_INT      47

// ---- microSD (SD_MMC, 4-bit SDIO) ------------------------------------------
#define SD_CLK_PIN    5
#define SD_CMD_PIN    4
#define SD_D0_PIN     6
#define SD_D1_PIN     7
#define SD_D2_PIN     2
#define SD_D3_PIN     3

// ---- Audio: ES8311 codec (I2S data, I2C control) + speaker amp --------------
#define I2S_MCLK_PIN  17
#define I2S_BCLK_PIN  18
#define I2S_LRCK_PIN  21    // WS
#define I2S_DOUT_PIN  15    // ESP32 -> codec DAC (speaker)
#define I2S_DIN_PIN   16    // codec ADC -> ESP32 (mic is routed through the ES8311)
#define AMP_EN_PIN    1     // speaker amp enable, ACTIVE LOW
#define ES8311_ADDR   0x18  // on the shared I2C bus (TOUCH_SDA/TOUCH_SCL, same as touch)

// ---- Battery ----------------------------------------------------------------
#define BAT_ADC_PIN   8     // battery voltage via divider (TP4054 charger on board)
#define BAT_DIVIDER   2.0f  // ASSUMED 1:2 divider - calibrate against a multimeter

// ---- RGB LED (single WS2812-type) ---------------------------------------------
#define RGB_LED_PIN   40

// ---- Buttons ----------------------------------------------------------------
#define BOOT_BTN_PIN  0     // low when pressed; usable as a key after boot

// ---- Expansion header P3 (1.25mm 4P) ---------------------------------------------
#define IO_HDR_1      45    // strapping pin - keep low-impact at reset
#define IO_HDR_2      46    // strapping pin

// ---- Free if serial/USB-CDC console is not on UART0 ---------------------------------
#define UART0_RX_PIN  44
#define UART0_TX_PIN  43
// USB D-/D+ are IO19/IO20 (native USB, Serial via USB CDC)
// Shared I2C (38/39) is also on the P4 header; LCD reset is wired to EN, not a GPIO.
