# CI times

How long the merge queue and the pull request checks take. Written by the
`ci_times` workflow from `scripts/ci-times.py`; the data is `ci-times.jsonl`.

Last 10 merges: 27 min from entering the queue to merged, 2.7 tries per merge.
Last 10 green merge groups: 18 min per run. Last 10 green pull request runs: 18 min.

A dot on the top edge of a chart is beyond its axis; its value is written next to it.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="time-to-merge-dark.svg">
  <img alt="time-to-merge" src="time-to-merge-light.svg">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="merge-group-dark.svg">
  <img alt="merge-group" src="merge-group-light.svg">
</picture>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="pull-request-dark.svg">
  <img alt="pull-request" src="pull-request-light.svg">
</picture>

## Runs far above the median

More than 1.5 times and 3 minutes above the median of the 7 runs before them, newest first.

| Date | Chart | Pull request | Took | Median before | Tries or slowest workflow |
| --- | --- | --- | --- | --- | --- |
| 2026-12-10 | Entering the merge queue until merged | #172 | 49 min | 19 min | 3 |
| 2026-12-10 | Pull request checks | #172 | 63 min | 18 min | build_test_mobile |
| 2026-12-08 | Entering the merge queue until merged | #168 | 844 min | 26 min | 2 |
| 2026-12-08 | Pull request checks | #168 | 865 min | 18 min | build_test_mobile |
| 2026-12-08 | Pull request checks | #166 | 35 min | 16 min | build_test_mobile |
| 2026-12-07 | Entering the merge queue until merged | #163 | 484 min | 28 min | 10 |
| 2026-12-03 | Entering the merge queue until merged | #160 | 521 min | 32 min | 6 |
| 2026-12-02 | One green merge-group run | #158 | 42 min | 26 min | clang_tidy |
| 2026-12-02 | Pull request checks | #159 | 60 min | 16 min | build_test_mobile |
| 2026-12-02 | Entering the merge queue until merged | #158 | 169 min | 54 min | 3 |
| 2026-12-02 | Pull request checks | #158 | 34 min | 16 min | build_test_mobile |
| 2026-11-29 | Pull request checks | #135 | 57 min | 16 min | build_test |
| 2026-11-25 | One green merge-group run | #117 | 42 min | 26 min | clang_tidy |
| 2026-11-24 | Entering the merge queue until merged | #114 | 264 min | 73 min | 3 |
| 2026-11-24 | One green merge-group run | #108 | 42 min | 22 min | clang_tidy |
| 2026-11-24 | One green merge-group run | #113 | 39 min | 22 min | clang_tidy |
| 2026-11-24 | Pull request checks | #108 | 32 min | 16 min | build_test_mobile |
| 2026-11-24 | One green merge-group run | #109 | 36 min | 18 min | clang_tidy |
| 2026-11-23 | Pull request checks | #109 | 264 min | 12 min | build_test_mobile |
| 2026-11-23 | Entering the merge queue until merged | #103 | 188 min | 53 min | 3 |

## Last merges

| Merged | Pull request | Queue to merged | Tries |
| --- | --- | --- | --- |
| 2026-12-10 20:01 | #172 | 49 min | 3 |
| 2026-12-10 10:05 | #170 | 19 min | 1 |
| 2026-12-09 14:15 | #169 | 17 min | 1 |
| 2026-12-09 08:22 | #168 | 844 min | 2 |
| 2026-12-08 17:27 | #165 | 10 min | 1 |
| 2026-12-08 14:18 | #164 | 11 min | 1 |
| 2026-12-07 23:16 | #163 | 484 min | 10 |
| 2026-12-07 11:29 | #162 | 28 min | 1 |
| 2026-12-03 18:29 | #160 | 521 min | 6 |
| 2026-12-03 16:20 | #161 | 26 min | 1 |
| 2026-12-02 19:37 | #159 | 26 min | 1 |
| 2026-12-02 17:25 | #158 | 169 min | 3 |
| 2026-11-26 14:09 | #119 | 55 min | 2 |
| 2026-11-26 09:59 | #118 | 26 min | 1 |
| 2026-11-25 16:56 | #116 | 32 min | 1 |
| 2026-11-25 15:15 | #117 | 63 min | 2 |
| 2026-11-25 10:21 | #115 | 26 min | 1 |
| 2026-11-24 21:18 | #114 | 264 min | 3 |
| 2026-11-24 17:33 | #108 | 54 min | 2 |
| 2026-11-24 16:12 | #113 | 73 min | 3 |
