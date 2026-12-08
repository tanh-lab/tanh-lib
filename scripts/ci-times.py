#!/usr/bin/env python3
"""Log and plot how long CI takes: the merge queue and pull request checks.

    ci-times.py collect --log ci-times.jsonl [--days 30] [--repo owner/name]
    ci-times.py render  --log ci-times.jsonl --out <dir>

`collect` reads the repository's workflow runs through `gh api` and appends what the log
does not hold yet, one JSON object per line:

    {"kind": "queue", ...}   one merge group (one try of the merge queue)
    {"kind": "pr", ...}      the checks of one pull request head commit

Each has `sha`, `pr`, `created`, `minutes` (first run created until the last required run
finished, so waiting for runners counts), `green`, and `workflows` (minutes per workflow).

`render` writes README.md with three charts (SVG, a light and a dark variant each) and
tables into the output directory: the place to see a pull request that made CI much slower.

Standard library only. The ci_times workflow runs both and commits the result to the
ci-metrics branch.
"""

import argparse
import datetime as dt
import json
import os
import re
import statistics
import subprocess
import sys

# The workflows whose results main's ruleset requires: what a merge waits for.
REQUIRED = {
    "build_test",
    "build_test_mobile",
    "build_web",
    "build_install",
    "sanitizers",
    "lint",
    "clang_tidy",
}
QUEUE_BRANCH = re.compile(r"^gh-readonly-queue/[^/]+/pr-(\d+)-")
# A point this far above the running median is called out.
SLOW_FACTOR = 1.5
SLOW_MINUTES = 3.0


def parse_time(text):
    return dt.datetime.fromisoformat(text.replace("Z", "+00:00"))


def gh(path):
    out = subprocess.run(["gh", "api", path], capture_output=True, text=True, check=False)
    if out.returncode != 0:
        raise SystemExit(f"gh api {path}: {out.stderr.strip()}")
    return json.loads(out.stdout)


# ── collect ──────────────────────────────────────────────────────────────────


def fetch_runs(repo, event, since):
    runs = []
    for page in range(1, 11):
        data = gh(
            f"repos/{repo}/actions/runs?event={event}&status=completed&per_page=100"
            f"&page={page}&created=%3E%3D{since:%Y-%m-%d}"
        )
        runs += data["workflow_runs"]
        if len(data["workflow_runs"]) < 100:
            break
    return runs


def summarise(kind, sha, runs):
    """One record for the runs of one commit, or None when nothing required ran."""
    # The newest attempt of each workflow is what the commit ended with.
    latest = {}
    for run in runs:
        if run["name"] in REQUIRED:
            kept = latest.get(run["name"])
            if kept is None or run["run_attempt"] >= kept["run_attempt"]:
                latest[run["name"]] = run
    # Every required workflow must have finished: a commit whose slow checks still run would
    # be logged with the time of its fast ones.
    if set(latest) != REQUIRED:
        return None
    # A superseded push leaves cancelled runs behind: not a measurement.
    if kind == "pr" and any(run["conclusion"] == "cancelled" for run in latest.values()):
        return None
    created = min(parse_time(run["created_at"]) for run in latest.values())
    finished = max(parse_time(run["updated_at"]) for run in latest.values())
    first = next(iter(latest.values()))
    pr = None
    if kind == "queue":
        match = QUEUE_BRANCH.match(first["head_branch"] or "")
        pr = int(match.group(1)) if match else None
    elif first.get("pull_requests"):
        pr = first["pull_requests"][0]["number"]
    return {
        "kind": kind,
        "sha": sha,
        "pr": pr,
        "branch": first["head_branch"],
        "created": created.strftime("%Y-%m-%dT%H:%M:%SZ"),
        "minutes": round((finished - created).total_seconds() / 60, 1),
        "green": all(run["conclusion"] == "success" for run in latest.values()),
        "workflows": {
            name: round(
                (parse_time(run["updated_at"]) - parse_time(run["run_started_at"])).total_seconds()
                / 60,
                1,
            )
            for name, run in sorted(latest.items())
        },
        "failed": sorted(n for n, run in latest.items() if run["conclusion"] != "success"),
    }


def pull_request_of(repo, sha):
    """The pull request a head commit belongs to; the run's own list is empty once it closed."""
    out = subprocess.run(
        ["gh", "api", f"repos/{repo}/commits/{sha}/pulls", "--jq", ".[0].number"],
        capture_output=True,
        text=True,
        check=False,
    )
    number = out.stdout.strip()
    return int(number) if out.returncode == 0 and number.isdigit() else None


def read_log(path):
    if not os.path.exists(path):
        return []
    with open(path, encoding="utf-8") as log:
        return [json.loads(line) for line in log if line.strip()]


