# Observer TFT dashboard

The dashboard renders to the existing RGB565 sprite. The two panel drivers keep their native DMA formats. The four numbered keys have one lamp each. Hold the selected key for 800 ms to dim, then hold again to sleep. The first tap while asleep only wakes the display.

| Key | View | Touch controls |
| --- | --- | --- |
| 1 | Traffic | Switch RATE / MIX and 20 / 60 minutes. In RATE tap the title for 15-second detail. |
| 2 | Airtime | Tap the title for detail or the right control to change the time range. |
| 3 | Wire Monitor | Tap a packet to inspect it. Tap the filter to cycle payload groups. HOLD freezes the snapshot while reception continues. RESUME returns to live data. |
| 4 | Status | Radio, Wi-Fi, time sync, memory, neighbors and six MQTT slots. Amber indicates degraded service. A blinking red lamp indicates a fault. |

Drag on Traffic or Airtime to inspect a sample. Release to return to the newest reading. The cursor restores the old background from one reusable strip in PSRAM, at most 45 × 210 pixels in portrait. Its markers use short leaders when readings coincide.

## Wire Inspector

Touch a populated Wire row, slide to adjust the highlight and lift to open it. Lift outside the rows to cancel. A press that starts while the list is redrawing is ignored until release, so a moving row cannot select the wrong packet or trigger a control. The selected packet stays pinned through rotation. LIST or a short press on key 3 returns to the same filter. LIVE catches up with new arrivals and HOLD keeps the original list. The other keys and the long press for brightness work as usual.

The strip shows one cell per received byte. BYTES uses the same colors for the header, optional transport codes, path descriptor, path and payload. Each page holds 128 bytes with hexadecimal offsets. MORE opens the second page, if present. SUMMARY returns to the readings.

PATH SEEN shows the hashes accumulated by a flood. PATH LEFT shows the remaining direct route. Direct TRACE packets carry per-hop SNR samples instead. An ellipsis means additional entries are visible in BYTES. Hashes can collide and advertised names are unverified. Encrypted data remains encrypted. FWD records a forwarding decision and does not establish delivery.

The inspector captures parsed frames before routing modifies them. Two 14-entry buffers use 7 KiB of PSRAM, allocated once at startup. The live list keeps receiving while the displayed snapshot is pinned. Refresh copies only new frames, up to one full ring. A routing update changes just the row metadata. No packet bytes are written to flash by the inspector. If allocation fails, Wire Monitor still works and the serial log reports that inspection is unavailable.

Switching between the list and inspector keeps the key row in place. Only the fourth lamp needs a separate update if its state changes. Rotation still redraws the whole panel.

## Measurement

The newest reading ends at the latest 15-second sample. Normal mode advances four sample intervals per point. Detail advances one interval per point and retains the rolling minute window. Its points overlap and must never be summed. Airtime uses actual elapsed milliseconds. The displayed range is shared between cadences, so a peak between minute endpoints can leave headroom in the normal view.

RX counts received packets. FWD counts forwards. DUP counts duplicates that were not forwarded. MIX groups received payloads into non-overlapping bins, with rounded cumulative boundaries and counts in the legend. At startup, the header reports the shorter observed duration. The footer labels the coverage of the RX and CRC counters. A gap over 30 seconds starts a fresh history baseline.

## Grid

`Metrics.h` owns the content edges, plot clearance, legend groups, key faces and table columns. The panel uses 16-pixel side margins at 480 × 320 and 12 at 320 × 480. The compact 320 × 240 and 240 × 320 test profiles use 8. Center the plot in the display and reserve equal space on either side for cursor rings. The capital letters and numerals occupy rows 4–13 of the bitmap, so their optical center is 9 pixels from the cell origin at 1× and 18 at 2×.

Rotation clears the cursor and redraws the dashboard without reallocating the framebuffer. All portrait chart modes share the same plot, baseline and legend area. Traffic and Airtime use three fixed rows. WINDOW shows the measured duration of the Airtime reading, including during inspection. Mix uses four rows of two categories with separate count and share columns. Wire shows the latest seven rows in landscape, 14 in portrait, or 10 in compact portrait. Filtering searches the visible window.

Compact Traffic and Mix report long uptimes in days. If the RX or CRC value outgrows its field, the footer shows the shared interval once and gives both counters room for every digit. Exact uptime remains on Status.

## Owner header spec (pre-#134)

At `33dc2fdf6`, titles used muted `AsciiFont8x16` at 1×, starting at the left margin with a 10 px advance (2 px extra space). The title and all button labels shared a vertical centerline within 1 px. Buttons were centered vertically in the header. The table gives pixel coordinates from the top left, with text y at the cell origin.

| Profile | Title x | Header height | Title y | Button y | Button height | Label y |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 480 × 320 | 16 | 56 | 21 | 8 | 40 | 21 |
| 320 × 480 | 12 | 56 | 21 | 8 | 40 | 21 |
| 320 × 240 compact | 8 | 42 | 14 | 6 | 30 | 14 |
| 240 × 320 compact | 8 | 42 | 14 | 6 | 30 | 14 |

