# Recommendation algorithm

This document describes how `cfrc` turns Codeforces data into personalized problem recommendations.

The implementation lives in:

- `include/cfrc/domain/recommendation.hpp` / `src/domain/recommendation.cpp` — pure scoring and ranking
- `include/cfrc/services/profile_builder.hpp` / `src/services/profile_builder.cpp` — user profile and topic skill estimation
- `include/cfrc/services/recommendation_service.hpp` / `src/services/recommendation_service.cpp` — data loading, preferences, and feedback integration

## Overview

The recommendation pipeline has five stages:

1. **Sync/load data**
   - problem catalog from `problemset.problems`
   - user submissions from `user.status`
   - rating history from `user.rating`
2. **Build user profile**
   - solved and attempted problems
   - attempt counts and recency
   - per-topic skill estimates with confidence
3. **Apply filters and feedback**
   - user preferences and CLI overrides
   - excludes solved, skipped, and feedback-marked problems
   - feedback adjusts topic difficulty targets and boosts interests
4. **Score candidates**
   - learning-zone difficulty fit
   - weak-topic bonus
   - exploration bonus
   - revisit bonus
   - popularity quality prior
   - feedback boost
   - fatigue penalty
5. **Select a diverse set**
   - greedy maximal-marginal-relevance style selection
   - penalizes similarity to already-selected problems

## Data model

### Problem

Each candidate problem contains:

- `contest_id`, `index`, `name`
- optional `rating`
- `tags`
- `solved_count` from `problemStatistics`

Problems without a rating are not recommended because difficulty cannot be estimated.

### Submission

Submissions provide:

- `contest_id`, `problem_index`
- `verdict`
- `creation_time_seconds`

A problem is considered solved if any submission has verdict `OK`.

## User profile

### Global rating

The profile rating is:

1. latest `newRating` from rating history, if available
2. otherwise configured `user.rating`
3. otherwise fallback `1200`

### Attempts and solved set

For every submission:

- increment `attempt_counts[problem_key]`
- track `last_attempt_time[problem_key]`
- add to `solved_keys` on `OK`

### Per-topic skill estimation

Each tag gets a `TopicSkill`:

- `skill` — estimated rating-like skill for that tag
- `confidence` — based on number of attempted problems
- `attempts`, `solved`
- `last_attempt_time`

Initialization:

```text
skill(tag) = profile.rating
confidence(tag) = 0
```

Attempted problems with a rating are processed chronologically by last attempt time. Topic skill is anchored to the user's current Codeforces rating so that self-selected practice cannot drift indefinitely away from the real level. For each problem outcome and each of its tags:

```text
age = latest_attempt_time - problem.last_attempt_time
w = 0.5 ^ (age / (180 days))

p = sigmoid((skill(tag) - problem.rating) / 300)
informativeness = 4 * p * (1 - p)

offset = skill(tag) - profile.rating
offset += 0.10 * w * informativeness * (outcome - p) * 300
offset *= (1 - 0.08 * w)
offset = clamp(offset, -250, 250)
skill(tag) = clamp(profile.rating + offset, 0, 4500)
confidence(tag) = attempts / (attempts + 5)
```

Where:

- `outcome = 1` for solved
- `outcome = 0` for attempted but unsolved

The update addresses three sources of miscalibration:

- **Recency**: observations older than the most recent attempt are down-weighted with a 180-day half-life, so stale practice does not dominate the current estimate.
- **Selection bias**: the logistic gradient is multiplied by `4 * p * (1 - p)` (Fisher-information damping). Solving a problem far below the current skill is nearly uninformative and barely changes the estimate.
- **Anchoring**: every observation shrinks the topic offset toward the raw Codeforces rating, and the offset is bounded to `±250`. Sparse or heavily-practiced topics therefore stay near the real rating; only repeated informative outcomes near the user's level can move a topic meaningfully.

## Candidate filtering

A problem is skipped when:

- it has no rating
- it is outside `--min-rating` / `--max-rating` bounds
- include tags are set and none match
- any exclude tag matches
- it is already solved
- it has recorded feedback (exact problem is excluded)
- it was attempted recently and `allow_recently_attempted` is false and it is within the revisit cooldown

Tag matching is case-insensitive and preserves internal spaces (e.g. `binary search`).

## Solve probability

For a problem, the effective skill is the global rating adjusted by a bounded, confidence-weighted average of its topic offsets:

```text
bounded_skill(tag) = clamp(tag_skill, profile.rating - 250, profile.rating + 250)
topic_offset = Σ((bounded_skill(tag) - profile.rating) * tag_confidence)
effective_skill = profile.rating
                  + clamp(topic_offset / (2.0 + Σ(tag_confidence)), -200, 200)
```

