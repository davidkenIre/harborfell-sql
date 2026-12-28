// The extension in a real VS Code, on SQLite: see launch.ts.

import { strict as assert } from 'assert';
import { join } from 'path';
import * as vscode from 'vscode';
import type { Connections, Profile } from '../connections';
import type { ResultsView } from '../results';
import type { Tree } from '../tree';

interface TestApi { connections: Connections; results: ResultsView; tree: Tree }

async function until(what: string, ready: () => boolean): Promise<void> {
    const end = Date.now() + 15_000;
    while (!ready()) {
        if (Date.now() > end) throw new Error(`Timed out waiting for ${what}`);
        await new Promise(r => setTimeout(r, 25));
    }
}

export async function run(): Promise<void> {
    const steps: [string, () => Promise<void>][] = [];
    const step = (name: string, f: () => Promise<void>) => steps.push([name, f]);

    const extension = vscode.extensions.all.find(e => e.packageJSON.name === 'harborfell-sql');
    assert.ok(extension, 'the extension is installed');
    const { connections, results, tree } = await extension.activate() as TestApi;
    const id = 'test-1';
    const profile: Profile = {
        id, name: 'Test', engine: 'sqlite', environment: 'test', host: '', port: 0, user: '', schema: '', ssl: 'preferred', service: '',
        file: join(process.env.HARBORFELL_TEST_DIR!, 'test.db'), createIfMissing: true, savePassword: true,
    };
    const live = () => connections.live(id)!;
    const latest = () => results.store.list()[0];
    const open = async (content: string) => {
        const document = await vscode.workspace.openTextDocument({ language: 'sql', content });
        connections.bind(document, id);
        return vscode.window.showTextDocument(document);
    };
    const runAll = async (command: string) => {
        const before = latest()?.key;
        await vscode.commands.executeCommand(command);
        await until('the run', () => latest() !== undefined && latest().key !== before && !latest().running);
        return latest();
    };

    step('every command in package.json exists', async () => {
        const have = new Set(await vscode.commands.getCommands(true));
        for (const c of extension.packageJSON.contributes.commands) assert.ok(have.has(c.command), c.command);
    });
    step('a saved connection keeps its password out of the settings', async () => {
        await connections.save({ ...profile, password: 'leak' } as Profile, 'secret');
        assert.ok(!JSON.stringify(connections.profiles()).match(/leak|secret/));
        assert.equal((await connections.withSecrets(profile))!.password, 'secret');
    });
    step('runs a script and offers to commit', async () => {
        await connections.connect(id);
        await open("create table people(id integer primary key, \"full name\" text);\ninsert into people values (1, 'Ada');\nselect * from people;");
        const r = await runAll('harborfell.runScript');
        assert.deepEqual(r.messages.filter(m => m.kind === 'error'), []);
        assert.deepEqual(r.results[0].rows, [['1', 'Ada']]);
        assert.equal(live().pending, 'changes');
        await vscode.commands.executeCommand('harborfell.commit');
        assert.equal(live().pending, undefined);
    });
    step('runs only the statement at the caret', async () => {
        const editor = await open('select 1;\nselect 2;');
        editor.selection = new vscode.Selection(1, 3, 1, 3);
        assert.deepEqual((await runAll('harborfell.runStatement')).statements, ['select 2']);
    });
    step('the tree lists the new table and its columns', async () => {
        const [connection] = await tree.getChildren();
        const groups = await tree.getChildren(connection);
        assert.equal(tree.getTreeItem(groups[0]).label, 'Tables');
        const [table] = await tree.getChildren(groups[0]);
        assert.deepEqual((await tree.getChildren(table)).map(c => tree.getTreeItem(c).label), ['id', 'full name']);
        await vscode.commands.executeCommand('harborfell.showDdl', table);
        assert.match(vscode.window.activeTextEditor!.document.getText(), /CREATE TABLE people/);
        const before = latest().key;
        await vscode.commands.executeCommand('harborfell.topRows', table);
        await until('the top rows', () => latest().key !== before && !latest().running);
        assert.equal(latest().results[0].rows.length, 1);
    });
    step('completes columns and quotes what needs it', async () => {
        const { document } = await open('select p. from people p');
        const list = await vscode.commands.executeCommand<vscode.CompletionList>('vscode.executeCompletionItemProvider', document.uri, new vscode.Position(0, 9));
        const item = list.items.find(i => i.label === 'full name');
        assert.equal(item?.insertText, '"full name"');
        assert.ok(list.items.some(i => i.label === 'id'));
    });
    step('formats', async () => {
        const { document } = await open('select a,b from people where id=1');
        const edits = await vscode.commands.executeCommand<vscode.TextEdit[]>('vscode.executeFormatDocumentProvider', document.uri, { tabSize: 4, insertSpaces: true });
        assert.match(edits.map(e => e.newText).join(''), /^SELECT/);
    });
    step('disconnects', async () => {
        assert.ok(await connections.disconnect(id));
        assert.equal(connections.live(id), undefined);
        await connections.remove(id);
    });

    // Written out by hand: the log is the only thing to go by when this fails on another machine.
    for (const [name, f] of steps) {
        try {
            await f();
            console.log(`  pass  ${name}`);
        } catch (e) {
            console.log(`  FAIL  ${name}\n${(e as Error).stack}`);
            throw e;
        }
    }
}
