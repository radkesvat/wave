# User Stats

In **Settings → User Stats**, select an AuthenticationServer and save a public
base path such as `/accounts/staff`. Each node has its own path, including nodes
in the same configuration. Paths start with `/` and use ASCII letters, numbers,
underscores, and hyphens in each segment. Wave lowercases letters and removes
one trailing slash. Paths cannot overlap each other or use reserved Wave route
segments such as `api` or `ws` anywhere in the path.
Apply or discard a configuration draft before changing its User Stats path.
Opening a menu or tool window temporarily hides the form and keeps unsaved input.

After saving a path, select an account or enter its ID and confirm the current
account details before issuing a private link. An account needs a stable
creation timestamp. For a legacy account, let WaterWall save that timestamp
to its database before distributing a link you expect to survive a restart.
For a launched configuration, Wave uses `list-users` to browse accounts and
`get-user` to confirm an account and serve its stats. You can revoke a
specific link from the saved grants even when the roster is unavailable.
When the configuration is offline, Wave reads its private managed primary
database. Stats are unavailable when Wave cannot verify that the database
belongs to that node, including shared or aliased databases.

Give each link only to its intended recipient. Issuing a replacement revokes
the previous link for that account. Revoking a link or clearing the node's path
invalidates the affected links without changing WaterWall passwords. The admin
can copy a freshly issued link or reveal it for manual selection. Wave clears
the displayed link when the admin dismisses it, leaves User Stats, or hides the
tab. The browser removes the bearer from the address bar when opening the link.
Reopen the original private link if the page has been closed or reloaded.

## Available data

User Stats shows cumulative upload and download charged bytes, configured
traffic limits, and the account's enabled setting. Charged bytes include any
WaterWall charge multipliers, and producer reports may arrive after traffic
occurs. A saved snapshot may predate the latest accepted usage. A reported zero
counter is shown as zero, a zero traffic limit is unlimited, and missing fields
are unavailable. An enabled account may still be subject to other access limits.

WaterWall 1.6.0 exposes cumulative counters and provides no calendar-month
totals. The page shows **This month** as unavailable. WaterWall applies reports
as they arrive and can lose unreported traffic or usage accepted since its last
successful save, so differences between snapshots cannot reliably recover
calendar-month totals.

## Storage and access

Wave persists the path and its private node ID as metadata in the saved
configuration. On Linux, Wave prepares the sealed in-memory config copy
before queuing WaterWall startup and strips the metadata from it. The saved
JSON editor and core config copies also omit this metadata. Wave workspace
backups preserve the paths and node IDs.
Link grants and their signing key live in the private panel database.
Workspace ZIP restores retire existing grants. Issue fresh links after
restoring a workspace.

The URL fragment contains the bearer, which stays out of the initial HTTP
request. The page uses a same-origin JSON POST to read one account and sends no
administrator cookies or referrer. Successful and rejected data responses
disable caching. Wave requires a direct TLS connection for public issuance and
access. For local use, plaintext works on a listener explicitly bound to a
numeric loopback address, with a direct loopback connection and a loopback
browser URL. Use TLS between a reverse proxy and Wave and keep request body
logging disabled for these paths.
