#!/usr/bin/env bash
# publish_wiki.sh — push docs/wiki/ to the repository's GitHub wiki.
#
# The pages live in this repo rather than only in the wiki for two reasons: they are reviewed and
# versioned alongside the code they describe, and — the immediate one — GitHub does not offer wikis
# on PRIVATE repositories below the Pro plan. The API does not refuse: a PATCH setting has_wiki=true
# is accepted and the value stays false, which is indistinguishable from a failed call until you
# check. See docs/wiki/README.md.
#
# So this script is written to be run LATER, unchanged, the moment the wiki becomes available.
#
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Ilia Arestov <code@ilia.ae>
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
src="$root/docs/wiki"

# Two plain substitutions rather than one clever pattern: BSD sed (macOS) has no lazy quantifiers, so
# the obvious `([^/]+/[^/]+?)(\.git)?$` is a syntax error there and works on GNU — the kind of
# difference that only shows up on somebody else's machine.
slug="${1:-}"
if [ -z "$slug" ]; then
    slug="$(git -C "$root" remote get-url origin \
            | sed -e 's#^.*github\.com[:/]##' -e 's#\.git$##')"
fi
work="${TMPDIR:-/tmp}/zignode-wiki.$$"

[ -d "$src" ] || { echo "no $src"; exit 1; }

# Check the feature is actually on before doing anything, so the failure names its own cause instead
# of surfacing as a confusing "Repository not found" from git.
if command -v gh >/dev/null 2>&1; then
    if [ "$(gh api "repos/$slug" --jq .has_wiki 2>/dev/null || echo unknown)" = "false" ]; then
        cat <<EOF
The wiki is disabled on $slug.

If the repository is PRIVATE this is a plan limit, not a permission problem — wikis need GitHub Pro
or above for private repos, and the API will accept has_wiki=true while leaving it false. Either:

  * make the repository public, or
  * upgrade the plan, or
  * leave the pages where they are: docs/wiki/ renders perfectly well on GitHub as it is.

Then re-run this script; nothing about the pages needs to change.
EOF
        exit 1
    fi
fi

echo "--- cloning $slug.wiki ---"
if ! git clone --quiet "https://github.com/$slug.wiki.git" "$work" 2>/dev/null; then
    # A wiki that is enabled but has never had a page has no repository to clone yet. Creating one
    # locally and pushing is enough to initialise it — no need to hand-write a first page in the
    # browser, which is the usual advice.
    echo "--- no wiki repository yet; initialising one ---"
    mkdir -p "$work"
    git -C "$work" init --quiet
    git -C "$work" remote add origin "https://github.com/$slug.wiki.git"
    git -C "$work" checkout --quiet -b master        # GitHub wikis are still master-based
fi

cp "$src"/*.md "$work/"
rm -f "$work/README.md"                              # repo-only note; not a wiki page

git -C "$work" add -A
if git -C "$work" diff --cached --quiet; then
    echo "--- wiki already up to date ---"
    rm -rf "$work"
    exit 0
fi

git -C "$work" commit --quiet -m "docs: sync wiki from docs/wiki/ ($(git -C "$root" rev-parse --short HEAD))"
git -C "$work" push --quiet origin HEAD
echo "--- pushed: https://github.com/$slug/wiki ---"
rm -rf "$work"
