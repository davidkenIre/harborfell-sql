// Runs suite.ts inside a real VS Code: the installed one, with a throwaway profile, so neither
// the user's settings nor their extensions are touched. Not @vscode/test-electron: that
// downloads a VS Code of its own on every clean machine, for the same result.

import { spawn } from 'child_process';
import { existsSync, mkdtempSync, rmSync } from 'fs';
import { tmpdir } from 'os';
import { join } from 'path';

const code = process.env.VSCODE_EXE ?? join(process.env.LOCALAPPDATA ?? '', 'Programs', 'Microsoft VS Code', 'Code.exe');
if (!existsSync(code)) {
    console.log(`skip: no VS Code at ${code} (set VSCODE_EXE)`);
    process.exit(0);
}
const dir = mkdtempSync(join(tmpdir(), 'harborfell-vscode-'));
const env: NodeJS.ProcessEnv = { ...process.env, HARBORFELL_TEST_DIR: dir };
// Set when this is itself run from inside VS Code, and would make Code.exe act as plain Node.
for (const k of Object.keys(env)) if (k.startsWith('ELECTRON_') || k.startsWith('VSCODE_')) delete env[k];

const child = spawn(code, [
    `--extensionDevelopmentPath=${join(__dirname, '..', '..')}`,
    `--extensionTestsPath=${join(__dirname, 'suite.js')}`,
    `--user-data-dir=${join(dir, 'user')}`, `--extensions-dir=${join(dir, 'extensions')}`,
    '--disable-workspace-trust', '--skip-welcome', '--skip-release-notes', '--disable-updates', '--disable-gpu',
], { env, stdio: 'inherit' });
const timer = setTimeout(() => { console.error('Timed out.'); child.kill(); }, 90_000);
child.on('exit', status => {
    clearTimeout(timer);
    try {
        rmSync(dir, { recursive: true, force: true, maxRetries: 10, retryDelay: 300 });
    } catch {
        console.warn(`Could not remove ${dir}`);  // a file still held: not a failed test
    }
    process.exit(status ?? 1);
});