def collect(args):
    repo = args.repo or os.environ.get("GITHUB_REPOSITORY")
    if not repo:
        raise SystemExit("no repository: pass --repo or set GITHUB_REPOSITORY")
    since = dt.datetime.now(dt.timezone.utc) - dt.timedelta(days=args.days)
    known = {(r["kind"], r["sha"]): r for r in read_log(args.log)}
    added = 0
    for kind, event in (("queue", "merge_group"), ("pr", "pull_request")):
        by_sha = {}
        for run in fetch_runs(repo, event, since):
            by_sha.setdefault(run["head_sha"], []).append(run)
        for sha, runs in by_sha.items():
            record = summarise(kind, sha, runs)
            if record is not None and record["pr"] is None and kind == "pr":
                old = known.get((kind, sha))
                record["pr"] = old["pr"] if old and old.get("pr") else pull_request_of(repo, sha)
            # A commit's record is replaced while reruns can still change it.
            if record is not None and known.get((kind, sha)) != record:
                added += (kind, sha) not in known
                known[(kind, sha)] = record
    records = sorted(known.values(), key=lambda r: (r["created"], r["kind"], r["sha"]))
    with open(args.log, "w", encoding="utf-8") as log:
        for record in records:
            log.write(json.dumps(record, sort_keys=True) + "\n")
    print(f"{len(records)} records in {args.log} ({added} new)")


# ── render ───────────────────────────────────────────────────────────────────

THEMES = {
    "light": {
        "surface": "#ffffff",
        "ink": "#191919",
        "ink2": "#666666",
        "grid": "#e7e7e7",
        "axis": "#c2c2c2",
        "line": "#257de0",
        "dot": "#84b9f3",
    },
    "dark": {
        "surface": "#191919",
        "ink": "#efefef",
        "ink2": "#9c9c9c",
        "grid": "#303030",
        "axis": "#474747",
        "line": "#338ced",
        "dot": "#1757ac",
    },
}
FONT = "font-family=\"-apple-system, 'Segoe UI', Helvetica, Arial, sans-serif\""


def running_median(points, window=7):
    """The median of each point and the window - 1 before it."""
    values = [y for _, y in points]
    # The first points share the median of the first three: one of two says little.
    return [
        (points[i][0], statistics.median(values[max(0, i - window + 1) : max(i + 1, 3)]))
        for i in range(len(points))
    ]


def nice_step(top):
    for step in (1, 2, 5, 10, 15, 20, 30, 60, 120, 240, 480):
        if top / step <= 6:
            return step
    return 960


