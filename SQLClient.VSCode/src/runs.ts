// What a run has produced so far, built from the server's events. Kept here rather than only in
// the results view, which VS Code may not have created yet when the first rows arrive. No
// 'vscode' import: tested in plain Node.

import { Cell, Column, RunEvent } from './protocol';

export interface Result { statement: number; columns: Column[]; rows: Cell[][]; limited: boolean; done: boolean }
export interface Message { kind: 'ok' | 'error' | 'output'; text: string; statement: number }

export interface Run {
    key: string;
    title: string;  // the connection's name
    production: boolean;
    statements: string[];
    results: Result[];
    messages: Message[];
    running: boolean;
    cancelled: boolean;
}

const KEEP = 8;  // finished runs kept for the view's list

export class RunStore {
    private readonly runs = new Map<string, Run>();
    // Events of a run whose reply is still being handled. The reply always comes first on the
    // wire, but both can be in one chunk, and the code awaiting the reply only continues after
    // the whole chunk has been read.
    private readonly early = new Map<string, RunEvent[]>();

    constructor(private readonly changed: (run: Run, event?: RunEvent) => void) {}

    static key(session: string, run: number): string { return `${session}:${run}`; }

    list(): Run[] { return [...this.runs.values()].reverse(); }
    get(key: string): Run | undefined { return this.runs.get(key); }

    begin(session: string, id: number, title: string, production: boolean, statements: string[]): Run {
        const key = RunStore.key(session, id);
        const run: Run = { key, title, production, statements, results: [], messages: [], running: true, cancelled: false };
        for (const [k, old] of this.runs) {
            if (this.runs.size < KEEP) break;
            if (!old.running) this.runs.delete(k);
        }
        this.runs.set(key, run);
        this.changed(run);
        const early = this.early.get(key) ?? [];
        this.early.delete(key);
        for (const e of early) this.apply(e);
        return run;
    }

    apply(e: RunEvent): void {
        const key = RunStore.key(e.session, e.run);
        const run = this.runs.get(key);
        if (!run) {
            const early = this.early.get(key);
            if (early) early.push(e);
            else this.early.set(key, [e]);
            return;
        }
        const statement = e.statement ?? 0;
        const last = run.results[run.results.length - 1];
        switch (e.event) {
            case 'resultStarted':
                run.results.push({ statement, columns: e.columns, rows: [], limited: false, done: false });
                break;
            case 'rows':
                // Not push(...rows): a large batch would overflow the argument list.
                for (const r of e.rows) last.rows.push(r);
                break;
            case 'resultFinished':
                last.done = true;
                last.limited = e.limited;
                break;
            case 'statementFinished': {
                for (const line of e.output ?? []) run.messages.push({ kind: 'output', text: line, statement });
                if (e.outputCut) run.messages.push({ kind: 'output', text: '(more output was dropped)', statement });
                run.messages.push({ kind: e.error ? 'error' : 'ok', text: describe(e, run), statement });
                break;
            }
            case 'runFinished':
                run.running = false;
                run.cancelled = e.cancelled;
                break;
        }
        this.changed(run, e);
    }

    /** The server went away: whatever was running never finishes. */
    abandon(why: string): void {
        this.early.clear();
        for (const run of this.runs.values()) {
            if (!run.running) continue;
            run.running = false;
            run.messages.push({ kind: 'error', text: why, statement: 0 });
            this.changed(run);
        }
    }
}

function describe(e: RunEvent & { event: 'statementFinished' }, run: Run): string {
    if (e.error) return e.message;
    const time = `${e.elapsed.toFixed(3)} s`;
    const mine = run.results.filter(r => r.statement === (e.statement ?? 0));
    if (mine.length) {
        const n = mine.reduce((sum, r) => sum + r.rows.length, 0);
        return `${plural(n, 'row')}${mine.some(r => r.limited) ? ' (stopped at the fetch limit)' : ''} in ${time}`;
    }
    const what = e.affected >= 0 ? `${plural(e.affected, 'row')} affected` : 'Done';
    return `${what} in ${time}${e.message ? ` (${e.message})` : ''}`;
}

export function plural(n: number, word: string): string {
    return `${n.toLocaleString('en')} ${word}${n === 1 ? '' : 's'}`;
}

export function cellText(c: Cell): string {
    return c === null ? '' : typeof c === 'string' ? c : c.text;
}

/** RFC 4180. NULL is an empty field and an empty string is "", so the two stay apart. */
export function toCsv(result: Result): string {
    const field = (c: Cell) => {
        if (c === null) return '';
        const s = cellText(c);
        return s === '' || /[",\r\n]|^\s|\s$/.test(s) ? `"${s.replace(/"/g, '""')}"` : s;
    };
    return [result.columns.map(c => field(c.name)), ...result.rows.map(r => r.map(field))].map(r => r.join(',') + '\r\n').join('');
}

/**
 * An array of objects. Values stay strings, numbers too: a NUMBER(38) or a BIGINT does not
 * survive JavaScript's doubles. Repeated column names get a number, or one would vanish.
 */
export function toJson(result: Result): string {
    const seen = new Map<string, number>();
    const names = result.columns.map(c => {
        const n = (seen.get(c.name) ?? 0) + 1;
        seen.set(c.name, n);
        return n === 1 ? c.name : `${c.name}_${n}`;
    });
    return JSON.stringify(result.rows.map(r => Object.fromEntries(r.map((c, i) => [names[i], c === null ? null : cellText(c)]))), null, 2) + '\n';
}

export function hasCutValues(result: Result): boolean {
    return result.rows.some(r => r.some(c => c !== null && typeof c === 'object'));
}
