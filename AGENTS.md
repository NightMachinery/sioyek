# Sioyek development

After completing and verifying a task that changes the Sioyek app, install the verified build locally using the established platform-specific install workflow.

On macOS, run `./scripts/install_mac.sh` (pass `--expect-command <name>` when adding or changing a command, or run `SIOYEK_BUILD_INCREMENTAL_P=y SIOYEK_NIGHT_P=y SIOYEK_INSTALL_P=y MAKE_PARALLEL=8 ./build_mac.sh`). It replaces `/Applications/sioyek.app`, signs and verifies the bundle, refreshes LaunchServices, quits any running Sioyek cleanly via AppleEvent, launches the installed build in the background (`open -g -a /Applications/sioyek.app`), and verifies that the installed Mach-O UUID and the running process's executable inode match `build/sioyek.app`. Because graceful quit and `open -g` do not take focus, no screen lock is needed for routine install and restart; only take the screen lock if a task performs interactive GUI steps that take focus.

Before reporting completion on macOS, ensure `./scripts/install_mac.sh --check` exits 0.

Never stage or back up app copies in `/Applications`. At task end, remove your own staging copies and scratch. Remove your finished worktrees only after checking for uncommitted work and unpushed commits. Keep any worktree with either.
