#!/bin/sh
# Builds quill and puts it on PATH (~/.local/bin) and in the app menu (~/.local/share/applications).
# Run it again after every update. Touches nothing outside your home directory and nothing on the keyboard.
set -e
cd "$(dirname "$0")"
cargo build --release
install -Dm755 target/release/quill "$HOME/.local/bin/quill"
mkdir -p "$HOME/.local/share/applications"
# the full path: an app menu often does not have ~/.local/bin on its PATH
sed "s|^Exec=quill|Exec=$HOME/.local/bin/quill|" ../extras/quill-f75.desktop > "$HOME/.local/share/applications/quill-f75.desktop"
command -v update-desktop-database >/dev/null && update-desktop-database "$HOME/.local/share/applications" || true
"$HOME/.local/bin/quill" --version
case ":$PATH:" in
    *":$HOME/.local/bin:"*) echo "Installed. Open it from the app menu (Quill F75) or type: quill" ;;
    *) echo "Installed, but ~/.local/bin is not on your PATH, so the terminal will not find 'quill'."
       echo "Run it as ~/.local/bin/quill, or add ~/.local/bin to PATH in your shell's config." ;;
esac
