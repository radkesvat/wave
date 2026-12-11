# Authoring a WaterWall schematic

A schematic is a Wave-owned JSON description of one WaterWall release. Wave
loads it when starting the backend or switching the selected release, and
sends it to authenticated workspaces. The schematic supplies the node and
core forms, graph links, checks, help, and release package information. The
Wave version and WaterWall version are independent.

Use [the bundled 1.6.0 schematic](../backend/schematics/waterwall-1.6.0.json)
as a starting point. Generate a separate file for each release and review it
against the exact source used for the release archives.

## Identify the release inputs

Work from the upstream release tag and its dereferenced commit. The WaterWall
v1.6.0 tag points to
`f4a5b3b1a4949d520ad5cd0c60afff8bc921290d`. Use an existing read-only upstream
checkout or obtain the release tag in a separate audit checkout.

```sh
release=1.6.0
git -C local/WaterWall rev-parse "v${release}^{}"
git -C local/WaterWall show "v${release}:core/imported_tunnels.c"
git -C local/WaterWall show "v${release}:ww/cmake/preset/linux.json"
git -C local/WaterWall show "v${release}:.github/workflows/ci.yaml"
```

For a later release, compare the previous and new tags. Review changes to
the build options, node registration, startup, configuration parsing, and
constructors, including any helpers the constructors call.

```sh
previous=1.6.0
release=1.6.1
git -C local/WaterWall diff --name-status "v${previous}" "v${release}" -- \
  CMakeLists.txt CMakePresets.json .github/workflows core ww tunnels
```

Fill in `version`, `source.tag`, and `source.commit`. Download the intended
official Linux archives for the target tag and compute each archive's SHA-256
with `sha256sum`. Set its filename and lowercase checksum in `packages`
under `linux-x86_64` or `linux-aarch64`. Wave uses the matching official release
URL and checks those archive bytes before extracting `Waterwall`. Check the
asset names and architecture coverage on the release itself. The bundled
schematic uses the two Linux GCC old-CPU builds.

## Inventory the nodes

Read `loadImportedTunnelsIntoCore` in `core/imported_tunnels.c`, then resolve
its preprocessor conditions from the release's CMake options, Linux presets,
and CI overrides. Read the registered type string and capabilities from each
node getter. The filename and C getter name are useful for locating the source.
The type string is the key Wave uses when reading a config.

For the 1.6.0 Linux builds, the 108 registration entries in the source resolve
to 95 runnable config types. Two entries, `HintConnectionIN` and
`HintPacketIN`, are replacement markers that fail startup until replaced with
a concrete input. Other excluded registrations depend on non-release features,
such as the disabled ProtoBuf and PreConnect builds. Check the actual release
options before including a type from a registration list or source directory.
Some runnable types, such as `DomainResolver` and `UserController`, live under
`tunnels/Internals/`.

The official 1.6.3 Linux builds have 96 runnable types. They enable
`PreConnectClient` and `PreConnectServer` and remove `UdpStatelessSocket`.
The 1.6.3 schematic also retains the old `UdpStatelessSocket` definition
for imported configurations.
[WaterWall 1.6.3 schematic](../backend/schematics/waterwall-1.6.3.json)

For every included node, record the following in `nodes`.

- Source path and declared previous and next ports, layer groups, and dual-ended
  behavior. Check any settings that disable or change a port.
- Constructor settings and inherited helpers. Capture required and optional
  keys, nested fields, accepted JSON forms, choices, aliases, ranges,
  defaults, and UI labels and hints. Verify the behavior when each field is
  omitted against the tagged constructors and helpers. Record required settings
  that WaterWall generates in the relevant metadata.
- Branches and references to other nodes, including collections of links,
  aliases, target-type restrictions, and conditions that make a link active.
  Check startup, chain, or link resolution code for constraints that appear
  outside the constructor.
- Dependencies between fields and graph constraints. Use `rules` for form
  settings and `graph_rules` for checks on whole nodes in a config. See the
  [rule expression reference](schematic-rules.md).
