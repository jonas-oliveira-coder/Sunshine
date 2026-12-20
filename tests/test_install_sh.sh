#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
INSTALL_SH="${ROOT_DIR}/install.sh"
PORTABLE_SH="${ROOT_DIR}/packaging/linux/install-portable.sh"

pass() { echo "[PASS] $1"; }
fail() { echo "[FAIL] $1" >&2; exit 1; }

# 1. Syntax check
bash -n "${INSTALL_SH}" || fail "syntax check install.sh"
bash -n "${PORTABLE_SH}" || fail "syntax check install-portable.sh"
pass "syntax checks"

# 2. --help
"${INSTALL_SH}" --help >/dev/null || fail "--help failed"
pass "--help"

# 3. --check-only --skip-system
"${INSTALL_SH}" --check-only --skip-system >/dev/null || fail "--check-only failed"
pass "--check-only --skip-system"

# Prepare temp workspace and mock bundle
TMP_WORK="$(mktemp -d)"
trap 'rm -rf "${TMP_WORK}"' EXIT

BUNDLE_SRC="${TMP_WORK}/bundle_src"
mkdir -p "${BUNDLE_SRC}"
cp "$(type -P true)" "${BUNDLE_SRC}/sunshine"
chmod +x "${BUNDLE_SRC}/sunshine"
printf '#!/usr/bin/env bash\necho ok\n' > "${BUNDLE_SRC}/sunshine-display-ctl"
chmod +x "${BUNDLE_SRC}/sunshine-display-ctl"
printf '{"apps":[]}\n' > "${BUNDLE_SRC}/apps.bazzite.json"
printf '# udev rule\n' > "${BUNDLE_SRC}/99-sunshine-bazzite.rules"

BUNDLE_TAR="${TMP_WORK}/sunshine-bazzite-portable.tar.gz"
tar -czf "${BUNDLE_TAR}" -C "${BUNDLE_SRC}" .

# 4. Bad checksum must abort before touching HOME
FAKE_HOME="${TMP_WORK}/home"
mkdir -p "${FAKE_HOME}/.local/bin"
printf 'existing-sunshine\n' > "${FAKE_HOME}/.local/bin/sunshine"
printf '0000000000000000000000000000000000000000000000000000000000000000  sunshine-bazzite-portable.tar.gz\n' > "${TMP_WORK}/SHA256SUMS.txt"

if HOME="${FAKE_HOME}" "${INSTALL_SH}" --local-bundle "${BUNDLE_TAR}" --checksum-file "${TMP_WORK}/SHA256SUMS.txt" --skip-system --yes >/dev/null 2>&1; then
  fail "expected checksum mismatch to fail"
fi
grep -q "existing-sunshine" "${FAKE_HOME}/.local/bin/sunshine" || fail "existing binary was overwritten on bad checksum"
pass "checksum mismatch aborts safely"

# 5. Valid bundle install (preserves existing apps.json)
(cd "${TMP_WORK}" && sha256sum sunshine-bazzite-portable.tar.gz > SHA256SUMS.txt)
mkdir -p "${FAKE_HOME}/.config/sunshine"
printf '{"custom":true}\n' > "${FAKE_HOME}/.config/sunshine/apps.json"

HOME="${FAKE_HOME}" "${INSTALL_SH}" --local-bundle "${BUNDLE_TAR}" --checksum-file "${TMP_WORK}/SHA256SUMS.txt" --skip-system --yes >/dev/null || fail "valid local-bundle install failed"

[ -x "${FAKE_HOME}/.local/bin/sunshine" ] || fail "sunshine binary not installed"
[ -x "${FAKE_HOME}/.local/bin/sunshine-display-ctl" ] || fail "sunshine-display-ctl not installed"
grep -q '"custom":true' "${FAKE_HOME}/.config/sunshine/apps.json" || fail "existing apps.json was overwritten"
[ -f "${FAKE_HOME}/.config/systemd/user/sunshine.service" ] || fail "sunshine.service not created"
grep -q "ExecStart=${FAKE_HOME}/.local/bin/sunshine" "${FAKE_HOME}/.config/systemd/user/sunshine.service" || fail "sunshine.service ExecStart mismatch"
pass "valid local-bundle install preserves apps.json"

# 6. Idempotent re-run
HOME="${FAKE_HOME}" "${INSTALL_SH}" --local-bundle "${BUNDLE_TAR}" --checksum-file "${TMP_WORK}/SHA256SUMS.txt" --skip-system --yes >/dev/null || fail "idempotent re-run failed"
grep -q '"custom":true' "${FAKE_HOME}/.config/sunshine/apps.json" || fail "apps.json overwritten on re-run"
pass "idempotent re-run"

# 7. --uninstall
HOME="${FAKE_HOME}" "${INSTALL_SH}" --uninstall --skip-system --yes >/dev/null || fail "--uninstall failed"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine" ] || fail "sunshine not removed on uninstall"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine-display-ctl" ] || fail "sunshine-display-ctl not removed on uninstall"
[ ! -e "${FAKE_HOME}/.config/systemd/user/sunshine.service" ] || fail "sunshine.service not removed on uninstall"
pass "--uninstall"

echo "ALL TESTS PASSED"
