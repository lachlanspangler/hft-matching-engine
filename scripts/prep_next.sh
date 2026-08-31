#!/usr/bin/env bash
#
# prep_next.sh -- supervised-cadence helper.
#
# Picks the first unchecked item in ROADMAP.md, creates a working branch off an
# up-to-date main, verifies the build and tests are green as a baseline, writes
# the task spec to NEXT_TASK.md, and posts a macOS notification.
#
# It deliberately does NOT write feature code or commit/push. The point is to
# tee up the next real increment so you (with your editor / assistant) implement
# and commit it yourself -- keeping the history honest and the code something
# you actually understand.
#
# Wire it to a launchd timer (see scripts/com.lachlan.hftengine.prep.plist) to
# run every day or two.

set -uo pipefail

REPO="/Users/spanglew/hft-matching-engine"
MISE_BIN="/Users/spanglew/.local/share/mise/installs/python/3.12.11/bin"
export PATH="$MISE_BIN:$PATH"

cd "$REPO" || { echo "repo not found: $REPO"; exit 1; }

notify() {
  # Best-effort desktop notification; harmless if osascript is unavailable.
  osascript -e "display notification \"$2\" with title \"$1\"" >/dev/null 2>&1 || true
}

log() { echo "[$(date '+%Y-%m-%d %H:%M:%S')] $*" | tee -a scripts/prep.log; }

# --- 1. Only proceed from a clean main so we never disturb in-flight work. ---
current_branch="$(git rev-parse --abbrev-ref HEAD)"
if [ "$current_branch" != "main" ]; then
  log "on branch '$current_branch', not main -- skipping (finish/merge current work first)."
  notify "hft-engine" "Skipped: still on branch $current_branch. Merge it first."
  exit 0
fi
if [ -n "$(git status --porcelain)" ]; then
  log "working tree dirty -- skipping so nothing gets clobbered."
  notify "hft-engine" "Skipped: uncommitted changes on main."
  exit 0
fi

git pull --ff-only origin main >/dev/null 2>&1 || log "warning: could not fast-forward main."

# --- 2. Find the next unchecked roadmap item. ---
next_line="$(grep -n -- '- \[ \]' ROADMAP.md | head -n 1 || true)"
if [ -z "$next_line" ]; then
  log "roadmap complete -- nothing to prep."
  notify "hft-engine" "Roadmap complete. Nothing left to build."
  exit 0
fi

# Extract the bold title between the first pair of ** ** on the item line.
item_title="$(printf '%s' "$next_line" | sed -n 's/.*\*\*\(.*\)\*\*.*/\1/p')"
[ -z "$item_title" ] && item_title="next roadmap item"
slug="$(printf '%s' "$item_title" | tr '[:upper:]' '[:lower:]' \
        | tr -c 'a-z0-9' '-' | sed 's/-\{2,\}/-/g; s/^-//; s/-$//' | cut -c1-40)"
branch="wip/$(date '+%Y%m%d')-$slug"

# --- 3. Create (or reuse) the working branch. ---
if git rev-parse --verify "$branch" >/dev/null 2>&1; then
  log "branch $branch already exists -- leaving it in place."
else
  git checkout -b "$branch" >/dev/null 2>&1
  log "created branch $branch"
fi

# --- 4. Verify a green baseline before you start. ---
build_status="PASS"
{
  cmake -S . -B build && cmake --build build && (cd build && ctest --output-on-failure)
} >>scripts/prep.log 2>&1 || build_status="FAIL"
log "baseline build+tests: $build_status"

# --- 5. Write the task spec for this session. ---
cat > NEXT_TASK.md <<EOF
# Next task ($(date '+%Y-%m-%d'))

Branch: \`$branch\`
Baseline build + tests: **$build_status**

## Item
$item_title

$(printf '%s' "$next_line" | sed 's/^[0-9]*://')

## When done
1. Implement on this branch; keep the fill-checksum parity between engines.
2. Update BENCHMARKS.md if numbers change; check the item off in ROADMAP.md.
3. Commit with a message describing the real change, open a PR or merge to main.
EOF

notify "hft-engine: ready to build" "$item_title (baseline: $build_status)"
log "prepped '$item_title' on $branch -- see NEXT_TASK.md"
