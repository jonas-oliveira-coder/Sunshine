#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
INSTALL_SH="${ROOT_DIR}/install.sh"

pass() { echo "[PASS] $1"; }
fail() { echo "[FAIL] $1" >&2; exit 1; }

# 1. Syntax check
bash -n "${INSTALL_SH}" || fail "syntax check install.sh"
pass "syntax checks"

# 2. --help
"${INSTALL_SH}" --help >/dev/null || fail "--help failed"
pass "--help"

# Prepare temp workspace, mock flatpak, and mock .flatpak bundle
TMP_WORK="$(mktemp -d)"
trap 'rm -rf "${TMP_WORK}"' EXIT

MOCK_BIN="${TMP_WORK}/bin"
mkdir -p "${MOCK_BIN}"
FLATPAK_LOG="${TMP_WORK}/flatpak.log"
cat > "${MOCK_BIN}/flatpak" <<EOF
#!/usr/bin/env bash
printf '%s\n' "\$*" >> "${FLATPAK_LOG}"
exit 0
EOF
chmod +x "${MOCK_BIN}/flatpak"
export PATH="${MOCK_BIN}:${PATH}"

# 3. --check-only --skip-system
"${INSTALL_SH}" --check-only --skip-system >/dev/null || fail "--check-only failed"
pass "--check-only --skip-system"

BUNDLE_FILE="${TMP_WORK}/sunshine-bazzite-x86_64.flatpak"
printf 'mock-flatpak-bundle\n' > "${BUNDLE_FILE}"

# 4. Bad checksum must abort before touching legacy files
FAKE_HOME="${TMP_WORK}/home"
mkdir -p "${FAKE_HOME}/.local/bin" "${FAKE_HOME}/.local/opt/sunshine/bin" "${FAKE_HOME}/.config/systemd/user"
printf 'legacy-bin\n' > "${FAKE_HOME}/.local/bin/sunshine"
printf 'legacy-opt\n' > "${FAKE_HOME}/.local/opt/sunshine/bin/sunshine"
printf '0000000000000000000000000000000000000000000000000000000000000000  sunshine-bazzite-x86_64.flatpak\n' > "${TMP_WORK}/SHA256SUMS.txt"

if HOME="${FAKE_HOME}" "${INSTALL_SH}" --local-bundle "${BUNDLE_FILE}" --checksum-file "${TMP_WORK}/SHA256SUMS.txt" --skip-system --yes >/dev/null 2>&1; then
  fail "expected checksum mismatch to fail"
fi
grep -q "legacy-bin" "${FAKE_HOME}/.local/bin/sunshine" || fail "legacy binary was removed on bad checksum"
grep -q "legacy-opt" "${FAKE_HOME}/.local/opt/sunshine/bin/sunshine" || fail "legacy opt was removed on bad checksum"
pass "checksum mismatch aborts safely"

# 5. Valid bundle install: cleans legacy files, migrates config, installs flatpak & overrides
(cd "${TMP_WORK}" && sha256sum sunshine-bazzite-x86_64.flatpak > SHA256SUMS.txt)
printf 'legacy-fork\n' > "${FAKE_HOME}/.local/bin/sunshine-fork"
printf 'legacy-ctl\n' > "${FAKE_HOME}/.local/bin/sunshine-display-ctl"
printf 'legacy-bp\n' > "${FAKE_HOME}/.local/bin/sunshine-steam-bigpicture"
printf '[Unit]\n' > "${FAKE_HOME}/.config/systemd/user/sunshine-fork.service"
ln -s /nonexistent/app-dev.lizardbyte.app.Sunshine.service "${FAKE_HOME}/.config/systemd/user/sunshine.service"
mkdir -p "${FAKE_HOME}/.config/sunshine"
printf '{"custom":true}\n' > "${FAKE_HOME}/.config/sunshine/apps.json"

HOME="${FAKE_HOME}" "${INSTALL_SH}" --local-bundle "${BUNDLE_FILE}" --checksum-file "${TMP_WORK}/SHA256SUMS.txt" --skip-system --yes >/dev/null || fail "valid local-bundle install failed"

[ ! -e "${FAKE_HOME}/.local/opt/sunshine" ] || fail "legacy ~/.local/opt/sunshine not removed"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine" ] || fail "legacy ~/.local/bin/sunshine not removed"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine-fork" ] || fail "legacy ~/.local/bin/sunshine-fork not removed"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine-display-ctl" ] || fail "legacy ~/.local/bin/sunshine-display-ctl not removed"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine-steam-bigpicture" ] || fail "legacy ~/.local/bin/sunshine-steam-bigpicture not removed"
[ ! -e "${FAKE_HOME}/.config/systemd/user/sunshine-fork.service" ] || fail "legacy sunshine-fork.service not removed"
[ ! -L "${FAKE_HOME}/.config/systemd/user/sunshine.service" ] || fail "broken sunshine.service symlink not removed"

FLATPAK_CFG="${FAKE_HOME}/.var/app/dev.lizardbyte.app.Sunshine/config/sunshine"
grep -q '"custom":true' "${FLATPAK_CFG}/apps.json" || fail "apps.json not migrated to Flatpak config dir"
grep -q "install --user -y --or-update" "${FLATPAK_LOG}" || fail "flatpak install --user not invoked"
grep -q "override --user" "${FLATPAK_LOG}" || fail "flatpak override --user not invoked"
pass "valid local-bundle install cleans legacy and installs flatpak"

# 6. Idempotent re-run preserves existing Flatpak apps.json
printf '{"flatpak_custom":true}\n' > "${FLATPAK_CFG}/apps.json"
HOME="${FAKE_HOME}" "${INSTALL_SH}" --local-bundle "${BUNDLE_FILE}" --checksum-file "${TMP_WORK}/SHA256SUMS.txt" --skip-system --yes >/dev/null || fail "idempotent re-run failed"
grep -q '"flatpak_custom":true' "${FLATPAK_CFG}/apps.json" || fail "Flatpak apps.json overwritten on re-run"
pass "idempotent re-run"

# 7. --uninstall
: > "${FLATPAK_LOG}"
HOME="${FAKE_HOME}" "${INSTALL_SH}" --uninstall --skip-system --yes >/dev/null || fail "--uninstall failed"
grep -q "uninstall --user -y dev.lizardbyte.app.Sunshine" "${FLATPAK_LOG}" || fail "flatpak uninstall not invoked"
pass "--uninstall"

echo "ALL TESTS PASSED"
