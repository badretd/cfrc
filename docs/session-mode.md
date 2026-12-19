# Session mode

Session mode turns `cfrc` into a local practice tracker. A session watches a source
file while the user solves a Codeforces problem, records every edit, links the
local activity to the Codeforces submissions made during that time, and produces a
timeline, statistics, and optional code snapshots for later review.

The design is local-first, consistent with the rest of `cfrc`: all tracking data
lives in the existing SQLite cache (`cfrc.db`), and Codeforces is only queried for
submissions/rating data that is already part of the cache model.

## Goals

- Track **all meaningful file activity** during a practice session without losing
  edits to editor save timing.
- Correlate local editing activity with **Codeforces submissions and verdicts**.
- Show an informative **activity timeline** with edit intensity, idle gaps,
  submissions, and snapshot markers.
- Let the user choose how much data to keep after a session:
  - everything (activity + all snapshots),
  - activity + snapshots only around submissions,
  - activity data only (no code contents),
  - delete the session entirely.
- Allow browsing and comparing **code snapshots** after the session.
- Support **multi-problem sessions** (one long sitting with several problem
  segments) and **freestyle sessions** (watch a file/directory first, detect and
  split problems afterward).
- Work in both CLI and TUI, with script-friendly `--json` output.
- Keep the implementation cross-platform enough to match the existing Linux and
  Windows build targets.

## Non-goals (v0.2)

- Cloud sync or sharing sessions.
- Editor extensions.
- Automated code grading or plagiarism checks.
- Full filesystem event monitoring with native APIs in the first MVP (polling is
  enough; the watcher interface leaves room for native backends later).

---

## 1. Core concepts

The model has three nested levels:

```
Session (a practice sitting, e.g. 2 hours, one or many problems, or freestyle)
  └── Segment (one problem attempt inside the session)
        └── Tracked file(s) (the source file(s) edited for that problem)
```

Events and snapshots belong to a **session** and reference a **file**; they are
attributed to a **segment** when the file-to-problem mapping is known. This is the
key design decision that makes multi-problem sessions and freestyle mode possible:
re-splitting or re-assigning a file after the fact only updates segment/file
mappings, never the recorded event history.

### Session (container)

A practice sitting. It can be:

- `problem` — explicit single problem (`session start 1873E --file main.cpp`),
- `multi` — explicit multiple problems (`--map 1873E=./e.cpp --map 1874B=./b.cpp`),
- `freestyle` — watch a file or directory without declaring problems up front;
  problems are detected/split at stop (or later).

| Field | Meaning |
|---|---|
| `id` | Short unique ID, e.g. `s-20261219-103500-a1b2` |
| `handle` | Codeforces handle owning the session |
| `mode` | `problem`, `multi`, or `freestyle` |
| `label` | Optional whole-session label, e.g. `Saturday contest prep` |
| `started_at`, `ended_at` | Unix timestamps (seconds) |
| `status` | `active`, `completed`, `interrupted` |
| `retention` | `all`, `submissions`, `activity`, or `delete` |
| `watcher_pid`, `heartbeat_at` | Liveness information for the background watcher |
| `active_seconds`, `idle_seconds` | Time accounting for the whole sitting |
| `note` | Optional free-form note |

A long multi-problem session is saved as **one session container** with several
segments inside it. That preserves the total sitting timeline and stats, while
per-problem views and aggregates are derived from segments. No physical splitting
is required; export/duplicate as separate sessions can be added later.

### Segment (problem attempt)

A problem-scoped slice inside a session. A session can contain multiple segments,
including multiple attempts at the same problem (e.g. WA attempt then a rewrite).

| Field | Meaning |
|---|---|
| `id` | Integer ID, unique within the session |
| `session_id` | Owning session |
| `contest_id`, `problem_index` | Target problem, nullable for unknown/freeform segments |
| `problem_name`, `problem_rating`, `tags` | Catalog metadata snapshot when known |
| `label` | Free-form label when no problem is assigned, or user override |
| `started_at`, `ended_at` | Bounds of activity for this segment |
| `source` | How the problem was determined: `explicit`, `filename`, `url`, `submission`, `inferred`, `manual`, `freeform` |
| `confidence` | `high`, `medium`, `low` (auto-detection certainty) |
| `confirmed` | Whether the user accepted the mapping |
| `status` | `solved`, `unsolved`, `unknown` (derived after sync or set manually) |

### Tracked file

A source file watched during a session. One segment may own several files (e.g.,
solution + reusable header); one session may own many files.

| Field | Meaning |
|---|---|
| `id` | Integer ID |
| `session_id` | Owning session |
| `segment_id` | Owning segment, nullable until resolved (freestyle) |
| `path` | Absolute path |
| `language` | Inferred from extension (e.g. `cpp`, `py`, `rs`) |
| `first_seen`, `last_seen` | Unix timestamps |
| `initial_hash`, `final_hash` | Content hashes |
| `start_bytes`, `end_bytes`, `end_lines` | Size metadata |
| `active` | Whether the watcher is still tracking this file |

### Activity event

Every observed change or lifecycle event is an append-only event in the session log.

Event kinds:

- `session_start`, `session_end`, `segment_detected`, `segment_assigned`
- `change` — file content changed (debounced)
- `save` — editor write detected with no content change (optional)
- `idle_start`, `idle_end`
- `snapshot` — a full snapshot was stored
- `submission` — a Codeforces submission was linked
- `verdict` — verdict/time update for a linked submission
- `note`

A `change` event stores:

