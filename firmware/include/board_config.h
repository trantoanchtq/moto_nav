#pragma once
#include <cstdint>

// MotoNav v2.1 Hardware Pinout & Display Profile
// Never touch ESP32-C3 strapping pins GPIO 2, GPIO 8.
// Never use GPIO 21 (U0TXD) for ACC input.

#if defined(MOTO_TARGET_C3_ST7789)
    #define MOTO_HW_NAME          "ESP32-C3 SuperMini ST7789"
    #define MOTO_HW_KIND          1u
    #define MOTO_SCREEN_W         240
    #define MOTO_SCREEN_H         320
    #define MOTO_BAND_H           32
    #define MOTO_CAPS_MASK        0x0000u

    // SPI2 IOMUX 80 MHz
    #define PIN_LCD_SCK           6
    #define PIN_LCD_MOSI          7
    #define PIN_LCD_CS            10
    #define PIN_LCD_DC            3
    #define PIN_LCD_RST           1
    #define PIN_LCD_BL            0
    #define LCD_SPI_HZ            (40 * 1000 * 1000)
    #define LCD_INVERT_COLOR      false

    // User & Vehicle I/O (sealed waterproof enclosure: controlled from phone app)
    #define PIN_BTN_USER          (-1)
    #define PIN_BTN_ZOOM_IN       (-1)
    #define PIN_BTN_ZOOM_OUT      (-1)
    #define PIN_ACC_SENSE         20

    // P1 CAN (SN65HVD230) - disabled in P0 bench test until wires moved
    #define PIN_CAN_CTX           5
    #define PIN_CAN_CRX           4

#elif defined(MOTO_TARGET_S3_AMOLED)
    #define MOTO_HW_NAME          "ESP32-S3 AMOLED 466x466"
    #define MOTO_HW_KIND          2u
    #define MOTO_SCREEN_W         466
    #define MOTO_SCREEN_H         466
    #define MOTO_BAND_H           32
    #define MOTO_CAPS_MASK        0x0006u // CAP_PSRAM | CAP_AMOLED (CAN disabled until P1)

    // Avoid GPIO 35, 36, 37 (occupied by OPI PSRAM on N16R8 modules)
    #define PIN_LCD_SCK           12
    #define PIN_LCD_MOSI          11
    #define PIN_LCD_CS            10
    #define PIN_LCD_DC            13
    #define PIN_LCD_RST           14
    #define PIN_LCD_BL            21
    #define LCD_SPI_HZ            (80 * 1000 * 1000)
    #define LCD_INVERT_COLOR      false

    #define PIN_BTN_USER          0
    #define PIN_BTN_ZOOM_IN       6
    #define PIN_BTN_ZOOM_OUT      7
    #define PIN_ACC_SENSE         1
    #define PIN_CAN_CTX           5
    #define PIN_CAN_CRX           4

#else
    #error "Define MOTO_TARGET_C3_ST7789 or MOTO_TARGET_S3_AMOLED"
#endif
