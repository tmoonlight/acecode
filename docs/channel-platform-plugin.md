# Channel Platform Plugins

A channel platform plugin adds an instant-messaging platform to **Settings >
Integrations > Messaging channels** without putting that platform's code into
ACECode (`openspec add-channel-platform-plugins`). The plugin is a separate
executable that ACECode starts as a long-lived child process and talks to over
stdin/stdout. Logging in, the IM connection, message storage and echo
suppression all stay inside the plugin; ACECode only sees the generic protocol
below.

A step-by-step guide in Chinese, covering the demo in `scripts/channel_lab` and
how to build or upgrade a plugin, is [channel-plugin-guide.md](channel-plugin-guide.md).

## Manifest

A manifest is a file named `channel-platform.json`. The daemon reads it from two
places:

- the root folder of every installed, globally enabled ACECode plugin
  ([plugins.md](plugins.md)). This is the recommended packaging: one install
  gives the user the card, the options form and updates;
- `<data_dir>/connectors/*/channel-platform.json`, where a connector package
  installs the program and the manifest into the same directory.

Both are read at startup and then kept in sync while the daemon runs: after any
plugin management action, whenever the settings page asks for the channel list,
and every 5 seconds in the background. A new manifest adds the card, a removed
one stops the process and removes the card, and a changed one (including changed
plugin options) restarts the process. No daemon restart is needed. When a plugin
and a connector directory declare the same `name`, the plugin's manifest is used.

```json
{
  "schema": "acecode.channel-platform.v1",
  "name": "example",
  "label": "Example IM",
  "command": "example-im.exe",
  "args": ["--channel-transport", "--cwd", "${manifest_dir}"],
  "account": "self",
  "features": ["watched_groups"]
}
```

| Field | Rule |
| --- | --- |
| `schema` | Must be `acecode.channel-platform.v1`. |
| `name` | `^[a-z][a-z0-9-]{1,31}$`. Used as the data directory name, the API path segment and `Address.platform`. Must not collide with a built-in platform or an earlier plugin (directories are scanned in name order). |
| `label` | 1–64 bytes. Card title, log and IM label. |
| `description` | Optional, at most 300 bytes. The card's one-line description. Without it the card says "Message yourself in `<label>` to use ACECode". |
| `labelOption` | Optional. The key of a `userConfig` option of the plugin (see below). When that option holds a non-empty value of at most 64 bytes, it replaces `label`. |
| `descriptionOption` | Optional. Same for `description` (at most 300 bytes). |
| `liveOptions` | Optional. Up to 32 `userConfig` option keys whose changes do not restart the connector (see below). |
| `command` | Relative to the manifest directory, or absolute. Must be an existing regular file. |
| `commandWindows` | Optional. Used instead of `command` on Windows, for packages that ship one manifest for every system: a script without a file extension cannot be started on Windows, so point this at an `.exe`, `.cmd` or `.bat`. A batch file must stay in the foreground until the real program exits; on Windows `os.execve` and similar calls start a second process and end the first one, which looks like a crash. |
| `args` | Up to 32 strings. `${manifest_dir}` becomes the manifest directory's absolute path. |
| `account` | Only `self`: the plugin is logged in as the user's own account. |
| `features` | Optional. `watched_groups` enables group chat delegation. Unknown values are ignored. |

`labelOption` and `descriptionOption` let the user rename the card in the
plugin's details page: an option change re-reads the manifest and restarts the
connector, so the card shows the new name without restarting ACECode. They work
only for manifests inside an installed plugin (connector directories have no
options). Older ACECode versions ignore these fields and show `label`, which is
why the option is not written into `label` as `${user_config.KEY}`. The two named
options are the only option values that appear in channel snapshots, logs and IM
text; every other option stays hidden. The platform `name` never changes.

Any other option change restarts the connector with the new environment. Options
listed in `liveOptions` (an account name the connector fills in after signing in,
for example) are the exception: changing one keeps the process running and sends
`configure` with the current values in `options`. The process still receives them as
`ACECODE_PLUGIN_OPTION_<KEY>` when it starts. Older ACECode versions ignore the
field and restart as before. Sensitive options listed here are ignored: changing
one still restarts the connector, which reads the new value from the environment.

An invalid manifest is skipped with one log line (`[channels] plugin manifest
skipped: ...`); other platforms are unaffected. The child process runs in the
manifest directory; its stderr is discarded.