Hit areas extended 6 px on every side, with at least 12 px between drawn buttons. Horizontally centered labels had at least 4 px of padding per side (3 px compact). Each keycap centered its number and LED as a pair at `keyCenter(m, i) ± keyPairOffset(m)`, with the number left and LED right by `m.keyWidth()/6`.

Local comparison from the repository root — `.scratch-tft480/compare/header_480x320.png`.

### How to restore

Consult `009781234` (alignment), `84039026d` (larger controls, bitmap titles and long-press brightness), `0875c047c` (portrait) and `33dc2fdf6` (key pairing). Use the last revision of `Metrics.h`, `Canvas.h` and `SpriteCanvas.h` at `33dc2fdf6` for geometry, drawing and font selection. Reflow the #134 subtitles before centering the title. Restore the matching `Bounds` helper and test from `test/test_observer_tft480/test_observer_tft480.cpp`.

```cpp
TEST(TFT480, HeaderAndKeycapAlignment) {
  for (auto m : profiles) {
    for (int tab = 0; tab < 4; ++tab) for (bool active : {false, true}) {
      Controls s;
      s.tab = tab;
      s.dim = s.mix = s.hold = active;
      s.minutes = active ? 60 : 20;
      s.filter = active ? Request : All;
      Bounds c;
      c.metrics = m;
      frame(c, s);
      auto title = c.labels.at(4);
      EXPECT_NEAR(title.y + title.h/2.0, m.header/2, 1);
      size_t letters = tab == 2 ? (m.vertical() ? 4 : 12) : tab == 3 ? 6 : 7;
      ASSERT_EQ(c.buttons.size()+letters+4, c.labels.size());
      for (size_t i = 0; i < letters; ++i) {
        EXPECT_EQ(c.labels[4+i].x, int(m.margin+10*i));
        EXPECT_EQ(c.labels[4+i].h, 16);
        EXPECT_EQ(c.labels[4+i].y, title.y);
      }
      if (!c.buttons.empty()) EXPECT_LE(c.labels[4+letters-1].x+8, c.buttons.front().x-6);
      for (size_t i = 0; i < c.buttons.size(); ++i) {
        auto r = c.buttons[i];
        auto l = c.labels[4+i+letters];
        EXPECT_EQ(r.h, m.small() ? 30 : 40);
        EXPECT_TRUE(Metrics::hit(r, r.x-6, r.y-6));
        EXPECT_TRUE(Metrics::hit(r, r.x+r.w+5, r.y+r.h+5));
        if (i) EXPECT_GE(r.x, c.buttons[i-1].x+c.buttons[i-1].w+12);
        int pad = m.small() ? 3 : 4;
        EXPECT_GE(l.x-r.x, pad) << l.value;
        EXPECT_GE(r.x+r.w-l.x-l.w, pad) << l.value;
        EXPECT_NEAR(l.x+l.w/2.0, r.x+r.w/2.0, 1);
        EXPECT_NEAR(l.y+7, title.y+title.h/2.0, 1);
        EXPECT_NEAR(l.y+7, r.y+r.h/2.0, 1);
        EXPECT_GE(l.y, r.y);
        EXPECT_LE(l.y+l.h, r.y+r.h);
      }
      ASSERT_EQ(c.keys.size(), 4u);
      for (int i = 0; i < 4; ++i) {
        auto r = c.keys[i];
        auto l = c.labels[i];
        EXPECT_NEAR(l.x+l.w/2.0, keyCenter(m, i)-keyPairOffset(m), 1);
        EXPECT_NEAR(l.y+7*m.dataScale, r.y+r.h/2.0, 1);
        EXPECT_GE(l.y, r.y);
        EXPECT_LE(l.y+l.h, r.y+r.h);
        EXPECT_GE(l.x, r.x+4);
        EXPECT_LE(l.x+l.w, r.x+r.w/2-4);
      }
    }
  }
}
```

## Validation

Run from the repository root.

```sh
pio test -e native -f test_observer_tft480 -f test_observer_dashboard -f test_mqtt_prefs_serializer -f test_utils
pio run -e heltec_v4_tft480_repeater_observer_mqtt -e heltec_v4_tft480_st7796_repeater_observer_mqtt
```

Before deployment, compare the `TFT480_UI_DEBUG` peak loop duration and transfer counts against the base on each physical panel. Check rotation and touch alignment in each orientation, text contrast, dim and wake, drag and release across the plot midpoint, held traffic, selecting a filtered packet during live traffic, rotating mid-inspection, paging through a long packet, and the fourth lamp during a fault.

`PixelFont.h` contains the 95 printable ASCII glyphs of Study Grid at 8 × 16 pixels, derived from UnifontExMono. See [the font license](UNIFONTEXMONO-OFL.txt).
