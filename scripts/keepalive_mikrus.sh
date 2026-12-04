#!/usr/bin/env bash
# Keepalive VPS (np. Mikr.us FROG) - logowanie co 2 tygodnie, aby konto nie wygaslo.
# Przyklad wpisu do crontab (`crontab -e`):
#   0 9 1,15 * * MIKRUS_USER=your-user MIKRUS_HOST=your-host.mikr.us MIKRUS_PORT=10000 API_PORT=20000 /sciezka/do/ultron/scripts/keepalive_mikrus.sh

set -euo pipefail

MIKRUS_USER="${MIKRUS_USER:-your-user}"
MIKRUS_HOST="${MIKRUS_HOST:-your-host.mikr.us}"
MIKRUS_PORT="${MIKRUS_PORT:-10000}"
API_PORT="${API_PORT:-20000}"
SSH_KEY="${SSH_KEY:-$HOME/.ssh/id_ed25519_ultron}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LOG_DIR="$(dirname "$SCRIPT_DIR")/logs"
LOG_FILE="${LOG_FILE:-$LOG_DIR/keepalive_mikrus.log}"
mkdir -p "$(dirname "$LOG_FILE")"

STAMP="$(date '+%Y-%m-%d %H:%M:%S')"
if OUTPUT=$(ssh -i "$SSH_KEY" -p "$MIKRUS_PORT" \
    -o BatchMode=yes \
    -o ConnectTimeout=15 \
    -o StrictHostKeyChecking=accept-new \
    "$MIKRUS_USER@$MIKRUS_HOST" \
    "date && rc-service ultron-server status && curl -kfsS https://127.0.0.1:${API_PORT}/health" 2>&1); then
  printf '[%s] OK: %s\n' "$STAMP" "$(echo "$OUTPUT" | tr '\n' ' ')" | tee -a "$LOG_FILE"
else
  printf '[%s] ERROR: %s\n' "$STAMP" "$(echo "$OUTPUT" | tr '\n' ' ')" | tee -a "$LOG_FILE" >&2
  exit 1
fi