- timestamp,
- `file_id` (and `segment_id` if already resolved),
- byte/line/character deltas,
- added/removed line counts,
- optional compact unified diff (enabled by `store_patches`),
- resulting byte size and line count.

This lets the activity timeline and "what changed between submissions" metrics work
even when snapshot contents are pruned, and lets segments be re-assigned later.

### Snapshot

A full copy of one tracked file at a point in time.

| Field | Meaning |
|---|---|
| `id` | Sequential snapshot ID |
| `session_id`, `segment_id`, `file_id` | Ownership/reference |
| `ts` | Unix timestamp |
| `trigger` | `start`, `manual`, `save`, `interval`, `submission`, `end` |
| `label` | Optional label, e.g. `before submit` |
| `hash` | Content hash for deduplication |
| `size_bytes`, `lines` | Size metadata |
| `content` | UTF-8 file content, stored as SQLite BLOB (nullable after pruning) |
| `submission_id` | Linked Codeforces submission, when applicable |

Snapshots with identical content as the previous snapshot for the same file are not
stored again; a marker event can still be appended if the user requested a manual
snapshot.

### Submission link

Maps a session/segment to Codeforces submissions for the same handle and problem
whose creation time falls inside the relevant window (with configurable grace).

| Field | Meaning |
|---|---|
| `session_id`, `submission_id` | Composite key |
| `segment_id` | Segment matched by problem + time, nullable if ambiguous |
| `verdict`, `creation_time_seconds` | Cached copy from Codeforces |
| `sync_grace_seconds` | Matching tolerance applied at sync time |

### Freestyle detection metadata

Freestyle sessions store detection proposals on segments (`source`, `confidence`,
`confirmed`). Unconfirmed segments can be listed, edited, merged, or deleted in a
split preview before finalizing or in the TUI later. The raw session data (events,
snapshots, files) is recorded the same way as in explicit sessions.

---

## 2. Storage schema

New tables in the existing `cfrc.db`:

```sql
CREATE TABLE IF NOT EXISTS sessions (
    id             TEXT PRIMARY KEY,
    handle         TEXT NOT NULL,
    mode           TEXT NOT NULL DEFAULT 'problem', -- problem | multi | freestyle
    label          TEXT,
    started_at     INTEGER NOT NULL,
    ended_at       INTEGER,
    status         TEXT NOT NULL DEFAULT 'active',
    retention      TEXT NOT NULL DEFAULT 'all',
    note           TEXT,
    watcher_pid    INTEGER,
    heartbeat_at   INTEGER,
    active_seconds INTEGER DEFAULT 0,
    idle_seconds   INTEGER DEFAULT 0
);

CREATE TABLE IF NOT EXISTS session_segments (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    contest_id     INTEGER,
    problem_index  TEXT,
    problem_name   TEXT,
    problem_rating INTEGER,
    problem_tags   TEXT,          -- JSON array, optional
    label          TEXT,
    started_at     INTEGER NOT NULL,
    ended_at       INTEGER,
    source         TEXT NOT NULL DEFAULT 'explicit',
    confidence     TEXT NOT NULL DEFAULT 'high', -- high | medium | low
    confirmed      INTEGER NOT NULL DEFAULT 1,
    status         TEXT NOT NULL DEFAULT 'unknown'
);
CREATE INDEX IF NOT EXISTS idx_session_segments_session
    ON session_segments(session_id, started_at);

CREATE TABLE IF NOT EXISTS session_files (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    segment_id     INTEGER REFERENCES session_segments(id) ON DELETE SET NULL,
    path           TEXT NOT NULL,
    language       TEXT,
    first_seen     INTEGER NOT NULL,
    last_seen      INTEGER NOT NULL,
    initial_hash   TEXT,
    final_hash     TEXT,
    start_bytes    INTEGER DEFAULT 0,
    end_bytes      INTEGER DEFAULT 0,
    end_lines      INTEGER DEFAULT 0,
    active         INTEGER NOT NULL DEFAULT 1,
    UNIQUE(session_id, path)
);
CREATE INDEX IF NOT EXISTS idx_session_files_segment
    ON session_files(segment_id);

-- A file can belong to several segments over disjoint time ranges
-- (e.g. a single scratch file reused for multiple problems).
CREATE TABLE IF NOT EXISTS session_segment_files (
    segment_id     INTEGER NOT NULL REFERENCES session_segments(id) ON DELETE CASCADE,
    file_id        INTEGER NOT NULL REFERENCES session_files(id) ON DELETE CASCADE,
    start_ts       INTEGER,
    end_ts         INTEGER,
    PRIMARY KEY (segment_id, file_id)
);

CREATE TABLE IF NOT EXISTS session_events (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    segment_id     INTEGER REFERENCES session_segments(id) ON DELETE SET NULL,
    file_id        INTEGER REFERENCES session_files(id) ON DELETE SET NULL,
    file_path      TEXT,
    ts             INTEGER NOT NULL,
    kind           TEXT NOT NULL,
    added_lines    INTEGER DEFAULT 0,
    removed_lines  INTEGER DEFAULT 0,
    added_chars    INTEGER DEFAULT 0,
    removed_chars  INTEGER DEFAULT 0,
    bytes          INTEGER DEFAULT 0,
    lines          INTEGER DEFAULT 0,
    patch          TEXT,
    snapshot_id    INTEGER,
    submission_id  INTEGER,
    meta           TEXT
);
CREATE INDEX IF NOT EXISTS idx_session_events_session_ts
    ON session_events(session_id, ts);
CREATE INDEX IF NOT EXISTS idx_session_events_file_ts
    ON session_events(file_id, ts);

CREATE TABLE IF NOT EXISTS session_snapshots (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    segment_id     INTEGER REFERENCES session_segments(id) ON DELETE SET NULL,
    file_id        INTEGER REFERENCES session_files(id) ON DELETE CASCADE,
    ts             INTEGER NOT NULL,
    trigger        TEXT NOT NULL,
    label          TEXT,
    hash           TEXT NOT NULL,
    size_bytes     INTEGER NOT NULL,
    lines          INTEGER NOT NULL,
    content        BLOB,
    submission_id  INTEGER
);
CREATE INDEX IF NOT EXISTS idx_session_snapshots_file_ts
    ON session_snapshots(file_id, ts);

CREATE TABLE IF NOT EXISTS session_submissions (
    session_id     TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    submission_id  INTEGER NOT NULL,
    segment_id     INTEGER REFERENCES session_segments(id) ON DELETE SET NULL,
    verdict        TEXT NOT NULL,
    creation_time_seconds INTEGER NOT NULL,
    source         TEXT NOT NULL DEFAULT 'sync',
    PRIMARY KEY (session_id, submission_id)
);
```