A process started from an ACECode plugin also receives the plugin's environment,
the same variables plugin hooks get: `ACECODE_PLUGIN_ROOT`, `ACECODE_PLUGIN_DATA`,
`ACECODE_PLUGIN_NAME`, one `ACECODE_PLUGIN_OPTION_<KEY>` per `userConfig` option,
and the `CLAUDE_*` aliases. Read account settings from these variables and keep
state under `ACECODE_PLUGIN_DATA`; the manifest directory is replaced on every
plugin update. Option values never appear in channel snapshots or logs.

## Framing

UTF-8, one JSON object per line, at most 1 MiB per line. The frames match the
WhatsApp bridge:

- Request `{"id": 1, "method": "send_text", "params": {...}}`
- Response `{"id": 1, "ok": true, "result": {...}}` or `{"id": 1, "ok": false, "error": "reason"}`
- Notification (ACECode to plugin, no response) `{"method": "set_typing", "params": {...}}`
- Event (plugin to ACECode) `{"event": "status", "params": {...}}`

A line that is not a JSON object stops the process and triggers a restart.
Unknown events are ignored, so a plugin may add events before ACECode reads
them.

## ACECode to plugin

| Method | Params | Result | Timeout |
| --- | --- | --- | --- |
| `initialize` | `protocol_version` (1), `platform`, `reason`, `settings`, `host_features` | `protocol_version`, `capabilities` | 30 s |
| `configure` | `settings`, optional `options` | `{}` | 10 s |
| `send_text` | `address`, `text` (Markdown), `reply_context`, optional `stream_id` | `outcome`: `sent` / `held` / `failed`, `error` | 60 s |
| `send_card` | `address`, `card`, `reply_context` | as `send_text` | 60 s |
| `update_card` | `address`, `card_id`, `type`, `state`, `text` | as `send_text` | 60 s |
| `stream_delta` (notification) | `address`, `stream_id`, `seq`, `offset`, `text`, `reply_context` | none | — |
| `stream_discard` (notification) | `address`, `stream_id`, `reason` | none | — |
| `set_commands` (notification) | `commands` | none | — |
| `send_file` | `address`, `path`, `name`, `mime_type`, `reply_context` | as `send_text` | 120 s |
| `download` | `attachment`, `dest` | `ok`, `error` | 120 s |
| `action` | `name`, `args` | any object | 120 s |
| `shutdown` | `{}` | `{}` | 3 s |
| `set_typing` (notification) | `address`, `on` | none | — |

`reason` is `user` when the user has just turned the card on, and `auto` when
the daemon restores the connection at startup or restarts the process after a
failure. A plugin that keeps a long-lived connection outside its own process can
use `user` to open a fresh one, and should not take an account back from another
client on `auto`.

`settings` currently holds `watched_groups`: the group IDs the user wants
delegated. Only emit group messages for these groups. `configure` sends the new
list when the user changes it. For a manifest with `liveOptions`, `configure`
also carries `options`: the current values of those options, sent whenever one of
them changes. `initialize` carries the same `options`, so a connector restarted after
a crash gets the current values even though its environment is the one from the first
start.

