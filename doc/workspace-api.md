# Workspace snapshots and actions

See [authentication and workspace transport](authentication.md) for session
requirements and [account management](managing-users.md) for the UI.

## Snapshot fields

The workspace snapshot reports the Wave build version in `server.version`.
`server.checking_updates` stays true until both parts of a combined check finish.
The `server.panel` object reports `checking_updates` and an
`update_check_generation` that advances after each completed manual lookup.
It reports the display version of the latest known Wave tag in `latest_version`
and whether that tag is newer than the running version in `update_available`.
A failed check adds `update_check_error` and keeps the last known version. A
successful lookup with no tags removes `latest_version`.
The `server.core` object reports the selected WaterWall `version`, `state`,
`available_versions` from the local cache, its highest `latest_version`, and
whether it is newer than the selected version in `update_available`.
While a run is active, `run_revision` identifies the launched set of graphs.
An accepted `start_core` reply returns `result.run_revision`. An accepted
`restart_core` reply returns the expected replacement run revision. If its
deferred launch fails before creating the new run, the snapshot reports that
expected revision in `restart_failed_run_revision`. Snapshots report
`startup_status` for the actual run as `pending`, `succeeded`, `failed`, or `cancelled`.
The outcome persists until the next launch or core replacement. A core with no
launch yet reports `idle`.
It also reports `checking_updates` and any `update_check_error`. While Wave
installs another version, `update_target` identifies it. A failed update reports
`update_error`. The object also reports
any installer or process `error`, `configs`, and the `lifecycle` and `configs`
capability flags. Config registry rows in workspace snapshots expose the saved
JSON `name` as the visible label and a stable numeric `id`. For opaque storage
directories (or older directories with a differing JSON name), the snapshot
also exposes `storage_id`. The persisted registry's `name` is the immutable
storage key; the visible name is derived from the config file.

