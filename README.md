# WiFi (Access point mode or Station mode) HTTP-server with UART communication

The Example consists of HTTPD server providing next URI:
 - `GET URI /` returns Device start page (index.html)
 - `GET URI /favicon.ico` returns page icon (favicon.h)
 - `GET URI /query/*` returns data from STM32 board (via UART) [STM32 Project](https://github.com/oktilon/stm-den)
 - `GET URI /led/*` command to switch LED pin ON/OFF

## Hardware requirements

 - A development board with ESP32/ESP32-S2/ESP32-C3 SoC (e.g., ESP32-DevKitC, ESP-WROVER-KIT, etc.)
 - A MicroUSB cable for power supply and programming

## Software requirements

 - Requires [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/get-started/linux-macos-setup.html) from [Espressif](https://www.espressif.com/)


## Build and Flash

### Prepare EspIdf
```bash
. $HOME/esp/esp-idf/export.sh
```
OR, If configured alias:
```bash
get_idf
```

### Configure project
Before build you need to configure project first
```bash
idf.py menuconfig
```
Enter `Den Server Configuration` and setup WiFi mode, SSID and password<br>

### Build
Build the project and flash it to the board (example for ESP32 board)
```bash
IDF_TARGET=esp32
idf.py build
```

### Flash and monitor
```bash
idf.py -p /dev/ttyUSB0 flash monitor
```
>Note: Replace `/dev/ttyUSB0` with the path to the device serial port

(To exit the serial monitor, type ``Ctrl-]``.)

## Make changes to page and favicon
### Update index.h file with web page
After changes in index.html there are two steps:
 1. Update `index.htm` (without extra spaces) with python script:
```bash
python make.py
```
 2. Update index.h from index.htm:
```bash
cd main
xxd -i index.htm > index.h
```

### Update favicon.h file new image (favicon.ico)
```bash
xxd -i favicon.ico > main/favicon.h
sed -i 's/unsigned char/char/g' main/favicon.h
```