Notes:

- Each session also has an implicit/default segment even in single-problem mode, so
  all code paths handle segments uniformly.
- Snapshot content is plain UTF-8 for v0.2. Deduplication by hash avoids duplicate
  storage. Compression can be added later without schema changes.
- Existing `clear_all_cache()` and `delete_user_data()` should also clear session
  tables for the relevant handle so `cfrc data ...` remains consistent.
- Events keep a redundant `file_path` alongside `file_id` for resilience if a file
  is removed from tracking; `ON DELETE SET NULL` preserves history.

---

## 3. Tracking engine

### File watcher

Use a platform-independent polling watcher for the MVP:

- poll interval: `session.poll_interval_ms` (default `500` ms),
- the watcher holds a set of tracked files (explicit list, or discovered from a
  freestyle directory scan),
- on each tick stat each tracked path, and if `mtime`/size changed read the file,
  compute a content hash, and diff against the previous known content for that
  file,
- detect external saves, paste, formatter rewrites, creates, and deletes,
- ignore editor temp files unless the temporary path is the watched file itself,
- reject binary files (NUL bytes) with a clear error,
- cap tracked file size (`session.max_file_bytes`, default 2 MiB) to avoid
  accidentally watching a huge generated file,
- cap tracked files per session (`session.max_tracked_files`, default 200).

A `FileWatcher` interface abstracts "watch path and emit changes" so native
backends (inotify / FSEvents / ReadDirectoryChangesW) can be added later.

### Debouncing vs. completeness

Editors often write files in bursts. To avoid one event per single keystroke while
still preserving all content states:

- coalesce changes that occur within `session.change_debounce_ms` (default 300 ms)
  into one `change` event with a combined diff,
- compute diffs line-based using a simple LCS algorithm (Myers optional later);
  track added/removed lines and characters,
- if a change is much larger than the recent average (e.g., > 200 lines added in
  one event), tag it in `meta` as a likely paste/bulk rewrite for later stats.

Because polling can miss intermediate states that are overwritten before the next
poll, snapshots still record the full content at each trigger. This limitation is
documented; native watchers can improve granularity later.

### Snapshot triggers

A snapshot is attempted when any of these happen:

| Trigger | Default behavior |
|---|---|
| `start` | Always snapshot initial file content (or mark file missing if not created yet) |
| `manual` | User runs `--snapshot` equivalent or TUI hotkey |
| `save` | Content changed and the write looks like an editor save (debounced change settles); configurable |
| `interval` | Content changed since last snapshot and `snapshot_interval_minutes` elapsed (default 5 min) |
| `submission` | At sync time, keep the nearest snapshot at or before each linked submission and optionally one after the verdict |
| `end` | Always snapshot final content before finalizing |

Limits:

- `session.max_snapshots` per session (default `100`): when exceeded, skip
  interval snapshots first, then oldest non-submission/non-manual snapshots; never
  drop the start/end snapshot or snapshots needed by the chosen retention mode.
- `session.max_snapshot_bytes` (default 1 MiB) and `max_file_bytes` prevent
  runaway storage. If a snapshot exceeds the cap, store metadata only and warn.

### Watcher process lifecycle

`cfrc session start` must return control to the shell so the user can edit code.
Two supported modes:

1. **Background watcher (default)**
   - `session start` creates the session row and spawns an internal detached
     command such as `cfrc session __watch --session <id>`.
   - The watcher writes a heartbeat every few seconds and exits on stop request.
   - `session stop` marks the stop request, waits briefly for the watcher to
     finalize, and finalizes itself if the watcher already died.
   - On Unix, detach with a new session/process group; on Windows, use detached
     process creation. If process spawn fails, fall back to foreground mode with
     a clear message.
2. **Foreground watcher**
   - `session start --foreground` runs the watcher in the current terminal until
     Ctrl+C / `session stop`.
   - TUI uses the background watcher so closing the TUI does not stop tracking.

Stale-session recovery:

- If a session is `active` but the watcher PID is gone or heartbeat is older than
  `session.watcher_timeout_seconds` (default 30 s), the next `session status/list`
  marks it `interrupted` and offers/auto-finalizes with an end snapshot if the
  file still exists.
- `session recover <id>` can resume tracking an interrupted session.
- Optional `session.idle_auto_stop_minutes` (default `0` = disabled) stops a session
  after long inactivity to avoid overnight sessions.

### Time accounting

- An edit within `session.idle_threshold_seconds` (default 120 s) of the previous
  activity counts as active time; larger gaps split active and idle intervals.
