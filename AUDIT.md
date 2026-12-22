# cyanbox wildchild — audit

## Summary

The branch `main..wildchild` (25 commits, incl. the just-landed `b861fe8` DSP refinement) is in good
health. The deepest review — the History / CDJ-sessions feature (`4fbfca0 8bd8d9a fbc5a28 ba3434d
9024be5`) — turned up no high- or medium-severity problems: the v3→v4 migration is correct, every
stick value reaches SQLite as a bound parameter (no injection), the UI session nodes and ordering are
right, and the one-time backfill is sound for the common cases. The untrusted USB-stick input is
handled very defensively (openat2 path confinement, regular-file checks, checked `sscanf`, bounded
buffers), the wildchild batch worker is race-free, and the in-place re-encode is data-safe. All 68
tests pass (62 Ok / 0 Fail / 6 Skipped, steady state).

The findings are all **low** severity and mostly in the backfill's anonymous-row selection, where a
pull-written anonymous `deck_history` row is indistinguishable from a manual "Add to History" row.
None are data-loss in the normal path; the only confirmed loss is a single row after a DB error
during the one-time migration. No high/medium issues found anywhere in the branch.

All five bug/security findings are now **fixed** on `wildchild` (the backfill's row selection takes
a play-table-time preference with an occurrence-counted coverage, the wildchild tick recovers a lost
end-of-batch, and the backfill's names take the apply's width), each with a test; the one
optimization note stands as-is (negligible, one-time).

## Bugs

