# Revision B

What the next board should change, and why. Each point comes from revision A boards on the bench.

## 1. Take the TV's hot-plug to an ESP32 pin

The TV's hot-plug (J2 pin 19, `TXA_HPD`) reaches the GSV2001 on pin 23 and nothing else. The ESP32 can only
learn the TV's state by asking the splitter over I2C — page `0x60`, register `0xc5`, bit 4, read by
`tv_hotplug_track()` in `firmware/main/hdmi.c`.

That single fact sets the floor on how little the board can do while the TV is off. The capture chip's core is
switched off, the decoder is stopped and the splitter's own state machine is paused, but the splitter still has
to be powered and answering, and the firmware still has to poll it five times a second, purely as a doorbell.

**Change:** `TXA_HPD` to a spare ESP32 pin through a divider — it can be 5 V. The module has 33 unconnected
pads, so there is no shortage. `ESP_IO37` (pad 22) is not a candidate: GPIO37 is a JTAG strapping pin that
carries a 10k pull-up for that reason.

**Payoff:** `GSV_RESETB` can be held low for as long as the TV is off, so the splitter stops rather than idling,
and waking becomes a cold start instead of resuming a state machine that has been standing still.

## 2. Put the splitter's +1V2 under GPIO control

`buck("U6", "+1V2", "10k", "10k", "+5V", S)` — the enable is tied straight to +5 V, so the splitter's core rail
is on whenever the board is. `GSV_RESETB` is the only lever revision A has over that chip.

U7 already shows the pattern worth copying: `buck("U7", "+1V1", "10k", "12k", "MS_PWR_EN", S)` puts the MS2130's
core rail on a GPIO, and switching it really does take the rail to zero — there is a 1k bleed from +1V1 to
ground for exactly that reason.

**Change:** give U6's enable a GPIO of its own, the way `MS_PWR_EN` drives U7.

Worth doing only together with change 1 — without a hot-plug pin there is nothing left to notice the TV.