- An empty `fields` or `links` array when the constructor or graph exposes
  none. Imported values outside the form can remain editable through Custom
  JSON. Verify upstream restrictions for those values too.

Use the tagged node `description.md`, examples, and upstream tests as
cross-checks. Where their descriptions and the release parser differ, follow
the release parser and record the relevant distinction in the hint.

For example, a registered node with an optional integer setting can use this
entry under its registered type name.

```json
{
  "ports": { "previous": true, "next": false, "dual_ended": false },
  "fields": [
    {
      "key": "idle-timeout-ms",
      "label": "Idle timeout (ms)",
      "kind": "integer",
      "minimum": 1,
      "maximum": 60000,
      "hint": "Defaults to 5000 milliseconds."
    }
  ],
  "links": [],
  "rules": [],
  "graph_rules": []
}
```

Every node setting of kind `choice` needs a nonempty `choices` array of
strings, including settings nested in `children`.

An optional field with selectable options must declare a typed JSON `default`
whenever omitting the field selects a fixed option. Use `"default": false`
for a Boolean and a string from `choices` for a `choice` or `port` field.
Wave shows a `port` field's special values as buttons below the input.
For a `text` field that also accepts useful named values or runtime expressions,
define `choices` as an array of verified strings. Wave displays the same
shortcut buttons while still accepting arbitrary valid text. This also applies
to nested destination fields. Do not list a context expression unless the
release parser accepts it for that particular field.
A mode like `"random"` can be a fixed default even when it produces a
different value each time. Wave adds a muted `(default)` hint beside the
matching option. Choosing it writes the value explicitly. Leaving the field
unset keeps it out of config JSON.

If omission inherits another setting, depends on runtime conditions, or
leaves the field unspecified, describe that behavior in `hint`. Use the same
rules for nested fields. Describe verified defaults that have no matching
option in the field's hint.

The `object` and `object_list` kinds take nested `children`. Use `required`,
`nullable`, and `aliases` to match how the constructor reads a value. Other
kinds include `text`, `boolean`, `number`, `string_list`, `array`, `text_or_list`,
`integer_or_boolean`, `port`, `port_list`, `port_range`, `json`, and
`node_target`. Use `node_target` and the matching entry in `links` for
a graph-visible target. A `branch` carries traffic and a `reference` names
a dependency. Review the corresponding examples in the bundled file for
nested settings objects, arrays of routes, and conditional links.

### Equivalent option names

Represent one behavior with one selectable option in every guided node form,
including nested fields and the shortcut buttons for `text` and `port` fields.
Keep every accepted spelling in `choices`, and group verified equivalent values
with `choice_aliases`. Each object key is the canonical choice shown in the UI;
its array contains the other accepted names for that choice.

```json
{
  "key": "limit-mode",
  "label": "Rate limit scope",
  "kind": "choice",
  "required": true,
  "choices": ["per-connection", "per-line", "all-connections", "all-lines", "per-worker"],
  "choice_aliases": {
    "per-connection": ["per-line"],
    "all-connections": ["all-lines"]
  }
}
```

Wave shows `per-connection`, `all-connections`, and `per-worker` for this
field. A `?` beside a grouped option explains its aliases. An existing alias
selects the same visible option, but opening the form or editing another field
preserves the original JSON spelling. Choosing a different option writes that
option's canonical spelling. Unknown custom values retain their existing editor
behavior.

Use this metadata only for values with the same meaning in the exact release
parser. Check every nested field and shortcut list during a schematic audit.
Do not infer equivalence from similar names, a shared numeric result in different
contexts, or behavior that coincides only with particular settings. Prefer the
current documented spelling; when several names are equally current, choose a
clear, stable representative. For example, `proxy-protocol-v2` makes the header
version explicit, while `proxy-protocol` remains an accepted alias.

