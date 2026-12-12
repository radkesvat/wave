# Managing WaterWall accounts

Open **Users** in the sidebar. If there is a single AuthenticationServer or
you are already viewing one, Wave opens its account list directly. Otherwise,
search by configuration or node name and select **Open**. **Switch node**
returns to the directory. The configuration's users tab and the sidebar
share the same draft and one active list subscription. A removed node or
a reassigned database requires a new selection.

## Saved and live accounts

Saving an **AuthenticationServer** adds one users tab with the node's name.
While WaterWall is stopped, Wave uses the private JSON file under
`configs/<storage-id>/` and validates the current file each time an operator opens the
roster, including when another operator already has it open. **Refresh from
disk** picks up external edits while the tab is open. Saved rosters have no timed
reads. Committed Wave edits also update active viewers of that file. Wave sets the node's
`db-path` and keeps the same file when the node is renamed. When WaterWall
runs the selected config, the same tab uses the local API. While at least one
operator views a live roster, Wave shares one revision check for the node
every 500 ms. Browsers receive changed summaries and removed IDs after their
initial load. Starting and stopping pause account access. If the selected config is
inactive or the API is unavailable, the tab shows the reason and disk access
resumes after WaterWall stops.

During a refresh or account request, the spinner appears at the right end of
the summary above the Users table. The rows stay in place. Returning to the
browser tab also keeps the last complete rows visible until the refresh finishes.
The row actions become available again when Wave verifies the refreshed list.
Successful account changes appear in **Logs**.

## Finding accounts

**Search** finds an exact decimal ID or a case-insensitive substring of the
displayed name. Surrounding whitespace is ignored, and spaces inside names
are significant. Exact-ID lookup also ignores surrounding whitespace and
accepts leading zeroes. Both sources use Unicode case folding and preserve
accent distinctions. Search, column sorting and scrolling work over the full roster in
the browser. WaterWall 1.6.0 list summaries show at most 256 UTF-8 bytes of a
name. Search uses that displayed preview. **Actions** can open the full name
with the `get-user` grant. When only exact-ID lookup is available or the
live list is unavailable, **Find account** opens that account's details
directly. A `get-user` grant is enough to view it. Save or cancel pending
account edits before using **Change password** when that action is granted.
Add `list-users` to enable browsing and name search.

Open **Filters** to combine enabled status, group, expiry and quota criteria.
Enter group `0` for the default group. Expiry filters include the next seven
days and accounts awaiting first use. Check quotas at 90% to under 100% or
at their limit, including upload, download and combined caps. **Compact rows**
fits more accounts on the screen. **Save filters** keeps the criteria in
memory for this node in the current tab. The search string is separate.
Reloading the page clears these presets.

## Enabling or disabling multiple accounts

1. Choose **Select**. Pick individual rows or use **Select filtered** for
   up to 500 matches across the full list.
2. Choose **Enable selected** or **Disable selected**. Review the
   configuration, node, source and exact account IDs before confirming.
3. Check each outcome. Accounts already in the requested state, missing
   accounts and accounts over the detail limit can be skipped.

Saved changes use one read and one backup-first JSON write for the batch.
The live workflow needs `list-users`, `get-user` and `update-user`. It reads
each account immediately before changing its enabled flag. WaterWall's
edit token can change after any write. A conflict is shown for that ID.
An unknown write outcome stops further requests. Check the affected
account before trying again. **Stop after current request** and switching
nodes prevent outstanding work from starting. Confirmed edits remain in
effect.

## Stats and sharing

Open **Node options** in the AuthenticationServer user toolbar. In the drawer,
enable per-user stats and select a path and port. **Save stats options** keeps the drawer open
and applies to existing and future accounts. To share a private bookmark,
choose **Actions → Copy stats URL** on the account’s row or open **Access** in
the account drawer to see and copy the link. Save and copy results appear in
**Logs**. Nodes can share the panel port or a dedicated port.
Both use the panel's active TLS settings. Plain HTTP requires a direct connection to an explicitly
bound numeric loopback address. After upgrading from the old User Stats tab,
enable each previously configured node and share its new URLs. [Per-user stats](user-stats.md)

Under **QR code syntax**, enter the link template for that node. For example,
`vless://{password}@{domain}:{port}/x=231,y={variable 1}` uses the selected
account's password and three custom variables. Add each custom variable by name
and value, then select **Save QR syntax**. The built-in variables are `{password}`,
`{name}`, and `{id}`. Names are case-sensitive and can contain internal spaces.
Values and literal text are copied as entered. Use `\{`, `\}`, `\:`, and
`\\` for literal braces, a colon, or a backslash. An empty syntax disables sharing.
Wave omits QR templates and per-user stats options from the configuration
JSON editor and WaterWall launch files. It ignores both settings in pasted JSON.

