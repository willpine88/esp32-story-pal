#!/usr/bin/env bash
# Run as the backend host user. No Docker GPU runtime or sudo needed.
set -euo pipefail
source_dir="$(cd "$(dirname "$0")" && pwd)"
install_dir="$HOME/.local/share/story-pal-asr"
uv_bin="${UV_BIN:-$HOME/.local/bin/uv}"
if [[ "$(loginctl show-user "$USER" -p Linger --value)" != yes ]]; then
    echo "Boot persistence requires the owner to run: sudo loginctl enable-linger $USER" >&2
    exit 1
fi
mkdir -p "$install_dir" "$HOME/.config/systemd/user"
"$uv_bin" venv --allow-existing --python 3.12 "$install_dir/.venv"
"$uv_bin" pip install --python "$install_dir/.venv/bin/python" -r "$source_dir/requirements.txt"
"$install_dir/.venv/bin/python" "$source_dir/download-model.py"
cp "$source_dir/server.py" "$install_dir/server.py"
cp "$source_dir/story-pal-asr.service" "$HOME/.config/systemd/user/story-pal-asr.service"
systemctl --user daemon-reload
systemctl --user enable story-pal-asr.service
systemctl --user restart story-pal-asr.service
