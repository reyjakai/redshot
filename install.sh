#!/usr/bin/env sh
# Redshot Linux x86_64 Installer (zero root/sudo required, fail-closed SHA-256 verification!)
# Usage: curl -fsSL https://raw.githubusercontent.com/reyjakai/redshot/main/install.sh | sh
set -eu

REPO="reyjakai/redshot"
VERSION="${1:-latest}"
BIN_DIR="${HOME}/.local/bin"
APP_DIR="${HOME}/.local/share/applications"
BIN_PATH="${BIN_DIR}/redshot"

echo ""
echo "  Redshot Linux Installer (Native Blood Screenshot & Annotation Editor)"
echo "  ---------------------------------------------------------------------"

ARCH="$(uname -m)"
if [ "$ARCH" != "x86_64" ] && [ "$ARCH" != "amd64" ]; then
    echo "Error: Prebuilt Linux binary is x86_64 (detected: $ARCH). Build from source with Blood v0.0.30+." >&2
    exit 1
fi

if ! command -v sha256sum >/dev/null 2>&1; then
    echo "Error: sha256sum is required to verify the download checksum." >&2
    exit 1
fi

if [ "$VERSION" = "latest" ]; then
    API_URL="https://api.github.com/repos/${REPO}/releases/latest"
else
    case "$VERSION" in v*) TAG="$VERSION" ;; *) TAG="v$VERSION" ;; esac
    API_URL="https://api.github.com/repos/${REPO}/releases/tags/${TAG}"
fi

echo "[1/4] Fetching release info from GitHub..."
JSON="$(curl -fsSL -H 'User-Agent: Redshot-Installer' "$API_URL")"
TAG="$(printf '%s' "$JSON" | sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' | head -n 1)"
if [ -z "$TAG" ]; then
    echo "Error: Could not resolve latest release tag from GitHub." >&2
    exit 1
fi
DL_URL="https://github.com/${REPO}/releases/download/${TAG}/redshot-linux-x86_64"
SUMS_URL="https://github.com/${REPO}/releases/download/${TAG}/SHA256SUMS.txt"

mkdir -p "$BIN_DIR" "$APP_DIR"
TMP_BIN="${BIN_PATH}.download"
trap 'rm -f "$TMP_BIN"' EXIT INT TERM

echo "[2/4] Downloading Redshot ${TAG} (linux-x86_64)..."
curl -fSL -H 'User-Agent: Redshot-Installer' -o "$TMP_BIN" "$DL_URL"

SUMS_TEXT="$(curl -fsSL -H 'User-Agent: Redshot-Installer' "$SUMS_URL")"
EXPECTED="$(printf '%s\n' "$SUMS_TEXT" | awk '$2 == "redshot-linux-x86_64" || $2 == "*redshot-linux-x86_64" {print $1; exit}')"
if [ -z "$EXPECTED" ]; then
    echo "Error: SHA256SUMS.txt does not contain an entry for redshot-linux-x86_64." >&2
    exit 1
fi
ACTUAL="$(sha256sum "$TMP_BIN" | awk '{print $1}')"
if [ "$ACTUAL" != "$EXPECTED" ]; then
    echo "Error: SHA-256 mismatch! Expected $EXPECTED, got $ACTUAL" >&2
    exit 1
fi
echo "      SHA-256 verified (${ACTUAL%????????????????????????????????????????????????}...)"

echo "[3/4] Installing to ${BIN_PATH}..."
chmod 0755 "$TMP_BIN"
mv -f "$TMP_BIN" "$BIN_PATH"
trap - EXIT INT TERM

echo "[4/4] Writing desktop entry (${APP_DIR}/redshot.desktop)..."
cat > "${APP_DIR}/redshot.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Redshot
Comment=Native Blood Screenshot & Annotation Editor
Exec=${BIN_PATH} --region
Terminal=false
Categories=Graphics;Utility;
Keywords=screenshot;capture;annotate;ocr;
EOF

echo ""
echo "  Redshot ${TAG} installed to ${BIN_PATH}!"
case ":${PATH}:" in
    *":${BIN_DIR}:"*) ;;
    *) echo "  Note: Add ${BIN_DIR} to your PATH (e.g. export PATH=\"\$HOME/.local/bin:\$PATH\")" ;;
esac
echo "  - Run 'redshot --region' (or bind it to PrintScreen in GNOME/KDE/Hyprland)"
echo "  - Run 'redshot --tray' for X11 background global hotkeys (PrintScreen, Ctrl+Shift+O)"
echo "  - Optional CLI helpers for Wayland/OCR: grim, slurp, wl-copy (or xclip), tesseract"
echo ""
