<!-- SPDX-FileCopyrightText: 2026 Imran <log8ka@proton.me> -->
<!-- SPDX-License-Identifier: Apache-2.0 -->
# cfrc

`cfrc` is a local-first Codeforces companion for the terminal. It tracks your rating history, caches the problem catalog and submissions in SQLite, recommends practice problems based on your history, and provides an interactive TUI so you only need the browser to read statements and submit solutions.

## Features

- Codeforces handle initialization with rating and timezone detection
- Rating history graph and contest table
- SQLite cache for problems, tags, submissions, feedback, and recommendation history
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

# Sync cached data
cfrc sync
cfrc sync --force

# Recommendations
cfrc recommend
cfrc recommend -n 10 --explain
cfrc recommend --min-rating 1200 --max-rating 1800
cfrc recommend --tags dp,graphs
cfrc recommend --exclude-tags geometry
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
cfrc preferences reset

# Config
cfrc config path
cfrc config show
cfrc config validate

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
| `1`..`6` | Jump to tab |
| `↑` `↓` | Select rows |
| `r` | Refresh rating, data, recommendations, and catalog |
| `?` | Help overlay |
| `o` / `s` | Open problem / submit page in browser |
| `k` / `e` / `h` / `i` | Recommendations: skip / too easy / too hard / interested |
| `/` | Problems: search by name, ID, or tag |
| `f` | Problems/Submissions: cycle filter |
| `e` / `Enter` | Settings: edit selected preference |
| `q` / `Esc` | Quit / cancel edit |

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

[preferences]
default_limit = 10
target_solve_probability = 0.42
revisit_cooldown_days = 7
allow_recently_attempted = false
include_tags = []
exclude_tags = []
```

Cached data lives in the cache directory (`$XDG_CACHE_HOME/cfrc`, `~/.cache/cfrc`, or `CFRC_CACHE_DIR`) as:

- `cfrc.db` — SQLite cache
- `rating_<handle>.json` — rating history cache

## Documentation

- [Recommendation algorithm](docs/recommendation-algorithm.md)

## License

Licensed under the Apache License, Version 2.0. See [LICENSE](LICENSE).
