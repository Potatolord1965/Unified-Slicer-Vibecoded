#!/usr/bin/env bash
# Keeps every built dependency tree as assets of the ci-deps pre-release, so a
# job that misses the actions cache (evicted after a week unused, or saved on
# another ref) downloads the tree instead of rebuilding it. A rebuild also
# downloads every dependency's sources from upstream, which fails whenever one
# of those hosts errors or rate-limits.
#
#   fetch KEY PATH    unpacks KEY's tree into PATH, relative to the working
#                     directory. Writes found=true or found=false to
#                     $GITHUB_OUTPUT and never fails the job.
#   publish KEY PATH  packs PATH and uploads it, unless KEY is stored already.
#                     build_orca.yml runs it only for main and release branches.
#
# A tree is stored as <KEY>.<sha>.tar.zst.<aa..> parts, since a release asset
# is capped at 2 GiB, and a <KEY>.sha256 manifest naming them, uploaded last.
# The parts carry their archive's hash, so two jobs publishing the same KEY at
# once cannot mix their parts. Only the newest KEEP keys of each build leg are
# kept. The tag is not a version, so the in-app updater skips the release.
#
# Environment: GH_TOKEN, REPO.
set -uo pipefail

TAG=ci-deps
PART_SIZE=1900m
KEEP=3
# The trees hold third-party binaries, several under (L)GPL, so the release says
# where their licences and corresponding sources are.
NOTES="Built dependencies for CI, written by scripts/ci_prebuilt_deps.sh. Not an app release.

The archives hold third-party libraries, each under its own licence: see the licence files installed in each tree and THIRD_PARTY_NOTICES.txt in the repository. Sources: the URL and SHA-256 of each library are in deps/<Name>/<Name>.cmake, with the patches beside them, at the commit whose deps/ and build scripts produce the key in the asset name."

mode=${1:-}
key=${2:-}
path=${3:-}
manifest="$key.sha256"
work="${RUNNER_TEMP:-/tmp}/prebuilt-deps"
# Git Bash on Windows: a POSIX path, which its tools and gh both accept.
command -v cygpath > /dev/null && work=$(cygpath -u "$work")

out() { echo "$1" >> "${GITHUB_OUTPUT:-/dev/stdout}"; }

sha256() {
  if command -v sha256sum > /dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi
}

retry() {
  local i
  for i in 1 2 3; do
    "$@" && return 0
    echo "Attempt $i failed: $*" >&2
    [ "$i" -lt 3 ] && sleep $((i * 20))
  done
  return 1
}

have_tools() {
  local tool
  for tool in gh zstd tar split; do
    if ! command -v "$tool" > /dev/null; then
      echo "$tool is not installed, so prebuilt deps are not used here."
      return 1
    fi
  done
}

# Prints "id<TAB>name<TAB>created_at" for every asset of the release.
assets() {
  local id
  id=$(gh api "repos/$REPO/releases/tags/$TAG" --jq '.id' 2> /dev/null) || return 1
  gh api --paginate "repos/$REPO/releases/$id/assets?per_page=100" --jq '.[] | [.id, .name, .created_at] | @tsv'
}

# Whether the asset list $1 has this key's manifest.
stored() { awk -F'\t' -v m="$manifest" '$2 == m { found = 1 } END { exit !found }' <<< "$1"; }

