<!-- SPDX-License-Identifier: BSD-3-Clause -->
# USB keyboards, 2.4 GHz dongles and mice

Everything here lives in `drivers/xhci.c` (the controller driver) and `drivers/usbhid.c` (descriptor parsing and key decoding).
Licensed under the BSD 3-Clause license like the rest of VesperOS.

## What counts as a "keyboard driver" here

A USB-A to USB-C cable is only a cable, and a 2.4 GHz dongle is a normal USB HID device: the radio link between keyboard and
dongle is inside the dongle's chip, the computer never sees it. So there is no model-specific driver for the GravaStar
Mercury K1. It works the same way any USB keyboard does:

* **wired (USB-C to USB-A cable)**: the keyboard enumerates as a USB HID keyboard.
* **2.4 GHz dongle**: the dongle enumerates as a USB HID device, usually a composite one (a boot keyboard interface, a second
  interface for N-key rollover and media keys, and a vendor interface the maker's software talks to).
* **Bluetooth mode is not supported.** That needs a Bluetooth controller driver and the HID-over-GATT stack, a separate project.

The driver claims one typing interface per device: the boot keyboard interface if there is one, otherwise the first interface
whose report descriptor has keys in it. Media keys, the volume knob and the vendor interface are left alone. A boot mouse
interface is claimed too.

## What works

* every xHCI controller on the board (up to 3, B550 boards have two or three), root ports only
* up to 8 devices per controller, hot plug and unplug (plug the dongle in after boot, switch between wired and dongle)
* composite devices, 32 and 64 byte contexts, low/full/high/super speed ports
* shift, caps lock, ctrl combinations, keypad with num lock, key repeat (500 ms, then 25 per second)
* N-key rollover keyboards that have no boot interface (report descriptor is parsed)
* the UHCI driver (QEMU `-usb`) uses the same key decoder

## UEFI

The first real-hardware reports said: UEFI boots enumerate the keyboard but no keys arrive, BIOS boots work (BIOS mode hides
the problem by making the keyboard look like PS/2). Things that were wrong in the old xHCI driver and are fixed now:

* the driver never took the controller over from the firmware (the BIOS/OS ownership handshake in the USB Legacy Support
  capability). Firmware can keep an SMI handler running that fights the OS for the keyboard. Now: ask for ownership, switch
  the firmware's SMI sources off, then reset the controller.
* the interrupt endpoint was set up with no error retries and a maximum payload of 0, which many controllers treat as "do
  not poll this endpoint". Now it matches what the spec asks for periodic endpoints.
* the polling interval was the raw descriptor value; it is now converted the way the spec wants for each speed.
* a halted endpoint (stall, transfer error) was never recovered, so one error ended the keyboard. Now it is reset and re-armed.
* only the first controller was driven, and the second device on a controller had a misaligned context. Now every
  controller is driven and every structure is checked.
* the number of scratchpad buffers was read from the wrong bits, which could hand the controller pointers to address 0.

All of this is checked on the host against a simulated controller (`make test-xhci`). Real hardware is the part I cannot
check: see "Reporting a problem".

## Commands

* `lsusb` lists what is on the xHCI ports: controller, port, speed, vendor:product, interfaces, and which are driven.
* `lsusb -v` adds the descriptors in hex, plus the controller summary. The device descriptors of the K1 and its dongle are the
  most useful thing to send back if a key does not work.
* at boot, if no USB HID device is found, the boot screen prints where bring-up stopped.

## Limits

* no USB hubs: a keyboard behind a hub or a monitor's USB ports is not seen (plug into the board directly)
* no LEDs (caps lock light stays off), no media keys, US layout only, arrow/function keys produce no characters yet
* mass storage and other classes are listed by `lsusb` as "(no driver)"
* i686 kernel: a controller whose registers sit above 4 GiB is skipped (the diagnosis line says so)

## Reporting a problem

On the machine that fails, run `lsusb -v` and photograph the screen, or note the last two lines the boot screen prints.
On Linux, `lsusb -v -d <vendor:product>` for the keyboard in wired mode and for the dongle shows what the device really
reports and lets us add the exact descriptors as a test case in `tests/xhcitest.c`.

## Tests

* `make test-usbhid`: descriptor parsing, every printable key with and without shift, caps lock, rollover, key repeat, fuzzing
* `make test-xhci`: the driver against a strict simulated controller (alignment, context fields, scratchpads, ring cycle bits,
  endpoint states). Mutation-checked: putting any of the old bugs back makes it fail.
* `make verify`: the finished image's xHCI structures are aligned
