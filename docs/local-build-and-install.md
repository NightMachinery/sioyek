# Local build and install (macOS)

How this fork is built and installed on the development machine. Kept here so
the procedure does not have to be rediscovered each time.

## Build

Run from the repository root:

```
SIOYEK_BUILD_INCREMENTAL_P=y SIOYEK_NIGHT_P=y MAKE_PARALLEL=8 ./build_mac.sh
```

- `SIOYEK_BUILD_INCREMENTAL_P=y` skips the release-only steps (bundling Qt,
  clean rebuilds) so repeated builds are fast. Object files land in the
  repository root, which is why it is full of `*.o` and `moc_*` files.
- `SIOYEK_NIGHT_P=y` enables this fork's additions, including the
  `sioyek://` URL scheme ([url-scheme.md](url-scheme.md)).
- Prerequisites come from Homebrew: `qt` (6.9 at the time of writing),
  `freeglut`, `mesa`, `harfbuzz`, `hiredis`.
- A full build takes several minutes; an incremental one after touching
  `ui.h` still recompiles most of `pdf_viewer/` because that header is
  included almost everywhere.
- On Apple Silicon the build includes `arm_acle.h` before Qt headers, which
  keeps older Qt 6 releases compatible with newer Apple Clang versions. The
  deployment target comes from `pdf_viewer_build_config.pro` and is also passed
  to the MuPDF build, so its libraries target the same minimum macOS version.
  When changing that target, rebuild MuPDF from a clean output directory: make
  does not detect changes in deployment-target compiler settings.
- The result is `build/sioyek.app`. Bundle resources (`prefs.config`,
  `keys.config`, shaders, tutorial) live in `Contents/Resources`.

### mupdf submodule gotcha

mupdf 1.26+ has nested submodules (brotli, zint, zxing-cpp). After bumping
the mupdf pointer, run:

```
git -C mupdf submodule update --init --recursive
```

or the mupdf build fails on a missing `brotli/encode.h`.

## Install without starting Sioyek, with rollback

Use this procedure on either Mac. It changes the installed app but does not
start or quit it. First save your work and close **all** Sioyek windows
normally. Keep it closed until the install or rollback finishes. The commands
below stop if a `sioyek` process is still running. Run the Bash snippets in
order and stop if any fails. They do not touch the user configuration or
document data.

In one terminal, select the candidate app and installer. On the build Mac, run
from the repository root:

```bash
set -e
set -o pipefail
installer="$PWD/scripts/install_mac.sh"
candidate="$PWD/build/sioyek.app"
```

On the second Mac, prepare the transferred files as described below, then set
`installer` and `candidate` to those paths instead. Run these snippets in a
Bash terminal and keep it open: `rollback_dir` holds that Mac's own backup.

Before replacing the app, check the candidate, available space, installed
signature, and signing identity. The installer needs Python 3 and `trash`.
It can fall back to ad hoc signing, but that can lose macOS privacy grants;
these checks require the stable local identity instead. If a check fails, stop
and resolve it before installing.

```bash
set -e
set -o pipefail
(
  set -e
  test -z "$(pgrep -x sioyek || true)" || { echo 'Close Sioyek first.'; exit 1; }
  test -x "$installer"
  test -x "$candidate/Contents/MacOS/sioyek"
  test -d /Applications/sioyek.app
  command -v python3
  command -v trash
  command -v macos-local-signing
  macos-local-signing ready 'Sioyek Local Signing'
  codesign --verify --deep --strict /Applications/sioyek.app
  df -h /private/tmp /Applications
  du -sh "$candidate" /Applications/sioyek.app
)
```

Ensure there is room for the incoming app, an installer staging copy, the
previous app and its rollback archive. The installer needs `/private/tmp` and
`/Applications` on the same filesystem for its atomic swap. If space is
insufficient, stop and free space manually. The backup procedure below assumes
an existing installation; a first install has no previous app to restore.

