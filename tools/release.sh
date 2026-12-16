#!/usr/bin/env bash
# Publishes a release for the Payload Manager source (repo.json).
#   bash tools/release.sh            -> version from src/version.h; "-rc"/"-beta" become pre-releases
# Steps: clean tree check, build, checksum, tag vX.Y.Z on HEAD, GitHub release with the .elf,
# repo.json updated to the new version, commit and push. Needs gh logged in.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
REPO="imPhreaker/ps5-twitch-live"

[ -z "$(git status --porcelain)" ] || { echo "commit your changes first"; exit 1; }
VER="$(sed -n 's/^#define PTL_VERSION "\(.*\)"/\1/p' src/version.h)"
TAG="v$VER"
git rev-parse -q --verify "refs/tags/$TAG" >/dev/null && { echo "tag $TAG already exists"; exit 1; }

bash build.sh
ELF=out/ps5-twitch-live.elf
SUM="$(sha256sum "$ELF" | cut -d' ' -f1)"
DATE="$(date +%Y-%m-%d)"
PRE=""
case "$VER" in *-*) PRE="--prerelease" ;; esac

git tag -a "$TAG" -m "ps5-twitch-live $VER"
git push -q origin "$TAG"
NOTES="$(awk -v v="## $VER " 'index($0, v) == 1 {on = 1; next} /^## / {on = 0} on' CHANGELOG.md)"
gh release create "$TAG" "$ELF" --repo "$REPO" $PRE --title "ps5-twitch-live $VER" \
    --notes "${NOTES:-ps5-twitch-live $VER}

SHA-256: $SUM"

python3 - "$VER" "$SUM" "$DATE" "$TAG" <<'PY'
import json, sys
ver, sha, date, tag = sys.argv[1:]
d = json.load(open("repo.json", encoding="utf-8"))
p = d["payloads"][0]
p["version"], p["checksum"], p["last_update"] = ver, sha, date
p["url"] = f"https://github.com/imPhreaker/ps5-twitch-live/releases/download/{tag}/ps5-twitch-live.elf"
json.dump(d, open("repo.json", "w", encoding="utf-8", newline="\n"), indent=2, ensure_ascii=False)
open("repo.json", "a").write("\n")
PY
git add repo.json
git commit -q -m "Payload Manager source: $VER"
git push -q origin HEAD
echo "released $TAG ($SUM)"
