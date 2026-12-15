# R663/R664: stop the false 20 s failure, restore bitrate-based fetch limit

Two source changes in response to the b664 log (Nutstore 1411 k WAV,
`fw=2026-12-14 21:24:45`). Firmware b665 was built afterwards on 2026-12-14
21:56: 16M merged MD5 `2a5076b8014cb3ac31e1f87596d1d28c`, copied to
`/mnt/sdb1/esp32/bin/`. The embedded `fw=` timestamp must be read from the
board's `/log` after flashing.

## R663 — do not kill a file that already produced audio

`NetRadio.cpp`'s "no decoded sample for 20 s" watchdog also fired after audio
had already started: a short upstream supply pause drained the input buffer,
the library reset its playback clock, and the watchdog mistook that for a file
that never produced sound. The condition now also requires `!fileHadAudio`.
Files that never produced audio keep the existing 20/45 s timeout; files that
did produce audio are left to the existing 25 s stream watchdog (which only
fires when the buffer is empty and both clock and byte position are frozen)
or resume naturally when the source starts sending again.

## R664 — fetch budget = 2x the bitrate

`Audio.cpp`'s `processWebFile()` no longer uses a fixed 512 KB burst cap for
known bitrates. The per-second budget is `bitrate / 8 * 2` bytes, issued per
call according to the measured interval since the previous call (`dt`, clamped
to 10..1000 ms). Multiple calls therefore add up to roughly twice the bitrate
instead of dumping a whole second of budget at once. Unknown bitrates fall
back to 512 KB; budgets below 16 KB are raised to one TLS record. The old
R641 `dt > 1000 -> 300` under-estimate and its startup 512 KB exemption are
not reinstated.

## Untouched

`r589Cap` value source for known bitrates is the only speed-related change.
R642's 300 ms empty-window retry, 16 KB chunks, segmented buffer commits,
LaneStream / stream code, InBuff, decoder, CPU frequency and WiFi logic are
unchanged. Three `static uint32_t` counters live in `.bss`; no internal SRAM
or external PSRAM heap allocation is added.
