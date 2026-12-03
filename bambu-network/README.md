# Bambu network library

Unified Slicer can swap Bambu Lab's closed network plug-in for
[Open Bambu Networking](https://github.com/persano/open-bamboo-networking)
(AGPL-3.0), patched to keep every saved Bambu account connected at once. The
Accounts tab offers the swap; see `docs/HLSD/bambu-network.md`.

- `upstream.env`: the upstream repository, the commit the patches apply to, and
  the plug-in ABI series the build reports (`<ABI>.99`).
- `patches/`: our changes, applied in order with `git apply`.

`.github/workflows/bambu_network.yml` builds the patched library for Windows
x64, Linux x64 and macOS arm64, runs its tests, and publishes it to the
`bambu-network-latest` prerelease with a signed `.sha256` per file.

The build is clean-room: upstream compiles in no key taken from Bambu's software
(from v0.2.74 on). Pin only commits that keep it that way.

To move to a newer upstream commit, change `OBN_COMMIT`, rebase the patches
(`git am` them onto the new commit, fix conflicts, `git format-patch`), and run
the library's tests.
