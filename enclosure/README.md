# Enclosure: ESP32 30-pin DevKit + screw-terminal adapter

![preview](preview.png)

A two-part, support-free box for an **ESP32 30-pin DevKit (USB-C, CH340C)** plugged into the black
**"TERMINAL ADAPTER FOR ESP32 30PIN"** screw-terminal board.

- **Solid lid** (no screwdriver slots): take the lid off to reach the terminal screws.
- **Wire slots** in both long walls, two per wall: a **bottom** slot level with the terminal wire openings (1.5–7.5 mm above the board), and a **top** notch from the rim 10 mm down (63.6 mm long, closed by the lid).
- **USB-C opening** in one end wall: 15 mm wide, centred, 15–25 mm above the inside floor. **Vents** in the other end.
- **4 standoffs under the lid** for a **4 × 6 cm perfboard** (60 × 40 mm, holes 56 × 36 mm apart), e.g. for MOSFET drivers. The board hangs 6 mm below the lid.
- Lid-screw bosses inside the 4 corners. They have a 45° base, so they print without supports and nothing sticks out of the box.
- 2 tabs for screwing the box to a wall.

| | Length | Width | Height |
|---|---|---|---|
| Terminal board (measured) | 78 mm | 63 mm | 60 mm space wanted |
| **Inside** (board + 0.8 mm clearance each side) | **79.6 mm** | **64.6 mm** | **60 mm** |
| **Outside, base** (2.2 mm walls, 2 mm floor) | **84 mm** | **69 mm** | **62 mm** |
| Outside, closed with the lid (2.4 mm) | 84 | 69 | **64.4** |
| With the wall tabs | 106 | 69 | |

The terminal screws are reached with the lid off.
There are about 27 mm between the top of the ESP32 and the underside of the perfboard, for the components hanging down from the perfboard.

## Files

| File | |
|---|---|
| `base.stl` | print as is (floor on the bed) |
| `lid.stl` | already turned over: top face on the bed, lip and standoffs pointing up |
| `both_parts_one_plate.stl` | base and lid side by side, ready to print together |
| `make_enclosure.py` | the parametric model; change the numbers at the top and run `python make_enclosure.py` (needs Python 3, numpy and Pillow) |

## Printing (checked in Bambu Studio)

- PLA or PETG, 0.2 mm layers, 2 walls, 15–20 % infill, **no supports**.
- About 8 h and ~61 g for both parts (`both_parts_one_plate.stl`, 106 × 148 mm on the plate).
- The bridges over the wire slots and the USB opening print fine without supports.

## Hardware

| Qty | Part | Where |
|---|---|---|
| 4 | M3 × 6 self-tapping screws (or M3 × 8) | adapter board into the standoffs |
| 4 | M3 × 10 screws | lid into the corner posts (2.6 mm pilot holes, 9 mm deep; 3.2 mm plain holes in the lid) |
| 4 | M2 × 6 self-tapping screws | perfboard under the lid (1.8 mm pilot holes) |
| 2 | M4 screws or wood screws | wall-mounting tabs |

## Before you print: measure your board

Boards differ between sellers. These defaults are typical values, **not measured from your board**.
Measure with a caliper and change these numbers in `make_enclosure.py`:

| Parameter | Default | What to measure |
|---|---|---|
| `pcb_l`, `pcb_w` | 78.0, 63.0 (measured) | adapter board length (USB end to other end) × width (terminal row to terminal row) |
| `hole_inset` | 3.5 | from a board edge to the centre of a mounting hole |
| `term_row_len` | 72.0 | length of one terminal row |
| `term_screw_in` | 3.5 | from the long board edge to the terminal screw centres |
| `wire_z0`, `wire_z1` | 1.5, 7.5 | bottom and top of the wire openings, measured from the board surface |
| `esp_top` | 19.0 | from the adapter board surface to the top of the plugged-in ESP32 |
| `wire_top` | 10 | side wire slots: open notch from the top rim down this far (0 = slots at board level) |
| `wire_bottom`, `lid_slots` | True, False | bottom side wire slots on; lid screwdriver slots off |
| `usb_z0`, `usb_z1`, `usb_w` | 15, 25, 15 | USB-C opening: bottom and top above the inside floor, and width (centred) |

If you don't have a caliper, print just the lid first (about 50 min) and lay it on the board as a test fit.
