# Per-user stats

Open **Users**, find the configuration or AuthenticationServer and choose
**Open**. You can also select the node's user tab in the configuration.
Choose **Node options** above its user list. In the drawer, turn on **Enable
per-user stats**, enter a **Path** and **Port**, and choose **Save stats
options**. The drawer stays open for further edits. Save and copy results
appear in **Logs** under **Panel**. Select **Close** or click outside the
drawer to dismiss it.

Wave suggests the panel’s current listening port, including when the
operating system assigned it. The saved port stays with the node if the
panel moves. Apply or discard a configuration draft before editing these
options.

Paths start with `/` and use ASCII letters, digits, underscores, and hyphens in
each segment. Wave lowercases letters and removes one trailing slash. The base
path can be up to 128 bytes. On the panel port, choose a path whose account URLs
stay outside the admin and setup routes. Nodes can share a port with distinct
paths, including nested paths such as `/staff` and `/staff/team`. Two nodes can
use the same path on different ports. If another process already owns the
requested port, Wave records the bind error in **Logs** and keeps the previous
settings. If a dedicated listener stops serving requests, open **Node options**
to check the listener and consult **Logs** for the affected port. Correct
the reported problem and choose **Save stats options** to retry. Existing
bookmarks work when the listener recovers.

For a panel at `https://panel.example:8443/panel`, select `/staff` and port
`8443` to share the panel listener. Accounts with IDs `1` and `2` then get URLs
of the form `https://panel.example:8443/staff/1#<token>` and
`https://panel.example:8443/staff/2#<token>`. Select port `9443` for both `/staff`
and `/customers` to share one listener dedicated to stats. Wave uses the
panel's active bind address, TLS certificate, and configured TLS hostname on
both ports. Plain HTTP is available only on an explicitly bound numeric
loopback address with a direct loopback connection.

Open the account row's **Actions** and choose **Copy stats URL**, or open
**Access** in the account drawer to view and copy its link. Saving the node
makes this action available for existing and future accounts. While WaterWall
runs the config, Wave reads the account with `get-user`. When the config is
offline, Wave uses the managed primary database after verifying that it
belongs to the node. Shared or aliased databases can make stats unavailable.
For legacy accounts with a creation time assigned in memory, let WaterWall
save the database before sharing a bookmark that needs to survive a core restart.

To copy the link manually, select it in **Access** and use the browser's Copy
command. The private URL stays out of the logs.

Give each link only to its intended recipient. A user can open it in a fresh
browser, reload it, and bookmark it. The URL fragment holds the token and is
kept in the bookmark. The browser sends the token in a same-origin JSON POST
without admin cookies or a referrer. Copying the URL again yields the same
link after a panel restart or a WaterWall password change.

## Available data

User Stats shows cumulative traffic and the combined quota first, followed by
separate upload and download usage and limits. The progress bar appears when
both usage counters and a finite combined quota are available. The page also
shows the account's enabled setting and whether the counters came from the live
core or saved database. Traffic and quota values use decimal units.
One MB is 1,000,000 bytes, and one GB is 1,000 MB. The value tooltip
shows the exact byte count. Disabled accounts can still open their stats while
the node's options are enabled. Charged bytes include any
WaterWall charge multipliers, and producer reports may arrive after traffic
occurs. A saved snapshot may predate the latest accepted usage. A reported zero
counter is shown as zero, a zero traffic limit is unlimited, and missing fields
are unavailable. An enabled account may still be subject to other access limits.

WaterWall 1.6.0 exposes cumulative counters. It applies reports as they
arrive and can lose unreported traffic or usage accepted since its last
successful save. Differences between snapshots cannot reliably recover
calendar-month totals.

## Saved stats reads

When WaterWall is offline, simultaneous page opens and link copies can share
one read of an unchanged JSON database. Wave keeps up to eight file snapshots
in memory, with a combined limit of 100,000 accounts. Each entry contains only
the ID, creation time, enabled flag, traffic counters and quotas. A file with
more accounts still supports individual lookups without caching. Wave checks
the file revision, database ownership, configuration and account identity on
each request. Live reads always use WaterWall.

## When to share new URLs

- After upgrading from the old User Stats tab, visit each previously configured
  AuthenticationServer, enable per-user stats, review its saved path and
  suggested port, and share the new URLs. Old links expire at upgrade.
- Share new URLs after changing the stats path or port, or disabling and
  re-enabling stats for the node. Disabling ends access for every link on the node.
- When an account is deleted, its link becomes unavailable. An account created
  later with the same ID and a new creation time gets its own URL.
- After restoring a workspace, share fresh URLs for the active routes. Check
  **Logs** for details if Wave cannot activate a restored route.

Workspace backups preserve enabled flags, paths, ports, and node identities.
Wave keeps its signing key in the private panel database and replaces it on a
committed restore. The core JSON editor, JSON copies and imports, and WaterWall
launch configs omit the node options.