The global rating has a fixed prior weight of `2.0`, so adding more tags cannot outvote the real rating, and each tag and the final blend are bounded. Untagged problems have no topic offsets and therefore fall back directly to `profile.rating`.

Predicted solve probability:

```text
p_solve = sigmoid((effective_skill - problem.rating) / 300)
```

clamped to `[0.01, 0.99]`.

The default learning target is `target_solve_probability = 0.42`, configurable via preferences or `--target-probability`.

## Feedback integration

Feedback entries are stored in SQLite:

- `skip`
- `too_easy`
- `too_hard`
- `interested`

Effects:

- Every feedback-marked problem is excluded from candidate results.
- `too_easy` lowers the target solve probability for that problem's tags by `0.05` per feedback entry (asking for harder problems).
- `too_hard` raises the target solve probability for that problem's tags by `0.05` (asking for easier problems).
- `interested` adds `+0.25` tag boost, capped at `1.0`.

Per-tag target offsets are clamped to `[-0.30, 0.30]`. For a problem, the average offset across its tags is added to the global target and clamped to `[0.1, 0.9]`.

## Scoring

For each candidate problem:

### Difficulty fit

```text
difficulty_fit = exp(-((p_solve - target_probability) / 0.22)^2)
```

This peaks when predicted solve probability matches the target learning zone.

### Weakness

For each tag with profile data:

```text
gap = clamp((profile.rating - tag_skill) / 300, 0, 1)
weakness = max(gap * tag_confidence)
```

Higher values mean the problem targets a topic where the user is currently weaker than their global rating.

### Exploration

```text
tag_exploration = 1 / (1 + tag_attempts)
exploration = max(tag_exploration) over the problem's tags
```

Unseen or under-practiced tags get higher exploration scores.

### Revisit

If the problem was attempted but not solved:

```text
revisit = min(1, 0.6 + 0.1 * (attempts - 1))
```

### Quality

A mild popularity prior from catalog `solved_count`:

```text
quality = clamp(log1p(solved_count) / log1p(200000), 0, 1)
```

### Feedback boost

```text
feedback_boost = max(tag_boost over problem tags)
```

### Fatigue penalty

If any of the problem's tags was attempted within the last 3 days:

```text
fatigue = max((3 - age_days) / 3)
```

### Base score

```text
score =
    0.55 * difficulty_fit
  + 0.25 * weakness
  + 0.10 * exploration
  + 0.12 * revisit
  + 0.08 * quality
  + 0.10 * feedback_boost
  - 0.08 * fatigue
```

## Diversity selection

The top results should not be near-duplicates. Selection uses greedy MMR-style reranking.

Similarity between two problems:

```text
tag_similarity = 1.0 if both problems have no tags
                 else tag_jaccard (0.0 if only one has tags)
similarity = 0.65 * tag_similarity
           + 0.25 * max(0, 1 - |rating_a - rating_b| / 400)
           + 0.10 * (same_contest ? 1 : 0)
```

Treating two untagged problems as belonging to the same bucket prevents untagged problems with identical ratings and scores from monopolizing the top results; after the first untagged pick, subsequent untagged candidates receive a substantial diversity penalty relative to tagged problems.

For each selection step, every remaining candidate receives:

```text
adjusted_score = base_score - 0.22 * max_similarity_to_selected
```

The highest adjusted score is selected, and the process repeats up to the requested limit. Ties are broken deterministically by contest ID, problem index, and catalog order.

## Explanation reasons

Each recommendation carries human-readable reasons:

- learning-zone difficulty fit or confidence/stretch message
- weak target topic with estimated skill
- unexplored or under-practiced tag
- revisit note
- feedback-adjusted difficulty note
- interest match note

## Preferences

Recommendations use `[preferences]` values from config, which can be overridden by CLI flags:

- `default_limit` / `--limit`
- `target_solve_probability` / `--target-probability`
- `revisit_cooldown_days` / `--cooldown-days`
- `allow_recently_attempted`
- `min_rating`, `max_rating`
- `include_tags`, `exclude_tags`

## History and reset

Every recommendation batch can be recorded in `recommendation_history` in SQLite. Feedback is stored in the `feedback` table. `cfrc data reset-recommendations` clears both for the selected handle; `--preferences` also resets preferences.

## Known limitations and future work

- Topic skill estimates are anchored online updates, not a trained ranking model.
- The scaling constants and weights are fixed and tuned for sensible defaults.
- Cold-start users without rating history default to `1200`.
- Offline backtesting/calibration metrics are not yet automated.
- Future versions can add learned weights, implicit solve feedback from recommendation history, and topic-specific difficulty models.