def chart(title, subtitle, points, labels, theme):
    """Dots (one per run) and their running median over time. points: [(datetime, minutes)]."""
    c = THEMES[theme]
    width, height = 860, 320
    left, right, top, bottom = 52, 96, 78, 34
    plot_w, plot_h = width - left - right, height - top - bottom
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
        f'viewBox="0 0 {width} {height}" role="img" aria-label="{title}">',
        f'<rect width="{width}" height="{height}" fill="{c["surface"]}"/>',
        f'<text x="{left}" y="24" {FONT} font-size="15" font-weight="600" fill="{c["ink"]}">{title}</text>',
        f'<text x="{left}" y="42" {FONT} font-size="12" fill="{c["ink2"]}">{subtitle}</text>',
    ]
    if not points:
        out.append(
            f'<text x="{left}" y="{top + plot_h / 2}" {FONT} font-size="13" '
            f'fill="{c["ink2"]}">No data yet.</text></svg>'
        )
        return "\n".join(out)

    t0, t1 = points[0][0], points[-1][0]
    span = max((t1 - t0).total_seconds(), 3600.0)
    # The axis ends above the bulk of the points. A run far beyond it (hours of waiting for
    # a runner) would flatten everything else: it sits on the top edge with its value.
    values = sorted(y for _, y in points)
    bulk = values[min(len(values) - 1, int(len(values) * 0.85))]
    y_top = min(values[-1], bulk * 1.3) * 1.08
    step = nice_step(y_top)
    y_top = step * (int(y_top / step) + 1)
    inset = 8

    def px(t):
        return left + inset + (plot_w - 2 * inset) * (t - t0).total_seconds() / span

    def py(y):
        return top + plot_h * (1 - min(y, y_top) / y_top)

    tick = 0
    while tick <= y_top:
        y = py(tick)
        color = c["axis"] if tick == 0 else c["grid"]
        out.append(f'<line x1="{left}" y1="{y:.1f}" x2="{left + plot_w}" y2="{y:.1f}" stroke="{color}"/>')
        out.append(
            f'<text x="{left - 8}" y="{y + 4:.1f}" {FONT} font-size="11" text-anchor="end" '
            f'fill="{c["ink2"]}">{tick}</text>'
        )
        tick += step
    out.append(
        f'<text x="{left - 8}" y="{top - 10}" {FONT} font-size="11" text-anchor="end" '
        f'fill="{c["ink2"]}">min</text>'
    )
    # A date label per day that has points, where it has room.
    last_x = -1e9
    for day in sorted({t.date() for t, _ in points}):
        x = px(dt.datetime.combine(day, dt.time(12), tzinfo=dt.timezone.utc))
        x = min(max(x, left + 18), left + plot_w - 18)
        if x - last_x < 64:
            continue
        last_x = x
        out.append(
            f'<text x="{x:.1f}" y="{height - 12}" {FONT} font-size="11" text-anchor="middle" '
            f'fill="{c["ink2"]}">{day:%d %b}</text>'
        )

    for t, y in points:
        out.append(
            f'<circle cx="{px(t):.1f}" cy="{py(y):.1f}" r="4" fill="{c["dot"]}" '
            f'stroke="{c["surface"]}" stroke-width="2"/>'
        )
    median = running_median(points)
    path = " ".join(f"{'M' if i == 0 else 'L'}{px(t):.1f},{py(y):.1f}" for i, (t, y) in enumerate(median))
    out.append(
        f'<path d="{path}" fill="none" stroke="{c["line"]}" stroke-width="2" '
        f'stroke-linejoin="round" stroke-linecap="round"/>'
    )
    end_t, end_y = median[-1]
    out.append(
        f'<circle cx="{px(end_t):.1f}" cy="{py(end_y):.1f}" r="4" fill="{c["line"]}" '
        f'stroke="{c["surface"]}" stroke-width="2"/>'
    )
    out.append(
        f'<text x="{px(end_t) + 10:.1f}" y="{py(end_y) + 4:.1f}" {FONT} font-size="12" '
        f'font-weight="600" fill="{c["ink"]}">{end_y:.0f} min</text>'
    )
    out.append(
        f'<text x="{px(end_t) + 10:.1f}" y="{py(end_y) + 18:.1f}" {FONT} font-size="11" '
        f'fill="{c["ink2"]}">median of 7</text>'
    )
    # Labels: every point beyond the axis with its value, and the few far above the median
    # with their pull request number. One that would run into its neighbour is left out.
    named = {(t, y): text for t, y, text in labels}
    wanted = [(t, y, named.get((t, y), "")) for t, y in points if y > y_top or (t, y) in named]
    placed = []
    for t, y, text in sorted(wanted, key=lambda w: -w[1]):
        if y > y_top:
            text = f"{text} {y:.0f} min".strip()
        x = min(max(px(t), left + 30), left + plot_w - 30)
        if not text or any(abs(x - other) < 78 and abs(py(y) - oy) < 14 for other, oy in placed):
            continue
        placed.append((x, py(y)))
        out.append(
            f'<text x="{x:.1f}" y="{py(y) - 9:.1f}" {FONT} font-size="11" '
            f'text-anchor="middle" fill="{c["ink"]}">{text}</text>'
        )
    out.append("</svg>")
    return "\n".join(out)


def slow_points(records, points):
    """Records far above the running median of the points before them."""
    slow = []
    for i, record in enumerate(records):
        before = [y for _, y in points[max(0, i - 7) : i]]
        if len(before) < 3:
            continue
        base = statistics.median(before)
        if points[i][1] > base * SLOW_FACTOR and points[i][1] - base > SLOW_MINUTES:
            slow.append((record, points[i][1], base))
    return slow


def merges(queue):
    """Per pull request: from its first merge group to its green one."""
    done = []
    open_tries = {}
    for record in queue:
        if record["pr"] is None:
            continue
        tries = open_tries.setdefault(record["pr"], [])
        tries.append(record)
        if record["green"]:
            start = parse_time(tries[0]["created"])
            end = parse_time(record["created"]) + dt.timedelta(minutes=record["minutes"])
            done.append(
                {
                    "pr": record["pr"],
                    "created": tries[0]["created"],
                    "merged": end,
                    "minutes": round((end - start).total_seconds() / 60, 1),
                    "tries": len(tries),
                }
            )
            del open_tries[record["pr"]]
    return done


def picture(name):
    return (
        "<picture>\n"
        f'  <source media="(prefers-color-scheme: dark)" srcset="{name}-dark.svg">\n'
        f'  <img alt="{name}" src="{name}-light.svg">\n'
        "</picture>\n"
    )


