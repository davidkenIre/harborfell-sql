// The connection form, in an editor tab.

import { randomUUID } from 'crypto';
import * as vscode from 'vscode';
import { Connections, Profile } from './connections';
import { SshSettings, WireProfile } from './protocol';
import { page, webviewOptions } from './webview';

const field = (id: string, label: string, only: string, input: string, hint = '') =>
    `<div class="field" data-for="${only}"><label for="${id}">${label}</label>${input}${hint ? `<small>${hint}</small>` : ''}</div>`;
const text = (id: string, type = 'text') => `<input id="${id}" type="${type}" spellcheck="false" autocomplete="off">`;
const select = (id: string, options: [string, string][]) => `<select id="${id}">${options.map(([v, l]) => `<option value="${v}">${l}</option>`).join('')}</select>`;
const check = (id: string, label: string, only: string) => `<div class="field check" data-for="${only}"><input id="${id}" type="checkbox"><label for="${id}">${label}</label></div>`;
const SERVERS = 'mysql oracle sqlserver';

// data-for: the engines a field belongs to. The rest are hidden, and saved empty.
export const FORM_BODY = `<form id="form" autocomplete="off">
<h1 id="title">Connection</h1>
<fieldset><legend>Connection</legend>
${field('name', 'Name', '*', text('name'), 'Left empty, the server\u2019s address is used.')}
${field('engine', 'Database', '*', select('engine', [['mysql', 'MySQL / MariaDB'], ['sqlite', 'SQLite'], ['oracle', 'Oracle'], ['sqlserver', 'SQL Server']]))}
${field('environment', 'Environment', '*', select('environment', [['none', 'Not set'], ['development', 'Development'], ['test', 'Test'], ['production', 'Production']]), 'Production asks before running anything that may change data.')}
</fieldset>
<fieldset><legend>Server</legend>
${field('file', 'Database file', 'sqlite', `<div class="row">${text('file')}<button type="button" id="browse" class="secondary">Browse\u2026</button></div>`)}
${check('createIfMissing', 'Create the file if it does not exist', 'sqlite')}
${field('host', 'Host', SERVERS, text('host'), '<span data-for="oracle">Leave empty to use the service as a tnsnames.ora alias.</span><span data-for="sqlserver">server\\instance finds a named instance.</span>')}
${field('port', 'Port', SERVERS, text('port', 'number'))}
${field('service', 'Service name or TNS alias', 'oracle', text('service'))}
${field('schema', '<span data-for="mysql oracle">Default schema</span><span data-for="sqlserver">Database</span>', SERVERS, text('schema'))}
${field('ssl', 'Encryption', 'mysql sqlserver', select('ssl', [['disabled', 'Off'], ['preferred', 'Preferred'], ['required', 'Required']]), '<span data-for="mysql">Required refuses a server that does not encrypt. Neither setting checks the server\u2019s certificate.</span><span data-for="sqlserver">Preferred encrypts without checking the server\u2019s certificate. Required also checks it.</span>')}
</fieldset>
<fieldset data-for="${SERVERS}"><legend>Sign-in</legend>
${field('user', 'User', SERVERS, text('user'), '<span data-for="sqlserver">Leave empty to sign in with your Windows account.</span><span data-for="oracle">Type / for a wallet or operating system login.</span>')}
${field('password', 'Password', SERVERS, text('password', 'password'))}
${check('savePassword', 'Remember the password (in VS Code\u2019s secret storage)', SERVERS)}
</fieldset>
<fieldset data-for="${SERVERS}"><legend>SSH tunnel</legend>
${check('sshOn', 'Connect through an SSH server', SERVERS)}
<div id="ssh">
${field('sshHost', 'SSH server', '*', text('sshHost'), 'The host above is then the database as this server sees it.')}
${field('sshPort', 'SSH port', '*', text('sshPort', 'number'))}
${field('sshUser', 'SSH user', '*', text('sshUser'))}
${field('sshAuth', 'Sign in with', '*', select('sshAuth', [['agent', 'SSH agent or default keys'], ['key', 'Key file'], ['password', 'Password']]))}
<div id="sshKeyRow">${field('sshKeyFile', 'Key file', '*', text('sshKeyFile'))}</div>
<div id="sshSecretRow">${field('sshSecret', '<span id="sshSecretLabel">Password</span>', '*', text('sshSecret', 'password'))}</div>
</div>
</fieldset>
<div id="status" role="status"></div>
<div id="buttons">
<button type="submit">Save and Connect</button>
<button type="button" id="save" class="secondary">Save</button>
<button type="button" id="test" class="secondary">Test Connection</button>
</div>
</form>`;