### [low] Backfill can rename a manual "Add to History" row instead of the pull's row  (src/export/stick.c:1499-1517)
- Status: FIXED — the rename now takes the candidate whose time sits on the play table (±1 s, the
  apply wrote both rows from the same moment), falling back to the oldest; a manual add at another
  time keeps its row. Tested in test_export (HISTORY 005: the manual add's row stays unnamed, the
  pull's row takes the session).
- What happens: for a track in the old pull's list, `history_backfill` renames the first anonymous
  (`session = ""`, `player = 0`) `deck_history` row it finds for that track. A manual "Add to
  History" row is also anonymous, so if such a manual row sorts before the pull's row it is the one
  renamed to the session name; a track that then appears again in the list is skipped by the `has`
  check, leaving the pull's actual row unnamed.
- Why: rows come back `ORDER BY played_at, id` (library.c:1673), oldest first. A pull row carries
  the pull time; a manual add carries the add time. So the pull row is picked first *unless* the user
  added the track to History **before** the (pre-sessions) pull, in which case the manual row is older
  and is renamed instead. `anon` cannot tell the two apart — both are `session=""`/`player=0`, and the
  pass uses one `stamp` for all adds, so the timestamp doesn't disambiguate either.
- Consequence: one or two rows shown in the wrong History section (a manual add under the CDJ session;
  a pull play shown unnamed). Cosmetic, no data loss. Narrow: needs a pre-sessions pull + an earlier
  manual add of the same track.
- Suggested fix: match pull rows by their play-table timestamp (each pull row's time equals a
  play-table entry for that track), or record the exact row ids the pull wrote in a setting.

### [low] Repeated track + a failed first backfill pass orphans the extra rows  (src/export/stick.c:1493-1548)
- Status: FIXED — the pass now counts the rows the list already backfilled (`cov`) against the
  occurrence index of the entry (`occ`) instead of asking "does a named row exist": a repeated entry
  is covered only by its own rows, one each, in the order the pass took them, so a retry of a
  half-finished pass covers the remaining occurrences without doubling a completed one. Tested in
  test_export (HISTORY 004: the track twice in the session, a first pass renamed only the first,
  the retry names the second and stamps).
- What happens: if a track appears more than once in a session list and the first backfill pass
  renames one of its rows but then fails *before* stamping the marker (a transient DB error, OOM, or
  the final `setting_set` returning EIO), the marker stays in the old form. On the next diff the `has`
  check sees the already-renamed row (`session == h->name`) and skips **every** occurrence of that
  track, so the remaining anonymous rows are never renamed or added.
- Why: `has` only asks "does a row named for this list exist?"; it cannot distinguish a completed pass
  from a half-finished one.
- Consequence: some plays of the repeated track missing from the session (shown unnamed). Requires a
  failed first pass (rare).
- Suggested fix: on failure, leave enough state to retry the partial rows, or derive list membership
  from the play-table timestamps rather than the current session names.

### [low] Backfill discards `cb_library_history_add`'s error  (src/export/stick.c:1541)
- Status: FIXED (a527dd7) — the add's error now breaks the pass before the stamp; the next diff
  retries the remaining entries, the rows already renamed or added not taken twice.
- What happens: `(void)cb_library_history_add(lib, t, stamp, 0, h->name);` drops the return. If the
  add fails (DB error / OOM), that play's row is not written, yet the pass continues and the marker is
  still stamped in the new form (`"%d:%08x:h"`), so a later diff never re-adds the row.
- Why: the return is cast to `(void)` and the loop falls through to the marker stamp regardless.
- Consequence: one History row lost after a DB error during the one-time migration. Low — the migration
  runs once.
- Suggested fix: check the return; on failure stop the pass and leave the marker unstamped so a
  re-diff retries the remaining entries.

### [low] OOM during a batch can leave the wildchild gate stuck  (src/app/app.c:1281-1289)
- Status: FIXED — `wildchild_tick` now clears `running` when the mailbox is drained and the pool
  reports no job pending (`cb_pool_pending == 0`), the end the owner never saw.
- What happens: `wildchild_batch` posts an end-of-batch message; `app->wildchild.running` is cleared
  only when the owner consumes that message in `wildchild_apply`. If the end-message `cb_mailbox_post`
  fails (only possible on OOM inside `mailbox_grow`, thread.c:237) the message is freed and `running`
  is never cleared, so later `cb_app_wildchild_tracks` calls keep returning -EBUSY until restart.
- Why: the worker frees a failed post rather than signalling the owner that the batch ended.
- Consequence: the "Condition Tracks" entry stays disabled after an OOM mid-batch. Very minor.
- Suggested fix: have the owner clear `running` when the pool reports idle, or make the end-message
  post infallible (it is the only message the owner depends on).

## Security

For a local, single-user desktop app reading untrusted USB input, the parsing is very solid. No
high- or medium-severity issues; the one note below is cosmetic.

### [low] Session-name truncation differs between apply and backfill  (src/export/stick.c:1594 vs 1531,1541)
- Status: FIXED — one `session_name` width (the item's `session[64]`) now feeds both writers, so a
  long name stores the same truncation on both paths and the session stays one. Tested in
  test_export (HISTORY 006: the 66-char name's row takes the 63-char truncation).
- What happens: `play_items` writes the list name into `CBSyncItem.session[64]` (snprintf truncates to
  63 chars), but `history_backfill` writes the full, unbounded `HistList.name` to the DB. For a session
  name longer than 63 chars, a normal apply and a backfill store different (truncated vs full) names
  for the same list.
- Why: the two writers use different widths for the same logical name.
- Consequence: one CDJ session could appear under two slightly different names for very long names, in
  a rare mixed-build scenario. Cosmetic.
- Suggested fix: truncate `h->name` to the same width in the backfill, or widen `CBSyncItem.session`.

## Optimizations

### [low] Backfill nested scans are O(count·np) and O(count·nh) per list  (src/export/stick.c:1482-1516)
- Status: CONFIRMED (one-time)
- What happens: the `stamp` computation is a nested loop over `count` list entries × `np` play-table
  rows, and the `anon`/`has` selection is `count` × `nh` history rows, each per list, for `nb_hist`
  lists.
- Why: no index from track id to the relevant row is built up front.
- Consequence: negligible at realistic sizes (hundreds of tracks, a few thousand history rows) since it
  runs once on the first post-pull diff; at extreme sizes (100k plays, a 1000-entry list, 10 lists) it
  could reach ~1e9 comparisons (a few seconds).
- Suggested fix (only if the play table grows large): build a `track_id → min(played_at)` map and a
  per-track anonymous-row index once, making each pass O(count + np + nh).

## Clean areas

- **db.c migration v3→v4** — `deck_history.session TEXT NOT NULL DEFAULT ''` added with a constant
  default (no table rewrite), the statement table gained the guarded `set_session`
  (`... AND session = ''`), and `CB_DB_SCHEMA` is correctly 4 (the `ba3434d` fix, with v1/v2/v3
  degradation tests). Correct.
- **library.c history** — parameterized SQL throughout (bound parameters, no string interpolation → no
  injection); `cb_library_history_set_session` returns a clear tri-state (0 no-op / >0 renamed / <0
  error) and its `AND session = ''` guard makes the rename idempotent; `cb_core_changed` is marked
  correctly.
- **stick.c untrusted input** — path confinement via `openat2(RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS |
  RESOLVE_NO_XDEV)` with a per-component `O_NOFOLLOW` + same-device (EXDEV) fallback (stick.c:111-176);
  `cb_stick_path_safe` rejects absolute/`.`/`..` (stick.c:88-100); the opened fd is required to be a
  regular file (`S_ISREG`, stick.c:302); `sscanf` results are checked (`nf == 2`); all stick values are
  bound as SQL parameters. No overflow / traversal / injection found.
- **wildchild batch worker (a46d2f5)** — the worker never touches the library or `app->wildchild`; it
  only posts to an unbounded growable-ring mailbox (thread.c:252-270); the owner owns all shared state;
  destroy joins the pool *before* draining/destroying the mailbox (app.c:4217-4227), so no deadlock and
  no data race on app state.
- **in-place re-encode (encode.cpp)** — decode → process in memory → temp WAV → atomic `rename`; the
  temp files are unlinked on every failure path; a `gettid()` suffix avoids collisions; unsupported
  rates return -ENOTSUP leaving the file byte-for-byte.
- **wildchild DSP (b861fe8)** — the static gain is the min of the loudness ask, the headroom cap
  (ceiling − measured true peak), and the boost cap, with `isfinite` guards for silent tracks; the
  limiter only crosses blocks past the ceiling and `min_gain` starts at 1.0 (fixing the old -inf
  report); the de-clipper and the clip measurement share one flatness test (0.008) correctly tuned to
  the -0.1 dB threshold (a full-scale sine dome spans ~0.011 → not a clip).
- **grid downbeat (94989e1)** — handles the before-first-beat case (bpm=0 → infinite period → m=0, no
  crash), the sub-beat shift is < half a beat, and `extend_first` re-expresses later sections' bar
  counts.
- **Tests** — full suite 62 Ok / 0 Fail / 6 Skipped (steady state). The wildchild tests (dsp,
  loudness, encode, import) pass; `wildchild_import` flaked once under full-parallel load (an I/O
  "Operation not supported" on a fixture) but passed on re-run and in isolation.
