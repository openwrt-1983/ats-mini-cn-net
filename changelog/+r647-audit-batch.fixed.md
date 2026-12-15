# R647: full-source audit batch — 70 findings triaged and fixed

A complete audit of the firmware sources (against Espressif official docs and
the project's own engineering ledger) produced 70 findings: 7 high, 29 medium
and 34 low. This batch fixes every actionable one in code; the rest are
recorded as monitored notes or intentionally kept as-is.

## Stability (high-severity)

- **Audio decoder task**: every shared-buffer access now honors the decoder
  mutex. A stalled decoder can no longer be force-fed; `stopSong` reliably
  breaks a 15 s lock hold; mid-stream seeks no longer mutate the input buffer
  under the decoder's feet (the seek path now stages the new data in PSRAM
  outside the lock).
- **Concurrent stream teardown**: trimming audio lanes for memory and closing
  a stream are now mutually exclusive, so a memory-pressure trim can no longer
  free a stream object another task is reading (the R472 crash family).
- **Live-stream lanes**: a live radio stream keeps exactly one lane and a
  single continuous connection. The old multi-lane range logic could spin in
  place on live sources; it is now bypassed entirely for them, and a stale
  `connected()` no longer reports success after the socket is gone.
- **Config guard**: the entries cache lock now times out safely instead of
  walking shared lists without a lock when contention hits.
- **Web restore**: importing a settings file no longer blocks the one and
  only HTTP task for up to 20 s. The page answers immediately; parsing runs
  in the main task; the outcome (applied / skipped / error) is written to the
  system log where it survives a browser disconnect, and the unit restarts
  ~1.5 s after parsing completes.

## Memory (internal heap / PSRAM)

- **Plain POST bodies** (large textareas: playlist, favorites, connections,
  podcast feeds) are staged in one PSRAM allocation while parsing instead of
  growing a heap string byte by byte. Playing music while saving settings no
  longer reproduces the old stutter/reboot pattern.
- The import parser, the WebDAV directory parser and the backup exporter now
  parse and emit in place (pointer + length) instead of allocating short-lived
  strings per line — thousands of small heap allocations per import/refresh.
- The web page renderer returns a readable "out of memory" fallback page
  instead of a blank one when PSRAM is exhausted.
- AAC decoding reuses its work buffers across frames (with a guarded
  one-time fallback), and HE-AAC streams that advertise an unsupported
  profile fall back to AAC-LC once instead of failing outright.

## Radio / hardware

- I2C runs at the SI4732 datasheet limit (400 kHz); register-status reads,
  RDS text assembly and patch downloads are bounded and validated instead of
  spinning unbounded on a missing tuner; a failed AM patch load is now
  reported through the bus-timeout channel instead of being silently ignored.
- I2S initialization is atomic across tasks, so the first network-radio start
  and the first TV-audio start can no longer both initialize the bus if they
  race.
- The frequency scan keeps its bounded, abortable behavior; encoder waits now
  carry a 3 s cap.

## Network / playback

- The WAN probe skips entirely while audio is actually streaming (it only
  needs to run when a stream is down), and its connect timeout dropped from
  1.5 s to 0.8 s, so a dead WAN no longer freezes the UI every 5 s.
- Wi-Fi lightweight reconnect refuses to dial an empty stored-network table
  instead of spinning through endless scans.
- Domestic-direct probes cache failures for 60 s: retrying a foreign source
  no longer re-pays 2.5 s per attempt.
- The 6 KB pre-play heap gate now covers every entry point (station toggle
  and cooldown reconnect included), matching the R568 intent.
- Dead `CMD_NETTV` dispatch code is removed everywhere it lingered; TV runs
  on the network-play command, so future edits cannot re-introduce the old
  two-track bug that once killed TV audio.

## Other

- System log formatting happens outside the spin lock; slots are filled by
  exact content length (no more copying uninitialized stack bytes).
- The `getStackHighWaterMark` API docs now state the unit correctly (bytes),
  which once caused a 4x error in stack-trimming decisions.
- Fixed several dead-code leftovers (an unused playlist reader, an unused
  TLS client path, unused restore-result accessors) and a few misleading
  comments discovered during the audit's cross-review.

All fixes carry `// R647` markers with reasoning. Verified: clean compile
against esp32 core 3.3.12, plus a full diff cross-review of every file.
