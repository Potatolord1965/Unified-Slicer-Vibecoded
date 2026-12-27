#!/usr/bin/env bash
# Keeps CI build trees as assets of a pre-release, which have no total size cap,
# unlike the 10 GB actions cache, which evicts the least recently used entries
# once it is full.
#
# The ci-deps release holds the built dependencies, so a job that misses the
# actions cache downloads them instead of rebuilding them, which also
# downloads every dependency's sources from upstream. The ci-ccache release
# holds each build leg's compiler cache.
#
#   fetch KEY PATH        unpacks KEY's tree into PATH, relative to the working
#                         directory.
#   fetch-newest PATH LEG...
#                         unpacks the newest key of any LEG.
#   publish KEY PATH      packs PATH and uploads it, unless KEY is stored already.
#
# The fetch modes write found=true or found=false to $GITHUB_OUTPUT and never
# fail the job. A key is <LEG>-<id>, where the id has no '-'. A tree is stored
# as <KEY>.<sha>.tar.zst.<aa..> parts, since a release asset is capped at
# 2 GiB, and a <KEY>.sha256 manifest naming them, uploaded last. The parts carry
# their archive's hash, so two jobs publishing the same KEY at once cannot mix
# their parts. Publishing keeps only the newest KEEP keys of its leg, and drops
# every key starting with STALE_PREFIX that is older than STALE_DAYS. Tags are
# not versions, so the in-app updater skips these releases.
#
# Environment: GH_TOKEN, REPO, and optionally TAG (default ci-deps), KEEP
# (default 3), LEVEL (zstd level, default 10), STALE_PREFIX and STALE_DAYS.
set -uo pipefail

TAG=${TAG:-ci-deps}
KEEP=${KEEP:-3}
LEVEL=${LEVEL:-10}
PART_SIZE=1900m

mode=${1:-}
key=
path=
case "$mode" in
  fetch | publish) key=${2:-}; path=${3:-} ;;
  fetch-newest) path=${2:-} ;;
esac
work="${RUNNER_TEMP:-/tmp}/release-cache-$TAG"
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
      echo "$tool is not installed, so $TAG is not used here."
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
stored() { awk -F'\t' -v m="$key.sha256" '$2 == m { found = 1 } END { exit !found }' <<< "$1"; }

# Prints "created_at<TAB>key" for every stored key in the asset list $1 whose
# leg is $2, newest first.
leg_keys() {
  awk -F'\t' -v leg="$2" '$2 ~ /\.sha256$/ {
    k = $2; sub(/\.sha256$/, "", k); l = k; sub(/-[^-]*$/, "", l)
    if (l == leg) print $3 "\t" k
  }' <<< "$1" | sort -r
}

# Deletes key $2's manifest and parts, given the asset list $1.
delete_key() {
  local id
  echo "Removing $2 from $TAG."
  while IFS=$'\t' read -r id _; do
    gh api -X DELETE "repos/$REPO/releases/assets/$id" > /dev/null || true
  done < <(awk -F'\t' -v k="$2" '$2 == k ".sha256" || index($2, k ".") == 1 { print $1 "\t" $2 }' <<< "$1")
}