- `active_seconds` is the sum of active intervals; `idle_seconds` is the remaining
  wall-clock duration.
- Snapshot/submission events alone do not create active time.

---

## 4. Multi-problem and freestyle sessions

### Explicit multi-problem sessions

```bash
cfrc session start --map 1873E=./e.cpp --map 1874B=./b.cpp
cfrc session start 1873E=./e.cpp 1874B=./b.cpp
cfrc session start 1873E 1874B --dir ./solutions   # auto-resolve 1873E.* / 1874B.*
```

- Every problem/file mapping creates a segment. Repeated mappings for the same
  problem add files to the same segment (e.g. `--map 1873E=./a.cpp
  --map 1873E=./hdr.hpp`).
- While a session is active, `cfrc session add <id> --problem 1875C --file ./c.cpp`
  attaches another segment/file without restarting tracking.
- Segment start/end bounds are derived from the first/last event on its files,
  not the whole session wall clock, so per-problem active time is meaningful.
- Submission sync matches each segment's problem. If the same problem has
  multiple segments, submissions are assigned to the chronologically nearest
  preceding segment; ambiguous cases remain unassigned and can be fixed with
  `session assign`.
- The long sitting is still one `sessions` row with child segments; `session show`
  displays the overall timeline plus a per-segment breakdown, and `session show
  --segments` focuses on one segment. Per-segment retention pruning can be added
  later on top of the same model.

### Freestyle sessions

```bash
cfrc session freestyle --dir . --ext cpp,py,rs
cfrc session freestyle --file ./scratch.cpp
cfrc session freestyle --dir ./solutions --recursive --dry-run
```

`freestyle` watches one file or a directory (non-recursive by default) and defers
problem attribution until stop/sync. Safety and scope rules:

- `--dry-run` prints the files that would be tracked and exits.
- Only text source files with allowed extensions are tracked by default
  (`cpp`, `cc`, `cxx`, `c`, `h`, `hpp`, `py`, `rs`, `java`, `go`, `kt`, ...;
  configurable with `--ext`).
- Always ignore `.git`, build/output directories, hidden/cache directories,
  binary files, and files over `max_file_bytes`.
- `--recursive` is opt-in; default scans the given directory non-recursively.
- An ephemeral file discovery event is logged for newly created matching files.

#### Detection pipeline (ordered)

Each candidate assignment records `source`, `confidence`, and a human-readable
reason. Proposals are pure domain logic and can be re-run at any time.

1. **Explicit** (`source=explicit`, high) — user passed `--map`/`--file` or ran
   `session assign`.
2. **File header reference** (`source=url`, high) — a Codeforces URL or problem ID
   comment in the first ~4 KiB of the file
   (`codeforces.com/contest/1873/problem/E`, `problemset/problem/1873/E`,
   `// CF 1873E`).
3. **Filename / path pattern** (`source=filename`, medium alone, high combined with
   a matching submission) — patterns such as `1873E.cpp`, `1873_E.py`,
   `1873-E.cpp`, `1873/E.cpp`, `1873/e.cpp`. Require the file stem/folder to
   match the pattern; avoid matching arbitrary numbers, and prefer catalog-valid
   contests/problems when the catalog is available.
4. **Submission correlation** (`source=submission`, medium) — after syncing
   submissions in the session window, associate unassigned files with a matching
   problem when the file was actively edited shortly before a submission of that
   problem. If exactly one problem and one active file match, propose/auto-assign;
   if several files or problems are plausible, leave the proposal unconfirmed.
5. **Sequential scratchpad split** (`source=inferred`, low) — when the same file
   is edited for multiple problems, cluster events into disjoint time windows using
   idle gaps (`idle_threshold_seconds`), submission timestamps, and content
   resets/large rewrites. The same file can belong to multiple segments over
   different time ranges (`session_segment_files.start_ts/end_ts`). Always require
   confirmation; never auto-confirm low-confidence splits.

Auto-confirm policy: only `high` confidence assignments are confirmed
automatically (configurable `freestyle_auto_confirm = "high" | "none"`). Medium and
low proposals remain pending until the user confirms them. Unresolved activity is
kept as a freeform/unknown segment — raw events are never discarded.

#### Stop / split flow

On `session stop` (or `session split <id>` later), sync submissions, run the
detection pipeline, and show a split preview:

```
Session s-20261219-103500-a1b2  (freestyle, 1h 05m)
Detected 3 segments:
  #1  1873E  main.cpp     10:35-10:58  solved (OK 10:57)   filename+submission  high
  #2  1874B  b.cpp        11:02-11:24  unsolved (2 WA)    filename             medium
  #3  ?      scratch.cpp  11:25-11:40  unknown            inferred             low

Keep one session with these segments? [y/N]
# then: confirm/edit assignments, or run `session split <id> --interactive`
```

- `session split <id>` re-runs detection on a completed session and prints/updates
  proposed segments without deleting events.
- `session assign <id> --file ./b.cpp --problem 1874B` (optionally
  `--segment N`, `--from/--to` for a time range) binds a file or time slice to a
  problem/label.
- `session merge <id> --segments 2,3` combines segments; `session unassign` clears
  a wrong binding; TUI provides the same review UI.
- Saving retention applies to the whole session container by default; per-segment
  modes can be added later because events/snapshots are already segment-tagged.

#### Risks and mitigations

- **Accidental capture**: dry-run, extension filters, ignore lists, file limits,
  explicit path display in `session status`, and easy session deletion.
- **False positives**: confidence labels, never delete raw data on re-split,
  manual assignment available forever.
