# SSH tunnels (planned, decision 229)

Reach a database through an SSH server: OwlSql logs in to the SSH server, listens on a local
port, and forwards each database connection made to that port through the SSH session to the
database host. Drivers stay unaware of it (driver-api.md §3.1): they get `127.0.0.1:<local port>`.

## 1. Library

**libssh** (LGPL-2.1, vcpkg port `libssh`), in process. It does password, public key and
ssh-agent logins, known_hosts, `~/.ssh/config` parsing and ProxyJump. Rejected:

- **libssh2** (decision 124's first choice): no config parsing, no ProxyJump; agent and
  known_hosts need more of our own code.
- **The system `ssh -L`**: password prompts need an askpass helper, errors arrive as text,
  a child process to manage (Windows included), and it is hard to test.

## 2. Configuration

In the session's `ssh` column (app-store.md §3, already in the schema; `NULL` = no tunnel), as
JSON — not in `ConnectionParams`:

```json
{
  "host": "bastion.example.com",
  "port": 22,
  "user": "deploy",
  "auth": "agent",          // "agent" | "key" | "password"
  "keyFile": "~/.ssh/id_ed25519",
  "useSshConfig": false     // slice d: resolve host aliases, ProxyJump from ~/.ssh/config
}
```

`SessionInfo::ssh` (`std::optional<SshOptions>`) round-trips it; exports (app-store.md §6)
include it, key files flagged if missing like TLS files. Secrets use the names already reserved
(app-store.md §2): `ssh-password` and `ssh-key-passphrase`, each with its `keychain` / `ask` /
`none` mode; "ask" goes through the password dialog with the SSH host named.

## 3. The tunnel

`SshTunnel` (app layer) runs on its own thread:

1. Connect to `host:port` (the session's connect timeout).
2. Check the host key (§4).
3. Log in: agent, key file (with its passphrase), or password. Failures name the step:
   "SSH: authentication failed for deploy@bastion".
4. Listen on `127.0.0.1:0`; `localPort()` is what the driver connects to.
5. For every accepted local socket, open a `direct-tcpip` channel to the database's
   `host:port` (as the SSH server resolves it) and copy bytes both ways in a poll loop.
   Several channels share one SSH session.
6. Keepalive every 30 s; the SSH session dropping closes every channel, so the database
   connections see a lost connection and the usual reconnect flow starts a new tunnel.

**One tunnel per session**, reference-counted: the tree's connection and every query tab's own
connection share it; it closes with the last one. `SshTunnelPool::acquire(sessionId, options,
target)` starts or reuses it.

**Connect path.** `ConnectionWorker` asks the pool for the tunnel before calling the driver, then
connects to `127.0.0.1:<local port>`. The Test button does the same, so its message says which
step failed (SSH or database).

**TLS through the tunnel.** The certificate is still checked against the real host name:
PostgreSQL gets `hostaddr=127.0.0.1` with `host=<db host>` (libpq connects to the address and
verifies the name); MySQL / MariaDB set the expected server name for verification the same way
in their driver. Sockets and SQLite files can't be tunneled: the SSH tab is hidden for them.

## 4. Host keys

- Known keys: `~/.ssh/known_hosts` (read only) and OwlSql's own `known_hosts` in the app data
  folder (app-store.md §1), which OwlSql writes.
- Unknown host: a dialog shows the host, key type and SHA256 fingerprint — **Trust and
  Connect** / Cancel; trusted keys go to OwlSql's file.
- Changed key: a hard error ("SSH: the host key of bastion changed — possible
  man-in-the-middle"), no override in the dialog; the user removes the old key from the file
  OwlSql names.

## 5. UI

The session editor gets its **SSH** tab (design-system.md §8.2 already shows it):

```
─ Connection  TLS / SSL  SSH  Advanced ─────────────────────────
 ☑ Connect through an SSH server
 SSH host [ bastion.example.com      ]  Port [ 22 ]
 User     [ deploy                   ]
 Log in with  (•) SSH agent  ( ) Key file  ( ) Password
 Key file [ ~/.ssh/id_ed25519      ][…]   Passphrase [ •••• ] ☑ Save in keychain
```

The session list's second line shows "via bastion" for tunneled sessions; the status bar's
session tooltip too.

## 6. Importers

They map the tools' tunnel settings instead of the "SSH tunnel not imported" warning:

| Tool | Where | Notes |
|---|---|---|
| DBeaver | `handlers.ssh_tunnel.properties` (host, port, user, authType, keyPath) | password in credentials-config.json when saved |
| HeidiSQL | `SSHtunnelHost`, `SSHtunnelHostPort`, `SSHtunnelUser`, `SSHtunnelPrivateKey` | no password exported |
| MySQL Workbench | `sshHost` (`host:port`), `sshUserName`, `sshKeyFile` | password in the system keychain: asked |
| pgAdmin 4 | `TunnelHost`, `TunnelPort`, `TunnelUsername`, `TunnelIdentityFile`, `TunnelAuthentication` | no password exported |

Passwords that don't come with the file become `ask`.

## 7. Testing

- An OpenSSH server container (`linuxserver/openssh-server`) next to the PostgreSQL and MySQL
  test containers, locally (README) and in the Linux CI job, with a test user, a password, an
  authorized key and `AllowTcpForwarding yes`; `OWL_TEST_SSH_URL` points at it.
- Unit: options JSON round trip, importer mappings, known_hosts parsing.
- Integration: password, key (with and without passphrase), wrong key, unknown and changed host
  key, several connections over one tunnel, the SSH server going away mid-query.
- The driver conformance suites run a second time through the tunnel.

## 8. Slices

| Slice | Content |
|---|---|
| a | libssh via vcpkg; `SshOptions` in the session; `SshTunnel` + pool; agent and key-file (no passphrase) login; PostgreSQL and MySQL through it, TLS name checks; SSH tab; the test container and integration tests |
| b | Password and key passphrase (keychain / ask); host key dialog and OwlSql's known_hosts |
| c | Importers map tunnel settings (§6) |
| d | `~/.ssh/config` host aliases and ProxyJump (jump hosts) |
