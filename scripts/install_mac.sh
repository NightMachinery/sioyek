#!/usr/bin/env bash
set -euo pipefail

# Install build/sioyek.app into /Applications/sioyek.app on macOS, sign it,
# refresh LaunchServices, restart Sioyek cleanly in the background (without
# taking focus), and verify bundle, signature, LaunchServices, and live-process
# parity.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

BUILD_APP="${SIOYEK_BUILD_APP:-${REPO_ROOT}/build/sioyek.app}"
INSTALL_APP="${SIOYEK_INSTALL_APP:-/Applications/sioyek.app}"
SIGNING_IDENTITY="${SIOYEK_SIGNING_IDENTITY:-Sioyek Local Signing}"
BUNDLE_ID="info.sioyek.sioyek"
LSREGISTER="/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"

VERIFY_ONLY=0
NO_RESTART=0
ALLOW_STALE_BUILD=0
EXPECT_COMMANDS=()

usage() {
    cat <<'EOF'
Usage: scripts/install_mac.sh [OPTIONS]

Install build/sioyek.app into /Applications/sioyek.app, sign it, refresh
LaunchServices, restart Sioyek cleanly in the background (open -g, no focus),
and verify that the installed bundle and running process match the build.

Options:
  --check, --verify-only   Verify installed bundle, signature, LaunchServices,
                           and running process without modifying anything.
  --no-restart             Install, sign, refresh LaunchServices, and verify
                           without quitting or launching Sioyek.
  --allow-stale-build      Do not fail if files under pdf_viewer/ are newer
                           than build/sioyek.app.
  --expect-command NAME    Also verify NAME appears in the installed binary
                           (repeatable).
  -h, --help               Show this help.
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --check|--verify-only)
            VERIFY_ONLY=1
            shift
            ;;
        --no-restart)
            NO_RESTART=1
            shift
            ;;
        --allow-stale-build)
            ALLOW_STALE_BUILD=1
            shift
            ;;
        --expect-command)
            if [[ $# -lt 2 ]]; then
                echo "error: --expect-command requires a command name" >&2
                exit 2
            fi
            EXPECT_COMMANDS+=("$2")
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

BUILD_BIN="${BUILD_APP}/Contents/MacOS/sioyek"
INSTALL_BIN="${INSTALL_APP}/Contents/MacOS/sioyek"

macho_uuid() {
    otool -l "$1" | awk '/cmd LC_UUID/{found=1} found && /uuid / && !seen {print $2; seen=1}'
}

file_inode() {
    /usr/bin/stat -f '%i' "$1"
}

running_sioyek_pids() {
    pgrep -x sioyek || true
}

pid_exec_info() {
    local pid="$1"
    lsof -nP -d txt -a -p "${pid}" -F in 2>/dev/null | awk '
        done { next }
        /^i/ { inode = substr($0, 2); next }
        /^n/ { path = substr($0, 2); print inode "\t" path; done = 1 }
    '
}

check_source_freshness() {
    if [[ "${ALLOW_STALE_BUILD}" -eq 1 ]]; then
        return 0
    fi
    if [[ ! -d "${REPO_ROOT}/pdf_viewer" ]]; then
        return 0
    fi
    local newer
    newer="$(find "${REPO_ROOT}/pdf_viewer" -type f \
        ! -name '*.o' \
        ! -name '.DS_Store' \
        ! -name '*_user.config' \
        -newer "${BUILD_BIN}" 2>/dev/null || true)"
    if [[ -n "${newer}" ]]; then
        echo "error: source files under pdf_viewer/ are newer than ${BUILD_BIN}:" >&2
        printf '%s\n' "${newer}" | sed 's/^/  /' >&2
        echo "Rebuild first (SIOYEK_BUILD_INCREMENTAL_P=y SIOYEK_NIGHT_P=y MAKE_PARALLEL=8 ./build_mac.sh), or pass --allow-stale-build." >&2
        return 1
    fi
}

validate_bundle_path() {
    local label="$1" path="$2" must_exist="$3"

    if [[ -z "${path}" || "${path}" != /* || "${path}" == "/" ]]; then
        echo "error: ${label} must be a non-root absolute path: '${path}'" >&2
        exit 1
    fi
    case "/${path}/" in
        */../*)
            echo "error: ${label} must not contain '..' segments: '${path}'" >&2
            exit 1
            ;;
    esac

    local base base_lc
    base="$(basename "${path}")"
    base_lc="$(printf '%s' "${base}" | tr '[:upper:]' '[:lower:]')"
    if [[ "${base_lc}" != "sioyek.app" ]]; then
        echo "error: ${label} must end in sioyek.app: '${path}'" >&2
        exit 1
    fi

    if [[ -L "${path}" ]]; then
        echo "error: ${label} must not be a symlink: '${path}'" >&2
        exit 1
    fi

    if [[ -e "${path}" ]]; then
        if [[ ! -d "${path}" ]]; then
            echo "error: ${label} exists but is not a directory: '${path}'" >&2
            exit 1
        fi
        local plist="${path}/Contents/Info.plist"
        local actual_id=""
        if [[ -f "${plist}" ]]; then
            actual_id="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleIdentifier' "${plist}" 2>/dev/null || true)"
        fi
        if [[ "${actual_id}" != "${BUNDLE_ID}" || ! -f "${path}/Contents/MacOS/sioyek" ]]; then
            echo "error: ${label} is not a valid ${BUNDLE_ID} app bundle: '${path}' (CFBundleIdentifier='${actual_id:-<missing>}')" >&2
            exit 1
        fi
    elif [[ "${must_exist}" -eq 1 ]]; then
        echo "error: ${label} does not exist: '${path}'" >&2
        exit 1
    fi
}

exchange_bundle() {
    # Darwin renamex_np never falls back to copying across filesystems.
    # After a swap, the old bundle occupies the candidate path.
    python3 - "${candidate}" "${INSTALL_APP}" <<'PYTHON'
import ctypes
import os
import sys

source, target = map(os.fsencode, sys.argv[1:])
RENAME_SWAP, RENAME_EXCL = 2, 4
flags = RENAME_SWAP if os.path.exists(target) else RENAME_EXCL
if ctypes.CDLL(None, use_errno=True).renamex_np(source, target, flags):
    error = ctypes.get_errno()
    raise OSError(error, os.strerror(error), os.fsdecode(target))
PYTHON
}

# Scope cleanup to this step, including failures before publication.
publish_bundle() (
    local stage candidate candidate_inode=""
    stage="$(mktemp -d /private/tmp/sioyek-install.XXXXXXXX)"
    candidate="${stage}/sioyek.app"
    cleanup_stage() {
        if [[ -d "${candidate}" && -n "${candidate_inode}" &&
              "$(file_inode "${candidate}")" != "${candidate_inode}" ]]; then
            # Never recursively delete the previous installation.
            if ! trash "${candidate}" || [[ -e "${candidate}" ]]; then
                if [[ -e "${candidate}" ]]; then
                    if [[ "$(file_inode "${INSTALL_APP}")" != "${candidate_inode}" ]] ||
                       ! exchange_bundle; then
                        echo "error: previous app retained at ${candidate}" >&2
                        exit 1
                    fi
                fi
                rm -rf -- "${stage}"
                exit 1
            fi
        fi
        rm -rf -- "${stage}"
    }
    trap cleanup_stage EXIT
    trap 'exit 1' HUP INT TERM
    cp -R "${BUILD_APP}" "${candidate}"
    if command -v macos-local-signing >/dev/null 2>&1 &&
        macos-local-signing ready "${SIGNING_IDENTITY}" >/dev/null 2>&1; then
        echo "Signing ${candidate} with '${SIGNING_IDENTITY}'..."
        macos-local-signing codesign "${SIGNING_IDENTITY}" --force --deep "${candidate}"
    else
        echo "Warning: '${SIGNING_IDENTITY}' unavailable; falling back to ad-hoc codesign." >&2
        codesign --force --deep --sign - "${candidate}"
    fi

    codesign --verify --deep --strict "${candidate}"

    candidate_inode="$(file_inode "${candidate}")"
    exchange_bundle
)

install_and_sign() {
    validate_bundle_path "BUILD_APP" "${BUILD_APP}" 1
    validate_bundle_path "INSTALL_APP" "${INSTALL_APP}" 0

    if [[ ! -x "${BUILD_BIN}" ]]; then
        echo "error: built binary not found: ${BUILD_BIN}" >&2
        echo "Build first: SIOYEK_BUILD_INCREMENTAL_P=y SIOYEK_NIGHT_P=y MAKE_PARALLEL=8 ./build_mac.sh" >&2
        exit 1
    fi

    check_source_freshness

    if [[ -e "${INSTALL_APP}" ]] && ! command -v trash >/dev/null; then
        echo "error: trash is required to retain the previous installation." >&2
        exit 1
    fi
    publish_bundle

    if [[ -x "${LSREGISTER}" ]]; then
        "${LSREGISTER}" -f "${INSTALL_APP}"
        "${LSREGISTER}" -u "${BUILD_APP}" >/dev/null 2>&1 || true
    fi
}

restart_app() {
    local old_pids pid i remaining
    old_pids="$(running_sioyek_pids)"

    if [[ -n "${old_pids}" ]]; then
        local pid_list
        pid_list="$(printf '%s\n' "${old_pids}" | tr '\n' ' ' | sed 's/[[:space:]]*$//')"
        echo "Quitting running Sioyek cleanly (PIDs: ${pid_list})..."
        osascript -e "tell application id \"${BUNDLE_ID}\" to quit" >/dev/null 2>&1 || true

        for ((i = 0; i < 60; i++)); do
            remaining=""
            for pid in ${old_pids}; do
                if kill -0 "${pid}" 2>/dev/null; then
                    remaining="${remaining} ${pid}"
                fi
            done
            if [[ -z "${remaining}" ]]; then
                break
            fi
            sleep 0.25
        done

        if [[ -n "${remaining}" ]]; then
            echo "error: Sioyek did not exit cleanly within 15s (remaining PIDs:${remaining})." >&2
            echo "Close it cleanly (to preserve unsaved drawings/session) and re-run." >&2
            exit 1
        fi
    fi

    echo "Launching ${INSTALL_APP} in background (open -g, no focus)..."
    open -g -a "${INSTALL_APP}"

    local expected_inode
    expected_inode="$(file_inode "${INSTALL_BIN}")"

    for ((i = 0; i < 60; i++)); do
        local pids info proc_inode proc_path
        pids="$(running_sioyek_pids)"
        for pid in ${pids}; do
            info="$(pid_exec_info "${pid}")"
            proc_inode="${info%%$'\t'*}"
            proc_path="${info#*$'\t'}"
            if [[ "${proc_inode}" == "${expected_inode}" && "${proc_path}" == "${INSTALL_BIN}" ]]; then
                echo "Running Sioyek verified: PID ${pid}, inode ${proc_inode}."
                return 0
            fi
        done
        sleep 0.25
    done

    echo "error: launched ${INSTALL_APP}, but no process mapping inode ${expected_inode} appeared within 15s." >&2
    exit 1
}

verify_install() {
    local failures=0

    validate_bundle_path "BUILD_APP" "${BUILD_APP}" 1
    validate_bundle_path "INSTALL_APP" "${INSTALL_APP}" 1

    if [[ ! -x "${BUILD_BIN}" ]]; then
        echo "FAIL: built binary missing: ${BUILD_BIN}" >&2
        return 1
    fi
    if [[ ! -x "${INSTALL_BIN}" ]]; then
        echo "FAIL: installed binary missing: ${INSTALL_BIN}" >&2
        return 1
    fi

    if ! check_source_freshness; then
        failures=$((failures + 1))
    fi

    local build_uuid install_uuid
    build_uuid="$(macho_uuid "${BUILD_BIN}")"
    install_uuid="$(macho_uuid "${INSTALL_BIN}")"
    if [[ -z "${build_uuid}" || "${build_uuid}" != "${install_uuid}" ]]; then
        echo "FAIL: Mach-O UUID mismatch: build=${build_uuid:-<none>} installed=${install_uuid:-<none>}" >&2
        echo "      Run scripts/install_mac.sh to install build/sioyek.app." >&2
        failures=$((failures + 1))
    else
        echo "OK: Mach-O UUID matches (${install_uuid})"
    fi

    local rel
    for rel in Contents/Info.plist Contents/Resources/keys.config Contents/Resources/prefs.config; do
        if ! cmp -s "${BUILD_APP}/${rel}" "${INSTALL_APP}/${rel}"; then
            echo "FAIL: bundle file differs from build: ${rel}" >&2
            failures=$((failures + 1))
        fi
    done

    if codesign --verify --deep --strict "${INSTALL_APP}" 2>&1; then
        local sig_line
        sig_line="$(codesign -dvv "${INSTALL_APP}" 2>&1 | awk '/^(Authority|Signature)=/ && !seen {print; seen=1}')"
        echo "OK: codesign verified (${sig_line:-signed})"
    else
        echo "FAIL: codesign --verify --deep --strict failed for ${INSTALL_APP}" >&2
        failures=$((failures + 1))
    fi

    local cmd
    # macOS Bash 3.2 treats empty arrays as unset under nounset.
    for cmd in ${EXPECT_COMMANDS[@]+"${EXPECT_COMMANDS[@]}"}; do
        if strings "${INSTALL_BIN}" | grep -Fx "${cmd}" >/dev/null; then
            echo "OK: binary contains command '${cmd}'"
        else
            echo "FAIL: installed binary lacks command '${cmd}'" >&2
            failures=$((failures + 1))
        fi
    done

    local ls_bundle_path
    ls_bundle_path="$(osascript -l JavaScript -e "ObjC.import('AppKit'); const u = $.NSWorkspace.sharedWorkspace.URLForApplicationWithBundleIdentifier('${BUNDLE_ID}'); u ? u.path.js : '';" 2>/dev/null || true)"
    if [[ "${ls_bundle_path}" != "${INSTALL_APP}" ]]; then
        echo "FAIL: LaunchServices resolves ${BUNDLE_ID} to '${ls_bundle_path:-<none>}', expected '${INSTALL_APP}'" >&2
        failures=$((failures + 1))
    else
        echo "OK: LaunchServices bundle ID ${BUNDLE_ID} -> ${ls_bundle_path}"
    fi

    local url_scheme
    url_scheme="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleURLTypes:0:CFBundleURLSchemes:0' "${INSTALL_APP}/Contents/Info.plist" 2>/dev/null || true)"
    if [[ "${url_scheme}" == "sioyek" ]]; then
        local ls_url_path
        ls_url_path="$(osascript -l JavaScript -e "ObjC.import('AppKit'); const u = $.NSWorkspace.sharedWorkspace.URLForApplicationToOpenURL($.NSURL.URLWithString('sioyek://open')); u ? u.path.js : '';" 2>/dev/null || true)"
        if [[ "${ls_url_path}" != "${INSTALL_APP}" ]]; then
            echo "FAIL: LaunchServices resolves sioyek://open to '${ls_url_path:-<none>}', expected '${INSTALL_APP}'" >&2
            failures=$((failures + 1))
        else
            echo "OK: LaunchServices URL scheme sioyek:// -> ${ls_url_path}"
        fi
    fi

    local expected_inode pids pid info proc_inode proc_path matched=0
    expected_inode="$(file_inode "${INSTALL_BIN}")"
    pids="$(running_sioyek_pids)"
    if [[ -z "${pids}" ]]; then
        if [[ "${VERIFY_ONLY}" -eq 0 && "${NO_RESTART}" -eq 0 ]]; then
            echo "FAIL: no running sioyek process found after launch" >&2
            failures=$((failures + 1))
        else
            echo "OK: no running sioyek process (installed bundle verified)"
        fi
    else
        for pid in ${pids}; do
            info="$(pid_exec_info "${pid}")"
            proc_inode="${info%%$'\t'*}"
            proc_path="${info#*$'\t'}"
            if [[ "${proc_inode}" != "${expected_inode}" || "${proc_path}" != "${INSTALL_BIN}" ]]; then
                echo "FAIL: running PID ${pid} maps inode=${proc_inode:-<unknown>} path=${proc_path:-<unknown>} (expected inode=${expected_inode} path=${INSTALL_BIN})" >&2
                echo "      Quit and relaunch Sioyek to pick up the installed build." >&2
                failures=$((failures + 1))
            else
                echo "OK: running PID ${pid} maps installed binary (inode ${proc_inode})"
                matched=$((matched + 1))
            fi
        done
    fi

    return "${failures}"
}

[[ "${BASH_SOURCE[0]}" == "$0" ]] || return 0

if [[ "${VERIFY_ONLY}" -eq 1 ]]; then
    verify_install
    exit $?
fi

install_and_sign

if [[ "${NO_RESTART}" -eq 0 ]]; then
    restart_app
fi

verify_install
