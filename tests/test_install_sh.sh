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

# 3. --check-only --skip-system
"${INSTALL_SH}" --check-only --skip-system >/dev/null || fail "--check-only failed"
pass "--check-only --skip-system"

TMP_WORK="$(mktemp -d)"
trap 'rm -rf "${TMP_WORK}"' EXIT

BUNDLE_FILE="${TMP_WORK}/sunshine-bazzite-x86_64.AppImage"
printf '#!/usr/bin/env bash\necho ok\n' > "${BUNDLE_FILE}"
chmod +x "${BUNDLE_FILE}"

# 4. Bad checksum must abort before touching legacy files
FAKE_HOME="${TMP_WORK}/home"
mkdir -p "${FAKE_HOME}/.local/bin" "${FAKE_HOME}/.local/opt/sunshine/bin" "${FAKE_HOME}/.config/systemd/user"
printf 'legacy-bin\n' > "${FAKE_HOME}/.local/bin/sunshine"
printf 'legacy-opt\n' > "${FAKE_HOME}/.local/opt/sunshine/bin/sunshine"
printf '0000000000000000000000000000000000000000000000000000000000000000  sunshine-bazzite-x86_64.AppImage\n' > "${TMP_WORK}/SHA256SUMS.txt"

if HOME="${FAKE_HOME}" "${INSTALL_SH}" --local-bundle "${BUNDLE_FILE}" --checksum-file "${TMP_WORK}/SHA256SUMS.txt" --skip-system --yes >/dev/null 2>&1; then
  fail "expected checksum mismatch to fail"
fi
grep -q "legacy-bin" "${FAKE_HOME}/.local/bin/sunshine" || fail "legacy binary was removed on bad checksum"
grep -q "legacy-opt" "${FAKE_HOME}/.local/opt/sunshine/bin/sunshine" || fail "legacy opt was removed on bad checksum"
pass "checksum mismatch aborts safely"

# 5. Valid bundle install: cleans legacy files, installs AppImage, desktop & systemd service
(cd "${TMP_WORK}" && sha256sum sunshine-bazzite-x86_64.AppImage > SHA256SUMS.txt)
printf 'legacy-fork\n' > "${FAKE_HOME}/.local/bin/sunshine-fork"
printf '[Unit]\n' > "${FAKE_HOME}/.config/systemd/user/sunshine-fork.service"
mkdir -p "${FAKE_HOME}/.config/sunshine" "${FAKE_HOME}/.config/autostart"
printf '[Desktop Entry]\nName=Sunshine\n' > "${FAKE_HOME}/.config/autostart/sunshine.desktop"
printf '{"custom":true}\n' > "${FAKE_HOME}/.config/sunshine/apps.json"

HOME="${FAKE_HOME}" "${INSTALL_SH}" --local-bundle "${BUNDLE_FILE}" --checksum-file "${TMP_WORK}/SHA256SUMS.txt" --skip-system --yes >/dev/null || fail "valid local-bundle install failed"

[ ! -e "${FAKE_HOME}/.local/opt/sunshine" ] || fail "legacy ~/.local/opt/sunshine not removed"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine" ] || fail "legacy ~/.local/bin/sunshine not removed"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine-fork" ] || fail "legacy ~/.local/bin/sunshine-fork not removed"
[ ! -e "${FAKE_HOME}/.config/autostart/sunshine.desktop" ] || fail "legacy autostart sunshine.desktop not removed"
[ ! -e "${FAKE_HOME}/.config/systemd/user/sunshine-fork.service" ] || fail "legacy sunshine-fork.service not removed"
[ -x "${FAKE_HOME}/.local/bin/sunshine.AppImage" ] || fail "sunshine.AppImage not installed"
grep -q "X-KDE-Wayland-Interfaces=zkde_screencast_unstable_v1;" "${FAKE_HOME}/.local/share/applications/dev.lizardbyte.app.Sunshine.desktop" || fail "desktop file missing KDE interface"
grep -q '"custom":true' "${FAKE_HOME}/.config/sunshine/apps.json" || fail "apps.json overwritten"
pass "valid local-bundle install cleans legacy and installs AppImage"

# 6. --uninstall
HOME="${FAKE_HOME}" "${INSTALL_SH}" --uninstall --skip-system --yes >/dev/null || fail "--uninstall failed"
[ ! -e "${FAKE_HOME}/.local/bin/sunshine.AppImage" ] || fail "sunshine.AppImage not removed on uninstall"
[ ! -e "${FAKE_HOME}/.local/share/applications/dev.lizardbyte.app.Sunshine.desktop" ] || fail "desktop file not removed"
[ ! -e "${FAKE_HOME}/.config/systemd/user/app-dev.lizardbyte.app.Sunshine.service" ] || fail "service file not removed"
pass "--uninstall"

echo "ALL TESTS PASSED"