Open **Actions → Share** on an account row to scan the QR code, download it as a
PNG, or copy the picture to the clipboard. Select the generated link in the
read-only field or use **Copy link**.
Wave generates the code in the browser after reading the selected account.
A template with `{password}` requires saved
database access while WaterWall is stopped. With live account lookup permission,
templates that omit `{password}` also work while WaterWall is running.

## Traffic and expiry

**Traffic usage** shows total charged upload and download combined in decimal
units, where 1 MB is 1,000,000 bytes and 1 GB is 1,000 MB. It can be sorted
locally, including for large imported accounts. A missing counter makes the
total unavailable. To clear one user's usage, stop WaterWall, open
**Actions → Reset traffic** on that user's row, and select **Yes**. Wave sets both
charged counters to zero. The account keeps its configured quota and expiry.
WaterWall 1.6.0 has no live API operation for this reset.

**Avg upload speed** and **Avg download speed** show estimated charged bytes
per second. Each live tab times two consecutive changes to an account's
counters, then divides the bytes added in each direction by that interval.
Estimates can vary slightly across viewers. For example, 6 MB of new upload
over 60 seconds gives 100.0 kB/s. WaterWall batches usage and can apply quota
multipliers.
Accounts with longer reporting intervals can take several minutes to show
their first estimate. Hover over a speed to see its interval and the age of
the last update. Both columns
sort locally. The last estimate stays visible between reports and clears if
the roster goes stale or the counters reset. Speeds are unavailable offline.

**Days Left** shows the earlier active
absolute or first-use deadline, with separate displays for expiry, unlimited
duration, first-use timers and unavailable values. Saved first-use durations
that have started show as unavailable while their accounting clock is offline.
Enable the optional **Group** column to see assigned groups. Unassigned rows
show **Default**. Extra table width stays after the last visible column.
Scroll horizontally when the columns exceed the available width.
Measured network speeds require additional WaterWall
telemetry. [Per-user rate proposal](waterwall-user-rates.md)

## Editing accounts

Wave checks a saved account's revision before committing a form edit. If
someone else has changed that account, use **Review latest values and keep
draft** to reconcile the edit. A change to a different account does not
invalidate the saved revision. Requests for the same file are serialized.
Parsing, validation, serialization and staging leave the workspace available
for other work.

**Add user** and **Edit user** slide in from the right and stop 5 pixels from
the viewport's right edge. They leave small gaps at the top and bottom. The
scrollable tab content fills the space above the action buttons and validation
messages. The drawers use 40% of the Users tab's content width on desktop and
match the workspace pane's width on narrow screens.
Click outside the drawer or choose **Cancel** to dismiss it. The drawer
slides out to the right when it closes. Wave honors reduced motion for
both transitions.
**Account** contains the name, password, expiry, traffic,
bandwidth and IP limits, and notes. **Access** contains the ID, email,
access settings, and remaining limits. For existing accounts, **Stats** shows
recorded times and usage. Related inputs and controls share a row when space
allows and stack on narrower drawers.

**Add user** starts with a randomly generated, ten-character password made
of uppercase and lowercase letters and digits. The first circular arrow
generates another ten-character password. The colored circular arrow generates
a random UUID v4 in the same password field. In a saved account row,
choose **Actions → Edit** to load the account and its saved password from the
verified offline database. Passwords are visible by default. Select **Hide**
to mask the field and **Show** to reveal it again. Wave generates passwords
in the browser, and the backend checks for duplicates when you submit.
The backend returns saved passwords only in the requesting administrator’s
account reply.

Leave **User ID** blank to start at `1` in an empty database and then use the
highest existing ID plus one. The form shows the next ID when it has a current
account list. Search and sort have no effect on this suggestion. In offline
mode Wave assigns the ID from the saved file when it writes the account.
Custom schematic ID ranges limit the sequence. If the highest ID has reached
the upper limit, enter an unused ID within the range.

A live panel with create permission alone picks a random ID within the allowed
range. If a permitted list is still loading or stale, wait for it to refresh
or enter an ID yourself. If another admin takes the suggested ID first, Wave
refreshes the list. Review the new suggestion, re-enter the password, and
submit again. A manually entered ID stays in the form until you change it.

For a live create, the browser knows the exact ID it sent.
An open browser tab retains the ID of an unconfirmed
create when the connection drops. Reconnecting to the same sign-in restores
the ID. The tab's local **Logs** also record the account ID, config and node for
confirmed or unconfirmed creates. If Wave loses the database identity during
a create, it closes the draft. Check the account ID in the original database
using the config and node recorded in Logs. A later acknowledgement can still
confirm the original write. Reloading the page or
starting a new sign-in clears these browser-local receipts.

Use **Actions** to fetch the account and open its access, expiry, activity and limit settings.
Existing IDs, creation and first-use times, and recorded statistics are shown for
reference. The inline switch fills the fixed-width **Enable** column when the
schematic defines the control and the source permits editing.

