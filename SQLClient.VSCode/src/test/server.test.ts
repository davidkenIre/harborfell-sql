// The real SQLClient.Server.exe over its real pipes, on SQLite. HARBORFELL_SERVER names the exe;
// without one built the tests skip, as the C++ tests do without a server.

import { strict as assert } from 'assert';
import { existsSync, mkdtempSync, rmSync } from 'fs';
import { tmpdir } from 'os';
import { join } from 'path';
import { test } from 'node:test';
import { Opened, RunEvent, RunReply } from '../protocol';
import { Result, Run, RunStore, toCsv, toJson } from '../runs';
import { ServerClient } from '../server';

const exe = process.env.HARBORFELL_SERVER ?? join(__dirname, '..', '..', 'bin', 'SQLClient.Server.exe');
const skip = existsSync(exe) ? false : `no server at ${exe}`;

function start() {
    const finished = new Map<string, (r: Run) => void>();
    const exits: string[] = [];
    const store = new RunStore(run => { if (!run.running) finished.get(run.key)?.(run); });
    const server = new ServerClient(exe, e => store.apply(e), why => exits.push(why));
    const run = async (session: string, text: string): Promise<Run> => {
        const r = await server.request<RunReply>('run', { session, text });
        const key = RunStore.key(session, r.run!);
        return new Promise(resolve => {
            finished.set(key, resolve);
            const now = store.begin(session, r.run!, 't', false, r.statements!);
            if (!now.running) resolve(now);
        });
    };
    return { server, run, exits };
}

const profile = (file: string) => ({ name: 't', engine: 'sqlite', file, createIfMissing: true });

test('runs a script and collects its results', { skip }, async () => {
    const { server, run } = start();
    try {
        const { session } = await server.request<Opened>('connection/open', { profile: profile(':memory:') });
        const r = await run(session, "create table t(a, b); insert into t values (1, 'caf\u00e9 \u{1F600}'), (2, null); select * from t; select nope;");
        assert.equal(r.results.length, 1);
        assert.deepEqual(r.results[0].rows, [['1', 'caf\u00e9 \u{1F600}'], ['2', null]]);
        assert.deepEqual(r.messages.map(m => m.kind), ['ok', 'ok', 'ok', 'error']);
        assert.match(r.messages[1].text, /^2 rows affected/);
    } finally { server.stop(); }
});

test('a large result arrives whole and in order', { skip }, async () => {
    const { server, run } = start();
    try {
        const { session } = await server.request<Opened>('connection/open', { profile: profile(':memory:') });
        const r = await run(session, "with recursive n(i) as (select 1 union all select i + 1 from n where i < 9000) select i, '\u20ac' || i from n");
        assert.equal(r.results[0].rows.length, 9000);
        r.results[0].rows.forEach((row, i) => assert.deepEqual(row, [String(i + 1), `\u20ac${i + 1}`]));
    } finally { server.stop(); }
});

test('errors reject, and the server carries on', { skip }, async () => {
    const { server } = start();
    try {
        await assert.rejects(server.request('connection/open', { profile: profile('Z:\\no\\such\\x.db') }));
        await assert.rejects(server.request('run', { session: '1', text: 'select 1' }), /closed/);
        assert.ok((await server.request<{ keywords: string[] }>('language/keywords')).keywords.includes('SELECT'));
    } finally { server.stop(); }
});

test('stopping rolls back and lets go of the file', { skip }, async () => {
    const dir = mkdtempSync(join(tmpdir(), 'harborfell-'));
    try {
        const file = join(dir, 'a.db');
        const first = start();
        const a = await first.server.request<Opened>('connection/open', { profile: profile(file) });
        await first.run(a.session, 'create table t(a)');
        await first.server.request('commit', { session: a.session });
        await first.run(a.session, 'insert into t values (1)');
        first.server.stop();
        assert.deepEqual(first.exits, []);  // asked for, so not reported as a crash

        const second = start();
        const b = await second.server.request<Opened>('connection/open', { profile: profile(file) });
        const r = await second.run(b.session, 'select count(*) from t');
        assert.deepEqual(r.results[0].rows, [['0']]);
        second.server.stop();
        await new Promise(r => setTimeout(r, 1000));
    } finally { rmSync(dir, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); }
});

test('a missing exe is reported, not thrown past', async () => {
    const exits: string[] = [];
    const server = new ServerClient(join(tmpdir(), 'no-such-server.exe'), () => {}, why => exits.push(why));
    await assert.rejects(server.request('initialize'), /could not start/);
    assert.equal(exits.length, 1);
});

test('events that beat the reply are kept', () => {
    const store = new RunStore(() => {});
    const e = (x: object) => ({ session: '1', run: 5, statement: 0, ...x }) as RunEvent;
    store.apply(e({ event: 'resultStarted', columns: [{ name: 'a', type: '', numeric: false }] }));
    store.apply(e({ event: 'rows', rows: [['x']] }));
    const run = store.begin('1', 5, 't', false, ['select']);
    assert.deepEqual(run.results[0].rows, [['x']]);
});

test('exports', () => {
    const r: Result = {
        statement: 0, limited: false, done: true,
        columns: ['a', 'a'].map(name => ({ name, type: '', numeric: false })),
        rows: [['say "hi", all', null], ['', '12345678901234567890']],
    };
    assert.equal(toCsv(r), 'a,a\r\n"say ""hi"", all",\r\n"",12345678901234567890\r\n');
    assert.deepEqual(JSON.parse(toJson(r)), [{ a: 'say "hi", all', a_2: null }, { a: '', a_2: '12345678901234567890' }]);
});
