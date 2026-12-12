# Host metrics history

Wave collects CPU use, memory use, upload rate and download rate every
500 ms. A single recorder owns the shared archive. Installed instances
use `/var/lib/wave/metrics/`. See [installation](installing.md) for shared
paths and [Server Status history](building.md#server-status-history) for
the charts, range limits and HTTP API.

The binary format is confined to host metrics. The recorder and checksum
code are built into Wave. No database server, migration command or new
runtime dependency is required.

## Retention and upgrades

Wave keeps 30 days of history. Each UTC day at the target interval costs
about 8.15 MiB for 172,800 samples and 1,440 minute summaries. Allow about
253 MiB for 31 daily file pairs. The recorder deletes files only after the
entire UTC day has aged out. Repeated restarts can add extra summaries.

New readers combine binary files with existing `.ndjson` and
`.minutes.ndjson` history, including on the day of an upgrade. Wave
leaves the old files in place until normal expiry. Earlier releases can
read the live `latest.json` snapshot and their own NDJSON history. Upgrade
each instance sharing the archive to see the new history on every panel.

## Binary format v1

Each file contains fixed-size little-endian records without a header.
The date in the filename is UTC. Times are Unix milliseconds. Metrics use
IEEE 754 binary64 values in the order CPU percent, memory used in GiB,
upload rate and download rate in MiB/s. Every record ends with an unsigned 32-bit
CRC-32 (zlib) over all preceding bytes of that record.

| File | Bytes per record | Contents in order |
| --- | ---: | --- |
| `YYYY-MM-DD.v1.bin` | 48 | Time, four metrics, flags, CRC |
| `YYYY-MM-DD.v1.minutes.bin` | 176 | Raw start offset, raw end offset, first time, last time, sample count, four metric summaries, flags, CRC |

Times, byte offsets and counts are unsigned 64-bit integers. The raw
end offset is exclusive. A missing reading is encoded as `-1.0`.
Each metric summary stores the minimum, maximum, sum and number of
available readings. A count of zero marks an unavailable metric.
Flags are unsigned 32-bit integers. Bit 0 marks a break before a sample
or summary. Bit 1 marks a continuous interval in a minute summary.

The recorder flushes raw samples before publishing a corresponding minute
summary. Readers skip incomplete or damaged records and use the raw samples
for missing summaries and partial minutes. On taking over, the recorder
truncates an incomplete sample at the end of the current day's file,
keeps the valid prefix of the minute index and rebuilds the remaining
summaries from the samples.

## Minute history HTTP response

The authenticated `GET /panel/metrics/minutes` request accepts UTC Unix
milliseconds `from_ms` (inclusive) and `to_ms` (exclusive) up to 30 days
apart. Wave combines readings from both archive formats and clips partial
minutes at the ends. Empty minutes have no record. If the panel misses
live readings, it can use the same endpoint to catch up from the recorder.

The response is `application/octet-stream` with little-endian fields.
The 24-byte header contains the eight ASCII bytes `WAVEMIN1` followed
by the two requested timestamps as unsigned 64-bit integers. Each
nonempty UTC minute contributes one 152-byte record, oldest first.
A 30-day range can intersect up to 43,201 UTC minutes (about 6.26 MiB).

| Byte offset | Type | Field |
| ---: | --- | --- |
| 0, 8 | Two unsigned 64-bit integers | First and last sample times in milliseconds |
| 16 | Unsigned 32-bit integer | Total samples |
| 20 | Unsigned 32-bit integer | Bit 0 marks a break before this minute, bit 1 a continuous interval |
| 24, 56, 88, 120 | Four 32-byte summaries | CPU, memory, upload, download, in the same units as the archive |

Each summary contains the minimum, maximum and mean as IEEE 754
binary64 values, followed by an unsigned 64-bit count of available
readings. A zero count marks the metric unavailable. When combining
minutes into a wider bucket, the panel weights each mean by that metric's
count and preserves the extrema and continuity flags. A locally displayed
minute that intersects a selected boundary retains its recorded time
bounds. Use **Inspect samples** for an exact range of individual readings.

The browser reuses recent detailed responses across all three charts.
When a range widens, it normally requests only the uncovered intervals.
If the cached bucket boundaries cannot be combined accurately or the
window spans too many separate responses, Wave requests one bounded
summary of the visible window. This avoids repeatedly evicting and
downloading the same intervals.
