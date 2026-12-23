<div align="center">
  <img src="https://raw.githubusercontent.com/SunshineStream/Sunshine/master/sunshine.png" />
  <h1 align="center">Sunshine</h1>
  <h4 align="center">Self-hosted game stream host for Moonlight.</h4>
</div>

<div align="center">
  <a href="https://flathub.org/apps/dev.lizardbyte.app.Sunshine"><img src="https://img.shields.io/flathub/downloads/dev.lizardbyte.app.Sunshine?style=for-the-badge&logo=flathub" alt="Flathub installs"></a>
  <a href="https://flathub.org/apps/dev.lizardbyte.app.Sunshine"><img src="https://img.shields.io/flathub/v/dev.lizardbyte.app.Sunshine?style=for-the-badge&logo=flathub" alt="Flathub Version"></a>
</div>

## ℹ️ About

Sunshine is a self-hosted game stream host for Moonlight.

LizardByte has the full documentation hosted on [Read the Docs](https://docs.lizardbyte.dev/projects/sunshine)

* [Stable](https://docs.lizardbyte.dev/projects/sunshine/latest/)
* [Beta](https://docs.lizardbyte.dev/projects/sunshine/master/)

This repo is synced from the upstream [Sunshine](https://github.com/SunshineStream/Sunshine) repo.
Please report issues and contribute to the upstream repo.

## Bazzite Fork (Flatpak)

- **Universal installer (installs Flatpak + permissions + removes legacy portable binaries):**
  `curl -fsSL https://raw.githubusercontent.com/jonas-oliveira-coder/Sunshine/master/install.sh | bash`
- **Safe local build (caps parallelism to avoid RAM exhaustion):**
  `./scripts/local_flatpak_build.sh --jobs 4`
- **Required host permissions (applied automatically by `install.sh`):**
  `--device=all`, `--filesystem=home`, `--filesystem=xdg-run/pipewire-0`, `--talk-name=org.freedesktop.Flatpak`, `--talk-name=org.kde.KWin`, `--talk-name=org.kde.StatusNotifierWatcher`, `--system-talk-name=org.freedesktop.Avahi`.
