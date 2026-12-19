# cfrc

`cfrc` is a local-first Codeforces companion for the terminal. It tracks your rating history, caches the problem catalog and submissions in SQLite, recommends practice problems based on your history, and provides an interactive TUI so you only need the browser to read statements and submit solutions.

## Features

- Codeforces handle initialization with rating and timezone detection
- Rating history graph and contest table
- SQLite cache for problems, tags, submissions, feedback, recommendation history, and sessions
- Session mode: background/foreground tracking, multi-problem and freestyle sessions, auto-detection/splitting, submission sync, timeline charts, snapshots, retention modes, exports and comparisons
- Personalized problem recommendations:
  - topic skill estimation
  - difficulty learning zone
  - weak-topic and exploration scoring
  - diversity-aware ranking
  - feedback-aware adaptation
- Terminal UI with:
  - Dashboard
  - Rating graph and contest browser
  - Recommendations with explanations and browser actions
  - Problem catalog search and filters
  - Submission history and weak-topic summary
  - Settings/preferences editor
- Script-friendly JSON output
- Local data management commands

## Requirements

- C++20 compiler
- CMake 3.20+
- SQLite3 development files
- Git and internet access for the first CMake configure (FetchContent dependencies)

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Run the CLI:

```bash
./build/cfrc --help
```

Optional install (set the install prefix during configure so bundled dependencies are installed consistently):

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build
cmake --install build
```

## Quick start

```bash
cfrc init -u <codeforces-handle>
cfrc sync
cfrc recommend --explain
cfrc tui
```

## Common commands

```bash
# Rating history
cfrc rating
cfrc rating --last 15
cfrc rating --table
cfrc rating --ascii

# Sync cached data (also links cached submissions to all sessions)
cfrc sync
cfrc sync --force

# Recommendations
cfrc recommend
cfrc recommend -n 10 --explain
cfrc recommend --min-rating 1200 --max-rating 1800
cfrc recommend --tags dp,graphs
cfrc recommend --exclude-tags geometry
cfrc --hide-tags recommend
cfrc --json recommend

# Feedback
cfrc feedback list
cfrc feedback set 1873E skip
cfrc feedback set 1873E too_easy
cfrc feedback set 1873E too_hard
cfrc feedback set 1873E interested
cfrc feedback clear 1873E
cfrc feedback clear --all

# Preferences
cfrc preferences show
cfrc preferences set default_limit 15
cfrc preferences set target_solve_probability 0.45
cfrc preferences set include_tags "dp, graphs"
cfrc preferences set hide_tags true
cfrc preferences reset

# Config
cfrc config path
cfrc config show
cfrc config validate

# Sessions (background watcher by default; use --foreground to block)
cfrc session start 1873E --file ./main.cpp
cfrc session freestyle --dir ./solutions --dry-run
cfrc session freestyle --dir ./solutions --recursive
cfrc session freestyle --file ./scratch.cpp
cfrc session start --map 1873E=./e.cpp --map 1874B=./b.cpp
cfrc session start 1873E 1874B --dir ./solutions
cfrc session add <session-id> --problem 1875C --file ./c.cpp

# One file for many problems: add/switch the active problem segment
cfrc session start 1873E --file ./scratch.cpp
cfrc session add <session-id> --problem 1874B --file ./scratch.cpp
cfrc session switch <session-id> 1875C --file ./scratch.cpp
cfrc session status
cfrc session snapshot <session-id> --latest
cfrc session snapshot <session-id> --latest --diff
cfrc session stop --retention submissions
cfrc session sync <session-id>
cfrc session show <session-id> --segments
cfrc session snapshots <session-id>
cfrc session segments <session-id>
cfrc session split <session-id> --auto
cfrc session assign <session-id> --file ./b.cpp --problem 1874B
cfrc session unassign <session-id> --file ./b.cpp
cfrc session merge <session-id> --segments 2,3
cfrc session save <session-id> --mode activity
cfrc session note <session-id> "binary search overflow bug"
cfrc session feedback <session-id> too_easy
cfrc session export <session-id> --format md --output report.md
cfrc session compare <session-id> <other-session-id>
cfrc session storage
cfrc session prune --older-than 30 --mode activity --force
cfrc session delete <session-id> --force
cfrc session list

# Data management
cfrc data status
cfrc data reset-recommendations
cfrc data delete-feedback
cfrc data delete-submissions
cfrc data delete-user
cfrc data clear-cache

# TUI
cfrc tui
cfrc tui --refresh
```

## TUI keys

| Key | Action |
| --- | --- |
| `Tab` / `Shift+Tab` / `←` `→` | Switch tabs |
| `1`..`7` | Jump to tab |
| `↑` `↓` | Select rows |
| `r` | Refresh rating, data, recommendations, catalog, and session links |
| `t` | Show/hide problem tags (persisted to config) |
| `?` | Help overlay |
| `o` / `s` | Open problem / submit page in browser |
| `k` / `e` / `h` / `i` | Recommendations: skip / too easy / too hard / interested |
| `/` | Problems: search by name, ID, or tag |
| `f` | Problems/Submissions: cycle filter |
| `g` | Problems/Recommendations: start a tracked session for the selected problem |
| `x` | Session: stop active session and choose retention mode |
| `v` / `Enter` | Session: review selected history session or view selected snapshot |
| `d` | Session: diff selected snapshot against the previous snapshot of that file |
| `e` | Session: review segments (confirm / unassign / switch) |
| `w` | Session: switch shared file to the next segment while active |
| `m` / `D` | Session: change saved retention mode / delete session (with confirmation) |
| `[` `]` | Snapshot viewer: previous/next snapshot |
| `Esc` | Close viewer / leave review / cancel edit |
| `e` / `Enter` | Settings: edit selected preference |
| `q` | Quit |

## Configuration

Config lives at:

- `$XDG_CONFIG_HOME/cfrc/config.toml`
- `~/.config/cfrc/config.toml`
- `%APPDATA%/cfrc/config.toml` on Windows
- overridden by `-c/--config` or `CFRC_CONFIG`

Example:

```toml
[api]
url = "https://codeforces.com"
timeout_seconds = 15
retries = 3

[user]
handle = "tourist"
timezone = "Europe/London"
rating = 3408

[session]
poll_interval_ms = 500
snapshot_on_save = true
snapshot_interval_minutes = 5
max_snapshots = 100
idle_threshold_seconds = 120
watcher_timeout_seconds = 30
default_retention = "all"

[preferences]
default_limit = 10
target_solve_probability = 0.42
revisit_cooldown_days = 7
allow_recently_attempted = false
hide_tags = false
include_tags = []
exclude_tags = []
```

Cached data lives in the cache directory (`$XDG_CACHE_HOME/cfrc`, `~/.cache/cfrc`, or `CFRC_CACHE_DIR`) as:

- `cfrc.db` — SQLite cache
- `rating_<handle>.json` — rating history cache

## Documentation

- [Recommendation algorithm](docs/recommendation-algorithm.md)
- [Session mode](docs/session-mode.md)

## License

The source code in this repository is licensed under the Apache License, Version 2.0. See [LICENSE](LICENSE).
