// The Connections view: saved connections, and under an open one its schemas and objects.

import * as vscode from 'vscode';
import { Connections, describe, ENGINE_NAMES, Live, Profile } from './connections';
import { ObjectItem, ObjectType } from './protocol';

export type Node =
    | { kind: 'connection'; profile: Profile }
    | { kind: 'schema'; live: Live; schema: string }
    | { kind: 'group'; live: Live; type: ObjectType; objects: ObjectItem[] }
    | { kind: 'object'; live: Live; object: ObjectItem }
    | { kind: 'leaf'; label: string; description: string; tooltip?: string; icon: string };

const GROUPS: [ObjectType, string, string][] = [
    ['table', 'Tables', 'table'], ['view', 'Views', 'eye'], ['procedure', 'Procedures', 'symbol-method'],
    ['function', 'Functions', 'symbol-function'], ['package', 'Packages', 'package'], ['type', 'Types', 'symbol-class'],
    ['trigger', 'Triggers', 'zap'], ['sequence', 'Sequences', 'symbol-numeric'], ['index', 'Indexes', 'list-tree'], ['event', 'Events', 'calendar'],
];
const ICONS = Object.fromEntries(GROUPS.map(([t, , icon]) => [t, icon])) as Record<ObjectType, string>;

// The desktop app's colours for the same three, as near as a theme has them.
const COLOURS = { none: undefined, development: 'charts.green', test: 'charts.blue', production: 'charts.red' } as const;

export class Tree implements vscode.TreeDataProvider<Node> {
    private readonly changed = new vscode.EventEmitter<Node | undefined>();
    readonly onDidChangeTreeData = this.changed.event;

    constructor(private readonly connections: Connections) {}
    refresh(): void { this.changed.fire(undefined); }

    getTreeItem(n: Node): vscode.TreeItem {
        const { Collapsed, None } = vscode.TreeItemCollapsibleState;
        switch (n.kind) {
            case 'connection': {
                const live = this.connections.live(n.profile.id);
                const item = new vscode.TreeItem(n.profile.name, live ? vscode.TreeItemCollapsibleState.Expanded : None);
                // A different id open and closed: VS Code keeps an item's folding by id, and one
                // first seen closed would never open by itself.
                item.id = `${n.profile.id}:${live?.session ?? ''}`;
                const colour = COLOURS[n.profile.environment];
                item.iconPath = new vscode.ThemeIcon(live ? 'database' : 'circle-outline', colour && new vscode.ThemeColor(colour));
                item.contextValue = !live ? 'connection.closed' : n.profile.engine === 'sqlserver' ? 'connection.open.databases' : 'connection.open';
                item.description = live?.database || (n.profile.environment === 'production' ? 'Production' : ENGINE_NAMES[n.profile.engine]);
                item.tooltip = [n.profile.name, `${ENGINE_NAMES[n.profile.engine]} \u00b7 ${describe(n.profile)}`, live?.opened.version].filter(Boolean).join('\n');
                if (!live) item.command = { command: 'harborfell.connect', title: 'Connect', arguments: [n] };
                return item;
            }
            case 'schema': {
                const item = new vscode.TreeItem(n.schema, Collapsed);
                item.iconPath = new vscode.ThemeIcon('symbol-namespace');
                if (n.schema === n.live.schema) item.description = 'current';
                return item;
            }
            case 'group': {
                const [, label, icon] = GROUPS.find(g => g[0] === n.type)!;
                const item = new vscode.TreeItem(label, Collapsed);
                item.iconPath = new vscode.ThemeIcon(icon);
                item.description = String(n.objects.length);
                return item;
            }
            case 'object': {
                const { type, name, detail } = n.object;
                const item = new vscode.TreeItem(name, ['table', 'view', 'package', 'type'].includes(type) ? Collapsed : None);
                item.iconPath = new vscode.ThemeIcon(ICONS[type]);
                item.contextValue = `object.${type}`;
                item.description = detail;
                if (item.collapsibleState === None) item.command = { command: 'harborfell.showDdl', title: 'Open Definition', arguments: [n] };
                return item;
            }
            case 'leaf': {
                const item = new vscode.TreeItem(n.label, None);
                item.iconPath = new vscode.ThemeIcon(n.icon);
                item.description = n.description;
                item.tooltip = n.tooltip;
                return item;
            }
        }
    }

    async getChildren(n?: Node): Promise<Node[]> {
        if (!n) return this.connections.profiles().map(profile => ({ kind: 'connection', profile }));
        try {
            return await this.children(n);
        } catch (e) {
            // In the tree, where it was asked for, rather than a pop-up for every node.
            return [{ kind: 'leaf', label: (e as Error).message, description: '', tooltip: (e as Error).message, icon: 'error' }];
        }
    }

    private async children(n: Node): Promise<Node[]> {
        switch (n.kind) {
            case 'connection': {
                const live = this.connections.live(n.profile.id);
                if (!live) return [];
                const schemas = await live.schemas();
                if (schemas.length === 1) return this.groups(live, schemas[0]);  // SQLite: no level for "main"
                const current = schemas.filter(s => s === live.schema);
                return [...current, ...schemas.filter(s => s !== live.schema)].map(schema => ({ kind: 'schema', live, schema }));
            }
            case 'schema': return this.groups(n.live, n.schema);
            case 'group': return n.objects.map(object => ({ kind: 'object', live: n.live, object }));
            case 'object':
                if (n.object.type === 'package' || n.object.type === 'type')
                    return (await n.live.members(n.object)).map(m => ({ kind: 'leaf', label: m.name, description: m.detail, icon: 'symbol-method' }));
                return (await n.live.columns(n.object)).map(c => ({
                    kind: 'leaf', label: c.name, description: c.type + (c.nullable ? '' : ' not null'), tooltip: c.comment, icon: c.key ? 'key' : 'symbol-field',
                }));
            case 'leaf': return [];
        }
    }

    private async groups(live: Live, schema: string): Promise<Node[]> {
        const objects = await live.objects(schema);
        return GROUPS.map(([type]): Node => ({ kind: 'group', live, type, objects: objects.filter(o => o.type === type) }))
            .filter(g => g.kind === 'group' && g.objects.length > 0);
    }
}
