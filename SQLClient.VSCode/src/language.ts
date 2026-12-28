// Completion and formatting. What fits at the caret, and how SQL is laid out, are worked out by
// the engine's own code (Core's Completion.cpp and Format.cpp), as in the desktop app; this
// supplies the names and turns the answers into VS Code's terms.

import * as vscode from 'vscode';
import { Connections, Live } from './connections';
import { Analysis, ColumnItem, DbObject, Engine, Insertable, MemberItem, ObjectItem, TableRef } from './protocol';

const Kind = vscode.CompletionItemKind;
const same = (a: string, b: string) => a.toLowerCase() === b.toLowerCase();

export class Completion implements vscode.CompletionItemProvider {
    private words: Promise<{ keywords: string[]; functions: string[] }> | undefined;

    constructor(private readonly connections: Connections) {}

    async provideCompletionItems(document: vscode.TextDocument, position: vscode.Position, token: vscode.CancellationToken): Promise<vscode.CompletionItem[]> {
        // Only a connected file: completion must never be what opens a connection.
        const live = this.connections.live(this.connections.idFor(document));
        if (!live) return [];
        const server = this.connections.server;
        const at = await server.request<Analysis>('language/analyze', {
            engine: live.profile.engine, text: document.getText(), caret: document.offsetAt(position),
        });
        if (at.kind === 'none' || token.isCancellationRequested) return [];

        const range = new vscode.Range(document.positionAt(at.wordBegin), position);
        const lower = /[a-z]/.test(at.prefix) && !/[A-Z]/.test(at.prefix);
        const items: vscode.CompletionItem[] = [];
        // order: what the statement is about first, then the schema, then the language.
        const add = (name: string, kind: vscode.CompletionItemKind, detail: string, order: number, text: Insertable) => {
            const item = new vscode.CompletionItem(name, kind);
            item.detail = detail;
            item.insertText = (lower ? text.insertLower : undefined) ?? text.insert ?? name;
            item.range = range;
            item.sortText = `${order}${name.toLowerCase()}`;
            items.push(item);
        };
        const addColumns = (columns: ColumnItem[], from: string) => { for (const c of columns) add(c.name, Kind.Field, from ? `${c.type} \u00b7 ${from}` : c.type, 0, c); };
        const addMembers = (members: MemberItem[]) => { for (const m of members) add(m.name, Kind.Method, m.detail, 0, m); };
        const addObjects = (objects: ObjectItem[]) => {
            for (const o of objects) if (o.type !== 'trigger' && o.type !== 'index') add(o.name, objectKind(o), o.type, 1, o);
        };
        const inside = async (o: DbObject) => o.type === 'package' || o.type === 'type' ? addMembers(await live.members(o)) : addColumns(await live.columns(o), '');

        try {
            switch (at.kind) {
                case 'object':
                    addObjects(await live.objects(live.schema));
                    for (const s of await live.schemas()) add(s, Kind.Module, 'schema', 2, {});
                    break;
                case 'member': {
                    if (at.outer) {
                        const o = await find(live, at.outer, at.qualifier);
                        if (o) await inside(o);
                        break;
                    }
                    const table = at.resolved && await findTable(live, at.resolved);
                    if (table) { await inside(table); break; }
                    const schema = (await live.schemas()).find(s => same(s, at.qualifier));
                    if (schema !== undefined) { addObjects(await live.objects(schema)); break; }
                    const o = await find(live, live.schema, at.qualifier);
                    if (o) await inside(o);
                    break;
                }
                case 'column':
                    for (const t of at.tables) {
                        const o = await findTable(live, t);
                        if (o) addColumns(await live.columns(o), t.alias || t.name);
                    }
                    break;
            }
        } catch {
            // The catalogue could not be read. The keywords below still help, and the tree is
            // where the error shows; one per keystroke would not be read by anyone.
        }
        if (at.kind === 'column' || at.kind === 'keyword') {
            const { keywords, functions } = await (this.words ??= server.request<{ keywords: string[]; functions: string[] }>('language/keywords'));
            const cased = (w: string) => ({ insert: lower ? w.toLowerCase() : w });
            for (const w of keywords) add(w, Kind.Keyword, 'keyword', 3, cased(w));
            for (const w of functions) add(w, Kind.Function, 'function', 4, cased(w));
        }
        return items;
    }
}

function objectKind(o: DbObject): vscode.CompletionItemKind {
    switch (o.type) {
        case 'table': return Kind.Struct;
        case 'view': return Kind.Interface;
        case 'procedure': case 'function': return Kind.Function;
        case 'package': return Kind.Module;
        default: return Kind.Value;
    }
}

const findTable = (live: Live, t: TableRef) => find(live, t.schema || live.schema, t.name);

async function find(live: Live, schema: string, name: string): Promise<ObjectItem | undefined> {
    const real = (await live.schemas()).find(s => same(s, schema));
    if (real === undefined) return undefined;
    const named = (await live.objects(real)).filter(o => same(o.name, name));
    // A table or view first: a package can share a table's name on Oracle.
    return named.find(o => o.type === 'table' || o.type === 'view') ?? named[0];
}

export class Formatter implements vscode.DocumentFormattingEditProvider, vscode.DocumentRangeFormattingEditProvider {
    constructor(private readonly connections: Connections) {}

    provideDocumentFormattingEdits(document: vscode.TextDocument, options: vscode.FormattingOptions): Promise<vscode.TextEdit[]> {
        return this.format(document, new vscode.Range(0, 0, document.lineCount, 0), options);
    }
    provideDocumentRangeFormattingEdits(document: vscode.TextDocument, range: vscode.Range, options: vscode.FormattingOptions): Promise<vscode.TextEdit[]> {
        return this.format(document, range, options);
    }

    private async format(document: vscode.TextDocument, range: vscode.Range, options: vscode.FormattingOptions): Promise<vscode.TextEdit[]> {
        range = document.validateRange(range);
        const config = vscode.workspace.getConfiguration('harborfell', document);
        const id = this.connections.idFor(document);
        const engine = (id !== undefined ? this.connections.profile(id)?.engine : undefined) ?? config.get<Engine>('defaultEngine', 'mysql');
        const text = document.getText(range);
        const done = await this.connections.server.request<{ text: string; ok: boolean }>('language/format', {
            engine, text, indent: options.tabSize, keywords: config.get('format.keywordCase', 'upper'), commaFirst: config.get('format.commaFirst', false),
        });
        // Not ok: the formatter's own check found it would have changed the meaning, and gave the
        // text back as it was.
        return !done.ok || done.text === text ? [] : [vscode.TextEdit.replace(range, done.text)];
    }
}
