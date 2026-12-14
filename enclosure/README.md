# Enclosure: ESP32 30-pin DevKit + screw-terminal adapter

![preview](preview.png)

A two-part, support-free box for an **ESP32 30-pin DevKit (USB-C, CH340C)** plugged into the black
**"TERMINAL ADAPTER FOR ESP32 30PIN"** screw-terminal board.

- **Screwdriver slots in the lid** above both terminal rows, so you can loosen or tighten every terminal screw with the lid on (3 mm flat driver, about 12 mm reach).
- **Wire slots** in both long walls, level with the terminal wire openings, so wires enter from the side.
- **USB-C opening** in one end wall, **vents** in the other.
- **Window** in the lid over the ESP32, so you can see the LEDs and press BOOT/EN.
- 4 corner posts for the lid screws, and 2 tabs for screwing the box to a wall.

Outside size: **69.5 × 63 × 31 mm**. Base height 28.6 mm, lid 2.4 mm.

## Files

| File | |
|---|---|
| `base.stl` | print as is (floor on the bed) |
| `lid.stl` | already turned over: top face on the bed, lip pointing up |
| `make_enclosure.py` | the parametric model; change the numbers at the top and run `python make_enclosure.py` (needs Python 3, numpy and Pillow) |

## Printing (checked in Bambu Studio)

- PLA or PETG, 0.2 mm layers, 2 walls, 15–20 % infill, **no supports**.
- About 4.5 h and ~33 g for both parts.
- The bridges over the wire slots and the USB opening print fine without supports.

## Hardware

| Qty | Part | Where |
|---|---|---|
| 4 | M3 × 6 self-tapping screws (or M3 × 8) | adapter board into the standoffs |
| 4 | M3 × 10–12 screws | lid into the corner posts (2.6 mm pilot holes, counterbored lid) |
| 2 | M4 screws or wood screws | wall-mounting tabs |

## Before you print: measure your board

Boards differ between sellers. These defaults are typical values, **not measured from your board**.
Measure with a caliper and change these numbers in `make_enclosure.py`:

| Parameter | Default | What to measure |
|---|---|---|
| `pcb_l`, `pcb_w` | 63.5, 57.0 | adapter board length (USB end to other end) × width (terminal row to terminal row) |
| `hole_inset` | 3.5 | from a board edge to the centre of a mounting hole |
| `term_row_len` | 56.0 | length of one terminal row |
| `term_screw_in` | 3.5 | from the long board edge to the terminal screw centres |
| `wire_z0`, `wire_z1` | 1.5, 7.5 | bottom and top of the wire openings, measured from the board surface |
| `esp_top` | 19.0 | from the adapter board surface to the top of the plugged-in ESP32 |
| `usb_z`, `usb_y` | 12.0, 0 | USB-C centre: height above the adapter board; offset from the middle |

If you don't have a caliper, print just the lid first (about 50 min) and lay it on the board as a test fit.