Workspace snapshots include a top-level `schematic_revision`. The first
snapshot on a connection and the first snapshot after a switch also carry
the decoded `schematic`. Requests that depend on the active WaterWall schematic
must include its current `schematic_revision`, even if the connection has
already received the schematic. Older clients can omit the revision while
Wave is on its initial bundled 1.6.0 selection before the first switch.
Selecting another release at startup also requires the revision. Requests
to enable, disable, or delete configs also require the current revision after
a workspace restore, which can reuse config IDs. Workspace actions use
the existing `request_id` and snapshot reply.
The opt-in Users roster stream uses separate messages. [Workspace roster protocol](authentication.md#workspace-roster-stream)
Checks, installs, and other operations that continue in the background
acknowledge receipt and report completion in later snapshots. Stop and restart
dialogs keep the spinner visible while WaterWall is changing state.
Installation and process outcomes appear in **Logs**.

When a reply includes `feedback_in_logs_only: true`, its message has been written
to Logs. The reply still carries `feedback` and any `result` data. Workspace
changes that time out or lose their connection add a browser-local log entry.
While a reply is pending, the controls block duplicate submissions. If the
connection closes, Server Status shows the last snapshot and offers to reconnect.

## Actions

| Action | Additional request fields |
| --- | --- |
| `check_updates` | None. Starts or joins checks for both Wave and WaterWall. |
| `install_core`, `start_core`, `stop_core`, `restart_core` | None |
| `check_panel_updates`, `check_core_updates` | None. Checks one project. |
| `update_core` | Cached WaterWall `version` to select |
| `apply_panel_port` | New `port`, an integer from 1 through 65535. Saving the currently bound automatic port makes it fixed and keeps existing connections open. A listener switch returns `port` and `base_path` in `result`. Snapshots report the active setting as `data.settings.panel_port`, with zero for an automatic port. |
| `apply_core_settings` | Overrides supported by the selected schematic as `settings`, up to 16 KiB |
| `apply_theme` | `theme` set to `default`, `light`, `classic`, `dark`, or `darker` |
| `apply_donation` | `answer` set to the string `no`, `1`, `3`, `5`, `10`, `15`, `30`, or `50_plus`. Older clients can still send `below_5` or `more_than_5`. The snapshot reports `answer`, `answered_at` (UTC), and `reminder_due` in `data.settings.donation`. `next_reminder_at` (UTC) is present when a donation reminder is scheduled and still upcoming. |
| `create_core_config` | `name` and optional boolean `add_auth_nodes`. Setting it to `true` provisions the starter chains with full scoped user management. Older clients can explicitly send `allow_live_user_management: false` to retain the template's original grants. |
| `get_core_config` | Config `id`. The result has `config`, `revision`, and `editable`, with the launched graph for an active config. `draft` is null or has its own `config`, `revision`, and `base_revision`. |
| `save_core_config` | Config `id`, edited `config` object, and last loaded `revision` |
| `save_core_config_draft` | Config `id`, edited `config`, the running or saved graph's `base_revision`, and the last draft `revision` (null to create). Returns the same result as `get_core_config`. |
| `discard_core_config_draft` | Config `id` and the current draft `revision` |
| `preflight_core_config_draft` | Config `id` and the current draft `revision`. The result reports `apply_mode` (`restart` for a live restart, `layout` for coordinates only on an active config, or `save` for an inactive config), `affected_configs`, `checks`, and a `token` when the plan can be applied. |
| `apply_core_config_draft` | Config `id` and the preflight `token` |
| `recover_core_config_draft` | Config `id` with recovery available |
| `set_core_config_enabled` | Config `id` and boolean `enabled` |
| `remove_core_config` | Config `id` |
| `get_config_users` | Offline scope, optional zero-based `page`, and optional `search` string |
| `get_config_user` | Offline scope and decimal string `user_id`. Returns the redacted editable account in `result.user`. Set `include_revision: true` for the opaque per-account `result.if_match` token. Boolean `include_password: true` adds `result.password` to the requesting administrator's reply. |
| `get_config_user_password` | Offline scope and decimal string `user_id`. Returns `result.password` to the requesting administrator. |
| `get_live_config_users` | `config_id`, AuthServer `node` name, and optional opaque `cursor` from the previous live page |
| `get_live_config_user_status` | Live scope. Returns the public database status. |
| `get_live_config_user` | Live scope and decimal string `user_id`. Returns a redacted `user`, `if_match` edit token, `accounting_time_ms` and `host_time_ms` samples. |
| `create_live_config_user` | Live scope, `user` object with an initial `password`, and a required canonical nonzero unsigned 64-bit decimal string in `user.id` or `user_id`. Both values must agree when both are supplied. |
| `edit_live_config_user` | Live scope, `user_id`, original `if_match`, and changed fields in `user` |
| `change_live_config_user_password` | Live scope, `user_id`, original `if_match`, and the new `password` |
| `create_config_user` | Offline scope, `user` object with `password` and optional decimal string `id`, and optional `page` or `roster: true` |
| `edit_config_user` | Offline scope, string `user_id`, changed fields in `user`, and optional `page` or `roster: true`. Set a numeric override to `null` to restore its default. |
| `set_config_users_enabled` | Offline scope, a `user_ids` array of 1–500 distinct nonzero decimal ID strings, and boolean `enabled`. The ordered `result.outcomes` array lists each `user_id` and its `outcome` of `applied`, `unchanged`, `missing`, or `too_large`. |
| `reset_config_user_traffic` | Current offline scope, decimal string `user_id`, and optional `page` or `roster: true`. Sets the saved charged upload and download counters to zero. |
| `delete_config_user` | Offline scope, string `user_id`, and optional `page` or `roster: true` |
| `user_stats_get_options` | `config_id` and AuthenticationServer `node` name. Returns saved form values, transport eligibility, any route error, and an opaque `options` revision. |
| `user_stats_set_options` | `config_id`, `node`, the last `options` revision as `previous_options`, and selected `enabled`, `base_path`, and integer `port`. On success, returns the current values and revision in the same format as `user_stats_get_options`. The outcome is recorded in the panel log. |
| `user_stats_copy_url` | `config_id`, `node`, and canonical decimal string `user_id`. Returns the private `url` in the requesting session's action reply. |
| `user_share_get_options` | `config_id` and AuthenticationServer `node` name. Returns `template` with `syntax` and a list of custom `variables` containing `name` and `value`, an opaque `options` revision, and `editable` with a `reason` if read-only. |
| `user_share_set_options` | `config_id`, `node`, the last `options` revision as `previous_options`, and the edited `template`. Returns the saved template and new revision. |

Config snapshots report `has_draft` when a persistent draft exists. During
apply and recovery, `server.core.draft_apply` reports the draft's config
`id`, the affected `config_ids`, the `state`, and any `error`. States
are `restarting`, `checking_startup`, `recovery_available`, and `recovering`.

Live scope consists of `config_id`, `node`, `source` set to `live`, and the
node's `run_id` from `users_access` on the config snapshot. The legacy paged
action remains available to existing clients.

Offline scope consists of `config_id`, `node`, `source` set to `offline`, and the
node's `run_id` from the current offline snapshot. The opaque scope includes the
generation of the node's assigned database. The browser tracks the opaque
`database_generation` across starts and stops and asks the operator to reopen
the account when the assignment changes. The reply to a stale request carries
the refreshed snapshot. Legacy paged account actions also accept just
`config_id` and `node` and use the current database mapping at dispatch.

For saved edits, send the original `if_match` from the account detail read.
Reset and delete also accept this token. A stale token returns `ok: false`
with `result.outcome` set to `conflict`. Older clients that omit the token
retain their original behavior. A batch applies only the requested enabled
flag to each current ID.

Single-account saved mutation replies with `roster: true` return the committed `user_id`
in place of a page. The roster stream delivers the resulting row change
independently of the action acknowledgement.
