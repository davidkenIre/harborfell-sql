// The connection form: shows the fields the chosen engine has, and hands back what was typed.
(() => {
  'use strict';
  const vscode = acquireVsCodeApi();
  const $ = id => document.getElementById(id);
  const PORTS = { mysql: 3306, oracle: 1521, sqlserver: 1433, sqlite: 0 };
  const TEXT = ['name', 'host', 'user', 'schema', 'service', 'file'];
  let isNew = true, engineWas = 'mysql';
  const touched = new Set();  // password boxes typed in: an untouched one keeps what is stored

  function show() {
    const engine = $('engine').value;
    for (const e of document.querySelectorAll('[data-for]')) {
      const list = e.dataset.for.split(' ');
      e.hidden = !list.includes('*') && !list.includes(engine);
    }
    $('ssh').hidden = !$('sshOn').checked;
    const auth = $('sshAuth').value;
    $('sshKeyRow').hidden = auth !== 'key';
    $('sshSecretRow').hidden = auth === 'agent';
    $('sshSecretLabel').textContent = auth === 'key' ? 'Passphrase, if the key has one' : 'Password';
  }

  function load(p) {
    if (p) {
      for (const f of TEXT) $(f).value = p[f] || '';
      for (const f of ['engine', 'environment', 'ssl']) $(f).value = p[f];
      $('port').value = p.port;
      $('createIfMissing').checked = p.createIfMissing;
      $('savePassword').checked = p.savePassword;
      if (p.ssh) {
        $('sshOn').checked = true;
        $('sshHost').value = p.ssh.host;
        $('sshPort').value = p.ssh.port;
        $('sshUser').value = p.ssh.user;
        $('sshAuth').value = p.ssh.auth;
        $('sshKeyFile').value = p.ssh.keyFile;
      }
      if (p.savePassword) $('password').placeholder = 'Unchanged';
      $('sshSecret').placeholder = 'Unchanged';
    }
    $('title').textContent = isNew ? 'New connection' : 'Edit connection';
    engineWas = $('engine').value;
    show();
    $('name').focus();
  }

  function read() {
    const engine = $('engine').value;
    // Hidden by the engine: not part of this connection, whatever was typed before switching.
    const has = id => !$(id).closest('[data-for]').hidden;
    const text = id => has(id) ? $(id).value.trim() : '';
    const profile = {
      engine, environment: $('environment').value, ssl: has('ssl') ? $('ssl').value : 'preferred',
      port: Number($('port').value) || PORTS[engine], createIfMissing: has('createIfMissing') && $('createIfMissing').checked,
      savePassword: $('savePassword').checked,
    };
    for (const f of TEXT) profile[f] = text(f);
    if (engine !== 'sqlite' && $('sshOn').checked)
      profile.ssh = { host: text('sshHost'), port: Number($('sshPort').value) || 22, user: text('sshUser'), auth: $('sshAuth').value, keyFile: text('sshKeyFile') };
    if (!profile.name) profile.name = engine === 'sqlite' ? profile.file.split(/[\\/]/).pop() : profile.host || profile.service;
    // Never trimmed: a password may begin or end with a space.
    const secret = id => isNew || touched.has(id) ? $(id).value : undefined;
    return { profile, password: secret('password'), sshSecret: secret('sshSecret') };
  }

  function wrong({ profile: p }) {
    if (p.engine === 'sqlite') return p.file ? '' : 'Choose the database file.';
    if (!p.host && !(p.engine === 'oracle' && p.service)) return p.engine === 'oracle' ? 'Enter a host, or a TNS alias as the service.' : 'Enter the host.';
    if (p.port < 1 || p.port > 65535 || !Number.isInteger(p.port)) return 'The port is a number from 1 to 65535.';
    if (p.ssh && !p.ssh.host) return 'Enter the SSH server, or turn the tunnel off.';
    if (p.ssh && !p.host) return 'A TNS alias can\u2019t go through an SSH tunnel. Enter the host and service name instead.';
    return '';
  }

  function status(message, kind) {
    $('status').textContent = message;
    $('status').className = kind;
  }

  function send(type) {
    const filled = read();
    const why = wrong(filled);
    status(why, 'error');
    if (!why) vscode.postMessage({ type, ...filled });
  }

  $('engine').onchange = () => {
    const engine = $('engine').value;
    // The new engine's usual port, unless one of the user's own is there.
    if (!$('port').value || Number($('port').value) === PORTS[engineWas]) $('port').value = PORTS[engine] || '';
    engineWas = engine;
    show();
  };
  $('sshOn').onchange = $('sshAuth').onchange = show;
  for (const id of ['password', 'sshSecret']) $(id).oninput = () => touched.add(id);
  $('browse').onclick = () => vscode.postMessage({ type: 'browse' });
  $('test').onclick = () => send('test');
  $('save').onclick = () => send('save');
  $('form').onsubmit = e => { e.preventDefault(); send('connect'); };

  window.addEventListener('message', ({ data: m }) => {
    if (m.type === 'load') { isNew = m.isNew; load(m.profile); }
    else if (m.type === 'file') $('file').value = m.path;
    else if (m.type === 'status') status(m.message, m.kind);
  });
  $('port').value = PORTS.mysql;
  $('sshPort').value = 22;
  $('ssl').value = 'preferred';
  $('savePassword').checked = true;
  show();
  vscode.postMessage({ type: 'ready' });
})();
