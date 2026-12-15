#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Starts the OpenSSH server the SSH tunnel tests use (docs/specs/ssh-tunnels.md §7):
#   tools/ssh-test-server.sh [port]     (default 52222)
#   export OWL_TEST_SSH_URL="ssh://owl:owlsql@127.0.0.1:52222?dbhost=host.docker.internal"
# User owl / password owlsql, tests/fixtures/ssh/id_ed25519.pub authorized, TCP forwarding on.
# The database containers are reached through the Docker host (host.docker.internal).
set -euo pipefail

port="${1:-52222}"
name="${OWL_SSHD_NAME:-owl-sshd}"
root="$(cd "$(dirname "$0")/.." && pwd)"

image=lscr.io/linuxserver/openssh-server:latest

# lscr.io rate-limits pulls ("toomanyrequests"), which CI runners hit now and then: retry with a
# growing pause before giving up.
if ! docker image inspect "$image" >/dev/null 2>&1; then
    for attempt in 1 2 3 4 5; do
        docker pull --quiet "$image" >/dev/null && break
        if [ "$attempt" -eq 5 ]; then
            echo "Cannot pull $image"; exit 1
        fi
        echo "Pulling $image failed (attempt $attempt), retrying in $((attempt * 15)) s"
        sleep $((attempt * 15))
    done
fi

docker rm -f "$name" >/dev/null 2>&1 || true
docker run -d --name "$name" \
    --add-host=host.docker.internal:host-gateway \
    -e USER_NAME=owl -e USER_PASSWORD=owlsql -e PASSWORD_ACCESS=true \
    -e "PUBLIC_KEY=$(cat "$root/tests/fixtures/ssh/id_ed25519.pub")" \
    -e DOCKER_MODS=linuxserver/mods:openssh-server-ssh-tunnel \
    -p "$port:2222" "$image" >/dev/null

for _ in $(seq 1 120); do
    docker logs "$name" 2>&1 | grep -q '\[ls.io-init\] done' && break
    sleep 1
done
if ! docker logs "$name" 2>&1 | grep -q '\[ls.io-init\] done'; then
    echo "$name did not start"; docker logs "$name" | tail -50; exit 1
fi

# The tests fail logins and drop connections before logging in on purpose; OpenSSH 9.8+ would
# then refuse the Docker host for a while (PerSourcePenalties).
docker exec "$name" sh -c \
    "grep -q '^PerSourcePenalties' /config/sshd/sshd_config \
     || echo 'PerSourcePenalties no' >> /config/sshd/sshd_config"
docker exec "$name" s6-svc -r /run/service/svc-openssh-server

for _ in $(seq 1 30); do
    if (exec 3<>"/dev/tcp/127.0.0.1/$port") 2>/dev/null; then
        echo "$name ready on port $port"
        exit 0
    fi
    sleep 1
done
echo "$name is not listening on $port"; exit 1