Canonical names and aliases must be distinct members of the field's `choices`.
An alias belongs to one canonical value and cannot itself be a canonical value;
chains and cycles are invalid. Keep deprecated and compatibility-only values in
`legacy_choices`, outside these current-option groups. Their JSON-only behavior
continues to apply. `choice_aliases` describes option values; the existing
`aliases` property describes alternate setting keys.

Preserve the parser's case rules. For example, PacketGenerator accepts `TCP` and
`tcp`, but does not accept arbitrary mixed case. List `tcp` as an explicit alias
of `TCP` and keep `case_insensitive` false. A parser that really accepts any case
can use `case_insensitive` together with equivalent-name groups.

#### Bundled release audit

The grouped choices were checked against WaterWall 1.6.0 commit
`f4a5b3b1a4949d520ad5cd0c60afff8bc921290d`, 1.6.2 commit
`10a5d4a4fff88fc8e6a76ea7af0d416c75792006`, and 1.6.3 commit
`68c1046a994925e2dd80c6b7c481aa53867e3316`. The choice mappings below are
the same across these releases. The ICMP type names first appear in 1.6.2.
Paths are relative to the upstream WaterWall source. Review their tagged
`description.md` files as well when carrying these groups into another release.

| Node or fields | Canonical choices with alternate names | Parser evidence |
| --- | --- | --- |
| SpeedLimit `limit-mode` | `per-connection` (`per-line`); `all-connections` (`all-lines`) | `tunnels/SpeedLimit/instance/create.c`, `parseLimitMode` |
| BlackHole `mode` | `passive` (`drop`, `packet-drop`, `silent`, `calm`); `active` (`close`, `aggressive`, `kill`, `kill-connection`) | `tunnels/BlackHole/instance/create.c`, `parseBlackHoleMode` |
| HeaderClient `data` | `proxy-protocol-v2` (`proxy-protocol`) | `tunnels/HeaderClient/common/helpers.c`, data-mode switch |
| HttpClient and HttpServer split placement fields | `query` (`query-parameter`, `query-param`, `param`); `header` (`http-header`); `cookie` (`cookies`); `path` (`path-segment`, `path-template`) | Both nodes' `instance/create.c`, `parseSplitPlacement` |
| IpManipulator TCP bit actions | `toggle` (`flip`, `switch`) in all upstream and downstream bit fields | `tunnels/IpManipulator/instance/create.c`, `parseTcpBitActionField` |
| PacketGenerator protocol and source port | `UDP`, `TCP`, `ICMP`, `ALL` (their lowercase spellings); `random` (`RANDOM`) | `tunnels/PacketGenerator/instance/create.c`, protocol and source-port readers |
| RealityClient and RealityServer `algorithm` | `chacha20-poly1305` (`chacha20poly1305`); `aes-gcm` (`aes256gcm`, `aes-256-gcm`) | Both nodes' `instance/create.c`, `parseAlgorithmFromSettings` |
| Socks5Client, TrojanClient, VlessClient, VmessClient `protocol` | `tcp` (`connect`); `udp` (`udp-associate`) | Each node's `instance/create.c`, protocol parser |
| SoftIpLimiter `on-identification-failure` | `passthrough` (`pass`, `pass-through`) | `tunnels/SoftIpLimiter/instance/create.c`, identification-failure parser |
| SpeedTestClient mode and direction | `tcp` (`TCP`); `udp` (`UDP`); `upload` (`UPLOAD`, `send`); `download` (`DOWNLOAD`, `receive`); `bidirectional` (`both`, `BOTH`) | `tunnels/SpeedTestClient/instance/create.c`, mode and direction parsers |
| TlsServer minimum and maximum versions | `TLSv1` (`1.0`, `TLS1.0`); the corresponding `TLSv1.1`, `TLSv1.2`, and `TLSv1.3` groups | `tunnels/TlsServer/instance/create.c`, `parseTlsVersionString` |
| PingClient and PingServer `icmp-type`, starting with 1.6.2 | `echo-request` (`echo`) | `tunnels/Internals/PingCommon/src/ping_ipv4_config.c`, `kIcmpTypes` |

