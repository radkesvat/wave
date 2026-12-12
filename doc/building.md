# Build and preview Wave

Wave builds a WebAssembly panel and a Linux server that manages the WaterWall
executable and supplies host metrics and preview workspace data. Use a browser
with WebGL 2 enabled. After sign-in, the workspace starts on **Server Status**.
See **Panel Controls** there for the WaterWall process state.

For a prebuilt Linux package, see [Install and manage a Wave release](installing.md).

## Prerequisites

- CMake 3.24 or newer and Ninja on your `PATH`
- Git and Python 3 for the Emscripten SDK setup
- Emscripten SDK 7.0.1
- Network access on the first build to fetch Dear ImGui v1.93.1, RKS_implot
  commit `1cacbfd`, nlohmann/json v3.12.0, utf8proc v2.12.0, Brotli v1.2.1,
  xterm.js 6.0.0, its Fit Addon 0.11.0, vanilla-jsoneditor 3.13.1,
  lossless-json 4.3.4, and the SDK's SDL2 port.
  [RKS_implot commit](https://github.com/radkesvat/RKS_implot/commit/1cacbfda931a17ca3f7803117b629c16dd0a034d) [xterm.js](https://www.npmjs.com/package/@xterm/xterm/v/6.0.0) [Fit Addon](https://www.npmjs.com/package/@xterm/addon-fit/v/0.11.0)

The SDK supplies the Clang-based `emcc` and `em++` drivers and the Emscripten CMake toolchain.
Install the SDK outside the Wave checkout and activate it in the shell you will
use to build. [Emscripten SDK setup](https://emscripten.org/docs/getting_started/downloads.html)

```sh
git clone https://github.com/emscripten-core/emsdk.git
cd emsdk
./emsdk install 7.0.1
./emsdk activate 7.0.1
source ./emsdk_env.sh
```

## Build

Run the build commands from the Wave root after activating the SDK.

### Debug

```sh
cmake --preset web-debug
cmake --build --preset web-debug
```

### Release

```sh
cmake --preset web-release
cmake --build --preset web-release
```

The release preset uses `-O3 -DNDEBUG` and enables link-time optimization
with `-flto` during compilation and linking. It generates a browser-only
JavaScript loader. [Emscripten optimization guide](https://emscripten.org/docs/optimizing/Optimizing-Code.html#lto)

`WAVE_ENABLE_UI_DEMOS` enables the Dear ImGui and ImPlot example windows in
**Tools**. It defaults to `OFF`, including in the web presets used by CI.
For development, set it to `ON` in a local `CMakeUserPresets.json` preset
or configure with `cmake --preset web-debug -DWAVE_ENABLE_UI_DEMOS=ON`.
In **ImPlot Demo → Plots → Dense Line Plots**, switch among Off, MinMax, and
LTTB to compare sampling while panning and zooming.

Run the native backend to serve either frontend build. Pass
`--site-dir build/web-debug/site` to use the debug build. [Native backend](#native-backend)

Each preset writes `index.html`, `index.js`, `index.wasm`, the console and
JSON editor assets, and third-party license notices to its own `site/`
directory. Add `--verbose` to a build command
to show the compile and link commands. When switching SDK versions, add
`--fresh` to the configure command to reset CMake's cached compiler and toolchain.

## Workspace theme

Wave starts with a near-black canvas, charcoal panes, and lavender text.
The active navigation row has a near-black fill and an orange right edge.
Orange also marks keyboard focus and highlighted values. Green indicates
success or an enabled state. Blue indicates links and information, amber
indicates warnings, and coral indicates errors. Controls and scrollbar thumbs
use a 4-pixel corner radius. Inset panes and cards use 6 pixels. Outer panes
and popups use 8 pixels. Table rows, plot grids, and progress fills have
straight edges. Corner radii and borders use logical pixels so they scale
with the canvas. [VS Code Modern UI corner radii](https://github.com/microsoft/vscode/blob/1.149.0/src/vs/workbench/contrib/modernUI/browser/media/roundedCorners.css)
[VS Code floating panes](https://github.com/microsoft/vscode/blob/1.149.0/src/vs/workbench/browser/media/floatingPanels.css)

The workspace starts directly below the header and leaves 5 pixels at the
left, right, and bottom edges. A 5-pixel gap separates the sidebar from the
main pane on desktop and the donation box from the main pane on narrow screens.
The same gap separates the sidebar from the donation box and the main pane from
Logs. The header background continues through these gaps and around the panes.

The tab strip and divider span the pane's inner width. The divider opens
beneath the selected tab, whose 1-pixel outline follows its 7-pixel corners
and curves into the divider on either side. Inactive tab labels use the
theme's secondary text color. Keyboard focus has its own outline.
[VS Code connected pane tabs](https://github.com/microsoft/vscode/blob/1.149.0/src/vs/workbench/contrib/modernUI/browser/media/connectedPaneTabs.css)

Action buttons across the workspace and dialogs use a lighter fill, a subtle
shadow, and distinct colors for hover and press. Disabled buttons have a flat,
muted face, and disabled fields and switches are dimmed. High contrast gives
disabled controls stronger text and borders. The header uses flat Menu and
Tools controls.

Wave embeds Poppins Medium 4.004. Workspace text uses 23 logical pixels from
1600 CSS pixels and 18 at narrower widths. Secondary text and headings use
shared sizes. The font notice is available in About and under `site/licenses/`.
The tall, scrollable phone workspace keeps its layout and touch coordinates
when Wave reduces the canvas pixel density to fit WebGL framebuffer limits.

The frontend theme defines the shared colors and geometry for ImGui widgets
and custom drawing. The frontend CMake file generates the browser shell and
C++ swatches. `WAVE_STARTUP_HEADER` and `WAVE_STARTUP_TEXT` supply the loading
screen colors, and `WAVE_STARTUP_CANVAS` supplies the default work pane fill.

Choose **Menu → Theme** to switch between **Default**, **Light**, **Classic**,
**Dark**, and **Darker**. The choice applies to the workspace, charts, node
graph, scrollbars, terminal, and both sign-in forms. Wave saves the preset
automatically as `theme` in `wave-db.json`. New visits to sign-in load that
preset, and open workspaces receive updates automatically. The loading screen
stays up while Wave loads the sign-in options or the initial workspace settings.
If the workspace connection fails, Wave shows the error and a **Reconnect** button.
**High contrast** strengthens boundaries, secondary text, and keyboard focus
for the current page with any theme.

On phones, Wave opens its on-screen keyboard at the bottom of the browser
when you focus a panel text field. It uses the browser's user-agent information
to identify phones and keeps the active field above the keyboard. Use **123**
for numbers and symbols and the down arrow to dismiss the keyboard. On desktop,
**Tools → Mini keyboard** opens a scratch field with the same keys and a
**Copy** button.

## Frontend tests

The browser smoke tests live in `tests/frontend/`. Use Node.js 22 or later
and npm to install the pinned test dependencies and headless Chromium.

```sh
npm ci --prefix tests/frontend
npm run --prefix tests/frontend install-browser
```

After building a preset, use the matching CTest command. The panel and
updates, config and graph editing, and user management suites each serve
the built site on a separate local port and supply a WebSocket fixture for
the workspace in Chromium.

```sh
ctest --preset web-debug
ctest --preset web-release
```

To run the Light theme smoke test on its own after a release build, point
the test at the generated site.

```sh
WAVE_SITE_DIR="$PWD/build/web-release/site" \
  node --test --test-name-pattern='applies the Light theme' tests/frontend/workspace-panel.test.cjs
```

The **Frontend** GitHub Actions workflow builds and tests both presets on
pushes to `main` and on pull requests. Each successful job uploads its
generated site as a separate artifact.

## Frontend C++ formatting

Use clang-format 23.1.6 with `clang-format` on your `PATH`. The
`frontend/.clang-format` configuration applies to the frontend sources
and headers. Run the check from the Wave root. [LLVM 23.1.6 release](https://github.com/llvm/llvm-project/releases/tag/llvmorg-23.1.6)

```sh
rg --files -0 frontend -g '*.cpp' -g '*.h' | xargs -0 clang-format --dry-run --Werror
```

Replace `--dry-run --Werror` with `-i` to apply the format.

## Native backend

The backend needs CMake 3.24 or newer, Ninja, host C and C++20 compilers, and
the OpenSSL 3 development package. The first configure downloads cpp-httplib
v0.67.0, nlohmann/json v3.12.0, utf8proc v2.12.0, the Argon2 reference implementation release
`20190702`, zxcvbn-c v2.7, Miniz 3.1.2, Brotli v1.2.1, and zlib 1.4, then verifies
their pinned archive checksums.
[cpp-httplib release](https://github.com/yhirose/cpp-httplib/releases/tag/v0.67.0),
[nlohmann/json release](https://github.com/nlohmann/json/releases/tag/v3.12.0),
[utf8proc release](https://github.com/JuliaStrings/utf8proc/releases/tag/v2.12.0),
[zxcvbn-c release](https://github.com/tsyrogit/zxcvbn-c/releases/tag/v2.7),
[Miniz release](https://github.com/richgel999/miniz/releases/tag/3.1.2),
[Brotli release](https://github.com/google/brotli/releases/tag/v1.2.1),
[zlib release](https://github.com/madler/zlib/releases/tag/v1.4),
[zxcvbn-c license](licenses/zxcvbn-c.txt)

On Linux, the build patches cpp-httplib so closing a WebSocket wakes a thread
that is still reading terminal input. Linux builds include HTTPS support by
default. Use `-DWAVE_ENABLE_AUTH=OFF` to build without HTTPS support.
HTTP still requires administrator sign-in.

Wave compresses panel files from 1,400 bytes through 64 MiB, including
WebAssembly, over HTTP and HTTPS. It prefers Brotli when the client accepts it,
with gzip and the original file as fallbacks. Byte-range requests use the
original file. The backend links Brotli and zlib statically.

Run these commands from the Wave root with the native compiler on `PATH`.
Use `backend-debug` in both commands for a debug build.

```sh
cmake --preset backend-release
cmake --build --preset backend-release
```

If an existing backend build directory was configured from `backend/`, add
`--fresh` to the first configure command to reset its CMake cache.

The executable is `build/backend-release/wave-backend` or
`build/backend-debug/wave-backend`. With Ninja Multi-Config, each configuration
builds the executable in its own directory, such as `Debug/` or `Release/`.
Keep the build's `licenses/` directory with the backend when distributing it.
The executable contains the default WaterWall 1.6.0 schematic. On first
startup, Wave creates its `waterwall_bin/` cache and seeds the default
release from that embedded copy. Rebuilding after a schematic edit updates
the copy in the executable. Existing cached schematics take priority.
After building the frontend with the `web-release` preset, start the backend
from the Wave root and open
[the local setup URL](http://127.0.0.1:2045/) for the first visit. Use the
saved base path for later visits. [Panel base path](authentication.md#set-the-panel-base-path)

Wave creates `wave-db.json` beside its executable on first launch and fills
in any missing listener settings. The default is `0.0.0.0:2045`, which binds
to all IPv4 interfaces. Before starting with an empty administrator list,
restrict network access to the intended administrator or set `listen.host`
to `127.0.0.1`. Wave uses HTTP when TLS is disabled in the database.
[Authentication and HTTPS configuration](authentication.md)

```sh
./build/backend-release/wave-backend
```

Unprivileged backends that use the same state directory share the archive in
`$XDG_STATE_HOME/wave/metrics/` and the recorder lock and live snapshot in
`$XDG_STATE_HOME/wave/run/`. When `XDG_STATE_HOME` is unset or relative, Wave
uses `~/.local/state/`. Pass `--metrics-root /absolute/path` to use a separate
`run/` and `archive/` for local testing. Use an absolute path without `.` or
`..` components.

The Logs pane shows panel activity alongside WaterWall's Core, DNS, Network,
and Internal messages. The five source checkboxes control what appears in the
list and what **Copy** includes. The pane also provides search and auto-scroll.
**Clear** clears the panel's view. Select **Logs** to collapse the pane.
The filtered warning and error counts and latest message remain visible.
Select **Logs** again to reopen it with the same filters.

Workspace operation results appear in **Logs**.

Menu opens version information and signs you out. Tools opens diagnostics
and input helpers. When built with `WAVE_ENABLE_UI_DEMOS`, Tools also
offers **ImGui Demo** and **ImPlot Demo**.

Preview dialogs share a square-cornered frame, a dark title strip, and a
right-aligned action row below the body. Workspace dialogs center in the
visible viewport, including when the page is scrolled. When space allows,
entry dialogs center beneath the **Welcome** bar on sign-in and the **Setup**
bar during administrator setup. In very short viewports, the dialog body
and actions scroll together. At larger heights, the actions
stay visible while a long body scrolls. Action rows wrap on narrow screens.
During a submitted action, a circular spinner appears at the lower left of
its dialog or beside its controls. Content areas waiting for initial data
stay empty until that data arrives. Workspace operation results are recorded
in **Logs**. Forms show validation where you enter the values.

Hover over or focus a **(?)** beside a field to read its help. On a touch
screen, tap the marker and tap outside the help to dismiss it.

### First-run setup

When the database lacks `panel-base-path`, Wave asks you to choose a base path,
starting with `/panel`. An empty `admin` array then opens **Set up administrator**.
Enter a username and password, then choose whether to add a 4×4 pattern
for faster sign-in. Draw the same pattern twice to confirm it. With a
pattern configured, draw and release it on the sign-in grid, or select
**Use username and password** in the footer. A browser with a valid session
opens the workspace directly.
[Administrator setup](authentication.md#set-up-the-administrator)

Use **Settings → Panel → Panel base path** to change the URL of a running
panel. The new path takes effect when you save it.
[Panel base path](authentication.md#set-the-panel-base-path)

Use **Settings → Panel → Administrator** to change the username or manage
password and pattern sign-in.
Saving administrator credentials signs out every active session. In the
**Panel** tab, **Session expiry (days)** controls how long new sign-ins last
and defaults to 3 days. The **TLS** box enables or disables HTTPS and saves the
domain, certificate chain path, and private key path. The fields are dimmed
and locked when **Enable TLS** is off. Enabling TLS on the HTTP panel restarts
the listener automatically. Certificate changes on an HTTPS panel and
disabling TLS take effect after a manual restart. [TLS configuration](authentication.md#configure-tls)

### Preview controls and server options

The sidebar starts with **Server Status** and [**Users**](managing-users.md),
followed by the WaterWall configurations.
**Console**, **Settings**, and **About** are pinned to the bottom of the desktop
sidebar and share the last row on narrow screens. The transparent donation box
sits below the sidebar and matches its width. Select the box to open **About**.
The box shows a cat for **no donation** and for donations of
**1 USD**, **3 USD**, **5 USD**, **10 USD**, **15 USD**, and **30 USD**. The
**50+ USD** choice uses the Gigachad sticker. Before the first answer, the box
shows **no donation**. When a reminder is due, it shows **donation?** with the
first cat.
Tab goes from **Menu** and **Tools** into the workspace. Press Enter on a
focused pane, then use Tab to move between its controls.

The **Donations** section in **About** records your answer and the time you
answered. Selecting a cat from **1 USD** through **30 USD** plays its meow
immediately. The six clips get deeper as the amount increases and are embedded
in the WebAssembly bundle. **10 USD** plays the original `deep-meow.mp3`.
**No donation** and **50+ USD** are silent.

Select **Donate** in this section or in the **No donation** response to open the
project's support page. Each donation answer schedules a reminder
for 30 days after you save it. The saved choice shows the next reminder date in
`YY/MM/DD` (UTC). **No donation** clears the reminder. **Change answer** opens
the choices in a dialog. Before the first answer, **Report donation** opens
the same dialog. The choices never appear inline, even when a reminder is due;
the user opens the dialog voluntarily. Cancelling leaves the answer unchanged.

Wave stores the answer and timestamp as plain JSON in `wave-db.json` under `donation`.
Set `answer` to `no`, `1`, `3`, `5`, `10`, `15`, `30`, or `50_plus` as a string.
Set `answered_at` to a UTC timestamp such as `2026-11-27T14:15:00Z`. Wave keeps
the original ranges for older answers saved as `below_5` or `more_than_5`. To
edit the file by hand, stop Wave, update the object, and restart Wave to load it.

Wave's scrollable panes use inset, rounded scrollbar thumbs and share the
same track, hover, and drag colors in each contrast mode. Classic page
scrollbars use those colors and rounded ends where browser styling is
supported. Overlay scrollbars use the browser's native appearance.

Server Status cards fill the workspace beside the sidebar and use the same
5-pixel gap as the other panes. CPU and Memory share the top row when there
is enough room. Server Information and Panel Controls sit below CPU, beside
Host Network. On narrower screens the five cards stack in the same order.
Each plot shows current readings in a legend inside its upper-left corner.
On a phone, swipe through the cards to reach Logs.
On desktop, scroll the cards when they stack or the window is short. Logs
stays in place, and the header uses the full canvas width.
The column count follows the browser viewport width.

`--site-dir` selects a frontend build directory relative to the current
working directory or by absolute path. It defaults to `build/web-release/site`
and must contain `index.html`, `index.js`, and `index.wasm`. Set `listen.host`
and `listen.port` in `wave-db.json` to choose the bind address and port. Use
`127.0.0.1` for local-only access. For an HTTP listener, port `0` lets the
operating system choose a free port. The backend prints its address and
bound port at startup. The `/panel/ws` endpoint echoes text messages over the
same port after authentication. Route examples use the default `/panel` base
path. Panel assets are served with `Cache-Control: no-store`.

The signed-in workspace opens `/panel/ws/workspace` on the same host and port. A JSON
frame with `type` set to `snapshot` carries logs, server metrics, config names,
and settings in `data`. Requests specify an `action` and its fields. The
server replies with a snapshot and action feedback. Config contents and
AuthenticationServer user lists are sent in the `result` of the requesting
browser's reply.

Wave's WebAssembly client opts into Brotli with `?snapshot_encoding=br`.
Initial and background snapshots at least 1 KiB can use a binary message
if compression saves bytes. The first four bytes are the uncompressed
length in network byte order, followed by the Brotli data. The decoder in
WebAssembly checks the output length against the 16 MiB snapshot limit
and passes the decoded JSON to the same parser. Text JSON remains the
default when the client omits the opt-in and is also used for action
replies and account roster messages.

Forms that wait for confirmation send a unique numeric `request_id`. The
server echoes it to the requesting browser, and the form completes only
from the reply carrying its ID. Browsers still apply valid snapshot data
when a reply arrives after the form has been closed or replaced. If the
socket closes between render frames, the form can still read a reply it
already received. A form still waiting for its reply reports the disconnect.

When the workspace WebSocket is unavailable, Wave exchanges snapshots and
actions over authenticated HTTP at `/panel/api/workspace`. It polls while the
tab is visible and submits actions one at a time, without replaying actions
whose outcome is unknown. Each request identifies the current sign-in, and
actions also identify the workspace instance. The streaming account list and
host terminal require their WebSocket connections. Live exact-ID account
lookup remains available with the corresponding WaterWall grant.

The snapshot's `settings.tls` object reports the saved `enabled`, `domain`,
`certificate_chain`, and `private_key` values, along with `supported` and
`restart_required`. Send `apply_tls_settings` with a `settings` object
containing `enabled`. When enabling, include `domain`, `certificate_chain`,
and `private_key` so the backend can validate them before saving. On an HTTP
listener, `activate: true` in the action restarts the listener with HTTPS
enabled. The reply includes the new address in `result.https_url`. When
disabling, the backend retains the saved paths.

#### Server Status history

Wave samples Linux CPU, RAM, and network counters twice per second,
including when browsers are disconnected. One running Wave backend records
the host's samples. Other installed instances on the same host read the
shared history. CPU shows aggregate busy time since the previous reading on
a 0–100% scale. Memory shows
`MemTotal - MemAvailable` against total usable RAM in GiB. Host Network uses
receive and transmit byte counters from non-loopback interfaces visible to
Wave. It calculates rates from counter changes on matching interfaces over
the measured interval and uses KiB/s for small rates. **Server Information**
shows the sent and received totals from the current interface counters in
decimal GB. Stacked virtual interfaces can count traffic on more than one link.
[Linux procfs](https://docs.kernel.org/filesystems/proc.html), [Linux interface statistics](https://docs.kernel.org/networking/statistics.html)

CPU and network rates become available after the first sampling interval.
The **Live** charts show up to 30 seconds of recent half-second samples.
Wave writes [binary history files](host-metrics.md) and can read both
these files and earlier NDJSON archives during the same 30-day window.
Use the range menu in a chart's header to select **Last 24 hours**, **Last 7 days**,
**Last 30 days**, or a **Custom range**. Wave stores UTC timestamps and
displays them in the browser's local time zone. Long ranges show averages
and min/max bands. A slim marker along the bottom of the chart marks gaps
between recorded intervals.

After sign-in, Wave loads up to 30 days of minute summaries in the
background. **Live** works during the download. CPU, Memory and Host Network
share the readings in browser memory and keep independent ranges and zoom
levels. Wave adds newly recorded readings to the cache and clears it on
sign-out. If the download is slow or unavailable, the panel can request
the selected range separately.

Scroll over a chart to zoom around the pointer, or drag with the left mouse
button to select a time window. Drag with the right mouse button to pan
through the selected range. Double-click a zoomed chart to return to its
selected range. **Reset zoom** at the bottom of the range menu returns
**Custom** ranges and **Raw** sample views to **Live** and restores the
selected range for other modes. With the minute summaries loaded, the
panel draws windows of 12 hours or longer locally. For shorter windows,
it draws cached readings immediately, then fetches missing detail when
you pause. Zooming out keeps the cached center visible while the edges
fill in. The charts share up to 32 recent detail responses. Live zoom
and zooming within loaded individual samples stay local. Chart tooltips
use up to two decimal places and show positive values below 0.01 as `<0.01`.
To request individual half-second readings, select a point and choose
**Inspect samples** from that chart's range menu.

When more than two recorded samples are visible per logical pixel of chart
width, the raw trace can use MinMax sampling to retain peaks and troughs in
each pixel column. Zoom in to see individual readings. Tooltips and sample
selection still use the recorded values.

For a **Custom range**, enter how many days ago each end should be, from 0 to
30. Use 0 for now. Each day is 24 elapsed hours. Wave uses the current time
when you apply the range or refresh its unzoomed view.

The **Inspect samples** date fields show local time with its UTC offset. When
editing a time that occurs twice during a daylight-saving fall-back, include
the offset for the occurrence you want.

If Wave cannot use the recorder lock or read a fresh shared snapshot, it
samples locally for the **Live** charts and reports history recording as
paused. A follower returns to the shared readings when a fresh snapshot is
available again.

The authenticated `GET /panel/metrics/minutes` endpoint serves the
[binary minute summaries](host-metrics.md#minute-history-http-response).
It takes `from_ms` and `to_ms` with the same time limits as the history
endpoint below. It uses a fixed resolution and rejects `buckets` and `raw`.

The authenticated `GET /panel/metrics/history` endpoint serves history
separately from the live workspace. Pass `from_ms` and `to_ms` as UTC
Unix milliseconds. The start is inclusive and the end is exclusive.
Requests cover up to 30 days. The optional `buckets` parameter defaults to
720 and accepts values from 1 through 1200. Short ranges return the
original samples when they fit. Longer ranges return bounded summaries
with sample counts, timestamp bounds, and continuity information. When the
requested resolution is one minute or coarser, summary buckets group whole
UTC minutes. The request still clips the first and last buckets to the exact
time range, and `resolution_ms` reports the maximum bucket width.
Pass `raw=1` for individual samples only, with a range of up to 10 minutes.
For raw requests, `buckets` is the maximum number of samples in the reply.
If the range exceeds that count, Wave returns HTTP 422 and asks for a shorter
range. The **Inspect samples** view requests raw data with a limit of 1200.

The authenticated `/panel/ws/overview` endpoint sends one JSON text frame and closes
the connection. It reports the same current `cpu_percent`, `memory_used_gib`,
`memory_total_gib`, and `uptime_minutes` as the workspace. Its
`download_mib_per_second` array contains up to 13 recent download samples,
oldest first.

With the default HTTP listener and base path, open
`http://<server-ip>:2045/panel/`. [HTTPS configuration](authentication.md#configure-tls)

### Console

Sign in and select **Console → Open terminal** to start a Linux shell. The
shell starts beside `wave-backend`, the same working directory Wave uses for
WaterWall. Wave uses Bash when installed and falls back to `/bin/sh`.
The shell has the permissions of the operating system account running Wave.
With a packaged systemd installation, that account is root.
Use HTTPS when accessing the console remotely.
[HTTPS configuration](authentication.md#configure-tls)

Run programs installed on the server, including `nano`, `btop`, and `htop`.
The browser sends keystrokes and paste to a Linux pseudoterminal with
`TERM=xterm-256color` and updates its dimensions as the pane resizes.
Full-screen programs use the host's `xterm-256color` terminfo entry.
Use **Ctrl+Shift+V** or the browser's Paste command to paste on Linux.
Select **Ctrl**, then press a letter to send its control character.
Select **Esc** to send Escape.
Press **Ctrl+Shift+Space** to move focus from the terminal to **Close terminal**
while the shell or a full-screen program keeps running. Enable **Screen reader
output** in the toolbar to read terminal rows and hear new output.
Use `exit` or **Close terminal** to end the session. Leaving Console,
disconnecting, and session revocation also close its terminal. A Wave backend
can host up to four console sessions at a time.
On Linux 5.1 and later, Wave can forcibly stop foreground pipeline stages
that ignore a terminal hangup. On older kernels, a foreground job that
ignores both interrupts and hangups can continue after disconnecting.

The terminal uses the authenticated, same-origin `/panel/ws/console` WebSocket.
Binary frames carry terminal bytes in both directions. A text frame such
as `{"type":"resize","cols":100,"rows":30}` starts the shell on first receipt
and resizes it thereafter. The server reports terminal status in text
frames with `type` set to `ready`, `exit`, or `error`.

Each binary input message can carry up to 64 KiB. The server allows up to
1 MiB of pending input per terminal. The browser requests input acknowledgements
with `"input_ack":true` in the first resize frame. The server adds
`"input_window":1048576` to its `ready`
frame and sends `{"type":"input_ack","bytes":N}` as it writes each group of
`N` bytes to the pseudoterminal. The browser sends a whole paste only when it
fits in the remaining window. If the queue is full, wait and retry the paste.
Split pastes larger than the window into smaller pieces. With an older backend
that omits `input_window`, the browser limits the WebSocket's outgoing buffer.

### Panel Controls and versioning

Wave and WaterWall have independent versions. **Server Information** shows
the running Wave version, the selected WaterWall version, and the latest known
version of each. A warning-colored dot appears beside a newer version. The
selected WaterWall version also appears in **Settings → Core** and **Version
information**. The backend uses one active WaterWall schematic.
When `wave-db.json` lacks `waterwall_version`, startup selects 1.6.0 and
saves it after validating its schematic. Wave reuses the saved selection on
later starts.

Wave's panel version comes from `project(Wave VERSION ...)` in `CMakeLists.txt`.
Set `WAVE_VERSION_CHANNEL` to `beta` for a beta build or leave it empty for a
stable build.

In **Panel Controls**, **Check for updates** checks both projects. Wave searches
all pages of GitHub tags for the highest numeric version and refreshes the
WaterWall schematic catalog. Wave accepts `MAJOR.MINOR.PATCH` tags with an
optional `v` prefix and optional `-beta` suffix. It skips unrelated tags and
prefers stable over beta at the same version. A newer Wave version opens a
dialog with an **Open build guide** button that links to the
[build and deployment guide](#native-backend). Check results and errors appear
in **Logs**. If WaterWall is installing, catalog discovery waits for the
installation to finish while the Wave tag lookup runs.

Wave checks for compatible schematics on startup, every 24 hours, and after
installing a release. The backend lists `backend/schematics/` on the Wave GitHub
repository's `main` branch and fetches new or revised files by Git blob ID. It checks
the bytes and validates the schematic before atomically replacing a cached
file. Core update checks use `curl` on `PATH` and download schematic files only.
If GitHub is unreachable or a file fails validation, Wave keeps its valid
cached releases and writes the error to **Logs**.
See the [schematic authoring guide](waterwall-schematics.md).

Save open edits and stop WaterWall before switching. In **Panel Controls**,
choose a **Target core version**, click **Change core version**, and confirm. Wave reuses
an installed binary or downloads the matching WaterWall archive and verifies
its SHA-256 before selecting the release. If installation fails, Wave keeps
the previous selection and writes the error to **Logs**. A successful switch
saves `waterwall_version` in `wave-db.json`, keeps the previous executable
available, and reloads open forms from saved settings and configs. The Wave
backend continues running, and the newly selected WaterWall stays stopped
until you start it.

Wave uses the following directories beside `wave-backend`.

- `waterwall_bin/<version>/` holds `Waterwall` and `waterwall-<version>.json`
  for that release. A catalog entry can have a schematic before its binary
  is installed. The installer uses the archive name and SHA-256 from the
  schematic for the current Linux architecture. Automatic installation
  requires `curl` and `unzip` on `PATH` and access to GitHub.
- `configs/` starts empty. The **Create config** menu item creates
  `configs/cfg-<32 random hexadecimal digits>/config.json` with a WaterWall
  configuration skeleton. The editable JSON `name` is the sidebar label, not a
  filename. Wave stores stable numeric IDs, immutable directory identifiers
  (in the registry's `name` field), and enabled flags under `core_configs`
  in `wave-db.json`.

On startup, Wave creates the runtime release directories as needed. Existing
version-folder schematics take priority. For missing schematics, Wave tries
`waterwall_bin/schematics/`, then `schematics/` beside `wave-backend`.
For 1.6.0, Wave also has the embedded schematic as a fallback.
Wave validates each candidate before publishing it
atomically. It also imports the legacy `waterwall_bin/Waterwall` executable
into `waterwall_bin/1.6.0/` and preserves the legacy originals. If the legacy
executable cannot be migrated, Wave reports a startup warning and continues
with the selected release.

On first startup, Wave installs the selected release in the background if
its binary is missing. Wave records that attempt in `wave-db.json`. After
an installation failure or removal of the currently selected executable, use
**Install core**. The panel remains available during installation and reports
any error. To provision WaterWall 1.6.0 offline, place its executable with
execute permission in `waterwall_bin/1.6.0/`. For another release, place
both its executable and its schematic in `waterwall_bin/<version>/`.
A published correction with unchanged
archive metadata becomes active on the next backend startup or after
switching away from and back to that version. If the published archive
metadata changes for a selected or installed release, Wave keeps its
cached schematic and reports the conflict.

**Upgrading from WaterWall 1.6.0 to 1.6.2.** Select **1.6.2** directly in
**Panel Controls**. The schematic uses the official Linux x86-64 and ARM64
archives. **Check for updates** discovers it after it reaches the Wave catalog
on GitHub. To test it before publication, place the schematic in
`schematics/` beside `wave-backend` before starting Wave.
[WaterWall 1.6.2 schematic](../backend/schematics/waterwall-1.6.2.json)

Upgrade both peers together when using `PingClient` or `PingServer`. The
carrier framing changed in 1.6.1 and adds 10 bytes to the inner IPv4 packet.
For example, a 1500-byte carrier MTU allows a 1490-byte inner packet before
any other encapsulation. On Linux, `TcpListener`, `TcpConnector`, and the TCP
legs of their combined TCP/UDP variants now enable bounded normal-close
linger by default. Set `linger-on-normal-close` to `false` on a node to retain
the earlier close behavior. If you tune lwIP, review the new memory-profile
defaults and the out-of-order receive buffer limit under **Settings → Core**.
[WaterWall 1.6.1 upgrade notes](https://github.com/radkesvat/WaterWall/releases/tag/v1.6.1)
[WaterWall 1.6.2 release](https://github.com/radkesvat/WaterWall/releases/tag/v1.6.2)

**Upgrading to WaterWall 1.6.3.** Before starting the new core, replace
`UdpStatelessSocket` with `UdpListener`, `UdpConnector`, or both as the
chain requires. Move legacy `IpOverrider` settings into `up` or `down`
groups containing `source-ip` or `dest-ip` rules. Wave preserves the old
JSON so you can edit it. Rebuild any external node libraries for ABI
revision 14. `TcpListener` and the TCP side of `TcpUdpListener` now
default to `nodelay: true`. Set `nodelay` to `false` to keep the previous
default behavior. On Linux, `TcpConnector` and the TCP side of
`TcpUdpConnector` now cap data discarded during ordinary close linger at
1 MiB per socket.
[WaterWall 1.6.3 schematic](../backend/schematics/waterwall-1.6.3.json)
[WaterWall 1.6.3 release](https://github.com/radkesvat/WaterWall/releases/tag/v1.6.3)

Panel Controls contains separate **Core** and **Panel** groups with titles
embedded in their borders and a compact row of play (start), pause (stop), and
restart icons. Play occupies half of the available button width, and Pause and
Restart each occupy a quarter. Button availability reflects the process state; WaterWall status
is shown in the page header instead of repeated inside the groups.
Hover or focus an icon for its action label. The pause icon stops the
process rather than suspending it. **Backup** and **Restore** still share a row.
The desktop grid uses shorter rows, and the stacked layout gives touch controls
more height. **Start core** is available after installation while WaterWall is
stopped. If this browser tab has unsaved node edits, Wave names the affected
configs and offers **Start core**, **Save and start core**, and **Cancel**.
**Start core** uses the last saved enabled configs and keeps the unsaved edits
in the current browser tab. **Save and start core** waits for those edits to
save successfully. Persistent running-config drafts have their own apply flow.
When the browser submits **Start core** or confirms **Restart core**, it plays
Unreal Engine's original compile start cue. For a restart, the old process
stopping does not count as a startup outcome. The tab plays the success cue
once Wave confirms the new WaterWall process has stayed up for 1.5 seconds,
or the failure cue if Wave rejects the launch or the process exits before
confirmation. Stopping WaterWall during startup
cancels the result cue. The three Epic Games Hot Reload cues are embedded in
 the WebAssembly build. `CompileStart_Cue`,
`CompileSuccess_Cue`, and `CompileFailed_Cue` originate in
`Engine/Content/EditorSounds/Notifications`. The MP3s preserve each cue's pitch
and level. [Unreal Engine compile sounds](https://issues.unrealengine.com/issue/UE-23168)
**Stop core** and **Restart core** ask for confirmation while WaterWall
is running. Restart waits for the old process to exit, then uses the saved
settings and enabled configs. If the executable is removed while WaterWall is
running, stop it to reinstall.
Packaged systemd installations launch WaterWall as root, which can bind
privileged ports.

**Stop panel** gracefully stops Wave and its WaterWall process, disconnecting all
browsers. **Restart panel** performs the same graceful shutdown and re-executes
the running Wave executable with its original arguments, reloading the saved
panel settings. Both actions require confirmation and are unavailable during
a conflicting core or panel operation or unresolved draft recovery. Save edits
before continuing. WaterWall is resumed on the next Wave startup according to
the saved startup-resume preference and launch record.

A fully stopped Wave cannot receive a request from its web UI, so the Panel
start icon is disabled while connected and cannot start a disconnected server.
Use the terminal manager (for example, 'wave start') or the original backend
launch command to start it again. After restarting, reconnect in the browser;
an automatically assigned panel port may have changed.

Wave checks private JSON recovery copies at startup. The panel can open
while large account files are being checked. Account access, workspace
changes and WaterWall startup wait for these checks. If an account file in
the saved launch requires recovery, review **Logs** and the affected
accounts before starting manually. See [JSON storage and recovery](storage.md).

**Resume WaterWall when Wave starts** under **Settings → Panel → WaterWall startup**
is on by default for new installations. When enabled, Wave automatically attempts
to resume the last healthy WaterWall launch whenever Wave starts, including after
a host reboot, a service restart, or a panel update. The attempt uses the settings
and ordered configuration files from the last launch, including a draft that was
applied successfully. Wave remembers a launch after the process stays up for
five seconds. Pending drafts and edits saved for a future launch do not take
effect. If a launch file is missing or has changed, Wave leaves WaterWall stopped
and reports the reason under **WaterWall startup**. Wave remembers each
configuration's display name with the launch so it can identify a missing file.
After the five-second check,
the card reports a successful resume and, for a host reboot, the boot time in UTC.
Remaining stopped at Wave startup is logged but not shown as a hint in Settings.
A successful manual start or restart clears the previous automatic startup result
after the five-second health check; **Stop core** clears it when the stop is
requested. The card updates without reloading the browser.

Wave allows up to five consecutive automatic start attempts per Linux boot.
It persists the attempt counter before launching and displays the current
attempt in **WaterWall startup**. If Wave stops before the five-second health
check completes, or WaterWall exits during that check, the next Wave start
can try again. A fifth unsuccessful attempt blocks further automatic attempts
until a confirmed manual launch or a new host boot. Missing or invalid launch
files and other configuration validation failures still block retries immediately.
A confirmed automatic or manual launch resets the counter.

**Stop core** clears the saved launch and retry counter. Starting Wave with
resume disabled also clears them. WaterWall exiting while Wave remains running
does not trigger an automatic restart. Restoring a workspace backup clears the
saved launch and retry counter while retaining the local startup preference.

Use **Settings → Core** to configure the selected WaterWall release. In the
bundled schematic, **Runtime** covers workers, memory profiles, MTU, TCP
tuning, library paths, and advanced userspace stack limits. **Logging** covers the log
directory and each of the four loggers. **DNS** covers address preference,
servers, search domains, lookup order, and advanced resolver and failover
options. Settings left at the core default are omitted so WaterWall can use
its built-in or system defaults. [WaterWall 1.6.0 core settings](https://github.com/radkesvat/WaterWall/blob/v1.6.0/core/readme.md)

Wave reads new lines from WaterWall's dated log files during each run. The
four logger file destinations must be enabled and distinct for Wave to identify
their sources. **Clear** leaves WaterWall's files intact. Wave retains up to 100
entries per source in memory.

Wave validates the form and saves the overrides in `wave-db.json` under
`core_settings`, grouped as `misc`, `log`, and `dns`. On **Start core**, Wave
builds `core.json` from those groups and prepares sealed in-memory copies of
the enabled configs before queuing the launch. Wave accepts saved configs up
to 5 MiB per file for launch. WaterWall reads the generated settings from
standard input and each config from an inherited descriptor.
Relative paths in the configs resolve from the directory containing
`wave-backend`. Wave omits per-user stats options from the launch copies.
Startup requires plain JSON. If a saved config contains WaterWall
variables or JSON comments, Panel Controls names the config and asks you to
resolve the variables and remove the comments before trying again.
Enable at least one config before starting. Saved settings and enabled flags
take effect on the next start.

Wave loads supported values saved by the previous JSON editor and converts
legacy aliases to the corresponding form options. If the saved settings include
unsupported fields or invalid values, review the notice in **Settings → Core**,
then save the form before starting WaterWall. Saving replaces the previous
`core_settings` with the supported values shown in the form.

For deployments using `waterwall_config/` from an earlier build, enter the
core settings in the form, create an entry for each config, and copy each node
JSON into its new `configs/<storage-id>/config.json`. Wave leaves the old directory
in place.

The top-bar **Menu** provides **Create config** on every workspace page.
New configs start disabled. Names are case-sensitive,
can contain up to 64 UTF-8 bytes, and must be unique after trimming surrounding
spaces. Blank names, `.` and `..`, path separators, and ASCII control
characters are invalid. Open a config in the sidebar and use the switch in its
**Nodes** header to enable or disable it. **Delete config** asks for
confirmation before removing its `config.json`, any saved draft, and any empty
config folder.
Configs in use by the running core can be edited as drafts.

Select **Add API and authentication database nodes** in **Create config** to
start with an **AuthenticationClient → AuthenticationServer** chain and a
**TcpListener → UsersApi** chain. The generated API client can run
`status`, `list-users`, `get-user`, `create-user`, `update-user`, and
`change-user-password` for this config's AuthenticationServer.
The single checkbox enables live account edits,
including the Enable switch and traffic quotas. Deletion is available after
stopping WaterWall. To enable live edits on a previously created
monitoring-only config, add `get-user` and `update-user` to its existing
`list-users` grant. If the config is running, apply the draft and restart.
Otherwise, save the config and start WaterWall.

Wave creates a private, empty user database, a random API token and a separate
shared secret for the authentication chain. By default, it sets the new
**AuthenticationClient → Usage report interval (ms)** to **500**. Edit that
field to change how often the client reports accumulated traffic to WaterWall.
The TCP listener uses `127.0.0.1` and a random port from 49152 to 65535.
Wave checks that the port can be bound
during creation and skips ports already assigned to conflicting listeners in
saved configs.

#### Edit a running config as a draft

Open an active config's **Nodes** tab. **Running** shows the graph launched
by WaterWall. Select **Draft** in the **Running / Draft** switch to create
an editable copy or reopen the saved draft. Use the switch to move between
the two versions. Wave keeps one saved draft per config on the server.
Edits save as they are completed. To save immediately or retry a failed save,
use **Save draft**. Save or discard the current draft changes before switching
to **Running**. Wait for **Draft saved** before refreshing or closing the
browser. Reopening the configuration opens its saved **Draft**, including from
another session.

From either version, select **Discard draft** and confirm to delete the draft
and return to the running graph. WaterWall continues serving live traffic
while you edit, leave, or discard a draft.

In **Draft**, select **Review and apply** to compare the two versions. Review
the changes to nodes, connections, and settings. Expand the collapsed layout
section to see canvas changes. Wave lists all configs that will be interrupted
by the shared WaterWall restart. It checks the saved draft's graph references,
the executable, the saved files for the active configs, and known file
dependencies. WaterWall checks additional node settings and chain compatibility
at startup.

If only node coordinates changed, **Save layout** updates the saved graph
and the launch revision while WaterWall keeps running. Wave checks the
current draft, on-disk file, running version and graph contents again before
saving. Changes to runtime settings still require a restart.

Select **Apply and restart** when you can interrupt the named configs. Wave
rechecks the plan, stops the shared process, and starts it with the draft in
place of the previous graph for that config. The restart uses the same set of
active configs and effective core settings as the previous run. Wave watches
the new process for five seconds. Restart progress and the result appear in
**Logs**, without adding a status banner above the graph.

If the draft's configuration is no longer active (including when WaterWall
is stopped), **Review and apply** compares Saved and Draft. **Apply draft**
validates and publishes the draft to the saved file without starting or
restarting WaterWall. Other active configurations keep running. A draft based
on a changed saved file remains available but cannot overwrite that file
without resolving the revision conflict.

If the new process exits during startup, use **Return to previous
configuration** to restore the previous graph and restart WaterWall. You can
also open the failed draft from **Server Status**. Wave keeps the draft
available for correction. Recovery restores the config file and uses the
current user databases and traffic records.

#### Nodes and AuthenticationServer users

Deprecated WaterWall nodes are not available in the node library or search.
Existing legacy nodes imported through JSON remain on the graph; their settings
open directly in **Settings JSON**, without a Fields tab. Legacy-only settings,
aliases, and option values on current nodes are also edited in Settings JSON.
Changing other fields preserves their original values. Use the current
replacement nodes and settings for new configurations.


Select a config in the sidebar and open the **Nodes** tab. Use the graph's
**Nodes** menu to add, edit, or delete nodes from the selected schematic.
**Add node** opens the **Node library**. For WaterWall 1.6.0 it starts at
**Connections**. In the **TCP** row, select **Listener** to configure a `TcpListener` or
**Connector** to configure a `TcpConnector`. Browse other categories by
purpose, or search across all categories by family or type name. **Other**
lists any types from the selected schematic that have no assigned category.
Choosing a type slides its settings into the same window. The library and
settings fill the same space above the footer. **Back**, beside
**Add node** or **Apply changes**, returns to the library. Reselecting the
current type keeps your edits. In **Edit node**, **Back to settings** also
returns to the current type. Choosing a different type keeps the node name
and opens **Fields** with empty settings and **Custom JSON** turned off.
**Cancel** at the left of the footer closes the dialog and discards these
edits. It is available on both the settings form and the node library.
The book icon beside the type name opens the current WaterWall
documentation for that node in a new tab.
Wave skips the slide when your device requests reduced motion.

The graph fills the workspace below the toolbar and follows its rounded bottom corners.
New nodes appear at the center of the visible graph at the current pan and
zoom. Right-click the graph for **Add node**, **Save**, and **Fit graph**. Right-click a node
for its **Edit node** and **Delete node** actions. Drag nodes to move them and
use the connection ports or the next node selector to link them. Double-click
a node card to open its editor. The graph labels links
defined in WaterWall settings, including split paths, pairs, fallbacks,
authentication dependencies, and route targets.
In **Node details**, enter a unique name and choose the next node when the type
supports one. On wider screens these details sit beside the settings. The
settings tabs stay above the scrolling fields, and the scrollbar runs along
the frame. On a phone the details appear above the settings, and both scroll
together. The box at the bottom of **Node details** appears only when there’s a
node editor error. Use **Fields** for the selected type’s controls and value
checks. The bundled 1.6.0 schematic includes named targets, Router rules, and
SniffRouter routes. Expand a list to edit its entries.
The trash button removes its row, and **+ Add entry** appends a row at the end.
Object entries show a name, address, or target when available. Expand an entry
to edit its fields.
**Options → Unset field** removes the entire setting. For an omitted text list
or object, **Set empty list** or **Set empty object** saves an explicit `[]`
or `{}`.

Port fields with special values show a button for each option below the input.
Changing a field updates **Settings JSON**
and preserves other settings in the object. You can open the **Settings JSON**
tab to inspect the object. Typing there selects **Custom JSON** and disables
the fields, including named-target selectors. A node saved with **Custom JSON**
reopens on the JSON tab. Clear **Custom JSON** to resume editing the parsed
object with the fields.
Wave checks JSON structure in both modes and checks graph references on save.
Renaming a node updates references in the config.
TunDevice and RawSocket show the connected port when placed at either end of
a chain. Unconnected adapters show both ports so you can attach either side.
Roll the mouse wheel up to zoom in around the pointer and down to zoom out.
Use **View** to zoom or fit the graph. When editing a config outside the
running-config draft workflow, select **Save** at the start of the menu bar
to write `config.json`. **Save** is highlighted while the config has unsaved
changes. Choose **Config → View saved JSON** to see
the saved configuration in read-only **Text** mode. Select formatted JSON
directly, or use **Copy JSON** to copy the full saved configuration.
Wave writes coordinates and each node's custom JSON preference into its
`panel-settings` object. WaterWall ignores that object. Imports receive an
initial automatic layout for any missing coordinates, which is saved with the
graph. For older files without coordinates, Wave records the displayed layout
before the first graph edit. Deleting, adding, or reconnecting nodes preserves
the positions of the other nodes, including existing explicit coordinates and
panel metadata. Opening a configuration or its JSON without editing does not
write layout changes.

Use **Config → Edit JSON** to edit the current draft in **Text**, which also
accepts a pasted `config.json` or JSON array of nodes. Both dialogs offer
**Level 2**, **Level 3**, and **Level 4** in **Text** and **Tree** to fold
containers at the chosen depth, counting the root as level 1. Press
**Ctrl+Shift+Space** to move keyboard focus between the JSON editor and the
dialog controls. **Apply JSON** replaces the entire draft document when a
configuration object is pasted, including its `name`, versions, author,
commits, and any other top-level metadata. Omitted top-level properties are
removed. A bare array replaces only the nodes and retains the other settings. A name-only edit enables **Save** just like a graph edit. The Nodes
header previews the edited name, and the sidebar shows the saved name after
saving (or applying a running-config draft). Wave retains the original registry
ID and storage folder, so a rename does not move user databases or other files.
Explicit WaterWall API grants that refer to the old configuration name must be
updated separately. Review the graph, then select **Save**. For imported AuthenticationServer
nodes, Wave keeps any existing local user database and assigns a local database
path to each new node.

Pasted configs with WaterWall variables or `//` comments require confirmation.
**Resolve and save** replaces unquoted `$name$` references with their JSON
values and removes the variable definitions and comments. All other top-level
fields, including commits metadata, are preserved. The graph
updates after the save succeeds. Paste and expansion are limited to 1 MiB each.

Wave edits JSON config files up to 256 KiB. If indentation would push a
config over that limit, Wave uses compact JSON. If another browser or a local
editor changes the file first, reload it before saving again. When you confirm
a reload with unsaved changes, the dialog stays open with a spinner until
Wave receives the saved config or the request fails. The editor
rejects duplicate JSON object keys and NUL characters because WaterWall
rejects them. Add and configure the nodes needed for each chain before enabling
the config. WaterWall checks each node's settings and chain compatibility when
it starts.

After saving an AuthenticationServer, open its tab or choose **Users** in
the sidebar. [Managing WaterWall accounts](managing-users.md) covers search,
filtering, bulk changes, quotas, live permissions, sharing and file limits.

### Workspace backup and restore

Stop WaterWall before using **Backup** or **Restore** in Panel Controls.
**Backup** downloads `wave-backup.zip`. Its `manifest.json` records the backup
format version, the source `wave_version`, the selected `waterwall_version`,
saved core settings, and the registered config IDs, names, and enabled flags.
Version 2 also records `panel_settings` with the base path, listener address and
port, TLS settings and PEM paths, session expiry, theme, donation answer and UTC
timestamp, and the administrator username and Argon2id hashes for the password
and any configured pattern. The ZIP
includes each config's
`config.json`, referenced AuthenticationServer databases, and their `.backup`
recovery files when present. Wave preserves the saved bytes of a primary and
recovery file when WaterWall can load the primary or recover from the backup.
The export captures the last applied or directly saved configuration and
excludes persistent running-config drafts, Wave session tokens, session
records, pattern attempt history, the JWT signing key, and TLS certificate and
key files. It retains per-user stats enabled flags, paths, ports, and node
identities. The stats signing key stays in the destination's private panel
database and is replaced on a committed restore. Share fresh URLs after
restoring. [Per-user stats](user-stats.md)

**Restore** validates the ZIP and shows the WaterWall version and the configs
that will be added, replaced, or removed from the workspace. The destination
must have a valid schematic for the recorded release. Wave reports a missing
executable or known external file dependencies, including databases required
by Router rules, before confirmation. It preserves disabled drafts and warns
when the selected release lacks one of their node types. Supply host-specific
files separately. Restore preview shows the restored administrator and base
path, and reports problems loading the restored TLS files.
ZIPs contain the Wave administrator's credential hashes and may contain WaterWall
credentials, so store them privately and use HTTPS for remote access.
[Authentication and HTTPS](authentication.md)

Confirm to apply the restored configuration files, core settings, and selected
WaterWall release together with any included panel settings. A version 2 restore
replaces the administrator credentials, signs out existing sessions, generates
a fresh JWT signing key, and switches to the restored base path. Sign in there
with the administrator credentials from the backup. If the listener address, port,
or TLS settings change, Wave restarts its panel listener. The initiating browser
opens the restored path and port using the TLS domain for HTTPS or its current
hostname for HTTP. If the port is unavailable or Wave cannot load the TLS
files, the restore saves the settings, keeps the previous listener active, and
reports the error in Logs. Stats use the surviving listener's bind address and
protocol. Check AuthenticationServer **Node options** for inactive restored routes.
A version 1 backup restores the WaterWall workspace and keeps the destination
panel settings and sessions.
Wave keeps unrelated files in the config folders, including
the files of configs removed from the workspace registry. Wave recovers an
interrupted restore at startup before opening the workspace. Keep the config
filesystems mounted until recovery finishes. Start WaterWall from Panel
Controls when the restored workspace is ready.

You can cancel while uploading a ZIP. If a release check delays Apply, retry
after it finishes. If the Apply response times out, check Server Status and
Logs for the outcome before attempting another restore.

The backend accepts ZIPs up to 512 MiB compressed and 512 MiB expanded, with
at most 4096 files. Config files are limited to 256 KiB and user databases
to 128 MiB each, including each recovery file. The authenticated HTTP routes relative to the panel base path
are `GET /api/backup`, `POST /api/backup/prepare` with a ZIP body, and
`POST /api/backup/apply` with the proposal token as JSON. POST requests use
the panel's origin and CSRF checks. A proposal expires after five minutes.
Apply returns HTTP 409 with `retryable: true` while a valid proposal is waiting
for a core operation to finish.

### Workspace protocol

[Workspace snapshots and actions](workspace-api.md) lists the API fields,
action limits, draft modes and account conflict handling.

### Backend tests

The backend smoke tests use Node.js 22 or later, a temporary site fixture,
and an OS-assigned loopback port. They can run without an Emscripten build
or npm dependencies. From the Wave root, run the test preset that matches the
build.

```sh
ctest --preset backend-debug
ctest --preset backend-release
```

To exercise all six live user operations and verify that recovery preserves
a live-created account and its recorded traffic, supply a WaterWall 1.6.0
executable. The test creates private config and database files in a temporary
deployment, uses loopback for the API and usage producer, and removes the
deployment when it finishes.

```sh
WAVE_BACKEND="$PWD/build/backend-release/wave-backend" \
WAVE_WATERWALL_V160="$PWD/build/backend-release/waterwall_bin/1.6.0/Waterwall" \
node --test tests/backend/users-real-core.test.cjs
```

Use a supported 1.6.0, 1.6.2 or 1.6.3 executable for the 50,000-account
checkpoint, offline read and exact ZIP restore regression.

```sh
WAVE_BACKEND="$PWD/build/backend-release/wave-backend" \
WAVE_WATERWALL="$PWD/build/backend-release/waterwall_bin/1.6.0/Waterwall" \
node --test tests/backend/users-real-scale.test.cjs
```

[Users roster validation and measurements](users-roster-validation.md)

`backend.waterwall-upgrade` validates the WaterWall 1.6.2 and 1.6.3 schematics
in regular test runs. Provide the official WaterWall executables and Linux ZIPs
for the host architecture to exercise catalog discovery, archive verification,
installation, and switching in both directions. The tests use the release
files locally and start the cores on loopback.

```sh
WAVE_WATERWALL_V160=/path/to/1.6.0/Waterwall \
WAVE_WATERWALL_V162_ARCHIVE=/path/to/1.6.2/Waterwall-linux-gcc-x64-old-cpu.zip \
WAVE_WATERWALL_V162=/path/to/1.6.2/Waterwall \
WAVE_WATERWALL_V163_ARCHIVE=/path/to/1.6.3/Waterwall-linux-gcc-x64-old-cpu.zip \
ctest --preset backend-release -R '^backend.waterwall-upgrade$'
```