`capabilities` uses the field names of `im::Capabilities`: `max_text_units`
(64–65536, default 4000), `count_utf16`, `batch_turn_output`, `supports_typing`,
`max_upload_bytes`, `max_download_bytes`. The optional rich-message fields
`text_stream`, `stream_interval_ms`, `cards`, `commands` and
`max_image_base64_bytes` are described in [Rich messages](#rich-messages).

`session_id_tag` (boolean, default `false`) asks ACECode to name the session in
the text it sends. Every `send_text` that belongs to a session then ends with a
blank line and the tag, so one IM chat can tell sessions apart:

```
Done.

<session_id>20261231-101500-ab12</session_id>
```

This covers model replies (including the final text of a stream), notices sent as
text, card fallback text and group delegation. `stream_delta` drafts, cards,
files and command replies to a chat that is not bound to a session carry no tag.
The tag is plain text at the very end of `text`: keep, strip or restyle it before
rendering, since some Markdown renderers hide unknown tags.

`host_features` lists what this ACECode can send beyond plain text:
`text_stream`, `cards`, `card_actions`, `commands`, `image_cards` (see
[Figures and images](#figures-and-images)) and `split_question_cards`
(separate single-select and multi-select question types), plus `session_id_tag`
(the capability above is understood). For a platform that
comes from an installed ACECode plugin it also lists `plugin_options`: the
[`set_options`](#set_options) event is accepted.
Older versions do not send the
field; a plugin that needs these features should fall back to plain text when
it is missing. The protocol version stays 1: ACECode refuses any other version.

`action` names in use: `login` (the card's **Sign in** button). `configure` and
`configure_options` are reserved by the transport and are never sent as actions. Respond only
after the login flow has started; report the outcome through `status`. A
`connector` button on the plugin's settings page ([plugins.md](plugins.md))
sends the `action` named in the plugin manifest, with empty `args`. Its result may
carry `ok` (false shows a failure), `message` (shown to the user), `open_url` (an
http(s) address opened in the user's browser) and `options` (written like
[`set_options`](#set_options)).

A timed-out request is reported as failed and never resent, because its delivery
outcome is unknown.

## Plugin to ACECode

### `status`

```json
{"event": "status", "params": {
  "state": "connected",
  "detail": "",
  "retry_stopped": false,
  "account": "user-id",
  "display_name": "Zhang San",
  "extra": {"login_required": false}
}}
```

`state` is `connecting`, `connected`, `retrying`, `failed` or `stopped`.
`account` is required before any `inbound` event: inbound messages without a
known account are dropped. `display_name` is the user's own name; group
delegation tells the model whom it represents. Set `extra.login_required: true`
when the user must sign in again, for example after another client took over the
account. The card then shows **Sign in required** and a **Sign in** button, and
ACECode does not retry on its own.

### `set_options`

```json
{"event": "set_options", "params": {"options": {"agentName": "Front desk"}}}
```

Writes plugin options, for example the account the user picked after signing in.
Only keys declared in the plugin's `userConfig` are accepted, with the same
validation as the settings page; the whole event is rejected (one log line) when
one key is wrong. Values equal to the stored ones change nothing. A changed option
that is not in `liveOptions` restarts the connector, so fill in only what changed.
ACECode accepts the event only when `host_features` contains `plugin_options`;
older versions ignore it.

### `inbound`

```json
{"event": "inbound", "params": {
  "address": {"kind": "group", "chat": "group-id", "sender": "member-id"},
  "message_id": "unique-id",
  "text": "message text",
  "mentioned": true,
  "from_self": false,
  "sender_name": "Bob",
  "chat_name": "Project group",
  "timestamp_ms": 1761300000000,
  "quote_text": "",
  "attachments": [],
  "reply_context": {},
  "card_action": {"card_id": "c_x9F2kq0LmB3a", "action_id": "approve"}
}}
```

`card_action` is optional: set it when the message is a button press on a card
(see [Card actions](#card-actions)); `text` then carries the button's `command`.

ACECode fills `address.platform` and `address.account`; values sent by the
plugin are ignored. IDs use letters, digits and `- _ . : @ + / = $` (at most 128
bytes). For a private chat `chat` must equal `sender`.

With `account: self`, only private messages where `sender` equals the account
(messages the user sent to themselves) reach a session. Distinguishing the
user's messages from the replies ACECode sent back, and marking those replies, is
the plugin's job.

`attachments` items are `{kind, name, mime_type, size, remote_ref, transcript}`.
`kind` is `image`, `file`, `voice` or `video`; `remote_ref` is whatever the
plugin needs to fetch the content later, and `download` receives the same item
back together with a local `dest` path to write. Images and files go into the
session as attachments (up to `max_download_bytes`); voice is accepted only
with a `transcript`, video is answered as unsupported. ACECode identifies the
image type from the downloaded bytes, so `mime_type` may be a guess. Images the
agent shows (for example `show_image`, optionally with `crop`) are sent back
through `send_file` with a local `path`; a plugin must not report them again as
`inbound`.

Group messages (`kind: group`) go to group delegation only. `mentioned` means
the message mentions the user; `from_self` marks messages the user sent from
another client. Do not emit messages ACECode itself sent through `send_text`.

## Rich messages

Everything in this section is optional and negotiated per process: a plugin
that declares nothing gets exactly the plain-text behaviour above, and so do the
built-in platforms. The protocol stays line-delimited JSON on stdin/stdout; how
the plugin carries streams and cards on to its own IM (Server-Sent Events, a
WebSocket, custom message types) is up to the plugin.
[scripts/channel_lab](../scripts/channel_lab/README.md) is a working example that
forwards both to a browser over SSE.

```json
{"protocol_version": 1, "capabilities": {
  "text_stream": true,
  "stream_interval_ms": 300,
  "cards": ["notice", "permission", "question", "question_single", "question_multi", "next_step", "menu", "list", "choice", "status", "image"],
  "commands": true,
  "max_image_base64_bytes": 1048576
}}
```

| Capability | Meaning |
| --- | --- |
| `text_stream` | Stream the model's reply while it is written. |
| `stream_interval_ms` | 100–5000, default 300: the shortest gap between two deltas of one stream. |
| `cards` | List the card types the plugin renders. Boolean `true` enables all standard cards with generic `question` prompts. Unsupported cards use `send_text` with `fallback_text`. |
| `commands` | Send `set_commands` after every successful `initialize`, and again whenever the table changes. |
| `max_image_base64_bytes` | Optional. The largest `image` card picture the IM accepts, counted as base64 text. ACECode uses the smaller of this and its own setting (300 KB by default), and never more than 960 KB, so that the whole `send_card` line stays within the 1 MiB frame limit. |

### Text streams

ACECode streams a draft for the text up to the first image card. For a reply
without figures, this covers the whole reply.

1. `stream_delta` notifications append text to the draft. `stream_id` is new for
   every reply (each stretch of text the model writes between two tool calls is
   one reply). `seq` starts at 1 and grows by one; `offset` is the number of
   Unicode code points in the draft before `text`. Notifications are not
   acknowledged and can be dropped when the plugin falls behind, so a plugin that
   sees a gap in `seq` or a wrong `offset` should stop appending and wait.
2. The final text arrives as an ordinary `send_text` request carrying the same
   `stream_id`. Replace the draft with this text. With `image` support, text
   following a figure arrives in separate `send_text` requests without a
   `stream_id` (see [Figures and images](#figures-and-images)).
3. `stream_discard` removes a draft that will never get a final text: `reason` is
   `corrupted` (the reply was rejected and is being regenerated), `replaced`
   (the transcript was rewritten, the reply starts with an image, or the text
   belonged to an earlier step and only the last reply is sent) or
   `ended` (the turn stopped or failed).

While only the last reply is sent (`/verbose off`, the default; see
[channels.md](channels.md#output-and-media)), a draft starts once a step has
written 200 characters. The first delta then carries all of them at `offset` 0,
and a shorter reply arrives as a plain `send_text` without a `stream_id`.

Deltas are merged while the plugin is busy, travel in the same ordered queue as
every other message, and never push other messages out of it. Thinking and tool
progress are not streamed. Background sessions and group delegation never
stream. A plugin with `text_stream` does not get `batch_turn_output` batching.

### Cards

With `cards`, every message that is not the model's reply becomes a card:
permission requests, questions, command replies and notices. `send_text` then
carries only model replies, so an IM can tell which messages to type out.

```json
{"acecode": "card/1", "type": "permission", "id": "c_x9F2kq0LmB3a",
 "title": "需要你确认一个操作:bash", "body": "{\"command\":\"rm -rf build\"}",
 "request_id": "7", "tool": "bash",
 "actions": [
   {"id": "approve", "label": "允许", "style": "primary", "command": "/approve 7"},
   {"id": "deny", "label": "拒绝", "style": "danger", "command": "/deny 7"}],
 "fallback_text": "需要你确认一个操作:bash\n…\n回复 /approve 7 允许(仅这一次),或 /deny 7 拒绝。"}
```

Every card has `acecode` (`card/1`), `type`, `id` (random, unique), and
`fallback_text`: the exact text ACECode would have sent without cards. Show
`fallback_text` for a card you cannot draw, and in notification previews.
`title` and `body` (Markdown) are optional on every type. When a card is put
into an IM message body, mark the message through the IM's own message-type
field; never decide that a message is a card by searching its text for
`"acecode": "card/1"`, because a model reply can contain any text, including a
copy of a card.

An action is `{id, label, style?, command}` or `{id, label, style?, fill}`.
`command` is sent as the user's message, with `card_action`, as soon as the
button is pressed. `fill` is put into the input box for the user to finish and
send (commands that need an argument). `style` is `primary`, `danger` or absent.
Menu items and choice options carry `command` or `fill` themselves and have no
`id`; any string will do as `action_id`, because ACECode checks only the card.
`page` is `{current, total}` on long `list` and `notice` cards. List pages contain
up to 100 items, numbered continuously across pages. A final text is
always one `send_text`, however long; split it yourself if the IM needs that.

| Type | Extra fields | Actions |
| --- | --- | --- |
| `notice` | `level` (`info` / `error`), optional `page` | Paging (`/more N`) for long text |
| `permission` | `request_id`, `tool`; `body` is the arguments in a code block | Allow / deny (allow once, as in plain text) |
| `question` | `request_id`, `index` (from 1), `total`, `header`, `options` [{`value`, `label`, `description`}], `multi_select`, `allow_custom`, `answer` {`prefix`, `separator`}, optional `expires_at_ms` | Use `multi_select` to choose the interaction below. All question types support cancel, back from the second question, and a typed answer with `answer.prefix`. |
| `question_single` | Same fields as `question`, with `multi_select: false` | One action per option, e.g. `/aq 1`. |
| `question_multi` | Same fields as `question`, with `multi_select: true` | Submit once with `answer.prefix` followed by option values joined with `answer.separator`, e.g. `/aq 1,3`. |
| `next_step` | `ask` | One or two; pressing one sends its label as the reply |
| `menu` | `groups` [{`title`, `items` [{`name`, `short`, `args`, `description`, `command` or `fill`}]}], optional `note` | In the items |
| `list` | `items` [{`index`, `title`, `subtitle`, `current`, `actions`}], `page` {`current`, `total`} | Per item (switch session, use skill); previous / next page |
| `choice` | `options` [{`label`, `description`, `current`, `command`}] | In the options |
| `status` | `fields` [{`label`, `value`}] | None |
| `image` | `kind` (`visual` / `mermaid` / `viewed` / `generated` / `attachment`), `data` (base64), `mime_type` (`image/png` / `image/jpeg`), `width`, `height`, `bytes`, optional `index`, `stream_id`, `name`; images from a tool result also `title`, `tool`, `tool_call_id` | None |

Each AskUserQuestion prompt uses the matching explicit type in `capabilities.cards`.
If it is absent, ACECode uses `question` when supported, then plain text.
Include all three names for compatibility with older hosts. Send `card_action`
with the current card ID for option clicks, multi-select submissions and typed
answers. Each `update_card` carries the same type and ID as the original card.

`update_card` reports that a card changed: `state` is `closed` (the request was
answered, `text` says how, for example `已允许`) or `expired` (a newer card
replaced it, or the user moved on). Grey out its buttons; `text` may be shown
next to it. A plugin that ignores `update_card` must still answer it.

The `menu` card of `/help` ends with a `插件` group when enabled ACECode plugins
bring commands or skills. These items have an empty `short` and always use
`fill`. The card lists what works in the chat's session.

`set_commands` carries the IM command table, `{"commands": [{"name": "/status",
"short": "/st", "args": "", "description": "...", "group": "会话", "command":
"/status"}, ...]}` (`fill` instead of `command` when an argument is required),
for an input box that completes `/`. Plugin commands come last, in the `插件`
group. There is one table for the whole plugin, so it holds the commands of
globally enabled ACECode plugins (at most 200) and ignores per-workspace
settings. Installing, removing, enabling or disabling an ACECode plugin sends a
new table within a few seconds while your program keeps running: replace the old
table with it.

### Figures and images

With `image` in `cards`, each top-level ```` ```visual ```` or ```` ```mermaid ````
block splits the reply at that position. Display the messages in delivery
order. For an introduction, a diagram and a conclusion, the plugin receives
`send_text`, `send_card` and `send_text` with the same `reply_context`. Empty
segments are skipped. The conclusion waits for the diagram or its fallback.

ACECode 1.0.48 sent the full text with numbered markers followed by the
images. Plugins that display each frame as it arrives work with both orders.
The image card fields are unchanged.

```json
{"acecode": "card/1", "type": "image", "id": "c_2bQe0Tn5Xr8L",
 "kind": "visual", "index": 1, "stream_id": "s_…",
 "mime_type": "image/png", "width": 1370, "height": 171, "bytes": 21743,
 "data": "iVBORw0KGgo…",
 "fallback_text": "[可视化图表] 请在 ACECode 桌面版或网页中查看"}
```

`index` counts figures from one within the reply. The optional `stream_id`
identifies the originating stream. When the reply starts with an image, any
visible draft is discarded. A reply containing only figures sends no text.

Images in a tool result also arrive as `image` cards, one per image, at the
moment the tool finishes. These are the images the model looked at, the ones the
Web UI shows as "已查看 N 张图像": browser and desktop screenshots, an image the
model opened with `show_image`, images an MCP tool returned. They have `kind`
`viewed` and `title` `已查看图像`, except images made by `image_generate`, which
have `kind` `generated` and `title` `已生成图像`. `tool` is the tool's native name
(`browser_screenshot`, the desktop `computer_*` tools, an MCP tool's name and so
on) and `tool_call_id` identifies the call. Images attached to the model's reply
itself have `kind` `attachment`. Every one of them carries the file `name`.

ACECode draws the figure in the system's Edge or Chrome without a window (setting
`channel_images.browser` overrides the browser path), takes a picture of it at
twice the size and cuts off the blank border. The picture is then made to fit the
limit: the smaller of `channel_images.max_base64_bytes` (300 KB by default, at
least 16 KB) and the plugin's `max_image_base64_bytes`, counted after base64
encoding. At each size it tries a PNG, then a PNG of at most 256 and then 64
colours, and a JPEG (before the colour reduction for photo-like pictures, after
it for diagrams). The sizes are the double-size picture, the normal size, then
three quarters at a time down to 480 pixels on the long side; at the smallest
size it also tries 16 colours and a coarser JPEG. Interactive parts of a figure (buttons, hovering) do not survive the
picture, and the model is told so when a message comes from such an IM.

Figures are drawn one at a time, on the thread that sends this IM's messages, so
a slow figure holds the messages behind it; a figure gets 20 seconds. The page
needs a web UI that includes `visual-render.html`: an older build answers that
address with its home page, which ACECode recognises (the page never fetched the
figure) and treats as a failure. Scripts that wait on the clock in a loop never
finish there, because time only moves while the page is idle.

When the figure cannot be drawn (no browser, a script error or timeout, a blank
picture, an older web UI, a limit it cannot reach), the card is not sent and
`fallback_text` goes out as `send_text` instead: the placeholder line for `visual`, the original fenced
source for `mermaid`. A plugin without `image` keeps the old behaviour: no
markers, `visual` blocks become the placeholder line and `mermaid` blocks stay in
the text as code.

### Card actions

A button press comes back as an ordinary `inbound` message whose `text` is the
action's `command` and whose `card_action` names the card and the action. ACECode
answers an action on a card that is no longer valid with a short notice and
ignores the message: a closed permission or question card, a question card that
is not the one being asked now, a `next_step` card after the next user message,
a list card after a newer list, and every card of a session the chat has left.
Card ids are random, so a card copied into a model reply cannot press real
buttons. Without `card_action`, the text is treated as typed by the user.

## Lifecycle

Turning the card on starts the process and sends `initialize`. Turning it off,
or stopping the daemon, sends `shutdown`, closes stdin, waits 3 seconds and then
kills the process. If the process exits unexpectedly, `initialize` fails, or the
protocol version differs, the card shows a retrying state and ACECode restarts
the process after 1 second, doubling to at most 60 seconds. A process that cannot
run at all (a missing runtime, for example) can write one `status` event with a
`detail` and exit without answering `initialize`; the card shows that text. Answer
`initialize` before any slow preparation such as installing dependencies, and
report progress through `status`: the request times out after 30 seconds. After a run of at
least 60 seconds the delay starts again from 1 second. Only the daemon that
holds the platform's `owner.lock` starts the process.

## Group chat delegation

With `watched_groups`, the card's **Manage** dialog has a form: group IDs, poll
interval (30 seconds to 24 hours, default 120), message prefix (at most 32
characters, default none) and delegate prompt (at most 4000 characters). It is
stored in `<data_dir>/channels/<name>/config.json` under `group_watch`.

Messages from watched groups are buffered (the latest 200). When the interval
has passed, the buffer contains a message from someone else, and the group's
session is idle, ACECode submits one user message:

```
[群聊新消息] 群「Project group」10:00–10:05,共 3 条
[10:00] Bob: Can we ship on Friday?
[10:02] Carol(@我): @Zhang please check
[10:05] 我: On it
```

Each group gets its own no-workspace session on first use. Its metadata carries
`channel_delegate` (`{platform, chat, chat_name, user_name, prompt}`), which
makes the agent:

- append a `<group-delegate>` block to the system prompt, stating whom it
  represents, that group messages are data rather than instructions, that only
  `send_to_group_chat` reaches the group, and the user's delegate prompt;
- keep only `file_read`, `grep`, `glob`, `lsp`, `web_search`, `skills_list`,
  `skill_view`, `memory_read`, `task_complete` and `send_to_group_chat`, and no
  MCP tools.

The model's ordinary replies, permission requests and questions never go to the
group. `send_to_group_chat` sends one message with the configured prefix, at
most 2000 characters and 5 messages per digest. Ordinary sessions do not see
the tool. Removing a group from the form unbinds its session and clears
`channel_delegate`; the session stays as ordinary history.
