# SSH tunnels (decisions 229–233)

Status: built (§8, slices a–d).

Reach a database through an SSH server: OwlSql logs in to the SSH server, listens on a local
port, and forwards each database connection made to that port through the SSH session to the
database host. Drivers stay unaware of it (driver-api.md §3.1): they get `127.0.0.1:<local port>`.

## 1. Library

**libssh** 0.12 (LGPL-2.1, vcpkg port `libssh` without its `server` / `pcap` features, CMake
target `ssh`), in process. It does password, public key and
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
  "useSshConfig": false,    // read ~/.ssh/config: host is then a Host alias (§3.1)
  "proxyJump": "ops@jump:22,inner"  // jump hosts, as ssh -J (§3.2); left out when none
}
```

`SessionInfo::ssh` (`std::optional<SshOptions>`, `sessioninfo.h`) round-trips it; JSON without a
`host` means no tunnel, missing keys take the defaults above, and `keyFile` may start with `~/`.
Exports (app-store.md §6) include it as `"ssh"`, and a missing key file is flagged on import like
a missing TLS file. Secrets use the names already reserved (app-store.md §2): `ssh-password` and
`ssh-key-passphrase`, each with its `keychain` / `ask` / `none` mode, set by the SSH tab's
"Save … in the system keychain" checkbox the way the database password's is:

- Saved: a typed value goes to the keychain; saved blank, it keeps what is stored, else `none`.
- Not saved: the SSH password is `ask`; the key's passphrase is `none`, asked only if the key
  turns out to be encrypted (below). A password login with no mode (e.g. an imported session)
  asks too.
- Changing "Log in with" drops the other method's secret from the keychain.

Connecting resolves the secrets in order, the SSH server's first, then the database password
(`Session::secretsToResolve()`): each from the keychain or asked through the password dialog,
whose title names it ("SSH password for deploy@bastion", "Passphrase for ~/.ssh/id_ed25519",
"Password for prod-pg"), with its "Remember in the system keychain" box. A key file that is
encrypted when no passphrase was given fails the login with `SshTunnel::needsPassphrase()` set;
the session then asks for the passphrase and logs in again. The Test button uses what the form
holds, or the stored secret when its field is blank; it asks for nothing.

## 3. The tunnel

`SshTunnel` (`app/sshtunnel.h`) runs on its own thread (`owlsql-ssh`), with its own event loop:

1. Resolve the route on the first start (`resolveSshRoute()`, §3.1–3.2): the SSH servers to log
   in to, jump hosts first. Connect to the last one's `host:port` (the session's connect
   timeout) — directly, or through the tunnel of the hops before it (§3.2). libssh never reads
   `~/.ssh/config` itself (`SSH_OPTIONS_PROCESS_CONFIG` off).
2. Check the host key (§4).
3. Log in: agent (then, with ~/.ssh/config, its IdentityFile), key file (with its passphrase),
   or password. Failures name the step:
   "SSH: authentication failed for deploy@bastion (the key was not accepted)", "SSH: cannot read
   the key file …: the file does not exist", "SSH: cannot connect to bastion:2222: …".
4. Listen on `127.0.0.1:0` (`QTcpServer`); the port is what the driver connects to. Like
   `ssh -L`, any local process can connect to it while the tunnel is up.
5. For every accepted local socket, open a `direct-tcpip` channel to the database's
   `host:port` (as the SSH server resolves it; the driver form's default port when it has none)
   and copy bytes both ways: the SSH socket's notifier runs `ssh_event_dopoll()`, then every
   channel is drained into its local socket; local data is written to its channel. Several
   channels share one SSH session. A channel the server refuses ("SSH: bastion cannot reach
   db:5432 …") closes its local socket at once.
6. Every 30 s an `SSH_MSG_IGNORE` keeps NAT and firewalls from dropping an idle session; a write
   error, a poll error or a disconnect means the SSH session dropped: every channel and local
   socket closes, so the database connections see a lost connection, and the next connection
   through the tunnel logs in again.

**One tunnel per session**, reference-counted by `shared_ptr`: the open `Session` holds it while
connected (created on the first connection, dropped on disconnect or when the meta connection
fails), and every connection holds it until it closes — the tree's connection, the per-database
connections and every query tab's own connection. The tunnel closes with the last one. (The
planned `SshTunnelPool` was not needed: a session is opened once, so the session is the pool.)

**Connect path.** `ConnectionWorker::open(params, startup, route)` takes the tunnel as an
`IConnectionRoute` (core, `connectionworker.h`). On the worker's thread, before the driver
connects, `route()` starts the tunnel if it is not up (blocking) and returns the parameters to
connect with: `host=127.0.0.1`, `port=<local port>`, `tlsHostName=<database host>`. If the
driver then fails, `routeError()` gives the tunnel's reason when it has one (a refused channel,
a dropped session) instead of the driver's "connection closed". The Test button builds its own
tunnel the same way, so its message says which step failed (SSH or database).

**TLS through the tunnel.** `ConnectionParams::tlsHostName` (coreApi 16) is the name the
certificate is checked against. PostgreSQL gets `hostaddr=127.0.0.1` with `host=<db host>`
(libpq connects to the address and verifies the name). MariaDB Connector/C treats `127.0.0.1` as
a local connection and would check neither the name nor, without a CA, the chain; for the verify
modes the MySQL driver installs its own verification callback, which adds those checks
(`verify-full`: name and chain, `verify-ca`: chain) and runs Connector/C's own check against the
real name. Sockets and SQLite files can't be tunneled: the SSH tab is not offered for SQLite,
and for a socket connection its checkbox is disabled with a note.

### 3.1 `~/.ssh/config`

With "Use ~/.ssh/config" (`useSshConfig`), the SSH host is looked up as ssh would
(`SshConfigFile`, `app/sshconfig.h`): `HostName`, `Port`, `User`, `IdentityFile` and
`ProxyJump` apply. OwlSql reads the file itself, a subset of ssh_config:

- `Host` patterns (`*`, `?`, `!negated`, several per line); lines before the first `Host` apply
  to every host; the first value found wins (`IdentityFile`: every one, in order).
- `Match all` and `Match host <patterns>`; other `Match` criteria (`exec`, `user`, …) never
  match — OwlSql doesn't run commands from the file.
- `Include` (globs; relative paths from `~/.ssh`), `%h`, `%r`, `%u`, `%d`, `%%` and `~` in
  `HostName` and `IdentityFile`.
- `ProxyCommand` is not run: a host that needs one is an error ("uses ProxyCommand …: use
  ProxyJump instead"), unless the SSH tab gives jump hosts.

The SSH tab wins where it says something: its user, a port other than 22 (22 is the field's
default, so it doesn't override a `Port`), the key file of a key login, and its jump hosts
(`none` turns the configuration's off). The session list says "via <alias>".

### 3.2 Jump hosts

`proxyJump` (the SSH tab's "Jump hosts", or the configuration's `ProxyJump`) is a
comma-separated list of `[user@]host[:port]` (also `[IPv6]:port` and `ssh://`), checked when the
session is saved. With the configuration, each jump host is looked up too, and the first one's
own `ProxyJump` comes before it (as ssh does), up to 8 deep — more is reported as a loop.