Create and verify a compressed backup **outside `/Applications`**. The archive
is not an app bundle and is not registered with LaunchServices. Record the
printed directory; `/private/tmp` is temporary and may be cleared on reboot.
Keep the archive and checksum until the new app has been checked and you no
longer need rollback.

```bash
set -e
set -o pipefail
test -z "$(pgrep -x sioyek || true)"
rollback_dir="$(mktemp -d /private/tmp/sioyek-rollback.XXXXXXXX)"
ditto -c -k --sequesterRsrc --keepParent /Applications/sioyek.app "$rollback_dir/previous.zip"
(cd "$rollback_dir"; shasum -a 256 previous.zip > previous.sha256; shasum -a 256 -c previous.sha256)
unzip -tq "$rollback_dir/previous.zip"
printf 'Rollback archive: %s\n' "$rollback_dir"
```

Install and verify, without restarting. The second stopped-process check is
intentional. The transferred installer works without a source tree: its
freshness check skips that check when `pdf_viewer/` is absent.

```bash
set -e
set -o pipefail
test -z "$(pgrep -x sioyek || true)"
test -n "${rollback_dir:-}"
(cd "$rollback_dir"; shasum -a 256 -c previous.sha256)
SIOYEK_BUILD_APP="$candidate" SIOYEK_INSTALL_APP=/Applications/sioyek.app SIOYEK_SIGNING_IDENTITY='Sioyek Local Signing' "$installer" --no-restart
SIOYEK_BUILD_APP="$candidate" SIOYEK_INSTALL_APP=/Applications/sioyek.app "$installer" --check
```

To restore the previous app, keep Sioyek stopped, verify the archive again,
extract it into the same private temporary directory, and use the installer to
sign, publish, and verify it. This does not restore or overwrite user data.
Keep the archive until you are satisfied with the restored app.

```bash
set -e
set -o pipefail
test -z "$(pgrep -x sioyek || true)"
(cd "$rollback_dir"; shasum -a 256 -c previous.sha256)
mkdir "$rollback_dir/restore"
ditto -x -k "$rollback_dir/previous.zip" "$rollback_dir/restore"
SIOYEK_BUILD_APP="$rollback_dir/restore/sioyek.app" SIOYEK_INSTALL_APP=/Applications/sioyek.app SIOYEK_SIGNING_IDENTITY='Sioyek Local Signing' "$installer" --allow-stale-build --no-restart
SIOYEK_BUILD_APP="$rollback_dir/restore/sioyek.app" SIOYEK_INSTALL_APP=/Applications/sioyek.app "$installer" --allow-stale-build --check
```

After verification, remove the extracted `restore` directory and, when rollback
is no longer needed, the archive directory. These are temporary copies created
by this procedure, not user configuration or documents.

## Install

The installed copy is `/Applications/sioyek.app`. Use the in-repo install
script from the repository root:

```
./scripts/install_mac.sh
```

To build and install in one step, pass `SIOYEK_INSTALL_P=y`:

```
SIOYEK_BUILD_INCREMENTAL_P=y SIOYEK_NIGHT_P=y SIOYEK_INSTALL_P=y MAKE_PARALLEL=8 ./build_mac.sh
```

What `scripts/install_mac.sh` does:

1. Checks that no source files under `pdf_viewer/` are newer than
   `build/sioyek.app/Contents/MacOS/sioyek` (pass `--allow-stale-build` to
   override).
2. Validates that both `build/sioyek.app` and any existing
   `/Applications/sioyek.app` are real `info.sioyek.sioyek` app bundles.
   Copies the build to a private temporary directory under `/private/tmp`.
