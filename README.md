# cputemp-hid

Linux driver for a water-cooler pump-head LCD that enumerates as a USB HID
"gaming keyboard" (`1A2C:4984`). It pushes the CPU temperature plus load or
power to the display — an equivalent of the vendor's Windows-only tool.

The display is a standard USB HID device, so no kernel driver is needed.
The two rows show: **top** = temperature (°C/°F), **bottom** = CPU load% or power (W).

## Build & install

### CMake

```sh
sudo apt install build-essential cmake     # Debian/Ubuntu/PVE
cmake -B build -S . && cmake --build build
sudo cmake --install build
```

### Debian package

```sh
sudo apt install build-essential cmake debhelper dpkg-dev
dpkg-buildpackage -b -us -uc
sudo apt install ../cputemp-hid_*.deb
sudo systemctl enable --now cputemp-hid
```

### Arch (PKGBUILD)

```sh
makepkg -si
```

## Usage

```sh
cputemp-hid                  # keep pushing temperature + load (default)
cputemp-hid --once           # send a single frame and print it
cputemp-hid --list           # list matching hidraw nodes
cputemp-hid --descriptor     # dump the HID report descriptor
cputemp-hid --fahrenheit     # top row in Fahrenheit
cputemp-hid --power          # bottom row shows package power (W, Intel RAPL)
cputemp-hid --interval 2     # refresh interval in seconds
cputemp-hid --device /dev/hidraw3   # use a specific node
cputemp-hid --raw "07 FD 00" # send an arbitrary feature report
```

Run as root, or install the bundled udev rule and add your user to the
`plugdev` group. Temperature comes from `/sys/class/hwmon` (coretemp/k10temp);
if it reads zero, install `lm-sensors` and run `sensors-detect --auto`.

## License

MIT — see [LICENSE](LICENSE).