Each hop is its own `SshTunnel` on its own thread, chained: the tunnel for the last hop owns one
for the hops before it, which logs in to its own hop and forwards to the next hop's SSH port.
The next hop's libssh session runs over a socket connected to that forward (`SSH_OPTIONS_FD`),
with its host and port set to the real ones, so its host key is checked — and, if unknown,
asked for in the dialog (§4) — under its real name. libssh's own ProxyJump support is not used:
it is compiled out on Windows and can't use OwlSql's host key dialog. Every hop logs in the way
the session does (agent, key file, password, with the same secret); a jump host's key is its
`IdentityFile` with the configuration, else the session's key file. Errors name the hop ("SSH:
cannot connect to jump:2200", "SSH: jump cannot reach inner:22"); the tunnel's `hops()` lists
them. When a jump host's session drops, the hops after it drop with it and the next connection
logs in to all of them again.

## 4. Host keys

- Known keys: `~/.ssh/known_hosts` (read only, checked first, with the system's file) and
  OwlSql's own `known_hosts` in the app data folder (app-store.md §1), which OwlSql writes.
- Unknown host: the login fails with the key type and SHA256 fingerprint, and the tunnel keeps
  the key it was shown (`SshTunnel::unknownHostKey()`). The session goes to `NeedsHostKey`
  (state `needsHostKey`) and `Sessions.hostKeyRequested` opens the **Unknown SSH server** dialog
  (`HostKeyDialog.qml`): host, key type and fingerprint (selectable, to compare) — **Trust and
  Connect** / Cancel. Trusting (`Sessions.trustHostKey()`) appends the key to OwlSql's file and
  connects again with the secrets already given; Cancel closes the session. The Test button
  offers the same dialog (request id `""`), and trusting runs the test again.
- Changed key: a hard error ("SSH: the host key of bastion changed — possible
  man-in-the-middle …"), no override; the message names the file to remove the old key from.

## 5. UI

The session editor's **SSH** tab (design-system.md §8.2), its fields drawn like a driver's form
(`ConnectionField`), in the draft's `ssh` map (`enabled`, `host`, `port`, `user`, `auth`,
`keyFile`, `proxyJump`, `useSshConfig`); `Sessions.validate()` reports `ssh.host` and
`ssh.keyFile` when they are missing and `ssh.proxyJump` when it isn't a jump host list:

```
─ Connection  TLS / SSL  SSH  Advanced ─────────────────────────
 ☑ Connect through an SSH server
 SSH host * [ bastion.example.com   ]  Port        [ 22         ]
 User       [ deploy                ]  Log in with [ Key file  ▾]
 Key file * [ ~/.ssh/id_ed25519                       ][Browse…]
 Key passphrase [ Asked on connect if the key has one          ]
 ☑ Save the passphrase in the system keychain
 Jump hosts [ user@bastion.example.com:22                        ]
   Optional: SSH servers to go through first, comma-separated, as ssh -J
 ☐ Use ~/.ssh/config: host aliases, jump hosts and keys from it
```

"Log in with" is SSH agent, Key file or Password; the secret field below it is the key's
passphrase or the SSH password (draft `ssh.secret`, never filled in; "Stored in the keychain"
as its placeholder when one is), with its keychain checkbox (`ssh.saveSecret`) right below and
`ssh.hasStoredSecret` beside it.

The session list's second line ends with "via bastion" for tunneled sessions; the status bar's
session tooltip says "Through the SSH server bastion".

## 6. Importers

The importers bring the tools' tunnel settings over (`importing::setTunnel()`); the database
host stays as the SSH server sees it, as it is in those tools:

| Tool | Where | Login | Secret |
|---|---|---|---|
| DBeaver | `configuration.handlers.ssh_tunnel`: `properties` host, port, `authType` (`PASSWORD`, `PUBLIC_KEY`, `AGENT`), `keyPath`; the user in credentials-config.json (`network/ssh_tunnel`), or in the handler in older files | as `authType` | the password or passphrase from credentials-config.json, when `save-password` |
| HeidiSQL | `SSHtunnelHost`, `SSHtunnelHostPort`, `SSHtunnelUser`, `SSHtunnelPrivateKey`, `SSHtunnelPassword` | a key file, else the password, else the agent (Pageant) | `SSHtunnelPassword`, decoded like the database password |
| MySQL Workbench | `sshHost` (`host:port`), `sshUserName`, `sshKeyFile` | a key file, else password | none: Workbench keeps it in the system keychain |
| pgAdmin 4 | `TunnelHost`, `TunnelPort`, `TunnelUsername`, `TunnelAuthentication` (0 password, 1 identity file), `TunnelIdentityFile` | as `TunnelAuthentication` | none: pgAdmin doesn't export it |

A secret that comes with the file goes to the keychain like the database password (`ask` without
a keychain); one that doesn't is asked on connect (§2). Warnings on the imported row: a key file
not on this computer, a PuTTY `.ppk` key (HeidiSQL's plink uses them; libssh reads OpenSSH keys:
"convert it with PuTTYgen"), and a tunnel whose SSH host isn't in the file (imported without
it). The import dialog shows tunneled rows as "host:port/db via bastion". The tools' jump host
settings aren't imported: set them up in the SSH tab.