# Unpacks key $key, which the asset list $1 holds.
unpack() {
  local manifest="$key.sha256"
  rm -rf "$work"
  mkdir -p "$work"
  retry gh release download "$TAG" -R "$REPO" -p "$manifest" -D "$work" || return 1
  local part parts=()
  while read -r _ part; do
    part=${part#\*}
    retry gh release download "$TAG" -R "$REPO" -p "$part" -D "$work" || return 1
    parts+=("$part")
  done < "$work/$manifest"
  if [ ${#parts[@]} -eq 0 ] || ! (cd "$work" && sha256 -c "$manifest"); then
    echo "::warning title=$TAG::The stored parts of $key don't match its manifest."
    return 1
  fi
  rm -rf "$path"
  # Through files, not pipes: pipes in Git Bash on Windows are slow, which made
  # a 1.4 GB compiler cache take minutes to unpack. Extracts only the tree
  # itself, so the archive cannot write elsewhere in the workspace.
  if ! (cd "$work" && cat "${parts[@]}" > archive.tar.zst && rm -f "${parts[@]}" \
      && zstd -d -q --rm -T0 archive.tar.zst -o archive.tar) || ! tar -xf "$work/archive.tar" "$path"; then
    echo "::warning title=$TAG::Unpacking $key failed."
    rm -rf "$path"
    return 1
  fi
  rm -rf "$work"
  if [ ! -d "$path" ]; then
    echo "::warning title=$TAG::$key holds no $path."
    return 1
  fi
  echo "Unpacked $key from $TAG into $path."
  out "found=true"
}

# Prints the asset list, or nothing when the release doesn't exist yet.
fetch_list() {
  if ! gh release view "$TAG" -R "$REPO" > /dev/null 2>&1; then
    echo "No $TAG release yet." >&2
    return 1
  fi
  retry assets
}

fetch() {
  out "found=false"
  have_tools || return 0
  local list
  list=$(fetch_list) || return 0
  if ! stored "$list"; then
    echo "$TAG has no $key."
    return 0
  fi
  unpack "$list" || true
}

# The newest key of any of the legs, not the first leg that has one: a pull
# request's own cache goes stale once main moves on (a version bump on main
# changes every file), and main's newer one then serves it better.
fetch_newest() {
  out "found=false"
  have_tools || return 0
  local list leg
  list=$(fetch_list) || return 0
  key=$(for leg in "$@"; do leg_keys "$list" "$leg"; done | sort -r | head -1 | cut -f2)
  if [ -z "$key" ]; then
    echo "$TAG has nothing for $*."
    return 0
  fi
  unpack "$list" || true
}

# The deps trees hold third-party binaries, several under (L)GPL, so that release says
# where their licences and corresponding sources are.
notes() {
  echo "Build trees for CI, written by scripts/ci_release_cache.sh. Not an app release."
  [ "$TAG" = ci-deps ] || return 0
  echo
  echo "The archives hold third-party libraries, each under its own licence: see the licence files installed in each tree and THIRD_PARTY_NOTICES.txt in the repository. Sources: the URL and SHA-256 of each library are in deps/<Name>/<Name>.cmake, with the patches beside them, at the commit whose deps/ and build scripts produce the key in the asset name."
}

ensure_release() {
  gh release view "$TAG" -R "$REPO" > /dev/null 2>&1 && return 0
  gh release create "$TAG" -R "$REPO" --prerelease --latest=false --title "CI build cache ($TAG)" \
    --notes "$(notes)" \
    || gh release view "$TAG" -R "$REPO" > /dev/null 2>&1
}

# Deletes all but the newest KEEP keys of this key's leg, and stale keys.
prune() {
  local list name cutoff
  list=$(assets) || return 0
  while read -r name; do
    delete_key "$list" "$name"
  done < <(leg_keys "$list" "${key%-*}" | tail -n +$((KEEP + 1)) | cut -f2)
  if [ -z "${STALE_PREFIX:-}" ] || [ -z "${STALE_DAYS:-}" ]; then
    return 0
  fi
  cutoff=$(date -u -d "-$STALE_DAYS days" +%FT%TZ 2> /dev/null || date -u -v-"$STALE_DAYS"d +%FT%TZ)
  while read -r name; do
    delete_key "$list" "$name"
  done < <(awk -F'\t' -v p="$STALE_PREFIX" -v c="$cutoff" \
    'index($2, p) == 1 && $2 ~ /\.sha256$/ && $3 < c { k = $2; sub(/\.sha256$/, "", k); print k }' <<< "$list")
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
    echo "$TAG has $key already."
    return 0
  fi
  rm -rf "$work"
  mkdir -p "$work"
  # A pipe here measured faster than going through a file on Windows (1.4 vs
  # 2.5 minutes for the compiler cache), unlike unpacking.
  tar -cf - "$path" | zstd -T0 -"$LEVEL" -q -o "$work/archive.tar.zst" || return 1
  local sum
  sum=$(sha256 "$work/archive.tar.zst" | cut -c1-12)
  (cd "$work" && split -b "$PART_SIZE" -a 2 archive.tar.zst "$key.$sum.tar.zst." && rm archive.tar.zst \
    && sha256 "$key.$sum".tar.zst.* > "$key.sha256") || return 1
  local part
  for part in "$work/$key.$sum".tar.zst.*; do
    retry gh release upload "$TAG" "$part" -R "$REPO" --clobber || return 1
  done
  retry gh release upload "$TAG" "$work/$key.sha256" -R "$REPO" --clobber || return 1
  rm -rf "$work"
  echo "Published $key to $TAG."
  # Keeps the notes of a release created before they named the licences.
  [ "$TAG" != ci-deps ] || gh release edit "$TAG" -R "$REPO" --notes "$(notes)" > /dev/null || true
  prune
}

usage() {
  echo "Usage: $0 fetch|publish KEY PATH, or $0 fetch-newest PATH LEG..." >&2
  exit 2
}
[ -n "$path" ] || usage
case "$mode" in
  fetch) [ -n "$key" ] || usage; fetch ;;
  fetch-newest) shift 2; [ $# -gt 0 ] || usage; fetch_newest "$@" ;;
  publish) [ -n "$key" ] || usage; publish ;;
  *) usage ;;
esac
