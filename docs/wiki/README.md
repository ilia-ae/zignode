# docs/wiki — the GitHub wiki, kept in the repository

These files are the **source of the project wiki**, laid out exactly as GitHub expects
(`Home.md`, `_Sidebar.md`, `[[WikiLink]]` syntax), so they can be pushed to `<repo>.wiki.git`
unchanged:

```sh
tools/publish_wiki.sh
```

## Why they are here and not only there

**Historically:** while this repository was private, GitHub would not offer a wiki at all — they need
Pro or above for private repos. Worth recording how that failed, because it does not look like a plan
limit: the API **accepts** `PATCH /repos/{owner}/{repo}` with `has_wiki=true` and simply leaves the
value `false`.

```console
$ gh api -X PATCH repos/OWNER/zignode -F has_wiki=true --jq .has_wiki
false
$ git clone https://github.com/OWNER/zignode.wiki.git
remote: Repository not found.
```

No error, no mention of plans. Exactly the shape of silent failure this project keeps running into,
so it is written down rather than rediscovered.

Going public flipped `has_wiki` to `true` on its own. One catch remains, and it is not a plan limit:
an enabled but **empty** wiki has no git repository yet, and neither a push nor the REST API can
create one (`GET /repos/{owner}/{repo}/wiki` is 404 by design). That takes one save in the browser,
once ever — open the repo's Wiki tab, create any first page, then `tools/publish_wiki.sh` overwrites
it with these files and every sync after that is automatic.

**The reason to keep doing it anyway,** even once the wiki works: pages in the repo are reviewed in the
same pull request as the code they describe, and cannot quietly drift from it. A wiki is a separate
repository with no review — documentation there ages invisibly.

## Division of labour with `docs/`

| | |
|---|---|
| `docs/` | reference. Exhaustive, aimed at somebody **changing** the firmware. |
| `docs/wiki/` | task-shaped. *I have this hardware in my hand, what do I do.* |

Where they overlap, `docs/` wins on detail and the wiki wins on getting started. The wiki links into
`docs/` rather than restating it — please keep it that way, as duplicated prose is what goes stale.

## Note on rendering

`[[WikiLink]]` is wiki syntax and will not render as a link when browsing this folder on GitHub — the
files are wiki *sources*. Do not "fix" them into relative Markdown links; that breaks them on the
wiki, which is where they are meant to be read.