Keep these similar-looking choices separate: DNS `native`, `direct`, and
`chain` select distinct policies (`ww/net/dns_policy.c`); LoggerTunnel `file`
and `tcp-payload-file` select different output modes; RealityServer `sequence`
and `counter` select different nonce policies. VMess `none` and `zero` differ in
framing and chunk flags (`VmessClient/instance/create.c`, `parseSecurity`).
ICMP code names depend on the ICMP type (`pingipv4ReadCode`), so code names that
share an integer across types are not aliases.

### Legacy compatibility

Mark a deprecated or obsolete node with `"legacy": true` at the node level.
The definition, ports, links, and validation rules remain in the schematic so
existing and imported configurations can still be displayed and saved. Wave
excludes the node from the library, search, and type picker; its settings dialog
offers only Settings JSON.

Mark legacy-only fields with `"legacy": true`, including nested descriptors.
If a current field accepts obsolete spellings or values, record those in
`legacy_aliases` (a subset of `aliases`) or `legacy_choices` (a subset of
`choices`). These remain valid for existing JSON but are not exposed as guided
fields or options. When a saved field uses a legacy alias or legacy option,
edit it in Settings JSON. Other form edits preserve those values unchanged.
Do not classify a current feature as obsolete merely because it has aliases;
follow the release parser and documentation.

