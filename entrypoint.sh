#!/bin/sh
set -e

# Centralized directory configuration.
ROOTFS_DIR="/app/rootfs"
BASE_DIR="/data"
DATA_DIR="${ROOTFS_DIR}${BASE_DIR}"
TOKEN_DB_PATH="${DATA_DIR}/mpl_db/kvs.sqlitedb"

# Ensure the account database directory exists.
mkdir -p "${DATA_DIR}/mpl_db"

if [ "$(stat -c %U "$DATA_DIR")" != "root" ] || [ "$(stat -c %G "$DATA_DIR")" != "root" ]; then
  chown -R root:root "$DATA_DIR"
fi

# Let the Android layer resolve through the container's DNS instead of a
# hardcoded public resolver.
mkdir -p "${ROOTFS_DIR}/etc"
if [ -s /etc/resolv.conf ]; then
  cp /etc/resolv.conf "${ROOTFS_DIR}/etc/resolv.conf"
fi

if [ ! -f "$TOKEN_DB_PATH" ]; then
  echo "Login required: account database not found."
  if [ -z "${USERNAME}" ] || [ -z "${PASSWORD}" ]; then
    echo "Error: USERNAME and PASSWORD environment variables must be set when account database is missing." >&2
    exit 1
  fi
  echo "Running login (place 2FA code into mounted data/2fa.txt if required)..."
  # Encode directly from the environment. No credentials in argv, temporary
  # files or the environment inherited by the login process.
  jq -cn '{appleEmail: env.USERNAME, applePassword: env.PASSWORD}' | (
    unset USERNAME PASSWORD
    exec ./wrapper-lite-rootless --login-stdin --code-from-file \
      --base-dir "$BASE_DIR" --host 0.0.0.0 --port 12340 "$@"
  )
fi

unset USERNAME PASSWORD
exec ./wrapper-lite-rootless \
  --base-dir "$BASE_DIR" \
  --host 0.0.0.0 \
  --port 12340 \
  "$@"
