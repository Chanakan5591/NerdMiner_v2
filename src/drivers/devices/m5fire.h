#ifndef _M5_FIRE_H_
#define _M5_FIRE_H_

#define M5FIRE_DISPLAY
#define SDCARD_DEFER_INIT
#define SDCARD_KEEP_SPI_BUS

// M5Stack FIRE v2.6/v2.7 microSD slot (shared VSPI bus with the LCD).
#define SDSPI_CS   4
#define SDSPI_CLK  18
#define SDSPI_MISO 19
#define SDSPI_MOSI 23

#endif // _M5_FIRE_H_
