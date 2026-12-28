// The SQL Results panel: shows a run's results and messages, and exports a result.

import * as vscode from 'vscode';
import { RunEvent } from './protocol';
import { cellText, hasCutValues, Result, Run, RunStore, toCsv, toJson } from './runs';
import { page, webviewOptions } from './webview';

export const RESULTS_BODY = `<div id="bar"><select id="runs" aria-label="Runs"></select><div id="tabs" role="tablist"></div><span id="note"></span></div>
<div id="grid" tabindex="0" role="grid"><div id="space"></div><div id="head"></div><div id="cells"></div></div>
<div id="messages" tabindex="0"></div>
<div id="empty">Run a SQL statement to see its results here.</div>`;

type FromView =
    | { type: 'ready' }
    | { type: 'run'; key: string }
    | { type: 'tab'; index: number }
    | { type: 'copy'; text: string }
    | { type: 'open'; row: number; column: number };

export class ResultsView implements vscode.WebviewViewProvider {
    private view: vscode.WebviewView | undefined;
    private ready = false;
    private shown: string | undefined;  // the run's key
    private tab = -1;                   // the result shown; -1: messages
    readonly store = new RunStore((run, event) => this.update(run, event));

    constructor(private readonly extension: vscode.Uri) {}

    resolveWebviewView(view: vscode.WebviewView): void {
        this.view = view;
        this.ready = false;
        view.webview.options = webviewOptions(this.extension);
        view.webview.onDidReceiveMessage((m: FromView) => void this.receive(m));
        view.onDidDispose(() => { if (this.view === view) this.view = undefined; });
        view.webview.html = page(view.webview, this.extension, 'results', RESULTS_BODY);
    }

    /** Brings the panel up without taking the caret out of the editor. */
    reveal(): void {
        if (this.view) this.view.show(true);
        else void vscode.commands.executeCommand('harborfell.results.focus', { preserveFocus: true });
    }

    show(run: Run): void {
        this.shown = run.key;
        const failed = !run.running && run.messages.some(m => m.kind === 'error');
        this.tab = run.results.length && !failed ? 0 : -1;
        this.sendAll();
        this.reveal();
    }

    private update(run: Run, event?: RunEvent): void {
        if (run.key !== this.shown) return;
        // The first result comes to the front by itself, unless the user is already elsewhere.
        if (event?.event === 'resultStarted' && run.results.length === 1) this.tab = 0;
        if (event?.event === 'rows') {
            this.post({ type: 'rows', index: run.results.length - 1, rows: event.rows });
            return;
        }
        if (event?.event === 'runFinished' && run.messages.some(m => m.kind === 'error')) this.tab = -1;
        const { results, ...rest } = run;
        // Without the rows: those have gone already, batch by batch.
        this.post({ type: 'state', run: { ...rest, results: results.map(({ rows, ...r }) => ({ ...r, count: rows.length })) }, tab: this.tab, runs: this.titles() });
    }

    private sendAll(): void {
        const run = this.shown === undefined ? undefined : this.store.get(this.shown);
        if (run) this.post({ type: 'all', run, tab: this.tab, runs: this.titles() });
    }

    private titles() {
        return this.store.list().map(r => ({ key: r.key, title: `${r.title}: ${(r.statements[0] ?? '').replace(/\s+/g, ' ').slice(0, 60)}` }));
    }

    private post(message: object): void {
        if (this.ready) void this.view?.webview.postMessage(message);
    }

    private async receive(m: FromView): Promise<void> {
        switch (m.type) {
            case 'ready':
                this.ready = true;
                this.sendAll();
                break;
            case 'run': {
                const run = this.store.get(m.key);
                if (run) this.show(run);
                break;
            }
            case 'tab': this.tab = m.index; break;
            case 'copy': await vscode.env.clipboard.writeText(m.text); break;
            case 'open': {
                const cell = this.current()?.rows[m.row]?.[m.column];
                if (cell === undefined || cell === null) break;
                if (typeof cell === 'object') void vscode.window.showInformationMessage('Only the start of this value was fetched, so that is what is shown.');
                const content = cellText(cell);
                const language = /^\s*[[{]/.test(content) ? 'json' : /^\s*</.test(content) ? 'xml' : 'plaintext';
                await vscode.window.showTextDocument(await vscode.workspace.openTextDocument({ content, language }));
                break;
            }
        }
    }

    private current(): Result | undefined {
        return this.shown === undefined ? undefined : this.store.get(this.shown)?.results[this.tab];
    }

    async export(): Promise<void> {
        const result = this.current();
        if (!result) {
            void vscode.window.showInformationMessage('There is no result to export. Select a result\u2019s tab first.');
            return;
        }
        if (!result.done) {
            void vscode.window.showInformationMessage('This result is still being fetched.');
            return;
        }
        // Said before the file is written, so a partial export is a choice.
        const partial = [
            result.limited ? 'Fetching stopped at the limit, so the file will hold only the rows shown.' : '',
            hasCutValues(result) ? 'Some large values were fetched only in part.' : '',
        ].filter(Boolean).join(' ');
        if (partial && await vscode.window.showWarningMessage('Export an incomplete result?', { modal: true, detail: partial }, 'Export') !== 'Export') return;
        const uri = await vscode.window.showSaveDialog({ filters: { CSV: ['csv'], JSON: ['json'] }, title: 'Export Result' });
        if (!uri) return;
        const text = uri.path.toLowerCase().endsWith('.json') ? toJson(result) : toCsv(result);
        await vscode.workspace.fs.writeFile(uri, Buffer.from(text, 'utf8'));
        void vscode.window.showInformationMessage(`Exported ${result.rows.length.toLocaleString('en')} rows.`);
    }
}