def render(args):
    records = read_log(args.log)
    os.makedirs(args.out, exist_ok=True)
    queue = [r for r in records if r["kind"] == "queue"]
    green = [r for r in queue if r["green"]]
    prs = [r for r in records if r["kind"] == "pr" and r["green"]]
    merged = merges(queue)

    def pts(items, key="created"):
        return [(parse_time(r[key]), r["minutes"]) for r in items]

    charts = {
        "time-to-merge": (
            "Entering the merge queue until merged",
            "One dot per merged pull request, failed tries included. Line: median of the last 7.",
            merged,
        ),
        "merge-group": (
            "One green merge-group run",
            "First run created until the last required check finished. Line: median of the last 7.",
            green,
        ),
        "pull-request": (
            "Pull request checks",
            "One dot per green head commit, push until the last required check. Line: median of the last 7.",
            prs,
        ),
    }
    slow_all = {}
    for name, (title, subtitle, items) in charts.items():
        points = pts(items)
        slow = slow_points(items, points)
        slow_all[name] = slow
        labels = [
            (parse_time(r["created"]), y, f"#{r['pr']}")
            for r, y, _ in sorted(slow, key=lambda s: -s[1])[:4]
            if r.get("pr")
        ]
        for theme in THEMES:
            with open(os.path.join(args.out, f"{name}-{theme}.svg"), "w", encoding="utf-8") as svg:
                svg.write(chart(title, subtitle, points, labels, theme))

    def med(values):
        return f"{statistics.median(values):.0f} min" if values else "no data"

    recent = merged[-10:]
    lines = [
        "# CI times",
        "",
        "How long the merge queue and the pull request checks take. Written by the",
        "`ci_times` workflow from `scripts/ci-times.py`; the data is `ci-times.jsonl`.",
        "",
        f"Last 10 merges: {med([m['minutes'] for m in recent])} from entering the queue to merged, "
        f"{sum(m['tries'] for m in recent) / len(recent):.1f} tries per merge."
        if recent
        else "No merge recorded yet.",
        f"Last 10 green merge groups: {med([r['minutes'] for r in green[-10:]])} per run. "
        f"Last 10 green pull request runs: {med([r['minutes'] for r in prs[-10:]])}.",
        "",
        "A dot on the top edge of a chart is beyond its axis; its value is written next to it.",
        "",
        picture("time-to-merge"),
        picture("merge-group"),
        picture("pull-request"),
        "## Runs far above the median",
        "",
        f"More than {SLOW_FACTOR:g} times and {SLOW_MINUTES:g} minutes above the median of the "
        "7 runs before them, newest first.",
        "",
    ]
    rows = []
    for name, slow in slow_all.items():
        for record, minutes, base in slow:
            slowest = max(record.get("workflows") or {"": 0}, key=(record.get("workflows") or {"": 0}).get)
            rows.append(
                (
                    record["created"],
                    f"| {record['created'][:10]} | {charts[name][0]} | "
                    f"{'#' + str(record['pr']) if record.get('pr') else record.get('branch') or ''} | "
                    f"{minutes:.0f} min | {base:.0f} min | "
                    f"{record.get('tries', '') or slowest} |",
                )
            )
    if rows:
        lines += [
            "| Date | Chart | Pull request | Took | Median before | Tries or slowest workflow |",
            "| --- | --- | --- | --- | --- | --- |",
        ]
        lines += [row for _, row in sorted(rows, reverse=True)[:20]]
    else:
        lines.append("None.")
    lines += [
        "",
        "## Last merges",
        "",
        "| Merged | Pull request | Queue to merged | Tries |",
        "| --- | --- | --- | --- |",
    ]
    lines += [
        f"| {m['merged']:%Y-%m-%d %H:%M} | #{m['pr']} | {m['minutes']:.0f} min | {m['tries']} |"
        for m in reversed(merged[-20:])
    ]
    with open(os.path.join(args.out, "README.md"), "w", encoding="utf-8") as readme:
        readme.write("\n".join(lines) + "\n")
    print(f"{len(merged)} merges, {len(green)} green merge groups, {len(prs)} green pull request runs")
    newest = [row for stamp, row in sorted(rows, reverse=True) if stamp[:10] >= f"{dt.date.today() - dt.timedelta(days=2)}"]
    for row in newest:
        print(f"::warning::far above the median: {row}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    c = sub.add_parser("collect")
    c.add_argument("--log", required=True)
    c.add_argument("--days", type=int, default=30)
    c.add_argument("--repo")
    c.set_defaults(run=collect)
    r = sub.add_parser("render")
    r.add_argument("--log", required=True)
    r.add_argument("--out", required=True)
    r.set_defaults(run=render)
    args = parser.parse_args()
    args.run(args)


if __name__ == "__main__":
    sys.exit(main())
