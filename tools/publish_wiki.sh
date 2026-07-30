#!/usr/bin/env bash
# publish_wiki.sh — push docs/wiki/ to the repository's GitHub wiki.
#
# The pages live in this repo rather than only in the wiki for two reasons: they are reviewed and
# versioned alongside the code they describe, and — the immediate one — GitHub does not offer wikis
# on PRIVATE repositories below the Pro plan. The API does not refuse: a PATCH setting has_wiki=true
# is accepted and the value stays false, which is indistinguishable from a failed call until you
# check. See docs/wiki/README.md.
#
# Making the repository public flips has_wiki to true by itself, since wikis ARE available on public
# repos at every plan level. The remaining catch is that an enabled-but-empty wiki still has no git
# repository, and neither a push nor the REST API can create one — that takes one save in the browser,
# once ever. The script says so rather than surfacing git's "Repository not found".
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
    # An enabled wiki that has never had a page has NO git repository yet, and it cannot be created
    # from here. Pushing to it was tried and refused ("Repository not found"), and there is no REST
    # API for wiki content either — GET /repos/{owner}/{repo}/wiki is 404 by design. The repository
    # is materialised only by saving a page in the browser, once.
    rm -rf "$work"
    cat <<EOF
The wiki is enabled on $slug but has no repository yet, and nothing here can create it:

  * pushing to $slug.wiki.git is refused until the wiki exists
  * the REST API does not expose wiki content at all

ONE manual step, once ever:

  1. open  https://github.com/$slug/wiki
  2. click "Create the first page", type anything, Save

Then re-run this script — it overwrites whatever that page contained with docs/wiki/.
EOF
    exit 2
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
