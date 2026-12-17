# MeshSmith EtherMesh 1W observers

Board and radio port from [MeshSmith/MeshCore, meshsmith-v1.18.0-r1](https://github.com/MeshSmith/MeshCore/tree/meshsmith-v1.18.0-r1/variants/ethermesh_1w).
Both roles use the IP101 PHY and DHCP. Connect Ethernet before boot. Read the
first-run WebConfig address and one-time code on UART at 115200 baud. If DHCP
takes longer than the boot probe, run `start webconfig` after the lease arrives.
There is no setup AP. The MeshSmith radio preset is 910.525 MHz, BW 62.5, SF7,
CR5. Check the local preset before transmitting.

| P4 family | SDK revision range | Repeater | Room server |
| --- | --- | --- | --- |
| ES, 360 MHz | 1–199 | `EtherMesh_1W_repeater_observer_mqtt` | `EtherMesh_1W_room_server_observer_mqtt` |
| Production, 400 MHz | 301–399 | `EtherMesh_1W_r3_repeater_observer_mqtt` | `EtherMesh_1W_r3_room_server_observer_mqtt` |

## Flashing

Build with `pio run -e <environment>`. The pinned pioarduino platform produces
`firmware.factory.bin`. The fork's `-t mergebin` target copies it to
`firmware-merged.bin`. Flash the combined image at **0x0**. Its components are
the family-specific bootloader at 0x2000, partition table at 0x8000, initial OTA
selection at 0xe000 and app at 0x10000.

Before erasing, verify ESP32-P4 and match `major * 100 + minor` against the
inclusive ranges above. Reject missing or unsupported revisions, including
200–300. For example, v1.3 is 103 and v3.2 is 302. The build checks the CPU clock
and silicon family against the selected SDK, stamps the SDK revision bounds
into both the bootloader and application, then regenerates the factory image.
Keep the families separate in the flasher and OTA manifests.

For an existing installation with matching bootloader and partitions, use
`start ota` and upload only the matching `firmware.bin` via HTTP at `/update`.
Stop WebConfig first to release port 80. The 16 MB layout has two 0x640000-byte
OTA slots at 0x10000 and 0x650000 and 0x360000 bytes of SPIFFS at 0xc90000.
