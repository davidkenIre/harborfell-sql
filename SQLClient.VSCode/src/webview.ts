// What the results grid and the connection form share: a page that may run only its own script.

import { randomBytes } from 'crypto';
import * as vscode from 'vscode';

export function page(webview: vscode.Webview, extension: vscode.Uri, name: 'results' | 'form', body: string): string {
    const nonce = randomBytes(16).toString('hex');
    const file = (f: string) => webview.asWebviewUri(vscode.Uri.joinPath(extension, 'media', f)).toString();
    // style-src has no 'unsafe-inline': the grid places its cells through element.style, which
    // the policy does not cover, never through style attributes in markup.
    return `<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src ${webview.cspSource}; script-src 'nonce-${nonce}'">
<link rel="stylesheet" href="${file(`${name}.css`)}">
<title>Harborfell SQL</title>
</head>
<body>
${body}
<script nonce="${nonce}" src="${file(`${name}.js`)}"></script>
</body>
</html>`;
}

export function webviewOptions(extension: vscode.Uri): vscode.WebviewOptions {
    return { enableScripts: true, localResourceRoots: [vscode.Uri.joinPath(extension, 'media')] };
}