- **One scratch file for many problems**: handled as tentative time slices needing
  confirmation; no silent splitting.
- **Many files / CPU**: polling cost grows with file count; default non-recursive
  and file cap, native watcher backend later.

---

## 5. Syncing with Codeforces submissions

Trigger points:

- automatically on `session stop` (config `session.auto_sync_on_stop = true`),
- manually via `cfrc session sync <id>`,
- when refreshing in TUI while a session is open,
- optionally periodic during a running session (`session.auto_sync_interval_seconds`,
  default `0` = disabled to avoid API pressure).

Matching rules:

- use cached `user.status` via the existing sync service (`sync_codeforces_data`),
- match submissions for the session handle where:
  - `contest_id` and `problem_index` match a session segment's problem (in
    freestyle mode, matching a submission can also create/propose a segment), and
  - `creation_time_seconds` is within the segment/session window
    `[started_at - grace, ended_at + grace]` (default grace 120 s),
- insert or update `session_submissions` idempotently; status changes are not
  expected after fetch, but re-sync can add late submissions,
- emit `submission`/`verdict` events at the submission timestamp for the timeline,
- for each matched submission, attempt a `submission`-trigger snapshot association:
  choose the latest snapshot with `ts <= submission_creation_time` as
  "nearest before submit"; if none exists, use the first snapshot after it and
  label accordingly. The snapshot keeps its original content; the association is
  recorded via `submission_id` and a marker event.

If the session has no problem attached, matching is by handle + time window; if
more than one problem has submissions in the window, the session prompt/CLI
reports the candidates and asks for `--problem`.

Derived metrics after sync:

- number of submissions and verdict sequence,
- time to first submission and time to first `OK`,
- time between submissions,
- whether the session ended solved,
- edits/lines changed between consecutive submissions (from events),
- "final stretch": edits in the last 5 minutes before `OK`.

---

## 6. Retention / saving options

At stop time (or later with `session save`), the user chooses what to keep:

| Mode | Events / timeline | Snapshots | Links / stats |
|---|---|---|---|
| `all` | keep | keep all snapshots (including full content) | keep |
| `submissions` | keep | keep only snapshots linked to submissions (nearest-before + nearest-after per submission, plus optional start/end markers metadata); delete other snapshot contents | keep |
| `activity` | keep | delete all snapshot contents; keep snapshot metadata markers only (or drop snapshots entirely) | keep |
| `delete` | delete session, events, snapshots, links | delete | delete |

Rules:

- `session stop --retention <mode>` (config default `session.default_retention = "all"`).
- `session save <id> --mode all|submissions|activity` can downgrade later. It
  cannot restore already-pruned content; upgrading from `activity` to `all` keeps
  whatever snapshots remain.
- Privilege/selection for `submissions` mode: if a submission has no nearby
  snapshot, keep the closest one and note it; do not silently keep everything.
- `session delete <id>` prompts in interactive terminals, supports `--force` in
  scripts, and removes all rows via cascade plus the session entry from history.
- `session delete --all` or `cfrc data delete-sessions` for bulk cleanup.
- Storage overview: `cfrc session storage` (or part of `data status`) reports
  session counts and snapshot bytes, and `session prune --older-than N --mode ...`
  can bulk-downgrade old sessions (future polish).

---

## 7. CLI interface

```bash
# Start a session for a problem and watch a file (background watcher by default)
cfrc session start 1873E --file ./main.cpp
cfrc session start 1873/E --file ./a.py --label "first attempt"
cfrc session start --file ./scratch.cpp --label "freeform practice"   # optional problem

# Multi-problem session (one long sitting, multiple problem segments)
cfrc session start --map 1873E=./e.cpp --map 1874B=./b.cpp
cfrc session start 1873E 1874B --dir ./solutions
cfrc session add s-20261219-103500-a1b2 --problem 1875C --file ./c.cpp

# Freestyle session: watch file/directory, detect/split problems later
cfrc session freestyle --dir . --ext cpp,py,rs
cfrc session freestyle --file ./scratch.cpp
cfrc session freestyle --dir ./solutions --recursive --dry-run

# Foreground watcher (Ctrl+C to stop and finalize)
cfrc session start 1873E --file ./main.cpp --foreground

# Current session / history
cfrc session status
cfrc session list
cfrc session list --json --limit 20

# Stop, sync submissions, summary + timeline graph
cfrc session stop
cfrc session stop --retention submissions
cfrc session stop --retention activity
cfrc session stop --retention delete
cfrc session stop --no-sync

# Post-session tools
cfrc session show s-20261219-103500-a1b2
cfrc session show s-20261219-103500-a1b2 --segments
cfrc session show s-20261219-103500-a1b2 --json
cfrc session show s-20261219-103500-a1b2 --last 15
cfrc session show s-20261219-103500-a1b2 --ascii

cfrc session sync s-20261219-103500-a1b2
cfrc session save s-20261219-103500-a1b2 --mode submissions
cfrc session delete s-20261219-103500-a1b2 --force

# Snapshots
cfrc session snapshots s-20261219-103500-a1b2
cfrc session snapshot s-20261219-103500-a1b2 --latest
cfrc session snapshot s-20261219-103500-a1b2 --at 103500
cfrc session snapshot s-20261219-103500-a1b2 --latest --diff   # diff vs previous snapshot

# Notes / export / comparison
cfrc session segments s-20261219-103500-a1b2
cfrc session split s-20261219-103500-a1b2 --auto
cfrc session split s-20261219-103500-a1b2 --interactive
cfrc session assign s-20261219-103500-a1b2 --file ./b.cpp --problem 1874B
cfrc session merge s-20261219-103500-a1b2 --segments 2,3
cfrc session unassign s-20261219-103500-a1b2 --file ./scratch.cpp

cfrc session note s-20261219-103500-a1b2 "binary search overflow bug"
cfrc session export s-20261219-103500-a1b2 --format md --output report.md
cfrc session export s-20261219-103500-a1b2 --format json
cfrc session compare <id1> <id2>
```

