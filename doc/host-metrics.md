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
