// Saved connections, the open ones, and which connection each SQL file uses.
//
// Saved connections are the extension's own: settings in globalState, passwords only in
// SecretStorage. The desktop app's are copied in once, on request, and never written back, so
// the two programs cannot overwrite each other's (issue #142).

import * as vscode from 'vscode';
import { ColumnItem, DbObject, Engine, MemberItem, ObjectItem, Opened, WireProfile } from './protocol';
import { ServerClient } from './server';

export interface Profile extends Omit<WireProfile, 'password'> {
    /** false: asked for at each connect, and never stored. */
    savePassword: boolean;
    /** The desktop connection it was imported from, so importing again updates it. */
    importedFrom?: string;
}

export const ENGINE_NAMES: Record<Engine, string> = { mysql: 'MySQL', sqlite: 'SQLite', oracle: 'Oracle', sqlserver: 'SQL Server' };

export function describe(p: Profile): string {
    if (p.engine === 'sqlite') return p.file;
    const where = p.host ? `${p.host}:${p.port}` : '';
    return p.engine === 'oracle' && p.service ? (where ? `${where}/${p.service}` : p.service) : where;
}

/** An open connection, and what has been read of its catalogue. */
export class Live {
    running = false;
    /** An open transaction: changes to commit, or only locks held. */
    pending: 'changes' | 'locks' | undefined;
    autocommit: boolean;
    schema: string;
    database: string;
    private cache = new Map<string, Promise<unknown>>();

    constructor(readonly profile: Profile, readonly opened: Opened, autocommit: boolean, private readonly server: ServerClient) {
        this.schema = opened.schema;
        this.database = opened.database;
        this.autocommit = autocommit;
    }

    get session(): string { return this.opened.session; }

    ask<T>(method: string, params: object = {}): Promise<T> {
        return this.server.request<T>(method, { session: this.session, ...params });
    }

    schemas(): Promise<string[]> { return this.once('schemas', () => this.ask('catalog/schemas')); }
    objects(schema: string): Promise<ObjectItem[]> { return this.once(`o:${schema}`, () => this.ask('catalog/objects', { schema })); }
    columns(object: DbObject): Promise<ColumnItem[]> { return this.once(`c:${object.schema}\x1f${object.name}`, () => this.ask('catalog/columns', { object })); }
    members(object: DbObject): Promise<MemberItem[]> { return this.once(`m:${object.schema}\x1f${object.type}\x1f${object.name}`, () => this.ask('catalog/members', { object })); }
    forget(): void { this.cache.clear(); }

    private once<T>(key: string, load: () => Promise<T>): Promise<T> {
        let p = this.cache.get(key) as Promise<T> | undefined;
        if (!p) {
            p = load();
            this.cache.set(key, p);
            // A failure is not remembered: the next look tries again.
            p.catch(() => { if (this.cache.get(key) === p) this.cache.delete(key); });
        }
        return p;
    }
}

export class Connections implements vscode.Disposable {
    private readonly open = new Map<string, Live>();  // by profile id
    private readonly opening = new Map<string, Promise<Live>>();
    private readonly files: Map<string, string>;      // document uri -> profile id
    private readonly changed = new vscode.EventEmitter<boolean>();
    /** Something shown about a connection changed. True: the tree too, not only whether it is running. */
    readonly onChange = this.changed.event;

    constructor(private readonly context: vscode.ExtensionContext, readonly server: ServerClient) {
        this.files = new Map(context.workspaceState.get<[string, string][]>('files', []));
    }
    dispose(): void { this.changed.dispose(); }
    touch(tree = false): void { this.changed.fire(tree); }

    // --- Saved ----------------------------------------------------------------------------

    profiles(): Profile[] {
        return [...this.context.globalState.get<Profile[]>('connections', [])].sort((a, b) => a.name.localeCompare(b.name));
    }
    profile(id: string): Profile | undefined { return this.profiles().find(p => p.id === id); }

    /** A secret left undefined keeps the stored one; an empty one clears it. */
    async save(profile: Profile, password?: string, sshSecret?: string): Promise<void> {
        const { ssh, ...rest } = profile;
        // Whatever the caller had in hand, no secret goes into globalState: that is a plain file.
        const clean: Profile = { ...rest };
        delete (clean as Partial<WireProfile>).password;
        if (ssh?.host) clean.ssh = { host: ssh.host, port: ssh.port, user: ssh.user, auth: ssh.auth, keyFile: ssh.keyFile };
        const others = this.profiles().filter(p => p.id !== clean.id);
        await this.store(this.passwordKey(clean.id), clean.savePassword ? password : '');
        await this.store(this.sshKey(clean.id), clean.ssh && clean.ssh.auth !== 'agent' ? sshSecret : '');
        await this.context.globalState.update('connections', [...others, clean]);
        this.touch(true);
    }

    async remove(id: string): Promise<void> {
        await this.store(this.passwordKey(id), '');
        await this.store(this.sshKey(id), '');
        await this.context.globalState.update('connections', this.profiles().filter(p => p.id !== id));
        this.touch(true);
    }