For example, `IpOverrider` keeps its current `up` and `down` rule groups and
shared `chance` and `only120` options. Its old top-level `direction`, `mode`,
`ipv4`, and `ipv6` fields are JSON-only. WaterWall 1.6.3 rejects those
top-level keys at startup. Wave keeps nested `ipv6` in Settings JSON.
WaterWall parses those fields and applies rewrites only to IPv4 packets.
`UdpStatelessSocket` opens in Settings JSON even after its removal from the
1.6.3 core. Migrate these configurations before starting 1.6.3.
[WaterWall 1.6.3 upgrade notes](https://github.com/radkesvat/WaterWall/releases/tag/v1.6.3)

#### Listener and connector endpoint fields

Wave treats primary `address` and `port` fields on current listener and connector
nodes as current, always-visible controls. This explicit Wave product policy
overrides the upstream wording that calls the TcpConnector and UdpConnector
single-destination forms legacy, pending correction of that wording. Both forms
remain supported by the exact 1.6.0, 1.6.2, and 1.6.3 parsers.

This policy covers `TcpConnector`, `UdpConnector`, `TcpUdpConnector`,
`TcpListener`, `UdpListener`, and `TcpUdpListener`. Keep their primary endpoint
fields out of legacy classifications, including in older cached schematics.
Nested destination `address` and `port` fields remain current too. The other
legacy classifications are unchanged: this exception does not expose deprecated
nodes, obsolete settings, or alternate field names such as `adresses` and
`destinations`.

For connectors, a top-level `address` and `port` pair and a weighted `addresses`
list remain mutually exclusive. Wave displays both supported forms, validates
that the configuration chooses one, and preserves the existing JSON until the
operator edits it. A single destination can use the direct pair; multiple
weighted destinations use the list with a positive `weight` for every entry.

## Record core and integration behavior

Review `core/core_settings.c` and `core/readme.md` alongside the release's
startup options and config loader.

| Section | What to verify |
| --- | --- |
| `core_settings` | Startup config list key, ordered tabs and field groups, JSON pointer paths, fields, ranges, choices, defaults, legacy forms, and help. |
| `config` | Config version keys and import behavior. Review `ww/node_builder/config_file.c` and `config_lexical.c` for comment and variable rules. |
| `runtime` | Startup argument, log directory and filenames, dated file and line format, log levels, and the offline database and authenticated API protocol. |
| `ui.users` | User fields, limits, defaults, labels, hints, and activity displayed by the corresponding user integration. |

Core field kinds are `integer`, `boolean`, `text`, `string_list`, `choice`,
and `flags`. Choices carry their saved JSON `value` and display `label`. Flags
also carry explicit bit values so legacy masks can be decoded. Use
`legacy_values`, `aliases`, and `case` to describe accepted legacy choice
forms where applicable. The optional `invalid` message can explain a
field-specific check. Group `preserve_empty` retains an explicit empty object
where that object changes the core's behavior.

For a user integration, review the AuthenticationServer database reader and
management operations, then check the APIServer access checks, codec, and
client examples. Update the registered roles, setting keys, database
defaults, API listener types, and optional starter template and substitution
slots in `config`. The starter template should contain placeholders for
credentials generated by Wave. Wave keeps the template's top-level members,
defaults absent `config-version` and `core-minimum-version` to `1` and `0`,
and supplies the config name, credentials, port, and database paths.
If the release exposes `AuthenticationClient.settings.push-interval-ms`,
Wave supplies `500` when the starter template omits it. An explicit template
value takes precedence, including `0` to disable periodic reports.

An `auth-json-and-api-v1` starter can define
`config.users_starter.management_operations_slot`. It is a JSON pointer
into the starter template for the `operations` array of one `APIServer`
client grant. The grant names supported user-management operations, targets
a user database node in the template, and uses the generated client token and
config name slots. Selecting **Add API and
authentication database nodes** sets that array to the adapter's six
user-management operations in the new config. For older schematics that omit
the pointer, Wave identifies the grant from the generated token, config name
and database node. The checkbox is available when Wave can identify one
such grant unambiguously.

WaterWall 1.6.3 adds the independent `reset-user-traffic` and
`get-user-with-password` permissions. The APIServer form accepts them by
exact name. The Wave starter grants the six operations its adapter uses.

When a node enables `user_database` with `auth-json-and-api-v1`, define
`ui.users.fields.id` with key `id` and path `/id`, and
`ui.users.fields.password` with key `password`. These keys refer to the
adapter's canonical fields. The optional `group` control uses key `gid`
and path `/gid`. The optional `name`, `email`, `notes`, and `enabled`
controls use their role names as keys. The optional `network` control uses
key `wireguard-allowed-ips`. Each path in `access_fields` or `limit_groups`
must identify an editable numeric field accepted by the adapter. A release
without user integration can omit `ui.users`.

The Users roster projects the same summary fields from the saved and live
adapters. The optional Enable control governs the inline switch and the
editor. Account detail actions load the other schematic fields when the
operator opens Options. In Activity, the WaterWall 1.6.0 adapter combines the
`/stats/traffic/up` and `/stats/traffic/down` descriptors into one **Traffic
usage** reading. The `/stats/speed/up` and `/stats/speed/down` descriptors show
**Avg upload speed** and **Avg download speed** from fresh roster observations.
The estimates use changes in charged bytes over time. Delayed reports and
quota multipliers affect them. Saved speed fields are import-only and have no
measurement time, so Activity shows **Unavailable** when offline.
[Per-user rate proposal](waterwall-user-rates.md)

An editable numeric descriptor can omit either `minimum` or `maximum`.
The adapter supplies the missing endpoint from its inclusive range. An
explicit ID ranges from `1` through `UINT64_MAX`, while
`record-stat-interval-ms` ranges from `0` through `INT_MAX`. Other editable
unsigned integers, including the group ID, range from `0` through
`UINT64_MAX`. Explicit bounds can narrow these ranges. Leave the user ID
blank in the editor to let Wave assign one automatically. Wave starts at the
configured minimum and advances beyond the highest ID in that range. If the
editor displays GB, the next ID must also fit its whole-megabyte precision.
When the sequence reaches the maximum, an operator can enter a lower unused ID.
Live creates without list access use a random ID within the same bounds.

For a quota displayed with `"gigabytes": true`, specify the bounds in bytes.
The editor accepts three decimal places in GB, so the range must include
at least one multiple of 1,000,000 bytes. For example, a range of 500,000
to 2,500,000 bytes allows `0.001` and `0.002` GB. To accept exact byte
amounts, omit `gigabytes` and label the field in bytes.

Keep `schema_version` at `1` for files using the current format. Its runtime
adapters recognize `config-stdin` for startup, `dated-files` for logs, and
`auth-json-and-api-v1` or `none` for the user integration. Use an existing
adapter only when its protocol matches the release. A change to the protocol,
config structure, or a rule the current engine cannot express requires a Wave
adapter or format change before that release can use it.

## Validate and publish the release

1. Save `backend/schematics/waterwall-<version>.json` in the Wave project.
   The filename and declared release version must agree. The following
   commands validate the bundled file after building the backend.

   ```sh
   cmake --build --preset backend-release
   build/backend-release/wave-backend --check-schematic backend/schematics/waterwall-1.6.0.json
   ```

2. Test in an isolated Wave deployment with the matching WaterWall binary.
   Check the node catalog and graph ports. Exercise required fields, alias
   normalization, edge values, branch links, and preserved imported configs.
   Check that dropdowns and special value buttons mark the release's fixed
   defaults, that choosing a marked option writes the value to Settings JSON,
   and that clearing the field removes the override. Verify that synonymous
   choices appear once, their `?` hints list the aliases, and unrelated edits
   preserve imported alias spellings, including in nested fields and shortcuts.
   Open the core settings, configure and start a minimal chain, check log
   sources, and exercise the offline and live user views if supported. Include
   examples and fixtures from the exact tag and keep any compatibility tests
   with the corresponding Wave code.
3. Publish the reviewed file to `backend/schematics/` on the Wave GitHub
   repository's `main` branch. The file becomes discoverable by deployed Wave
   backends once it is on that branch. Keep the existing package filenames
   and hashes when publishing a correction to a schematic for an installed
   release. Wave reports a conflict if a published correction changes a
   selected or installed release's package descriptors.
4. In an isolated deployment, click **Check for updates** and confirm
   that the new release appears in **Target core version**. With the core stopped,
   select it and click **Change core version**. Verify the archive installation,
   selected release, and reloaded settings and config forms before starting
   the new core.

The backend caches each published file at
`waterwall_bin/<version>/waterwall-<version>.json` beside `wave-backend`.
It verifies the bytes against the Git blob ID from the directory listing and
validates the schematic's format and runtime protocols before publishing it
to the cache. Checks retain valid files already in the cache. A correction
with unchanged package descriptors can be picked up on backend startup or by
switching away from and back to that release.

The native Wave executable embeds the reviewed 1.6.0 schematic and seeds
its cache from that copy on a fresh installation. For a cached schematic with
the same release and source, Wave can also use its bundled dropdown defaults,
text shortcuts, and choice-alias groups when the matching node and field omit
them. Alias groups are inherited only when all their choices remain available.
Wave also uses the bundled release's legacy presentation annotations when an
older cached schematic omits them. Explicit cached metadata takes precedence,
except that primary listener and connector endpoint fields follow the
[current-field policy](#listener-and-connector-endpoint-fields) even when an old
cache marks them legacy. An empty `choice_aliases` object suppresses alias-group
inheritance. To provision
1.6.0 offline, put the executable with execute permission at
`waterwall_bin/1.6.0/Waterwall`. For another release, provide its reviewed
schematic and its executable together in `waterwall_bin/<version>/`.

For existing deployments, Wave imports missing schematics from
`waterwall_bin/schematics/` and `schematics/` beside the backend executable.
It imports the legacy `waterwall_bin/Waterwall` into the 1.6.0 directory.
Version-folder files take precedence and the legacy originals are preserved.
You can preselect a release by setting `waterwall_version` in `wave-db.json`
with the Wave backend stopped. If the property is absent, Wave loads 1.6.0
and saves that selection after validating its schematic on startup.

Refer to
[Panel Controls and versioning](building.md#panel-controls-and-versioning)
for lifecycle and deployment details.
