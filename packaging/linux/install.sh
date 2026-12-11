#!/bin/sh
# Lance for Linux (Ubuntu 24.04 + GNOME): installs the runtime libraries, copies lance to ~/.local/bin and opens it.
set -e
cd "$(dirname "$0")"

echo "Instalando as bibliotecas que o Lance usa (pode pedir a senha do sudo)..."
sudo apt-get update -qq || true
for p in libayatana-appindicator3-1 libavcodec60 libavformat60 libavutil58 libpipewire-0.3-0t64 libpipewire-0.3-0 \
         libgtk-3-0t64 libgtk-3-0 pipewire-bin libnotify-bin; do
    sudo apt-get install -y -qq "$p" >/dev/null 2>&1 || true
done

mkdir -p "$HOME/.local/bin"
install -m 755 lance "$HOME/.local/bin/lance"

missing=$(ldd "$HOME/.local/bin/lance" | grep "not found" || true)
if [ -n "$missing" ]; then
    echo "Ainda faltam bibliotecas:"
    echo "$missing"
    exit 1
fi
if ! ls /usr/lib/x86_64-linux-gnu/libnvidia-encode.so.1 >/dev/null 2>&1; then
    echo "Aviso: nao achei o NVENC (libnvidia-encode). O Lance precisa do driver NVIDIA proprietario."
fi

echo "Pronto. Abrindo o Lance (fica na barra de cima, icone vermelho)."
echo "Na primeira vez o GNOME pergunta qual tela compartilhar: escolha o monitor e marque pra lembrar."
nohup "$HOME/.local/bin/lance" >/dev/null 2>&1 &
