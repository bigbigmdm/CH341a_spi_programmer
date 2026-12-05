# CH341a_spi_programmer
QT5 Linux programmer software for the readind/writing SPI NOR FLASH use the CH341a device.

The CH341a_spi_programmer is a free SPI NOR FLASH EEPROM programmer tool for CH341A device based on [QhexEdit2](https://github.com/Simsys/qhexedit2) and
modify [ch341 SPI c-programmer tools](https://github.com/setarcos/ch341prog).

This is a GUI program used widget QhexEditor. For setting the chip parameters you can use the `Detect` button for reading chip parameters (JEDEC information reading) or manually setting it.

The chip database format compatible with EZP2019, EZP2020, EZP2023, Minpro I, XP866+ programmers. You can edit the database use the [EZP Chip data Editor](https://github.com/bigbigmdm/EZP2019-EZP2025_chip_data_editor)

Read, erase, program, and verify run in the background. The progress bar stays active, and the window cannot close until the operation ends. **Go!** runs the selected steps in order and stops on the first error. Program and verify require an image the same size as the selected flash chip.

On a Wayland desktop, install the Qt 5 Wayland platform plugin for native display scaling. The app falls back to X11 if the Wayland plugin is unavailable.

![CH341A EEPROM programmer](img/ch341_spi_programmer.png)

## Building
```
mkdir build
cd build
cmake ..
make -j4
sudo make install
```

## System requirements
- cmake library
  
`sudo apt install cmake`

- libusb library

`sudo apt install libusb-1.0-0-dev`

- Qt5 development library

`sudo apt install qtbase5-dev`


## Related links

See also my [IMSProg](https://github.com/bigbigmdm/IMSProg) - universal linux programmer for the CH341a device (24xxx, 25xxx, 45xxx, 93xxx, 95xxx series chips supported).
