#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN_DIR="${HOME}/.local/bin"
CFG_DIR="${HOME}/.config/sunshine"
SYSTEMD_DIR="${HOME}/.config/systemd/user"

if [[ "$(uname -m)" != "x86_64" ]]; then
  echo "[ERR] Arquitetura não suportada: $(uname -m) (requer x86_64)" >&2
  exit 1
fi

if ldd "${SCRIPT_DIR}/sunshine" 2>&1 | grep -q 'not found'; then
  echo "[ERR] Bibliotecas compartilhadas ausentes para ${SCRIPT_DIR}/sunshine:" >&2
  ldd "${SCRIPT_DIR}/sunshine" 2>&1 | grep 'not found' >&2
  exit 1
fi

mkdir -p "${BIN_DIR}" "${CFG_DIR}" "${SYSTEMD_DIR}"

install -m 0755 "${SCRIPT_DIR}/sunshine" "${BIN_DIR}/sunshine"
install -m 0755 "${SCRIPT_DIR}/sunshine-display-ctl" "${BIN_DIR}/sunshine-display-ctl"

if [[ ! -f "${CFG_DIR}/apps.json" && -f "${SCRIPT_DIR}/apps.bazzite.json" ]]; then
  install -m 0644 "${SCRIPT_DIR}/apps.bazzite.json" "${CFG_DIR}/apps.json"
  echo "[OK] apps.json instalado em ${CFG_DIR}/apps.json"
else
  echo "[INFO] apps.json já existe em ${CFG_DIR}/apps.json (mantido)"
fi

cat > "${SYSTEMD_DIR}/sunshine.service" <<EOF
[Unit]
Description=Sunshine self-hosted game stream host
StartLimitIntervalSec=500
StartLimitBurst=5

[Service]
ExecStart=${BIN_DIR}/sunshine
Restart=on-failure
RestartSec=5s

[Install]
WantedBy=graphical-session.target
EOF

echo "[INFO] Instalando regras udev (pode pedir senha sudo)..."
sudo install -m 0644 "${SCRIPT_DIR}/99-sunshine-bazzite.rules" /etc/udev/rules.d/99-sunshine-bazzite.rules
sudo udevadm control --reload-rules
sudo udevadm trigger

if command -v setcap >/dev/null 2>&1; then
  sudo setcap cap_sys_admin+p "${BIN_DIR}/sunshine" || true
fi

systemctl --user daemon-reload
systemctl --user enable sunshine.service || true
systemctl --user restart sunshine.service || true

echo "[OK] Sunshine portátil instalado e configurado para Bazzite."