3. Signs the copy with `Sioyek Local Signing` via
   [macos-local-signing](https://github.com/NightMachinery/macos-local-signing)
   (ad hoc if unavailable) and verifies the signature. Python 3 calls macOS
   `renamex_np` to publish the complete bundle atomically. The temporary
   directory and destination must share a filesystem. Copy, signing and swap
   failures leave the installed app intact. The installer sends the previous
   bundle to Trash and cleans up staging before registration or restart.
4. Refreshes LaunchServices (`lsregister -f /Applications/sioyek.app`) and
   unregisters `build/sioyek.app` so only `/Applications/sioyek.app` handles
   `info.sioyek.sioyek` and `sioyek://`.
5. Quits any running Sioyek cleanly via AppleEvent
   (`osascript -e 'tell application id "info.sioyek.sioyek" to quit'`), waits
   for exit, and launches `/Applications/sioyek.app` in the background with
   `open -g -a /Applications/sioyek.app` (pass `--no-restart` to skip). Because
   neither step takes focus, no screen lock is needed.
6. Verifies Mach-O `LC_UUID` parity between `build/sioyek.app` and
   `/Applications/sioyek.app`, bundle resource parity (`Info.plist`,
   `keys.config`, `prefs.config`), `codesign --verify --deep --strict`,
   LaunchServices resolution, and that every running `sioyek` PID maps the
   installed binary's inode.

Notes on signing and bundle layout:

- An ad hoc signature (`codesign --sign -`) identifies the app by the hash of
  that one build, so every rebuild loses macOS privacy grants such as folder
  access. The certificate signature identifies it by bundle id and
  certificate, which survive rebuilds. Create the identity once per Mac, at
  its screen (it shows one password dialog):
  `macos-local-signing ensure "Sioyek Local Signing"`.
- The bundle is owned by the current user, so neither copy nor signing needs
  `sudo`.
- Some signature is required, or macOS refuses to launch the freshly copied
  binary.
- Add nothing to the bundle after signing: an added file breaks the seal
  (`codesign --verify --deep --strict` reports "a sealed resource is missing
  or invalid"). Older layouts kept `*.db` files in `Contents/MacOS/`; sioyek
  on macOS now reads them only from `~/Library/Application Support/sioyek/`.
- A running sioyek keeps executing the old binary until restarted.

The `build-sioyek` shell function in the developer's dotfiles runs
`build_mac.sh` and delegates install, signing, restart, and verification to
`scripts/install_mac.sh`.

## Sanity checks after installing

Run the read-only verification mode from the repository root (optionally
checking for a specific command such as `copy_file_path`):

```
./scripts/install_mac.sh --check --expect-command copy_file_path
```

If a configured command is missing from the command palette, check both
executables from the repository root. Building leaves the installed app
unchanged. If only the first check finds the command (for example
`copy_file_path`), run `./scripts/install_mac.sh` before changing any key
bindings:

```
strings build/sioyek.app/Contents/MacOS/sioyek | grep -Fx copy_file_path
strings /Applications/sioyek.app/Contents/MacOS/sioyek | grep -Fx copy_file_path
```

Manual checks (covered automatically by `./scripts/install_mac.sh --check`):

```
codesign -dvv /Applications/sioyek.app 2>&1 | grep Authority  # Authority=Sioyek Local Signing
codesign --verify --deep --strict /Applications/sioyek.app   # no output when the seal is intact
grep -c file_selector_extensions /Applications/sioyek.app/Contents/Resources/prefs.config
```

With `SIOYEK_NIGHT_P=y`, `scripts/install_mac.sh --check` also verifies that
`sioyek://` links reach `/Applications/sioyek.app`; see the Testing section of
[url-scheme.md](url-scheme.md) for manual link tests.

## User configuration

The personal `prefs_user.config` and `keys_user.config` are hardlinked into
`~/.config/sioyek/` from a dotfiles repository, so edits to the copies inside
`pdf_viewer/` in this repository do not affect the installed configuration.

## Transfer the build to a second Apple Silicon Mac

The incremental app links Homebrew Qt and hiredis dynamically. It is not a
self-contained app. Transfer only the built app archive, installer, and their
checksums; do not build or install packages on the second Mac as part of this
procedure. On the build Mac, from the repository root:

```bash
set -e
set -o pipefail
transfer_dir="$(mktemp -d /private/tmp/sioyek-transfer.XXXXXXXX)"
ditto -c -k --sequesterRsrc --keepParent build/sioyek.app "$transfer_dir/sioyek-build.zip"
cp scripts/install_mac.sh "$transfer_dir/install_mac.sh"
(cd "$transfer_dir"; shasum -a 256 sioyek-build.zip install_mac.sh > SHA256SUMS; shasum -a 256 -c SHA256SUMS)
printf 'Transfer directory: %s\n' "$transfer_dir"
```

When the second Mac reconnects, copy that directory over SSH. Replace the
placeholder with the target's SSH destination. This creates a new temporary
directory on the target and prints its path. Copy the path into the next
terminal on the target.

```bash
set -e
set -o pipefail
target='user@host'
remote_dir="$(ssh "$target" 'mktemp -d /private/tmp/sioyek-transfer.XXXXXXXX')"
[[ "$remote_dir" =~ ^/private/tmp/sioyek-transfer\.[A-Za-z0-9]+$ ]]
tar -C "$transfer_dir" -cf - sioyek-build.zip install_mac.sh SHA256SUMS | ssh "$target" "tar -C '$remote_dir' -xf -"
printf 'Target directory: %s\n' "$remote_dir"
```

If the Mac is still offline, copy the same directory using removable media.
On the target, set `transfer_dir` to the **absolute path** of the copied
directory, then verify both files before extraction:

```bash
set -e
set -o pipefail
transfer_dir='/absolute/path/to/copied/sioyek-transfer'
(cd "$transfer_dir"; shasum -a 256 -c SHA256SUMS)
mkdir "$transfer_dir/unpacked"
ditto -x -k "$transfer_dir/sioyek-build.zip" "$transfer_dir/unpacked"
installer="$transfer_dir/install_mac.sh"
candidate="$transfer_dir/unpacked/sioyek.app"
```

Before installing, inspect architecture, minimum macOS version, and linked
libraries. The target must be Apple Silicon, run at least the binary's minimum
macOS version, and already have compatible Homebrew libraries at every absolute
path listed by `otool`. Compare the target Qt and hiredis library versions with
those required by the binary; the target Qt 6 release must provide the APIs
used by the build. A differently named hiredis library does not satisfy the
recorded path. If anything is missing or compatibility is uncertain, stop;
do not attempt the install until the dependencies are available.

```bash
set -e
set -o pipefail
uname -m
sw_vers -productVersion
lipo -archs "$candidate/Contents/MacOS/sioyek"
otool -l "$candidate/Contents/MacOS/sioyek" | awk '$1 == "minos" && !seen { print; seen=1 }'
otool -L "$candidate/Contents/MacOS/sioyek"
```

For each `/opt/homebrew/...` dependency shown, check that its exact path exists
on the target and use `otool -L '<exact library path>'` to inspect its current
and compatibility versions. System libraries under `/usr/lib` and
`/System/Library` come with macOS. The full Homebrew `qt` formula creates the
`/opt/homebrew/opt/qt` path; the split Qt formulae alone may not. hiredis 1.5
renamed its library to `libhiredis.1.dylib`, whereas older builds may request
`libhiredis.1.1.0.dylib`. If the library is ABI compatible but has a different
name, an `install_name_tool -change <old-path> <new-path> "$candidate/Contents/MacOS/sioyek"`
can repoint the **unpacked** candidate before the installer signs it. Recheck
with `otool -L`; renaming alone does not establish ABI compatibility.

Check the target has enough free space for the transferred archive, unpacked
app, its own rollback archive, and the installer's staging copy. Then follow
**Install without starting Sioyek, with rollback** above, using these
`installer` and `candidate` variables. Its rollback archive must be made from
the target's existing app, not copied from the build Mac.

`macdeployqt` has produced incomplete bundles for this project, including
missing Qt components and brotli, so this procedure checks the target's
existing Homebrew dependencies instead.

After verification and once rollback is no longer needed, remove the temporary
transfer and rollback directories created by this procedure. The user's
configuration, history, and documents are separate and must not be deleted.