Common behavior:

- global `--json` works for all read commands,
- `--no-color` respected; `--ascii` uses ASCII chart mode like `rating`,
- interactive delete/retention prompts only on a TTY; non-TTY requires explicit
  flags or defaults with a warning,
- errors are actionable: missing file, binary file, watcher not running, stale
  session, no submissions found.

### `session show` output sketch

```
Session s-20261219-103500-a1b2   1873E  (1800)  main.cpp
Started 10:35  ·  Ended 11:12  ·  Duration 37m  ·  Active 28m  ·  Idle 9m
Status completed  ·  Solved  ·  Submissions 3  ·  First AC 34m
Kept: snapshots (submissions mode)  ·  Snapshots 4  ·  Size 18 KB

Activity (edits / minute, submissions marked)
 10:35 ┤▁▁▂▃▅█▇▅▂▂▁▁▁▂▃▂▁▁▁▁▁▁▂▄▆▇▅▃▂▁▁▁▁
       │                    ▲WA      ▲WA   ▲OK
 11:12 ┤▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁▁
       10:35                              11:12

Submissions
  10:52  WA    00:17 after start   2 edits before submit
  11:03  WA    00:28 after start   1 edit  before submit
  11:09  OK    00:34 after start   3 edits before submit
Snapshots
  10:35  start       42 lines   ~1.2 KB
  10:52  submission  58 lines   ~1.8 KB  (before WA)
  11:09  submission  64 lines   ~2.1 KB  (before OK)
  11:12  end         64 lines   ~2.1 KB
```

---

## 8. Graphs and visualization

Reuse the Braille/ASCII chart approach from `src/ui/chart.cpp` with a new session
chart renderer.

Data model for charts (pure function in `domain/session`):

```cpp
struct SessionBucket {
    std::int64_t start_time;
    int edits = 0;
    int added_lines = 0;
    int removed_lines = 0;
    int changed_chars = 0;
    bool idle = false;
};

struct SessionTimeline {
    std::vector<SessionBucket> buckets;
    std::vector<SessionMarker> submissions; // ts, verdict, id
    std::vector<SessionMarker> snapshots;   // ts, trigger, id
    std::vector<IdleSpan> idle_spans;
};
```

Bucket size is selected automatically: 10 s for short sessions, 30 s / 1 min for
medium, 5 min / 15 min for long sessions, with a `--bucket` override.

Metrics that can be plotted:

- edit count per bucket (default),
- lines added/removed per bucket,
- characters changed per bucket,
- cumulative lines / file size,
- optionally a "submission distance" lane.

Rendering:

- CLI: Unicode Braille by default, `--ascii` fallback, colored submission markers
  (green `OK`, red for WA/RE/TLE, yellow for others; disabled with `--no-color`).
- TUI: live sparkline in Session tab (updates as watcher writes events), marker
  lane, snapshot list, and summary panel.
- `--json` exposes raw buckets, markers, idle spans, and stats rather than
  rendered text.

Replay/watch snapshots:

- `session snapshots <id>` lists snapshots with time, trigger, lines, size,
  linked submission/verdict.
- `session snapshot <id> --latest` prints content with line numbers.
- `--diff` shows unified diff against the previous snapshot; `--diff <n>` against
  a specific snapshot.
- TUI snapshot viewer: select snapshot with `↑/↓`, view content with line numbers,
  toggle diff mode, jump to snapshot nearest a submission, `[`/`]` for
  previous/next.
- Optional `session replay <id>` steps through snapshots with a configurable
  delay (future polish; not required for MVP).

---

## 9. TUI integration

Add a seventh tab, **Session** (`kTuiTabSession`), keeping Settings as the last
tab (renumber hotkeys in help/README accordingly):

- Live status when active: problem, file, elapsed/active time, edit count,
  sparkline, submission markers.
- When inactive: recent sessions list with duration, verdict/solved badge,
  retention badge, quick actions.
- Multi-problem/freestyle sessions show a segment panel: per-problem row with
  problem/label, time range, solved badge, confidence/source marker; selecting a
  segment filters the chart and file/snapshot lists. Unconfirmed segments show a
  review action (assign/merge/unassign), matching CLI `session split`/`assign`.
- Keys inside Session tab:
  - `s` / `Enter` start or stop session (with file path prompt when starting),
  - `p` pause/resume? (optional; not needed for MVP; stop covers it),
  - `t` is reserved for global tag visibility, so use `a` for snapshot list / etc.
    Final key map must avoid existing global keys (`q`, `r`, `t`, `?`, `1..7`,
    `Tab`, arrows, `/`, `f`, `o`, `s`, `k/e/h/i`).
  - Proposed mapping: `n` new session, `x` stop session, `v` view snapshots,
    `d` diff, `m` change retention/save mode, `D` delete session, `n`/note.
- Starting from Problems/Recommendations tab: add a hotkey (e.g. `g`) to start a
  session for the selected problem with a file path prompt (defaulting to
  `session.last_file` or `./<contest><index>.<ext>`).
- On stopping a TUI session, show a retention chooser modal:
  `All snapshots` / `Submission snapshots` / `Activity only` / `Delete session` /
  `Cancel`.
