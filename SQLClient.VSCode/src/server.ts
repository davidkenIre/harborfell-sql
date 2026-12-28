// The engine process: starts SQLClient.Server.exe, sends requests and hands out its events.
// No 'vscode' import, so the tests can drive the real exe from plain Node.

import { ChildProcessWithoutNullStreams, spawn } from 'child_process';
import { StringDecoder } from 'string_decoder';
import { PROTOCOL, RunEvent } from './protocol';

interface Waiting { resolve(value: unknown): void; reject(error: Error): void }

export class ServerClient {
    private child: ChildProcessWithoutNullStreams | undefined;
    private starting: Promise<void> | undefined;
    private readonly waiting = new Map<number, Waiting>();
    private next = 1;

    /**
     * onExit: the process went without being asked to. Every connection it held is gone, and
     * the database has rolled back what was not committed.
     */
    constructor(
        private readonly exe: string,
        private readonly onRunEvent: (event: RunEvent) => void,
        private readonly onExit: (why: string) => void) {}

    async request<T>(method: string, params: object = {}): Promise<T> {
        await this.start();
        return this.send<T>(method, params);
    }

    /** Closing stdin is what ends the server; it closes its connections first. */
    stop(): void {
        const child = this.child;
        this.child = undefined;
        this.starting = undefined;
        this.failAll('The SQL engine was stopped.');
        child?.stdin.end();
    }

    private start(): Promise<void> {
        return this.starting ??= this.launch().catch(error => {
            this.starting = undefined;  // the next request tries again
            throw error;
        });
    }

    private async launch(): Promise<void> {
        const child = spawn(this.exe, [], { windowsHide: true });
        this.child = child;
        const gone = (why: string) => {
            if (this.child !== child) return;  // stopped on purpose, or already reported
            this.child = undefined;
            this.starting = undefined;
            this.failAll(why);
            this.onExit(why);
        };
        child.on('error', e => gone(`The SQL engine could not start: ${e.message}`));
        child.on('exit', code => gone(`The SQL engine stopped unexpectedly (exit code ${code}).`));
        child.stdin.on('error', () => { /* it has gone: 'exit' says so */ });
        // A chunk can end inside a character; the decoder keeps the half for the next one.
        const decoder = new StringDecoder('utf8');
        let parts: string[] = [];
        child.stdout.on('data', (chunk: Buffer) => {
            const lines = decoder.write(chunk).split('\n');
            parts.push(lines[0]);
            for (let i = 1; i < lines.length; i++) {
                const line = parts.join('');
                parts = [lines[i]];
                if (line) this.receive(line);
            }
        });
        const { protocol } = await this.send<{ protocol: number }>('initialize', {});
        if (protocol !== PROTOCOL) {
            this.stop();
            throw new Error('This extension and its SQL engine are different versions. Reinstall the extension.');
        }
    }

    private send<T>(method: string, params: object): Promise<T> {
        return new Promise<T>((resolve, reject) => {
            const child = this.child;
            if (!child) return reject(new Error('The SQL engine is not running.'));
            const id = this.next++;
            this.waiting.set(id, { resolve: resolve as (v: unknown) => void, reject });
            child.stdin.write(JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n');
        });
    }

    private receive(line: string): void {
        const m = JSON.parse(line) as { id?: number; result?: unknown; error?: { message: string }; method?: string; params?: unknown };
        if (m.method === 'run/event') {
            this.onRunEvent(m.params as RunEvent);
            return;
        }
        const w = m.id === undefined ? undefined : this.waiting.get(m.id);
        if (!w) return;
        this.waiting.delete(m.id!);
        if (m.error) w.reject(new Error(m.error.message));
        else w.resolve(m.result);
    }

    private failAll(why: string): void {
        const all = [...this.waiting.values()];
        this.waiting.clear();
        for (const w of all) w.reject(new Error(why));
    }
}
