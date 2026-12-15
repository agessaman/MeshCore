# Observer TFT dashboard

The dashboard renders to the existing RGB565 sprite. The two panel drivers keep their native DMA formats. The four numbered keys have one lamp each. Hold the selected key for 800 ms to dim, then hold again to sleep. The first tap while asleep only wakes the display.

| Key | View | Touch controls |
| --- | --- | --- |
| 1 | Traffic | Switch RATE / MIX and 20 / 60 minutes. In RATE tap the title for 15-second detail. |
| 2 | Airtime | Tap the title for detail or the right control to change the time range. |
| 3 | Wire Monitor | Tap the filter to cycle payload groups. HOLD freezes the snapshot while reception continues. RESUME returns to live data. |
| 4 | Status | Radio, Wi-Fi, time sync, memory, neighbors and six MQTT slots. Amber indicates degraded service. A blinking red lamp indicates a fault. |

Drag on Traffic or Airtime to inspect a sample. Release to return to the newest reading. The cursor restores the old background from one reusable strip in PSRAM, at most 45 × 210 pixels in portrait. Its markers use short leaders when readings coincide.

## Measurement

The newest reading ends at the latest 15-second sample. Normal mode advances four sample intervals per point. Detail advances one interval per point and retains the rolling minute window. Its points overlap and must never be summed. Airtime uses actual elapsed milliseconds. The displayed range is shared between cadences, so a peak between minute endpoints can leave headroom in the normal view.

RX counts received packets. FWD counts forwards. DUP counts duplicates that were not forwarded. MIX groups received payloads into non-overlapping bins, with rounded cumulative boundaries and counts in the legend. At startup, the header reports the shorter observed duration. The footer labels the coverage of the RX and CRC counters. A gap over 30 seconds starts a fresh history baseline.

## Grid

`Metrics.h` owns the content edges, plot clearance, legend groups, key faces and table columns. The panel uses 16-pixel side margins at 480 × 320 and 12 at 320 × 480. The compact 320 × 240 and 240 × 320 test profiles use 8. Center the plot in the display and reserve equal space on either side for cursor rings. The capital letters and numerals occupy rows 4–13 of the bitmap, so their optical center is 9 pixels from the cell origin at 1× and 18 at 2×.

Rotation clears the cursor and redraws the dashboard without reallocating the framebuffer. All portrait chart modes share the same plot, baseline and legend area. Traffic and Airtime use three fixed rows. WINDOW shows the measured duration of the Airtime reading, including during inspection. Mix uses four rows of two categories with separate count and share columns. Wire shows the latest seven rows in landscape, 14 in portrait, or 10 in compact portrait. Filtering searches the visible window.

Compact Traffic and Mix report long uptimes in days. If the RX or CRC value outgrows its field, the footer shows the shared interval once and gives both counters room for every digit. Exact uptime remains on Status.

## Validation

Run from the repository root.

```sh
pio test -e native -f test_observer_tft480 -f test_observer_dashboard -f test_mqtt_prefs_serializer
pio run -e heltec_v4_tft480_repeater_observer_mqtt -e heltec_v4_tft480_st7796_repeater_observer_mqtt
```

Before deployment, compare the `TFT480_UI_DEBUG` peak loop duration and transfer counts against the base on each physical panel. Check rotation and touch alignment in each orientation, text contrast, dim and wake, drag and release across the plot midpoint, held traffic, and the fourth lamp during a fault.

`PixelFont.h` contains the 95 printable ASCII glyphs of Study Grid at 8 × 16 pixels, derived from UnifontExMono. See [the font license](UNIFONTEXMONO-OFL.txt).