- TUI reads session events from SQLite; background watcher writes them
  concurrently using short transactions (WAL mode if not already enabled).

---

## 10. Configuration

New `[session]` section in `config.toml`:

```toml
[session]
poll_interval_ms = 500
change_debounce_ms = 300
snapshot_on_save = true
snapshot_interval_minutes = 5
max_snapshots = 100
max_file_bytes = 2097152
max_snapshot_bytes = 1048576
idle_threshold_seconds = 120
idle_auto_stop_minutes = 0
sync_grace_seconds = 120
auto_sync_on_stop = true
auto_sync_interval_seconds = 0
store_patches = true
default_retention = "all"
last_file = ""
max_tracked_files = 200
freestyle_recursive = false
freestyle_extensions = ["cpp", "cc", "cxx", "c", "h", "hpp", "py", "rs", "java", "go", "kt"]
freestyle_auto_confirm = "high"   # none | high
```

- Validated in `ConfigManager::validate` (positive ranges, enum values).
- CLI flags override config per command:
  `--snapshot-interval`, `--retention`, `--no-sync`, `--grace`, etc.
- `cfrc config show` / `config validate` include the new section.
- Existing legacy behavior is unchanged because defaults are permissive and the
  `[session]` table is optional.

---

## 11. Architecture and module plan

New files, following the existing layered structure:

- `include/cfrc/domain/session.hpp`, `src/domain/session.cpp`
  - session/segment/file models, retention enum, diff stats, idle/active time
    calculation, timeline bucketing, summary metrics, chart data preparation.
- `include/cfrc/domain/session_detect.hpp`, `src/domain/session_detect.cpp`
  - pure freestyle heuristics: filename/path patterns, header URL/comment parser,
    submission correlation, scratchpad time-window splitting, confidence scoring.
- `include/cfrc/infra/file_watcher.hpp`, `src/infra/file_watcher.cpp`
  - polling watcher for explicit file sets/directories, ignore/extension rules,
    hash/diff helpers, binary/size detection.
- `include/cfrc/services/session_service.hpp`, `src/services/session_service.cpp`
  - start/stop/watch/finalize, spawn/wait for background watcher, heartbeat/stale
    recovery, submission sync, retention pruning, snapshot queries, export.
- `src/infra/database.cpp` / `include/cfrc/infra/database.hpp`
  - session tables, CRUD, indexes, cascading delete, migration.
- `include/cfrc/ui/session_chart.hpp` / `src/ui/session_chart.cpp`
  - timeline chart rendering in Braille/ASCII.
- `src/ui/session_commands.cpp` — CLI subcommands (`session ...`).
- `src/ui/tui.cpp` — Session tab (later split into screen module as planned).
- `src/ui/data_commands.cpp` — include session data in status/delete/clear.
- `src/ui/config_commands.cpp` / `src/infra/config.cpp` — `[session]` config.
- `src/ui/format.*` — redaction/format helpers used by session output.

Domain logic must stay pure and unit-testable with injected clocks and paths;
services own filesystem/DB/network orchestration.

---

## 12. Additional feature ideas (brainstorm)

Nice-to-have ideas, ranked roughly by value/effort:

1. **Session-linked feedback** — after a session, mark the problem
   `too_easy` / `too_hard` / `interested` / `skip` directly, feeding the existing
   recommendation feedback loop.
2. **Cross-session comparison** — `session compare <id1> <id2>`: compare time to
   solve, submission count, total edits, churn, snapshot timeline for repeat
   attempts on the same problem.
3. **Aggregate practice stats** — `cfrc stats sessions`: total practice time,
   daily/weekly heatmap, solve rate, average time-to-AC, most practiced tags,
   session streaks (can share infrastructure with the recommendation profile).
4. **Export reports** — Markdown/HTML summary with embedded ASCII/SVG timeline
   and snapshot diffs for personal notes or sharing (with a privacy warning).
5. **Paste / bulk-rewrite detection** — tag large edit jumps so users can see
   whether a solve came from typing or pasting.
6. **Live submission status** — optional background sync during a session
   (respect API rate limits) so the TUI timeline updates live with verdicts.
7. **Problem detection from file** — parse a Codeforces URL/comment in the file
   header to auto-fill the problem, or infer from filename (`1873E.cpp`).
8. **Multi-file grouping** — group several files under one segment (solution +
   header) and remember file patterns; the base schema already supports multiple
   files per segment.
9. **Session folders / tags / notes** — organize sessions by custom labels
   (e.g. `#dp`, `#contest`, `#upsolve`) and search them; attach notes per
   session or per snapshot.
10. **Offline/freeform sessions** — already possible without a problem ID; add
    custom problem labels and optional manual verdicts.
11. **Global storage budget** — `session.max_storage_mb` with automatic pruning
    prompt or oldest-first downgrade; cleanup suggestions in `data status`.
12. **Native file watchers** — inotify/FSEvents/Windows API backend behind the
    `FileWatcher` interface for finer granularity and lower CPU.
13. **Snapshot compression** — zlib/zstd compression for snapshot BLOBs and
    reconstructed diffs if snapshots grow large.
14. **Editor/status integration** — a `cfrc session status --porcelain` line for
    shell prompts/tmux status, and optional editor extension hooks.
15. **Pause/resume and idle auto-stop** — pause tracking during breaks; auto-stop
    after long idle periods to keep active time meaningful.
16. **Session replay** — terminal/TUI playback of code evolution with timing
    controls; snapshot viewer is the prerequisite.