    /** The profile with its secrets, for the server. Undefined: a password was asked for and not given. */
    async withSecrets(p: Profile, given: { password?: string; sshSecret?: string } = {}): Promise<WireProfile | undefined> {
        let password = given.password ?? (p.savePassword ? await this.context.secrets.get(this.passwordKey(p.id)) : undefined);
        // Nothing to ask for: a file, the Windows account, or Oracle's external login.
        const external = p.engine === 'sqlite' || (p.engine === 'sqlserver' && !p.user) || (p.engine === 'oracle' && /^\s*\//.test(p.user));
        if (password === undefined && !p.savePassword && !external) {
            password = await vscode.window.showInputBox({
                title: `Connect to ${p.name}`, prompt: `Password for ${p.user || 'the server'}`, password: true, ignoreFocusOut: true,
            });
            if (password === undefined) return undefined;
        }
        const ssh = p.ssh && { ...p.ssh, secret: given.sshSecret ?? await this.context.secrets.get(this.sshKey(p.id)) ?? '' };
        return { ...p, password: password ?? '', ssh };
    }

    private passwordKey(id: string) { return `password:${id}`; }
    private sshKey(id: string) { return `ssh:${id}`; }
    private async store(key: string, value: string | undefined): Promise<void> {
        if (value === undefined) return;
        if (value) await this.context.secrets.store(key, value);
        else await this.context.secrets.delete(key);
    }

    // --- Open -----------------------------------------------------------------------------

    live(id: string | undefined): Live | undefined { return id === undefined ? undefined : this.open.get(id); }
    allLive(): Live[] { return [...this.open.values()]; }
    bySession(session: string): Live | undefined { return this.allLive().find(l => l.session === session); }

    /** Undefined: the user backed out. Connecting twice at once is one connect. */
    async connect(id: string): Promise<Live | undefined> {
        const already = this.open.get(id) ?? this.opening.get(id);
        if (already) return already;
        const p = this.profile(id);
        if (!p) throw new Error('This connection has been deleted.');
        const wire = await this.withSecrets(p);
        if (!wire) return undefined;
        const again = this.open.get(id) ?? this.opening.get(id);  // while the password was typed
        if (again) return again;
        const autocommit = vscode.workspace.getConfiguration('harborfell').get('autocommit', false);
        const opening = (async () => {
            const opened = await vscode.window.withProgress(
                { location: vscode.ProgressLocation.Notification, title: `Connecting to ${p.name}\u2026` },
                () => this.server.request<Opened>('connection/open', { profile: wire, autocommit }));
            const live = new Live(p, opened, autocommit, this.server);
            this.open.set(id, live);
            return live;
        })();
        this.opening.set(id, opening);
        try {
            return await opening;
        } finally {
            this.opening.delete(id);
            this.touch(true);
        }
    }

    /** False: the user chose to keep it open. */
    async disconnect(id: string): Promise<boolean> {
        const live = this.open.get(id);
        if (!live) return true;
        if (live.running || live.pending) {
            const why = live.running ? 'A statement is still running.' : live.pending === 'locks' ? 'It is holding locks.' : 'It has uncommitted changes, which will be rolled back.';
            const go = await vscode.window.showWarningMessage(`Disconnect from ${live.profile.name}?`, { modal: true, detail: why }, 'Disconnect');
            if (go !== 'Disconnect') return false;
        }
        this.open.delete(id);
        await this.server.request('connection/close', { session: live.session });
        this.touch(true);
        return true;
    }

    /** The server process went, and every connection with it. */
    dropAll(): void {
        this.open.clear();
        this.touch(true);
    }

    // --- Files ----------------------------------------------------------------------------

    idFor(document: vscode.TextDocument): string | undefined {
        const id = this.files.get(document.uri.toString());
        return id !== undefined && this.profile(id) ? id : undefined;
    }

    bind(document: vscode.TextDocument, id: string): void {
        const key = document.uri.toString();
        this.files.delete(key);  // so it goes to the end: the oldest are dropped first
        this.files.set(key, id);
        for (const k of this.files.keys()) {
            if (this.files.size <= 500) break;
            this.files.delete(k);
        }
        void this.context.workspaceState.update('files', [...this.files]);
        this.touch();
    }

    /** An untitled file's name is used again for the next one, which must not inherit a connection. */
    closed(document: vscode.TextDocument): void {
        if (document.isUntitled && this.files.delete(document.uri.toString()))
            void this.context.workspaceState.update('files', [...this.files]);
    }

    /**
     * The connection to run this file on. A file with none uses the only open connection;
     * with several open it asks, rather than guess which database a statement was meant for.
     */
    async forRun(document: vscode.TextDocument): Promise<Live | undefined> {
        let id = this.idFor(document);
        if (id === undefined) {
            const open = this.allLive();
            id = open.length === 1 ? open[0].profile.id : await this.pick();
            if (id === undefined) return undefined;
            this.bind(document, id);
        }
        return this.connect(id);
    }

    async pick(): Promise<string | undefined> {
        const profiles = this.profiles();
        if (!profiles.length) {
            const add = await vscode.window.showInformationMessage('There are no connections yet.', 'New Connection');
            if (add) await vscode.commands.executeCommand('harborfell.newConnection');
            return undefined;
        }
        const item = await vscode.window.showQuickPick(
            profiles.map(p => ({
                label: p.name, id: p.id, detail: describe(p),
                description: [ENGINE_NAMES[p.engine], p.environment === 'none' ? '' : p.environment, this.open.has(p.id) ? 'connected' : ''].filter(Boolean).join(' \u00b7 '),
            })), { title: 'Connection for this file', matchOnDetail: true });
        return item?.id;
    }
}
