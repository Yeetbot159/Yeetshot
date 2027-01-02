# Console criteria

`xbox/tools/console_criteria.py` checks ten criteria for the Direct3D 12 memory and crash work in the Xbox logs
`launcher.log` and `longshot_log.txt`. It uses plain Python 3, reads both logs as the console writes them, and needs
no game or console connection.

## Use

```sh
python -I xbox/tools/console_criteria.py <folder with the logs>
python -I xbox/tools/console_criteria.py --launcher <launcher.log> --log <longshot_log.txt>
python -I xbox/tools/console_criteria.py <folder> --baseline baseline.json
python -I xbox/tools/console_criteria.py <folder> --save-baseline baseline.json
python -I xbox/tools/console_criteria.py <folder> --json
```

| Option | Effect |
|---|---|
| `--launcher`, `--log` | Paths to the two logs; each overrides `logs_dir` |
| `--baseline` | Compare against saved B6, B7, B8 and C0 values |
| `--save-baseline` | Merge the measured B6, B7, B8 and C0 values into a JSON file, or create it |
| `--frame-times` | Frame-time CSV for criterion 9; overrides the automatic search |
| `--top-waits` | Number of pipeline-wait programs shown in the text report (default 5; 0 shows all) |
| `--strict` | Make `NO DATA` also return exit code 1 |
| `--json` | Print one compact JSON line instead of the text report |

The tool finds the frame-time CSV for criterion 9 in the folders of the log files: by default the log folder, or the
folders of the files given with `--launcher` and `--log`. Across both folders it tries `longshot_frames.csv` first,
then `RX_VK_FRAME_LOG`, and uses the first file with usable frame-time values. It reads only these millisecond columns:
`frametime_ms`, `frame_time_ms`, `frame_ms` and `ms`; values must be finite and not negative. A missing or invalid file
given with `--frame-times` returns exit code 2. The maximum frame time is not in either log, so criterion 9 is `NO DATA`
without a CSV.

Exit code 0 means no criterion failed. Exit code 1 means a criterion failed, or `--strict` was given and a criterion
has `NO DATA`. Exit code 2 means a file could not be read or an option is invalid.

## Criteria

Each criterion is `PASS`, `FAIL`, `NO DATA` or `N/A`.

| # | Title | What decides it |
|---|---|---|
| 1 | Lazy pool copy keeps startup hitches <= 10 ms | In lazy mode, each replay window's `storage snapshots` and `pools opened in place` must each be at most 5 ms, and their sum at most 10 ms. In default mode, fails when pressure level 1 or higher is logged before a whole copy of a pool of 32 MB or more |
| 2 | Zero-block skipping and copied-pools summary | Needs the final `d3d12: copied pools (final):` line at exit with peak copied MB. The 149 MB split pool needs 33 runs and at least 68.4 MB of zeros skipped. A whole copy of 32 MB or more needs its zero-span line. Per-pool `copied pool` lines give each address, size and lazy reason |
| 3 | Crash memory snapshots in both logs | Every `CRASH:` line needs all fields of `mem used/limit MB level N, M making, W waiting`; a line missing `used`, `limit`, `level`, `making` or `waiting` fails the criterion. The run needs five launcher and five host crash lines, each launcher line paired with its host line in `launcher.log` within 1 s. Crash memory must be within 100 MB of the nearest D3D12 memory line, or the nearest status line when that line is no more than 60 s old; the limit must match |
| 4 | Pressure-level logging | Checks pressure levels against the thresholds `limit - 400`, `limit - 150` and `limit` at the run's peak memory. Every reached level must be logged, every line's level must match its memory, and the same level must not repeat immediately |
| 5 | Pipeline waits name top programs | Every replay window with waits for pipelines or left-out draws needs its `pipeline waits:` lines. Each window has at most five lines, sorted by waited time. The report parses the oldest wait and reason, and shows the maximum window wait against the follow-up target of 10 ms |
| 6 | Precompile no regression | Needs a B6 baseline. Pipelines made and draw pipelines made must be at least the baseline values; their times must be at most 1.10 times the baseline times; summary lines must be present |
| 7 | Series X opens pools in place | Series S runs are `N/A`. A Series X run must open pools in place and have no copied, lazy or not-opened pools. Needs a B7 baseline: peak memory at most baseline peak + 50 MB, and the same number of pool open lines |
| 8 | No dropped draws at route end | Total dropped draws and dispatches across replay windows must be 0, and their left-out counts must be 0. With a B8 baseline, the total must not exceed baseline L0 |
| 9 | Frame time <= 50 ms | The frame-time CSV maximum must be at most 50 ms. Any `prof: a slow frame` line of 50 ms or more fails. Without a CSV the criterion is `NO DATA` |
| 10 | Lazy copy memory <= 250 MB vs default C0 | Default mode is `N/A` and measures C0 from the first copied-pools summary. Lazy mode requires every summary's copied MB to be at most 250 MB. A baseline C0 is shown as the difference |

## Baselines and JSON

`--save-baseline` stores measured values under `B6`, `B7`, `B8` and `C0` and keeps other keys already in the file.
`--baseline` uses those values for criteria 6, 7 and 8, and shows the C0 difference in criterion 10. Without a
baseline, relative criteria report `NO DATA` instead of a false pass. Criterion 10 still checks its absolute 250 MB
limit.

The `--json` report has these keys:

- `version`, `console`
- `summary`: counts of `pass`, `fail`, `no_data` and `na`
- `criteria`: each criterion's number, status and title
- `measurements`: measured B6, B7, B8 and C0 values
- `peaks`: `memory_mb`, `pressure_level`, `storage_snapshot_ms`, `pools_opened_in_place_ms`, `startup_hitch_ms`, `pipeline_wait_ms`, `pipeline_oldest_wait_ms`, `copied_pools_mb`, `copied_pools_peak_mb`, `slow_frame_ms`, `frame_time_ms`, `dropped_draws_total` and `dropped_draws_per_window`
- `copied_pool_lines`: each copied pool's address, size, lazy flag and reason
- `failures`: each failed criterion's number, title and reasons

## Tests

`python -I -B tests/test_console_criteria.py` checks the parser, all ten criteria, baselines, automatic frame-time
lookup and the JSON report with synthetic console logs that use the renderer, host and launcher line formats. It does
not replace a run on a console.