The editor shows traffic quotas in decimal GB and uses the roster's decimal
units for recorded traffic and estimated speeds. Use **Set upload/download**
beside the total quota to enter separate upload and download quotas. Select
**Use total limit** to switch back. Saving a different mode clears the replaced caps.
Enter up to three decimal places for quotas. `10.531` GB is 10 GB and 531 MB.
WaterWall stores the charged byte count. Saved values with finer precision
retain their exact byte count until the field is changed. Bandwidth limits
use bytes per second. Zero or blank limits mean unlimited.

Enter up to three decimal places in **Expire after (days)**. By default the
countdown starts when you save. Check **Start after first use** to measure
the duration from the account's first recorded use. Blank or zero clears the
expiry. Editing the expiry replaces the prior policy. Accounts with combined
saved expiries or traffic caps show their exact values in **Access** and
keep those policies through unrelated edits.

Clearing a numeric override restores WaterWall's default,
including the 120,000 ms statistics record interval. A WireGuard account can
have one IPv4 or IPv6 CIDR.

## Required access

| Action | WaterWall stopped | WaterWall running the selected config |
| --- | --- | --- |
| Browse, search, sort and monitor users | Saved roster and charged totals | `list-users` gives the roster and current charged totals. `status`, when granted, can accelerate revision checks. |
| Database status | — | `status` gives save, checkpoint, user count, and audit health |
| Account details and exact-ID lookup | Saved account data | `get-user` gives redacted account data |
| Create an account | Available | `create-user` |
| Edit account fields or toggle Enable | Available | `get-user` and `update-user` |
| Change password | Available in the account editor | Separate **Change password** action with `get-user` and `change-user-password` |
| View saved password | Shown when the account editor opens | — |
| Reset traffic usage | Choose **Actions → Reset traffic** and select **Yes** | — |
| Delete an account | Choose **Actions → Delete** and select **Yes** | — |

A successful live write updates the running core. WaterWall saves changes to
disk on its normal save cycle and can keep recovery backups in the same folder.
If a newer account edit conflicts with a draft, review the latest values
before trying again. If a live write loses its acknowledgement, use the
original account ID to inspect the result before taking further action.
If a live read fails temporarily, Wave marks the displayed rows stale. When
access is lost, Wave clears the list. Use **Retry** once access returns. An
open editor for the same verified account can review fresh details and
resume with independently granted edit or password access. When there are multiple
eligible local listeners, Wave can try another after a transport failure. A
write can move to another listener only when its complete request could not
have reached WaterWall. Once Wave sends the complete write, it waits for its
acknowledgement for the rest of the two-second request deadline.

## File and editor limits

Wave reads private databases up to 128 MiB. A save at or above 80% of
the limit includes a warning. Leave space for WaterWall to expand compact
JSON at checkpoint time and for the previous copy and staged files.
A roster can contain up to 100,000 rows and 32 MiB of normalized summaries.
These limits apply independently. A large imported password that cannot fit
a browser reply is never partially returned. The Users tab prevents a create,
edit, or traffic reset from taking saved account details over the editor's
16 KiB limit. The limit excludes the password. Larger imported accounts
remain visible in the roster and can be reset or deleted by ID.

Deleting a node or removing a config preserves these database files.
To manage an existing database, put it in the config folder and set the
node's `db-path` to that file. Each server
needs `auth-clients` settings to run. [WaterWall 1.6.0 AuthenticationServer](https://github.com/radkesvat/WaterWall/blob/v1.6.0/tunnels/AuthenticationServer/description.md)
If a saved node is reassigned to a different database, reopen the account in
its tab before editing or showing its password.
If Wave temporarily cannot read a saved config or its `nodes` field is missing
or is the wrong type, it keeps the Users tabs and nonsecret drafts. Account
actions pause until the config can be verified. A valid empty `nodes` array
removes the tabs.
Restore the config and select **Retry** to validate the binding and file again.

Use a dedicated API port on `127.0.0.1` or `::1`. For a listener with multiple
explicit ports or a socket-backed range, Wave checks which ports are dedicated
to the API. Wave also reaches wildcard listeners through loopback. In the APIServer's
`settings.clients`, set a client name, a 64-character hexadecimal token, and
an `allow` entry with the config's top-level `name`, the exact
AuthenticationServer node name, and the operations from the table above.
For example, `"operations": ["list-users", "get-user", "update-user"]` lets
the client monitor and edit accounts. Add each operation explicitly to give
the client additional access. If this config is running, apply its draft and
restart WaterWall to activate the new grants. Wave verifies the local TCP peer
belongs to its WaterWall process before sending credentials. [WaterWall 1.6.0 APIServer](https://github.com/radkesvat/WaterWall/blob/v1.6.0/tunnels/APIServer/description.md)

See [JSON storage and recovery](storage.md), [workspace actions](workspace-api.md)
and [roster validation](users-roster-validation.md).