/** From the form. A password that is undefined was not touched. */
interface Filled { profile: Omit<Profile, 'id' | 'importedFrom'>; password?: string; sshSecret?: string }
type FromForm = { type: 'ready' } | { type: 'browse' } | ({ type: 'test' | 'save' | 'connect' } & Filled);

export function openForm(extension: vscode.Uri, connections: Connections, existing?: Profile): void {
    const panel = vscode.window.createWebviewPanel('harborfell.form', existing ? `Edit ${existing.name}` : 'New Connection',
        vscode.ViewColumn.Active, { ...webviewOptions(extension), retainContextWhenHidden: true });
    const id = existing?.id ?? randomUUID();
    const status = (message: string, kind: 'busy' | 'ok' | 'error') => void panel.webview.postMessage({ type: 'status', message, kind });

    panel.webview.onDidReceiveMessage(async (m: FromForm) => {
        try {
            if (m.type === 'ready') {
                // Never the stored passwords: the form only says that there is one.
                await panel.webview.postMessage({ type: 'load', profile: existing, isNew: !existing });
            } else if (m.type === 'browse') {
                const picked = await vscode.window.showOpenDialog({ title: 'SQLite database', canSelectMany: false });
                if (picked) await panel.webview.postMessage({ type: 'file', path: picked[0].fsPath });
            } else {
                const profile: Profile = { ...m.profile, id, importedFrom: existing?.importedFrom };
                if (m.type === 'test') {
                    const wire = await connections.withSecrets(profile, m);
                    if (!wire) return;
                    status('Connecting\u2026', 'busy');
                    const r = await connections.server.request<{ ok: boolean; message: string }>('connection/test', { profile: wire });
                    status(r.message, r.ok ? 'ok' : 'error');
                    return;
                }
                // An open connection keeps the settings it was opened with, its environment and
                // so the Production question included: close it, so the new ones take hold.
                if (!await connections.disconnect(id)) return;
                await connections.save(profile, m.password, m.sshSecret);
                panel.dispose();
                if (m.type === 'connect') await vscode.commands.executeCommand('harborfell.connect', { kind: 'connection', profile });
            }
        } catch (e) {
            status((e as Error).message, 'error');
        }
    });
    panel.webview.html = page(panel.webview, extension, 'form', FORM_BODY);
}

/** Copies chosen connections, passwords included, from the desktop app. */
export async function importConnections(connections: Connections): Promise<void> {
    const found = await connections.server.request<(WireProfile & { savePassword: boolean })[]>('desktop/profiles');
    if (!found.length) {
        void vscode.window.showInformationMessage('The Harborfell SQL app has no saved connections on this computer.');
        return;
    }
    const mine = connections.profiles();
    const chosen = await vscode.window.showQuickPick(
        found.map(p => {
            const already = mine.find(m => m.importedFrom === p.id);
            return { label: p.name, description: already ? 'imported before: will be replaced' : p.environment === 'none' ? '' : p.environment, picked: !already, profile: p, already };
        }), { title: 'Import connections and their saved passwords', canPickMany: true });
    if (!chosen?.length) return;
    let count = 0;
    for (const { profile: { password, ssh, ...rest }, already } of chosen) {
        const id = already?.id ?? randomUUID();
        if (!await connections.disconnect(id)) continue;
        const plain: SshSettings | undefined = ssh && { host: ssh.host, port: ssh.port, user: ssh.user, auth: ssh.auth, keyFile: ssh.keyFile };
        await connections.save({ ...rest, ssh: plain, id, importedFrom: rest.id }, password ?? '', ssh?.secret ?? '');
        count++;
    }
    void vscode.window.showInformationMessage(`Imported ${count} connection${count === 1 ? '' : 's'}.`);
}