17. **Recommendation integration** — use actual session/solve history as implicit
    feedback (e.g. session confirmed a recommendation was solved, or abandoned
    after N minutes), improving the existing recommendation loop.
18. **Undo-safe watcher** — detect editor atomic saves, backups and temp files so
    they do not create spurious events.

---

## 13. Testing plan

Unit tests (pure domain):

- line diff stats (adds/removes), character/line counts,
- active/idle time accounting boundaries,
- timeline bucketing selection and aggregation,
- summary metrics (time to first AC, edits between submissions),
- retention pruning rules (which snapshots survive in each mode),
- freestyle detection: filename/path regex cases, header URL parsing, ambiguous
  patterns, submission correlation, scratchpad time-window splitting, confidence
  and auto-confirm policy,
- segment assignment/reassignment (assign, merge, unassign, time ranges) and
  per-segment timeline/summary aggregation,
- tag redaction in session notes/reasons where applicable.

Infrastructure/service tests:

- polling watcher detects create/modify/delete/paste and ignores binary/large
  files, with a temporary directory and injected clock/poll loop,
- snapshot triggers: start, save, interval, manual, end, dedup by hash, max limits,
- database CRUD, cascade delete, session history queries,
- submission matching with mock Codeforces server: time window/grace, problem
  filtering, idempotent re-sync, late submissions,
- watcher stale/heartbeat recovery,
- retention modes via CLI (`start`/`stop`/`save`/`delete`), JSON output,
- chart renderer smoke tests for empty/short/long sessions and ASCII mode,
- TUI model tests for session list/filter and snapshot selection (no terminal).

Manual/integration checks:

- run foreground watcher against a temp file edited with an editor and a script,
- start background watcher, edit, stop, verify events + snapshot + sync via mock,
- delete session and verify no rows/files remain,
- verify existing commands (`recommend`, `rating`, `sync`, `data`) still work
  with session tables present.

---

## 14. Implementation phases

**Phase 1 — foundation (MVP core)**
- `[session]` config section.
- DB schema with sessions, segments, files, events, snapshots, submissions
  (segments modeled from day one even though CLI is single-problem).
- Domain session models, diff stats, time accounting, summary metrics.
- Polling `FileWatcher` and foreground watcher loop for one explicit
  problem/file.
- CLI: `session start <problem> --file <path> --foreground`, `session stop`,
  `session status`, `session list`.
- Basic events + start/manual/end snapshots.

**Phase 2 — background watcher, multi-problem, sync, retention**
- Background watcher spawn/heartbeat/stale recovery.
- Explicit multi-problem mapping (`--map`, `problem=file`, `--dir` resolution,
  `session add`) and per-segment activity bounds/statistics.
- Submission sync + per-segment matching + snapshot association.
- Retention modes (`all`, `submissions`, `activity`, `delete`) and `session save`.
- CLI: `session show` with overall + per-segment summary and timeline chart,
  `session sync`, `session snapshots`, `session snapshot --latest/--diff`, JSON.

**Phase 3 — TUI and review experience**
- Session tab with live timeline, submission markers, segment panel, snapshot
  list/viewer/diff.
- Start session hotkey from Problems/Recommendations, file path prompt.
- Stop retention chooser modal; segment review UI.
- Session history view and delete confirmation.

**Phase 4 — freestyle mode and extras**
- Directory/file freestyle watcher with dry-run and extension/ignore rules.
- Detection pipeline (filename/path, header URL/comment, submission correlation,
  scratchpad time-window split) and split preview (`session split`, `assign`,
  `merge`, `unassign`; TUI review modal).
- Export Markdown/JSON, compare sessions, aggregate session stats, notes/tags,
  live sync option, session-linked feedback, storage budget, native watcher
  backend, compression, replay.

## 15. Open decisions before implementation

1. **Multi-problem and freestyle scope**: proposed yes — model segments/files in
   the schema from day one, ship explicit multi-problem in Phase 2 and freestyle
   detection/splitting in Phase 4. Confirm.
2. **Multi-problem syntax**: support both `--map <problem>=<file>` (repeatable)
   and positional `problem=file` pairs, plus `problem... --dir` filename
   auto-resolution. Confirm.
3. **Freestyle watch scope**: default to an explicit `--dir` (current directory
   when omitted), non-recursive, source extensions only, ignore `.git`/build/cache;
   `--recursive` opt-in and `--dry-run` preview. Confirm.
4. **Auto-confirm policy**: auto-confirm only high-confidence detections
   (explicit, URL/comment, or filename + matching submission); medium/low stay
   proposed until user review, and unknown activity is kept as freeform. Confirm.
5. **Long multiproblem saving**: one session container with segments (no forced
   physical split); per-segment retention can come later. Confirm.
6. **Background vs foreground default**: background watcher as the default for
   CLI, with `--foreground` fallback. Confirm.
7. **Default retention**: `all` (keep everything) vs `activity` (privacy/storage
   friendlier). Proposed default: `all`, with config override.
8. **Snapshot cadence**: save-trigger + 5-minute interval + submission/end/manual
   snapshots. Confirm defaults.
9. **Storage limits**: 1 MiB snapshots, 2 MiB files, 200 tracked files, 100
   snapshots/session.
10. **Submission sync**: on stop/manual/TUI refresh by default; live periodic
    sync opt-in to avoid API pressure.
11. **TUI tab numbering**: add Session as tab 7 so existing hotkeys 1–6 stay valid;
    review new per-tab hotkeys against existing bindings.

Once these are agreed, implementation can start with Phase 1 and the schema can
be added alongside existing database initialization without breaking existing
users' caches.
