// Harborfell SQL for VS Code (issue #142): wires the views and commands to the engine process.

import * as vscode from 'vscode';
import { Connections, ENGINE_NAMES, Live } from './connections';
import { importConnections, openForm } from './form';
import { Completion, Formatter } from './language';
import { DbObject, RunEvent, RunReply, VariableValue } from './protocol';
import { ResultsView } from './results';
import { ServerClient } from './server';
import { Node, Tree } from './tree';

let server: ServerClient | undefined;

export function activate(context: vscode.ExtensionContext): object | undefined {
    const results = new ResultsView(context.extensionUri);
    // The environment variable is for development and the tests. Not a setting: a workspace's
    // settings come with the folder, and must not choose what program runs.
    const exe = process.env.HARBORFELL_SERVER ?? context.asAbsolutePath('bin/SQLClient.Server.exe');
    server = new ServerClient(exe, onRunEvent, why => {
        const lost = connections.allLive().some(l => l.pending || l.running);
        results.store.abandon(why);
        connections.dropAll();
        void vscode.window.showErrorMessage(`${why} Its connections are closed.${lost ? ' Uncommitted changes were rolled back.' : ''}`);
    });
    const connections = new Connections(context, server);
    const tree = new Tree(connections);
    const variables = new Map<string, VariableValue>();  // the last values given, until VS Code closes; never saved

    // --- Running ----------------------------------------------------------------------------

    function onRunEvent(e: RunEvent): void {
        results.store.apply(e);
        if (e.event !== 'runFinished') return;
        const live = connections.bySession(e.session);
        if (!live) return;
        live.running = false;
        live.pending = pendingOf(e);
        const moved = live.schema !== e.schema || live.database !== e.database;  // a USE in the script
        if (e.schema) live.schema = e.schema;
        if (e.database) live.database = e.database;
        // No run yet when it finished before its reply was handled: run() below looks then.
        const run = results.store.get(`${e.session}:${e.run}`);
        const stale = moved || (run !== undefined && changesObjects(run.statements));
        if (stale) live.forget();
        connections.touch(stale);
    }

    async function run(live: Live, request: { text: string; caret?: number }): Promise<void> {
        if (live.running) throw new Error(`A statement is still running on ${live.profile.name}.`);
        const config = vscode.workspace.getConfiguration('harborfell');
        const params: Record<string, unknown> = { ...request, fetchLimit: config.get('fetchLimit', 1000), stopOnError: config.get('stopOnError', true) };
        for (;;) {
            // Set before the server answers: the run can be over by the time this continues.
            live.running = true;
            connections.touch();
            let reply: RunReply | undefined;
            try {
                reply = await live.ask<RunReply>('run', params);
            } finally {
                if (!reply?.run) {
                    live.running = false;
                    connections.touch();
                }
            }
            if (reply.run) {
                const production = live.profile.environment === 'production';
                const begun = results.store.begin(live.session, reply.run, live.profile.name, production, reply.statements ?? []);
                results.show(begun);
                if (!begun.running && changesObjects(begun.statements)) {
                    live.forget();
                    connections.touch(true);
                }
                return;
            }
            if (reply.needsVariables) {
                const values = await askVariables(reply.needsVariables, variables);
                if (!values) return;
                params.variables = values;
            } else if (reply.needsConfirmation) {
                const { first, count } = reply.needsConfirmation;
                const more = count > 1 ? `\n\n\u2026and ${count - 1} more statement${count > 2 ? 's' : ''} that may change it.` : '';
                const go = await vscode.window.showWarningMessage(`Run on ${live.profile.name}? It is a Production connection.`, { modal: true, detail: first + more }, 'Run');
                if (go !== 'Run') return;
                params.confirmed = true;
            }
        }
    }

    async function runEditor(whole: boolean): Promise<void> {
        const editor = vscode.window.activeTextEditor;
        if (!editor) return;
        const { document, selection } = editor;
        const request = whole ? { text: document.getText() }
            : selection.isEmpty ? { text: document.getText(), caret: document.offsetAt(selection.active) }
            : { text: document.getText(selection) };
        const live = await connections.forRun(document);
        if (live) await run(live, request);
    }

    // --- Commands ---------------------------------------------------------------------------

    /** The connection the user is looking at: the active file's, or the only one open. */
    function current(): Live | undefined {
        const document = vscode.window.activeTextEditor?.document;
        const id = document && connections.idFor(document);
        if (id !== undefined) return connections.live(id);
        const open = connections.allLive();
        return open.length === 1 ? open[0] : undefined;
    }

    async function endTransaction(how: 'commit' | 'rollback'): Promise<void> {
        // The one with something to end, if that is plain; never a guess between two.
        let live = current();
        if (!live?.pending) {
            const pending = connections.allLive().filter(l => l.pending);
            if (pending.length === 1) live = pending[0];
            else if (pending.length > 1) {
                const pick = await vscode.window.showQuickPick(pending.map(l => ({ label: l.profile.name, live: l })),
                    { title: how === 'commit' ? 'Commit on which connection?' : 'Roll back on which connection?' });
                if (!pick) return;
                live = pick.live;
            }
        }
        if (!live) return;
        const r = await live.ask<{ message: string; pendingChanges: boolean; locksOnly: boolean }>(how);
        live.pending = pendingOf(r);
        connections.touch();
        vscode.window.setStatusBarMessage(`${live.profile.name}: ${r.message}`, 4000);
    }

    async function openSql(live: Live, content: string): Promise<vscode.TextDocument> {
        const document = await vscode.workspace.openTextDocument({ language: 'sql', content });
        connections.bind(document, live.profile.id);
        await vscode.window.showTextDocument(document);
        return document;
    }

    async function definition(node: Node, body: boolean): Promise<void> {
        if (node.kind !== 'object') return;
        const object: DbObject = node.object;
        const ddl = await node.live.ask<string>('catalog/ddl', { object, body });
        if (ddl.trim()) await openSql(node.live, ddl);
        else void vscode.window.showInformationMessage(`The server gives no ${body ? 'body' : 'definition'} for ${object.name}.`);
    }

    const command = (name: string, action: (...args: any[]) => unknown) =>
        context.subscriptions.push(vscode.commands.registerCommand(`harborfell.${name}`, async (...args: unknown[]) => {
            try {
                await action(...args);
            } catch (e) {
                void vscode.window.showErrorMessage((e as Error).message);
            }
        }));

    command('newConnection', () => openForm(context.extensionUri, connections));
    command('importConnections', () => importConnections(connections));
    command('connect', (n: Node) => n.kind === 'connection' && connections.connect(n.profile.id));
    command('disconnect', (n: Node) => n.kind === 'connection' && connections.disconnect(n.profile.id));
    command('editConnection', (n: Node) => n.kind === 'connection' && openForm(context.extensionUri, connections, connections.profile(n.profile.id)));
    command('deleteConnection', async (n: Node) => {
        if (n.kind !== 'connection') return;
        const go = await vscode.window.showWarningMessage(`Delete the connection ${n.profile.name}?`,
            { modal: true, detail: 'Its saved password is deleted too. The database is not touched.' }, 'Delete');
        if (go === 'Delete' && await connections.disconnect(n.profile.id)) await connections.remove(n.profile.id);
    });
    command('refresh', () => {
        for (const live of connections.allLive()) live.forget();
        tree.refresh();
    });
    command('newQuery', async (n?: Node) => {
        const id = n?.kind === 'connection' ? n.profile.id : current()?.profile.id ?? await connections.pick();
        const live = id === undefined ? undefined : await connections.connect(id);
        if (live) await openSql(live, '');
    });
    command('useDatabase', async (n: Node) => {
        const live = n.kind === 'connection' ? connections.live(n.profile.id) : undefined;
        if (!live) return;
        const { names, current: now } = await live.ask<{ names: string[]; current: string }>('catalog/databases');
        const pick = await vscode.window.showQuickPick(names.map(label => ({ label, description: label === now ? 'current' : '' })), { title: `Database on ${live.profile.name}` });
        if (!pick) return;
        live.database = (await live.ask<{ current: string }>('catalog/useDatabase', { database: pick.label })).current;
        live.forget();
        connections.touch(true);
    });
    command('topRows', async (n: Node) => {
        if (n.kind !== 'object') return;
        const rows = vscode.workspace.getConfiguration('harborfell').get('topRows', 100);
        const { sql } = await n.live.ask<{ sql: string }>('catalog/topRows', { object: n.object, rows });
        await run(n.live, { text: sql });
    });
    command('showDdl', (n: Node) => definition(n, false));
    command('showBody', (n: Node) => definition(n, true));
    command('runStatement', () => runEditor(false));
    command('runScript', () => runEditor(true));
    command('cancel', async () => {
        const live = current();
        const running = live?.running ? [live] : connections.allLive().filter(l => l.running);
        // Stopping is safe to do to all of them; asking which would take longer than it is worth.
        await Promise.all(running.map(l => l.ask('cancel')));
    });
    command('commit', () => endTransaction('commit'));
    command('rollback', () => endTransaction('rollback'));
    command('toggleAutocommit', async () => {
        const live = current();
        if (!live) return;
        const on = !live.autocommit;
        if (on && live.pending) {
            const go = await vscode.window.showWarningMessage(`Turn autocommit on for ${live.profile.name}?`,
                { modal: true, detail: 'This commits the open transaction.' }, 'Commit and Turn On');
            if (!go) return;
        }
        const r = await live.ask<{ message: string; pendingChanges: boolean; locksOnly: boolean }>('setAutocommit', { on });
        live.autocommit = on;
        live.pending = pendingOf(r);
        connections.touch();
        vscode.window.setStatusBarMessage(`${live.profile.name}: ${r.message}`, 4000);
    });
    command('chooseConnection', async () => {
        const document = vscode.window.activeTextEditor?.document;
        if (!document) return;
        const id = await connections.pick();
        if (id === undefined) return;
        connections.bind(document, id);
        await connections.connect(id);
    });
    command('exportResult', () => results.export());

    // --- Status bar and menus ---------------------------------------------------------------

    const where = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 50);
    where.command = 'harborfell.chooseConnection';
    const transaction = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 49);
    transaction.command = 'harborfell.commit';
    const refresh = () => {
        const all = connections.allLive();
        const pending = all.filter(l => l.pending);
        void vscode.commands.executeCommand('setContext', 'harborfell.connected', all.length > 0);
        void vscode.commands.executeCommand('setContext', 'harborfell.running', all.some(l => l.running));
        void vscode.commands.executeCommand('setContext', 'harborfell.pending', pending.length > 0);

        const document = vscode.window.activeTextEditor?.document;
        if (document?.languageId === 'sql') {
            const id = connections.idFor(document);
            const profile = id === undefined ? undefined : connections.profile(id);
            const live = connections.live(id);
            where.text = !profile ? '$(database) No connection' : `$(${live?.running ? 'sync~spin' : live ? 'database' : 'circle-outline'}) ${profile.name}`;
            where.tooltip = !profile ? 'Choose a connection for this file'
                : `${ENGINE_NAMES[profile.engine]}${live ? `, connected${live.autocommit ? ', autocommit on' : ''}` : ', not connected'}. Click to change.`;
            // The loudest colour the status bar has: which tab is Production must be plain.
            where.backgroundColor = profile?.environment === 'production' ? new vscode.ThemeColor('statusBarItem.errorBackground') : undefined;
            where.show();
        } else where.hide();

        // Shown whatever is in front, so an open transaction is not forgotten.
        if (pending.length) {
            transaction.text = `$(warning) ${pending.length > 1 ? `${pending.length} open transactions` : pending[0].pending === 'locks' ? 'Holding locks' : 'Uncommitted changes'}`;
            transaction.tooltip = `${pending.map(l => l.profile.name).join(', ')}. Click to commit; Roll Back is in the SQL Results panel.`;
            transaction.show();
        } else transaction.hide();
    };

    const sql: vscode.DocumentSelector = { language: 'sql' };
    context.subscriptions.push(
        connections, where, transaction,
        connections.onChange(structure => { refresh(); if (structure) tree.refresh(); }),
        vscode.window.onDidChangeActiveTextEditor(refresh),
        vscode.workspace.onDidCloseTextDocument(d => connections.closed(d)),
        vscode.window.registerTreeDataProvider('harborfell.connections', tree),
        vscode.window.registerWebviewViewProvider('harborfell.results', results, { webviewOptions: { retainContextWhenHidden: true } }),
        vscode.languages.registerCompletionItemProvider(sql, new Completion(connections), '.'),
        vscode.languages.registerDocumentFormattingEditProvider(sql, new Formatter(connections)),
        vscode.languages.registerDocumentRangeFormattingEditProvider(sql, new Formatter(connections)));
    refresh();
    // For vscodetest\suite.ts, and only there: what activate returns is open to every other
    // extension, and connections can read the saved passwords.
    return context.extensionMode === vscode.ExtensionMode.Test ? { connections, results, tree } : undefined;
}