fetch() {
  out "found=false"
  have_tools || return 0
  if ! gh release view "$TAG" -R "$REPO" > /dev/null 2>&1; then
    echo "No $TAG release, so no prebuilt deps."
    return 0
  fi
  local list
  list=$(retry assets) || return 0
  if ! stored "$list"; then
    echo "No prebuilt deps for $key."
    return 0
  fi
  rm -rf "$work"
  mkdir -p "$work"
  retry gh release download "$TAG" -R "$REPO" -p "$manifest" -D "$work" || return 0
  local part parts=()
  while read -r _ part; do
    part=${part#\*}
    retry gh release download "$TAG" -R "$REPO" -p "$part" -D "$work" || return 0
    parts+=("$part")
  done < "$work/$manifest"
  if [ ${#parts[@]} -eq 0 ] || ! (cd "$work" && sha256 -c "$manifest"); then
    echo "::warning title=Prebuilt deps::The stored parts of $key don't match its manifest, so the deps are built."
    return 0
  fi
  rm -rf "$path"
  # Extracts only the tree itself, so the archive cannot write elsewhere in the workspace.
  if ! (cd "$work" && cat "${parts[@]}") | zstd -dc | tar -xf - "$path"; then
    echo "::warning title=Prebuilt deps::Unpacking $key failed, so the deps are built."
    rm -rf "$path"
    return 0
  fi
  rm -rf "$work"
  if [ ! -d "$path" ]; then
    echo "::warning title=Prebuilt deps::$key holds no $path, so the deps are built."
    return 0
  fi
  echo "Unpacked prebuilt deps $key into $path."
  out "found=true"
}

ensure_release() {
  gh release view "$TAG" -R "$REPO" > /dev/null 2>&1 && return 0
  gh release create "$TAG" -R "$REPO" --prerelease --latest=false --title "CI dependency builds" --notes "$NOTES" \
    || gh release view "$TAG" -R "$REPO" > /dev/null 2>&1
}

# Deletes all but the newest KEEP keys of this key's build leg.
prune() {
  local leg="${key%-cache-orcaslicer_deps-build-*}-cache-orcaslicer_deps-build-"
  local list old name id
  list=$(assets) || return 0
  old=$(awk -F'\t' -v leg="$leg" 'index($2, leg) == 1 && $2 ~ /\.sha256$/ { print $3 "\t" $2 }' <<< "$list" \
    | sort -r | tail -n +$((KEEP + 1)) | cut -f2)
  for name in $old; do
    name=${name%.sha256}
    echo "Removing old prebuilt deps $name."
    while IFS=$'\t' read -r id _; do
      gh api -X DELETE "repos/$REPO/releases/assets/$id" > /dev/null || true
    done < <(awk -F'\t' -v k="$name" '$2 == k ".sha256" || index($2, k ".") == 1 { print $1 "\t" $2 }' <<< "$list")
  done
}

publish() {
  have_tools || return 0
  if [ ! -d "$path" ]; then
    echo "No $path to publish."
    return 0
  fi
  retry ensure_release || return 1
  local list
  list=$(retry assets) || return 1
  if stored "$list"; then
    echo "Prebuilt deps $key are stored already."
    return 0
  fi
  rm -rf "$work"
  mkdir -p "$work"
  tar -cf - "$path" | zstd -T0 -10 -q -o "$work/archive.tar.zst" || return 1
  local sum
  sum=$(sha256 "$work/archive.tar.zst" | cut -c1-12)
  (cd "$work" && split -b "$PART_SIZE" -a 2 archive.tar.zst "$key.$sum.tar.zst." && rm archive.tar.zst \
    && sha256 "$key.$sum".tar.zst.* > "$manifest") || return 1
  local part
  for part in "$work/$key.$sum".tar.zst.*; do
    retry gh release upload "$TAG" "$part" -R "$REPO" --clobber || return 1
  done
  retry gh release upload "$TAG" "$work/$manifest" -R "$REPO" --clobber || return 1
  rm -rf "$work"
  echo "Published prebuilt deps $key."
  # Keeps the notes of a release created before they named the licences.
  gh release edit "$TAG" -R "$REPO" --notes "$NOTES" > /dev/null || true
  prune
}

if [ -z "$key" ] || [ -z "$path" ]; then
  echo "Usage: $0 fetch|publish KEY PATH" >&2
  exit 2
fi
case "$mode" in
  fetch) fetch ;;
  publish) publish ;;
  *) echo "Usage: $0 fetch|publish KEY PATH" >&2; exit 2 ;;
esac
