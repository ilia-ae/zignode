# CI reports

One report per CI run: `commits/<sha>/run-<N>.json` (read by the release gate, `ci-report check`) and `.md`; `commits/<sha>.json|md` — the newest for that commit.
Written by the CI jobs of this repository (ci-report publish); nothing else should push here.
