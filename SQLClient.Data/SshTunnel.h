#pragma once

// SSH tunnels (issue #94): reaching a database that only listens inside its own network,
// through an SSH server that can see it - as DataGrip and DBeaver do.
//
// The tunnel is Windows' own OpenSSH client (System32\OpenSSH\ssh.exe, in every Windows 10
// and 11 since 1809) running "ssh -N -L 127.0.0.1:<free port>:<db host>:<db port>", and the
// engine connects to that local port. Chosen over compiling an SSH library (libssh2) into the
// exe: no SSH or crypto code of our own to keep patched, Microsoft updates it with Windows, and
// keys, the agent and the user's ~/.ssh/config (ProxyJump and the like) work as they do at a
// prompt. The cost is that ssh.exe has no API, so:
//
// - Passwords and passphrases go through SSH_ASKPASS, forced (SSH_ASKPASS_REQUIRE=force): ssh
//   runs this same exe, which answers from HARBORFELL_SSH_SECRET - the secret DPAPI-encrypted
//   for this user, as it is in the registry, so it is never plain text in ssh's environment.
//   The helper answers only a password or passphrase prompt, never a yes/no question.
// - Host keys: the app's own known_hosts (%LOCALAPPDATA%\HarborfellSQL\known_hosts), trusted on
//   first use (StrictHostKeyChecking=accept-new) and refused if the key later changes, which ssh
//   reports and the error shows. The user's own known_hosts is left alone.
// - "Up" means the local port accepts a connection: ssh opens forwards only after it has
//   authenticated. ssh exiting first means the SSH leg failed, and its stderr says why.
// - ssh.exe runs in a job object that kills it when the app goes, however the app goes.
//
// One tunnel serves every connection to the same database through the same SSH login (a
// session opens several), and closes when the last of them does.
//
// The forwarded port listens on 127.0.0.1 only, but any local process could connect to it
// while it is open - as with any ssh -L. It still meets the database's own login.

#include <memory>
#include <string>

#include "Engine.h"

namespace sqc {

// The SSH leg failed: the database was never reached. TestConnection says which leg.
struct SshError : DbError {
    using DbError::DbError;
};

struct SshTunnel;

// Opens (or shares) a tunnel to targetHost:targetPort as the SSH server sees them. Blocks until
// it is up, or throws SshError. localPort: where to connect instead.
std::shared_ptr<SshTunnel> OpenSshTunnel(const SshSettings& ssh, const std::wstring& targetHost, int targetPort, int& localPort);

// ssh.exe's path, or empty when OpenSSH Client isn't installed.
std::wstring SshExePath();

// The askpass helper: when this process was started by ssh as SSH_ASKPASS, prints the secret
// (or refuses), sets exitCode and returns true. Called first thing in every main.
bool RunSshAskpassIfAsked(int& exitCode);

}  // namespace sqc
