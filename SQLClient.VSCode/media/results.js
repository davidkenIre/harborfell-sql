// The results grid. Only the cells on screen exist: a result can be a million rows, and even a
// few thousand as real table rows make scrolling stutter. Values are set with textContent,
// never as markup: they come from a database.
(() => {
  'use strict';
  const vscode = acquireVsCodeApi();
  const $ = id => document.getElementById(id);
  const grid = $('grid'), space = $('space'), head = $('head'), cells = $('cells'), messages = $('messages');
  const ROW = 22, HEAD = 26, MIN = 40, MAX = 420;
  // Browsers stop laying out boxes somewhere past 30 million pixels. Above this the scroll bar
  // is scaled: it still reaches every row, in larger steps.
  const TALLEST = 15000000;

  let run, tab = -1, runs = [];
  // Of the result shown
  let widths = [], lefts = [], numberWidth = 0;
  let sel;  // { row, column, toRow, toColumn }
  let queued = false;
  const looks = new Map();  // result index -> { widths, sel, top, left }, kept while the run is shown

  const result = () => run && run.results[tab];
  const el = (cls, text) => { const e = document.createElement('div'); e.className = cls; if (text !== undefined) e.textContent = text; return e; };
  const plural = (n, w) => `${n.toLocaleString('en')} ${w}${n === 1 ? '' : 's'}`;
  const textOf = c => c === null ? 'NULL' : typeof c === 'object' ? `${c.text}\u2026` : c;

  // --- Layout ------------------------------------------------------------------------------

  const ruler = document.createElement('canvas').getContext('2d');
  function measure(r) {
    ruler.font = getComputedStyle(grid).font;
    // Both ends: a sorted or numbered column is at its widest in the last rows, and a number with
    // its end cut off reads as a different number.
    const sample = [...r.rows.slice(0, 100), ...r.rows.slice(100).slice(-100)];
    return r.columns.map((c, i) => {
      let w = ruler.measureText(c.name).width + 8;
      // Long values only need to be known to be long.
      for (const row of sample) w = Math.max(w, ruler.measureText(textOf(row[i]).slice(0, 80)).width);
      return Math.round(Math.min(MAX, Math.max(MIN, w + 18)));
    });
  }

  function place() {
    lefts = [];
    let x = numberWidth;
    for (const w of widths) { lefts.push(x); x += w; }
    lefts.push(x);
    const r = result();
    space.style.width = `${x}px`;
    space.style.height = `${Math.min(TALLEST, HEAD + r.rows.length * ROW)}px`;
  }

  /** How far down the rows the view is, in real pixels, whatever the scroll bar's scale. */
  function rowScroll() {
    const real = HEAD + result().rows.length * ROW - grid.clientHeight;
    const shown = Math.min(TALLEST, HEAD + result().rows.length * ROW) - grid.clientHeight;
    return shown <= 0 ? 0 : real <= shown ? grid.scrollTop : grid.scrollTop / shown * real;
  }

  function draw() {
    queued = false;
    const r = result();
    if (!r) return;
    const top = rowScroll(), left = grid.scrollLeft, right = left + grid.clientWidth;
    const first = Math.max(0, Math.floor(top / ROW)), last = Math.min(r.rows.length, Math.ceil((top + grid.clientHeight - HEAD) / ROW) + 1);
    let from = 0;
    while (from < widths.length - 1 && lefts[from + 1] < left + numberWidth) from++;
    let to = from;
    while (to < widths.length && lefts[to] < right) to++;

    const header = document.createDocumentFragment();
    for (let c = from; c < to; c++) {
      const h = el(`h${r.columns[c].numeric ? ' num' : ''}`, r.columns[c].name);
      h.title = `${r.columns[c].name}${r.columns[c].type ? `\n${r.columns[c].type}` : ''}`;
      h.style.left = `${lefts[c] - left}px`;
      h.style.width = `${widths[c]}px`;
      h.dataset.column = c;
      const grip = el('grip');
      grip.dataset.grip = c;
      h.append(grip);
      header.append(h);
    }
    const corner = el('h n', '');
    corner.style.width = `${numberWidth}px`;
    header.append(corner);
    head.replaceChildren(header);

    const body = document.createDocumentFragment();
    const box = sel && range();
    for (let i = first; i < last; i++) {
      const y = i * ROW - top;
      for (let c = from; c < to; c++) {
        const v = r.rows[i][c];
        const selected = box && i >= box.r0 && i <= box.r1 && c >= box.c0 && c <= box.c1;
        const d = el(`c${r.columns[c].numeric ? ' num' : ''}${v === null ? ' null' : ''}${i % 2 ? ' odd' : ''}${selected ? ' sel' : ''}`,
          textOf(v).slice(0, 500));
        if (v !== null && typeof v === 'object') d.title = `Only the start was fetched: the whole value is ${v.size.toLocaleString('en')} bytes`;
        d.style.left = `${lefts[c] - left}px`;
        d.style.top = `${y}px`;
        d.style.width = `${widths[c]}px`;
        d.dataset.row = i;
        d.dataset.column = c;
        body.append(d);
      }
      const n = el('n', String(i + 1));
      n.style.top = `${y}px`;
      n.style.width = `${numberWidth}px`;
      n.dataset.row = i;
      body.append(n);
    }
    cells.replaceChildren(body);
    // The two layers stay put in the view while #space scrolls under them.
    for (const layer of [head, cells]) layer.style.width = `${grid.clientWidth}px`;
    cells.style.height = `${Math.max(0, grid.clientHeight - HEAD)}px`;
  }
  const redraw = () => { if (!queued) { queued = true; requestAnimationFrame(draw); } };

  function layOut() {
    const r = result();
    numberWidth = Math.max(36, String(r.rows.length).length * 8 + 16);
    place();
    redraw();
  }

  // --- What is shown -----------------------------------------------------------------------

  function keepLook() { if (result()) looks.set(tab, { widths, sel, top: grid.scrollTop, left: grid.scrollLeft }); }

  function select(index, tell) {
    keepLook();
    tab = index;
    if (tell) vscode.postMessage({ type: 'tab', index });
    render();
  }

  function render() {
    const r = result();
    $('empty').hidden = !!run;
    $('bar').hidden = !run;
    grid.hidden = !r;
    messages.hidden = !run || !!r;
    if (!run) return;
    renderBar();
    if (r) {
      const look = looks.get(tab);
      widths = look ? look.widths : measure(r);
      sel = look && look.sel;
      layOut();
      grid.scrollTop = look ? look.top : 0;
      grid.scrollLeft = look ? look.left : 0;
    } else renderMessages();
  }

  function renderBar() {
    document.body.classList.toggle('production', run.production);
    const list = $('runs');
    list.replaceChildren(...runs.map(r => { const o = document.createElement('option'); o.value = r.key; o.textContent = r.title; return o; }));
    list.value = run.key;
    const failed = run.messages.some(m => m.kind === 'error');
    const tabs = run.results.map((r, i) => [i, `Result ${i + 1}`]);
    tabs.push([-1, failed ? 'Messages (error)' : 'Messages']);
    $('tabs').replaceChildren(...tabs.map(([i, label]) => {
      const b = document.createElement('button');
      b.textContent = label;
      b.setAttribute('role', 'tab');
      b.setAttribute('aria-selected', String(i === tab));
      b.className = i === -1 && failed ? 'failed' : '';
      b.onclick = () => select(i, true);
      return b;
    }));
    note();
  }

  function note() {
    const r = result();
    const parts = [];
    if (r) parts.push(plural(r.rows.length, 'row') + (r.limited ? ' (stopped at the fetch limit)' : ''));
    if (run.running) parts.push('running\u2026');
    else if (run.cancelled) parts.push('stopped');
    $('note').textContent = parts.join(' \u00b7 ');
  }

  function renderMessages() {
    messages.replaceChildren(...run.messages.map(m => {
      const d = el(`m ${m.kind}`);
      if (m.kind !== 'output') d.append(el('sql', (run.statements[m.statement] || '').replace(/\s+/g, ' ').slice(0, 200)));
      d.append(el('text', m.text));
      return d;
    }));
  }

  window.addEventListener('message', ({ data: m }) => {
    switch (m.type) {
      case 'all':
        looks.clear();
        // Cleared before render: keepLook would otherwise save the last run's look as this one's.
        run = m.run; tab = m.tab; runs = m.runs;
        render();
        break;
      case 'state': {
        if (!run || run.key !== m.run.key) return;
        const old = run.results;
        const was = tab;
        keepLook();
        run = { ...m.run, results: m.run.results.map((r, i) => ({ ...r, rows: old[i] ? old[i].rows : [] })) };
        runs = m.runs;
        tab = m.tab;
        if (tab !== was || !result()) render();
        else { renderBar(); layOut(); }
        break;
      }
      case 'rows': {
        const r = run && run.results[m.index];
        if (!r) return;
        const first = r.rows.length === 0;
        for (const row of m.rows) r.rows.push(row);
        if (m.index !== tab) return;
        const now = measure(r);
        widths = first ? now : widths.map((w, i) => Math.max(w, now[i]));
        layOut();
        note();
        break;
      }
    }
  });

  // --- Selection ---------------------------------------------------------------------------

  const range = () => ({
    r0: Math.min(sel.row, sel.toRow), r1: Math.max(sel.row, sel.toRow),
    c0: Math.min(sel.column, sel.toColumn), c1: Math.max(sel.column, sel.toColumn),
  });
  const cellAt = target => target.dataset && target.dataset.row !== undefined
    ? { row: Number(target.dataset.row), column: target.dataset.column === undefined ? -1 : Number(target.dataset.column) } : undefined;

  function reveal(row, column) {
    const page = grid.clientHeight - HEAD, top = rowScroll();
    const total = HEAD + result().rows.length * ROW;
    let want = top;
    if (row * ROW < top) want = row * ROW;
    else if ((row + 1) * ROW > top + page) want = (row + 1) * ROW - page;
    if (want !== top) grid.scrollTop = total <= TALLEST ? want : want / (total - grid.clientHeight) * (TALLEST - grid.clientHeight);
    if (lefts[column] < grid.scrollLeft + numberWidth) grid.scrollLeft = lefts[column] - numberWidth;
    else if (lefts[column + 1] > grid.scrollLeft + grid.clientWidth) grid.scrollLeft = lefts[column + 1] - grid.clientWidth;
  }

  let dragging = false, sizing;
  grid.addEventListener('mousedown', e => {
    if (e.button !== 0 || !result()) return;
    if (e.target.dataset.grip !== undefined) {
      const c = Number(e.target.dataset.grip);
      sizing = { c, x: e.clientX, w: widths[c] };
      e.preventDefault();
      return;
    }
    const at = cellAt(e.target), last = widths.length - 1;
    if (at && at.column < 0) sel = { row: e.shiftKey && sel ? sel.row : at.row, column: 0, toRow: at.row, toColumn: last };
    else if (at) sel = e.shiftKey && sel ? { ...sel, toRow: at.row, toColumn: at.column } : { ...at, toRow: at.row, toColumn: at.column };
    else if (e.target.dataset.column !== undefined && result().rows.length) {
      const c = Number(e.target.dataset.column);
      sel = { row: 0, column: c, toRow: result().rows.length - 1, toColumn: c };
    } else return;
    dragging = !!at;
    grid.focus({ preventScroll: true });
    e.preventDefault();
    redraw();
  });
  window.addEventListener('mousemove', e => {
    if (sizing) {
      widths[sizing.c] = Math.max(MIN, sizing.w + e.clientX - sizing.x);
      place();
      redraw();
    } else if (dragging && e.buttons & 1) {
      const at = cellAt(e.target);
      if (!at) return;
      sel = { ...sel, toRow: at.row, toColumn: at.column < 0 ? widths.length - 1 : at.column };
      redraw();
    }
  });
  window.addEventListener('mouseup', () => { dragging = false; sizing = undefined; });
  grid.addEventListener('dblclick', e => {
    const at = cellAt(e.target);
    if (at && at.column >= 0) vscode.postMessage({ type: 'open', ...at });
  });

  // Tab-separated, which spreadsheets paste as cells. A value holding a tab, a line end or a
  // quote is quoted the way they read it. NULL is copied empty.
  function copy(withNames) {
    const r = result();
    if (!r || !sel) return;
    const { r0, r1, c0, c1 } = range();
    const field = v => { const s = v === null ? '' : typeof v === 'object' ? v.text : v; return /[\t\r\n"]/.test(s) ? `"${s.replace(/"/g, '""')}"` : s; };
    // One cell alone is copied as it is: it is going into a statement or a search box.
    const one = r0 === r1 && c0 === c1 && !withNames;
    const lines = one ? [textOf(r.rows[r0][c0] === null ? '' : r.rows[r0][c0])] : r.rows.slice(r0, r1 + 1).map(row => row.slice(c0, c1 + 1).map(field).join('\t'));
    if (withNames) lines.unshift(r.columns.slice(c0, c1 + 1).map(c => field(c.name)).join('\t'));
    vscode.postMessage({ type: 'copy', text: lines.join('\r\n') });
  }

  grid.addEventListener('keydown', e => {
    const r = result();
    if (!r || !r.rows.length) return;
    const ctrl = e.ctrlKey || e.metaKey;
    if (ctrl && e.key.toLowerCase() === 'c') { copy(e.shiftKey); e.preventDefault(); return; }
    if (ctrl && e.key.toLowerCase() === 'a') {
      sel = { row: 0, column: 0, toRow: r.rows.length - 1, toColumn: widths.length - 1 };
      e.preventDefault();
      redraw();
      return;
    }
    if (e.key === 'Enter' && sel) { vscode.postMessage({ type: 'open', row: sel.toRow, column: sel.toColumn }); return; }
    const page = Math.max(1, Math.floor((grid.clientHeight - HEAD) / ROW) - 1);
    const move = { ArrowUp: [-1, 0], ArrowDown: [1, 0], ArrowLeft: [0, -1], ArrowRight: [0, 1], PageUp: [-page, 0], PageDown: [page, 0],
      Home: [ctrl ? -Infinity : 0, -Infinity], End: [ctrl ? Infinity : 0, Infinity] }[e.key];
    if (!move) return;
    e.preventDefault();
    const clamp = (n, max) => Math.max(0, Math.min(max, n));
    const at = sel || { row: 0, column: 0, toRow: 0, toColumn: 0 };
    const row = clamp(at.toRow + move[0], r.rows.length - 1), column = clamp(at.toColumn + move[1], widths.length - 1);
    sel = e.shiftKey ? { ...at, toRow: row, toColumn: column } : { row, column, toRow: row, toColumn: column };
    reveal(row, column);
    redraw();
  });

  $('runs').onchange = e => vscode.postMessage({ type: 'run', key: e.target.value });
  grid.addEventListener('scroll', redraw);
  new ResizeObserver(() => { if (result()) redraw(); }).observe(grid);
  render();
  vscode.postMessage({ type: 'ready' });
})();