export function deactivate(): void {
    // Closing its stdin: it rolls back and closes every connection, then ends.
    server?.stop();
}

/** Whether the lists of tables and columns read before these ran may now be wrong. */
function changesObjects(statements: string[]): boolean {
    return statements.some(s => /^\s*(create|alter|drop|rename)\b/i.test(s));
}

function pendingOf(e: { pendingChanges: boolean; locksOnly: boolean }): Live['pending'] {
    return !e.pendingChanges ? undefined : e.locksOnly ? 'locks' : 'changes';
}

async function askVariables(asked: NonNullable<RunReply['needsVariables']>, last: Map<string, VariableValue>): Promise<Record<string, VariableValue> | undefined> {
    const values: Record<string, VariableValue> = {};
    for (const [i, v] of asked.entries()) {
        const title = `Variable ${v.name}${asked.length > 1 ? ` (${i + 1} of ${asked.length})` : ''}`;
        const before = last.get(v.key);
        let type: VariableValue['type'] = 'text';
        if (v.bind) {
            const types = [
                { label: 'Text', type: 'text' as const }, { label: 'Number', type: 'number' as const },
                { label: 'Date', type: 'date' as const, description: 'YYYY-MM-DD, or with HH:MI:SS' }, { label: 'NULL', type: 'null' as const },
            ];
            // Last time's type first, so Enter keeps it.
            types.sort((a, b) => Number(b.type === before?.type) - Number(a.type === before?.type));
            const pick = await vscode.window.showQuickPick(types, { title, placeHolder: 'Its type', ignoreFocusOut: true });
            if (!pick) return undefined;
            type = pick.type;
        }
        const text = type === 'null' ? '' : await vscode.window.showInputBox({
            title, value: before?.text, ignoreFocusOut: true, prompt: v.bind ? 'Sent as a value' : 'Put into the statement as text',
        });
        if (text === undefined) return undefined;
        values[v.key] = { type, text };
        last.set(v.key, values[v.key]);
    }
    return values;
}