## 7. Testing

- An OpenSSH server container (`linuxserver/openssh-server` with its `ssh-tunnel` mod for
  `AllowTcpForwarding yes`), started by `tools/ssh-test-server.sh` locally (README) and in the
  Linux CI job: user `owl` / password `owlsql`, `tests/fixtures/ssh/id_ed25519.pub` authorized
  (test-only keys), and `PerSourcePenalties no` — the tests fail logins on purpose, which
  OpenSSH 9.8+ would otherwise punish by refusing the Docker host for a while.
  `OWL_TEST_SSH_URL=ssh://owl:owlsql@127.0.0.1:52222?dbhost=host.docker.internal`, where
  `dbhost` is the database host as the SSH container sees it (the Docker host,
  `--add-host=host.docker.internal:host-gateway`), and `innerport` (default 2222) the SSH
  server's port inside its container, which the jump host tests reach through it.
- Unit: options JSON and store round trips, export / import, drafts and validation, "via", Test
  through an unreachable SSH server; the SSH tab in the UI smoke test. Importer mappings, from
  each tool's fixture (`tests/fixtures/importers/`), and SSH secrets stored by `applyImport()`.
- Integration (`tst_ssh_tunnel`): PostgreSQL and MySQL through the tunnel, several connections
  over one tunnel (channels closing with them), password, agent (an `ssh-agent` the test
  starts), wrong / missing / non-private key, unknown and changed host key (in OwlSql's file and
  in the user's), a database the SSH server can't reach, and the SSH connection dropping
  mid-query (cut by an in-process TCP relay) and the next connection logging in again.
  An encrypted key (`id_ed25519_encrypted`, the authorized key with the passphrase
  `owlsql-passphrase`): asked for, wrong, right. A session asking for its SSH password, then
  stopping at the unknown host key, trusting it and connecting without asking again. Jump
  hosts: through the SSH server to itself (`localhost:2222` inside its container) — the inner
  server's host key asked for under its own name, a query through both hops; the same route
  from an `ssh_config` file (aliases, ProxyJump, IdentityFile with no agent); an unreachable
  jump host, a hop the jump host can't reach, and a bad jump host list.
- Unit (`tst_ssh_config`): ssh_config patterns, Host / Match / Include, tokens, ProxyJump
  lists, and the routes options resolve to with and without the configuration (the tab's
  values winning, a jump host's own ProxyJump, loops, ProxyCommand).
- Unit: the order secrets are asked in and their titles; saving the SSH secret's modes and
  keychain entries; the host key dialog in the UI smoke test.
- The PostgreSQL and MySQL conformance suites run a second time through the tunnel
  (`tst_conformance_pg_ssh`, `tst_conformance_mysql_ssh`: `OWL_TEST_VIA_SSH=1`,
  `tests/support/sshtestserver.h`).

## 8. Slices

| Slice | Content |
|---|---|
| a ✓ | libssh via vcpkg; `SshOptions` in the session; `SshTunnel`, one per session; agent and key-file (no passphrase) login; PostgreSQL and MySQL through it, TLS name checks; SSH tab; the test container and integration tests |
| b ✓ | Password and key passphrase (keychain / ask); host key dialog and OwlSql's known_hosts |
| c ✓ | Importers map tunnel settings (§6) |
| d ✓ | `~/.ssh/config` host aliases and ProxyJump (jump hosts) |
