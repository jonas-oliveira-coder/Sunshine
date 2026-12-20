# Sunshine no Bazzite Imutável

Este guia cobre a instalação no Bazzite (KDE Wayland), os modos de tela via Apps (`apps.json`), o microfone virtual por dispositivo, o **touch nativo** e o **ADB via cabo**.

## 1. Instalação no Bazzite (Binário compilado no Fedora 44)

Se você compilar no distrobox Fedora 44 (`build-f44/sunshine`), o binário espera `assets/` em `~/.local/opt/sunshine/assets` e precisa de `libminiupnpc.so.21` e `libicu*.so.77` em `LD_LIBRARY_PATH` (sem `setcap` no binário, pois capabilities bloqueiam `LD_LIBRARY_PATH`):

- `~/.local/opt/sunshine/bin/sunshine` — binário compilado (`build-f44/sunshine`, sem `setcap`)
- `~/.local/opt/sunshine/assets/` — assets da interface web (`https://localhost:47990`)
- `~/.local/opt/sunshine/lib/` — `libminiupnpc.so.21` e `libicu*.so.77`
- `~/.local/bin/sunshine` — wrapper que exporta `PATH` + `LD_LIBRARY_PATH` e executa `~/.local/opt/sunshine/bin/sunshine`
- `~/.local/bin/sunshine-display-ctl` — utilitário auxiliar de topologia KWin
- `~/.config/sunshine/apps.json` — copiado de `packaging/linux/apps.bazzite.json`

### Regras `udev` (Touch nativo `/dev/uinput` / `/dev/uhid` e ADB)
```bash
sudo install -m 0644 packaging/linux/99-sunshine-bazzite.rules /etc/udev/rules.d/99-sunshine-bazzite.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
```

---

## 2. Apps / Modos de Tela (`apps.json` com `"display-mode"`)

Cada app em `apps.json` pode definir `"display-mode"` (`mirror_pc`, `extend_virtual`, `device_only` ou `join_session`):

- **Tela Existente (`mirror_pc`):** Espelha a tela física atual (`eDP-1`) sem criar tela virtual.
- **Nova Tela Virtual (`extend_virtual`):** Cria uma tela virtual dedicada para o dispositivo mantendo a tela física ativa.
- **Expandir Tela (`extend_virtual`):** Adiciona o dispositivo como extensão da área de trabalho atual.
- **Apenas Dispositivo (`device_only`):** Cria a tela virtual e desliga as telas físicas do PC, restaurando automaticamente ao encerrar.
- **Sessão Existente (`join_session`):** Permite entrar em uma sessão já ativa de outro dispositivo (ex.: celular/tablet).
- **Steam Big Picture (`device_only`):** Abre o Steam em modo Big Picture (ou traz para a frente se já estiver rodando) desligando a tela física do PC.

---

## 3. Microfone Virtual por Dispositivo (PipeWire / PulseAudio)

- O Sunshine escuta áudio PCM (48 kHz mono s16le) na porta TCP **`48016`** (também tunelada via `adb reverse` no `adb_tunnel`).
- Quando um cliente conecta com **Use device microphone** ativado no Moonlight Android, o Sunshine cria uma entrada de áudio **somente entrada** (`module-pipe-source`) nomeada `<Modelo>-Microfone-Sunshine`.
- A entrada **nunca** é definida como microfone padrão automaticamente — você escolhe diretamente nas configurações de som do KDE/sistema qual dispositivo usar.
