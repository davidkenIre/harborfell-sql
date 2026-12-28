# Engineering notes

This file records the design decisions behind SQL Client and the reasons for
them, including what was tried and rejected. The code comments say the same
things locally; this file collects them in one place.

## Why C++ and Win32, and why DiskSpaceMap's shape

The app was asked for in C++. DiskSpaceMap is an earlier native C++ app, so
this repo copies its layout instead of inventing a second native one:

- CMake + Ninja presets;
- `Core` / `UI` / `Tests`;
- the hand-rolled test runner;
- `cmake\Version.cmake`;
- `Build\Build.ps1` and `Build\BuildAndPackage.ps1`;
- the WiX installer;
- `FileLog`.

The files were copied with the names changed. Where they say "as DiskSpaceMap
does", that is literal.

The UI copies DiskSpaceMap's immediate-mode Direct2D toolkit and its Windows 11
Task Manager look (issue #2):

- `Graphics.*` is copied verbatim.
- `Ui.*`, `Theme.*` and the shell in `App.cpp` are copied, then extended.

Copying won over extracting a shared library. The two apps would have needed a
shared repo and versioning for what is about 3,000 lines, and SQL Client needed
changes immediately:

- monospace and grid fonts;
- a horizontal scroll bar;
- tooltips;
- cursor shapes;
- masked text boxes;
- text input for custom widgets (the editor and the grid).

If DiskSpaceMap gains a toolkit fix, port it by hand.

### Toolkit changes worth knowing

- **Which text widget has the keyboard.** DiskSpaceMap remembered "the last
  text box drawn" and treated the keyboard as a text box's when focus matched
  it. That breaks as soon as a frame draws several text boxes: in the connect
  dialog, typing into the name field went nowhere. The UI now keeps the list of
  every `TextBox` and `TextInput` id drawn last frame, and checks focus against
  that list.
- **Custom text widgets register with `TextInput`.** The editor and the grid
  call `TextInput(id, ...)` each frame. A single "last registration" slot made
  the grid steal typed characters from the editor once a result existed.

## Core holds no database driver

`SQLClient.Core` must never include a MySQL (or any other) client header:

- The engine interface (issue #4) lives in Core.
- Each engine's implementation lives outside it.
- Tests can therefore exercise statement splitting, result paging and
  transaction state against a fake engine, with no server and no network.

This is the C++ version of the house rule that `<App>.Core` references nothing.

Tests that do need a real server must **skip, not fail**, when it is
unreachable, as `MySqlAvailableFactAttribute` does in the .NET repos.

## MySQL through MariaDB Connector/C, linked statically

Issue #3 compared the options and chose **MariaDB Connector/C 3.4**:

- It is LGPL. libmysqlclient is GPLv2 with the FOSS exception.
- It speaks the MySQL protocol, including `caching_sha2_password`, MySQL 8's
  default.
- It builds from source with CMake.
- It does TLS through **Schannel**, so there is no OpenSSL to ship or patch.

`SQLClient.Data\CMakeLists.txt` fetches it (FetchContent) and builds it
**statically**, so the installer still ships one exe. Its options and the
traps they avoid:

- **Authentication plugins.** `caching_sha2_password`, `sha256_password` and
  `client_ed25519` are built in (STATIC). Otherwise each is a DLL the client
  looks for at run time, and the exe would need those DLLs beside it to log
  in to MySQL 8.
- **`pvio_shmem` is STATIC, not OFF.** Its registration does not accept OFF,
  and as a DLL it trips an INSTALL rule with no destination at configure time.
- **The other plugins are OFF:** dialog, clear and old password, GSSAPI,
  PARSEC, remote_io, replication, aurora and zstd. None is needed, and several
  pull in libraries we would have to ship.
- **`WIN32_LEAN_AND_MEAN` and `NOGDI`** are set for the whole Data directory.
  Built as a subproject, Connector/C does not set its own definitions. Without
  them `schannel.c` includes `winsock.h` through `windows.h` and then collides
  with `winsock2.h`.
- **The project's own definitions are not global.** `UNICODE`,
  `WIN32_LEAN_AND_MEAN` and the rest come from an INTERFACE library
  (`sqc_options`), not `add_compile_definitions`, so they reach our targets
  only. The fetched C libraries are built with their own definitions,
  as their authors test them.

**Cancel** opens a second connection and sends `KILL QUERY <thread id>`. It
runs on a detached thread holding a `shared_ptr` to the connection, because
over a slow link the kill takes a noticeable moment and must not freeze the UI.

## SQLite through the amalgamation

SQLite is the single-file amalgamation (3.55), fetched and compiled into
`SQLClient.Data`, so again there is no DLL. The query history uses it too.

- **Autocommit off is emulated.** SQLite has no such mode. With autocommit off,
  a statement that writes (`!sqlite3_stmt_readonly`) first runs `BEGIN`, and
  the user's Commit or Rollback ends the transaction. This matches MySQL's
  `SET autocommit = 0`. VACUUM, ATTACH, DETACH and PRAGMA are exempt, because
  they cannot run inside a transaction or should not open one. SQLite's DDL is
  transactional, so a rolled-back `CREATE TABLE` really is gone; MySQL's is
  not.
- **Cancel** is `sqlite3_interrupt`, which is safe to call from another thread.
- **`busy_timeout` is 5 s.** The metadata connection and the query connection
  are separate handles on the same file, so they can briefly lock each other
  out.

## Oracle through ODPI-C (issue #16)

Oracle has no static client library. OCI is `oci.dll` from an installed Oracle
Client. ODPI-C is Oracle's own thin C layer over OCI. Its source compiles into
`SQLClient.Data` from one file, and it loads `oci.dll` at run time on the
first Oracle connect. So the exe still has no DLL dependency, and only people
who use Oracle need a client. OCI was considered directly and rejected: it has
far more ceremony than ODPI-C and nothing this app needs that ODPI-C hides.

- **One context per process**, created on first use under `std::call_once`. A
  missing client fails once with DPI-1047, and the message says to install
  Instant Client and restart, because `oci.dll` is only looked for once.
- **Statement text.** Oracle rejects a trailing `;` on SQL (ORA-00911) and
  requires one on PL/SQL. The splitter (Core) keeps a PL/SQL block whole,
  `;` included, up to a `/` line, and `OracleConnection::Execute` strips
  `;` from everything else. `EXEC x` is SQL*Plus shorthand, so it runs as
  `BEGIN x; END;`. Blank lines inside PL/SQL do not split it at the caret.
- **Values come back as text, formatted by the server.** NUMBER is defined as
  bytes, so a NUMBER(38) is never squeezed through a double. Dates and
  timestamps follow NLS formats that the constructor pins to ISO. CLOB and
  BLOB are fetched inline as LONG data, not as one round trip per LOB, and
  binary values show as hex, capped at 2 KB.
- **Compile errors.** `CREATE PROCEDURE` with errors "succeeds" with warning
  ORA-24344. It is reported as a failure listing ALL_ERRORS, as Toad does,
  rather than a green tick on code that will not run.
- **Errors say where.** Oracle gives a byte offset into the statement; it is
  turned into line and column.
- **Autocommit** is ODPI's commit-on-success execute mode, not a server
  setting. Disconnecting rolls back explicitly.
- **Catalog.** ALL_* views. Schemas are limited to non-Oracle-maintained users
  plus your own, because a fresh database has dozens of system schemas. Generated,
  secondary and recycle-bin objects are hidden. Packages and Sequences joined
  the object types, which is why `ObjectType` and `kObjectTypeCount` grew.
  DDL is DBMS_METADATA, without storage clauses and with terminators.
- **Explain** is two statements, `EXPLAIN PLAN FOR` and then
  `DBMS_XPLAN.DISPLAY`, so `ExplainStatements` returns a list.
- **Cancel** is `dpiConn_breakExecution` (OCIBreak). It is safe from another
  thread, and the running statement fails with ORA-01013.
- **Implicit results.** `DBMS_SQL.RETURN_RESULT` sets are read through
  `NextResult`, as MySQL's CALL results are.
- **ODPI-C is pinned to 5.6.4, not the newest release.** ODPI-C 6.0 dropped
  support for Oracle Clients older than 19c. Its installation page still says
  11.2; the release notes are right. The development machine's client is 12.1,
  and with 26.1 every connect failed with DPI-1050 ("client 12.1, but 19.1 is
  needed"). 5.6.4 runs on 11.2 and later; its checks for 12.2, 18 and 23
  clients only guard optional features.
  - When changing the pin, clean the target (`ninja -t clean odpic`).
    `DOWNLOAD_EXTRACT_TIMESTAMP` keeps the archive's file times, so Ninja does
    not see `dpi.c` as changed and links the old object.
- **Character sets.** The test database (dbserver) was created as **US7ASCII**.
  VARCHAR2 there cannot hold é: the server stores `?`. The value-formatting
  test therefore uses `UNISTR` (NVARCHAR2, which is AL16UTF16). It is a
  property of that database, not a bug in the client, which talks UTF-8 both
  ways.

## The session: two connections, two worker threads

`sqc::Session` (`SQLClient.Data\Session.h`) owns everything that talks to the
server. The UI never touches a `Connection`.

- **The query worker** runs what the user executes. A long query never freezes
  the window, and Stop works while it runs.
- **The metadata worker** has its own second connection. It serves the object
  tree, the schema browser and the search box, so browsing keeps working while
  a query runs. Toad does the same.
- **Events.** Workers queue events (rows, statement finished, objects, and so
  on) and call a notify callback, which posts `WM_APP_SESSION`. An atomic
  "already posted" flag coalesces the posts, so a fast result does not flood
  the message queue. The UI drains the queue on its own thread with
  `TakeEvents`.
- **Rows** arrive in batches and stop at the fetch limit. MySQL results are
  streamed (`use_result`), and `mysql_free_result` on an unfinished one reads
  every remaining row first. So stopping at the limit sends `KILL QUERY`
  before freeing, or a million-row SELECT would still pull the whole table.
  The `MySqlAbandonedResultLeavesConnectionUsable` test covers this.
- **"Uncommitted changes"** is a dirty flag (set by a statement that changed
  something) AND the server's in-transaction flag. Neither alone is right:
  - The flag alone over-reports, because MySQL DDL commits implicitly.
  - The server's flag alone over-reports too: with autocommit off, a plain
    SELECT opens a transaction.

## Production safety

A connection is tagged Development, Test or Production (issue #9). On a
Production connection:

- a red rule runs across the top of the window;
- `App::StartRun` classifies every statement it is about to run with the Core
  lexer (`Classify`);
- if any of them modifies data or schema, it asks first, showing the first
  such statement and how many more follow.

It is a guard against the wrong tab, not a permission system. Settings can turn
it off.

**Explain** builds the statement itself: `EXPLAIN ` for MySQL,
`EXPLAIN QUERY PLAN ` for SQLite.

## The Claude assistant (issues #13, #14, #15)

A chat panel beside the editor that calls the Claude API.

### No SDK, so raw HTTP over WinHTTP

There is no official C++ SDK for the Claude API, so the app sends
`POST https://api.anthropic.com/v1/messages` itself.

- **WinHTTP**, because it is part of Windows. The installer stays one exe
  with no new DLL, and the system proxy settings apply. libcurl was the
  alternative, but it means another fetched and statically built library, and
  a TLS stack to choose.
- **One request per thread.** `ClaudeRequest` (`SQLClient.Data\ClaudeClient`)
  runs one streamed request on its own thread. It queues the server-sent
  events and posts `WM_APP_ASSISTANT`, the same shape as the session's events.
  - Stop closes the request handle from the UI thread, which is WinHTTP's way
    to abort a blocking read.
  - The thread holds the shared state, not the object, so dropping a request
    never waits for the network.
- **JSON** is a small parser and writer in Core (`Json.h`), for the same reason
  the test harness is hand-written: Core takes no dependencies. Strings stay
  UTF-8 exactly as received, and numbers keep their digits. That matters
  because thinking blocks must go back to the API byte for byte (below).

### Request shape

`assistant::BuildRequestBody` builds the body; each field has a reason:

| Field | Value | Why |
|---|---|---|
| `anthropic-version` header | `2026-10-21` | The API version the request is written against |
| `anthropic-beta` header | `server-side-fallback-2026-07-01` | Needed for `fallbacks` |
| `model` | `claude-opus-5-5` (or `claude-sonnet-5-5`) | Settings → Model |
| `stream` | `true` | Replies appear as they are written; long answers never hit a request timeout |
| `thinking` | `{"type": "adaptive"}` | The only thinking mode these models offer |
| `output_config.effort` | `low` / `medium` / `high` | Settings → Effort; the cost and depth control |
| `fallbacks` | `"default"` | If a safety classifier declines (benign database work occasionally trips one), the API retries on its recommended model inside the same call. `"default"`, not a named model, so a retired model never needs a release |
| `cache_control` | `{"type": "ephemeral"}` | A tool loop resends the whole conversation each round; caching the prefix makes later rounds mostly cache reads |
| `system` | `assistant::SystemPrompt` | The engine, version, default schema, environment and access level, plus how to write SQL for the panel |
| `tools` | `assistant::ToolDefinitions` | Left out entirely when there are none |

Every tool is `strict: true` with `additionalProperties: false`, and has
`eager_input_streaming: true`.

- Eager streaming sends a tool's input unbuffered, so the API does not
  validate it on the way.
- So `StreamAccumulator` parses the accumulated input JSON strictly.
- `ValidateToolInput` then checks it against the tool's schema before
  anything runs.

`tool_choice` is left at `auto`, because Opus 5.5 and Sonnet 5.5 reject
forced tool use.

### The conversation loop

The loop runs on the UI thread, driven by window messages
(`AssistantPanel.cpp`):

1. Send the conversation.
2. Stream the reply into a `StreamAccumulator`.
3. If it stops with `tool_use`, run each call on the session's metadata
   worker (`Session::AssistantTool` → `ToolResult` event).
4. Send every result back in one user message, in order.
5. Repeat until Claude stops with `end_turn`.

One question may make at most 16 tool calls. After that the app answers each
further call with an error telling Claude to answer with what it has.

- **History is echoed exactly.** The assistant message sent back is the
  reply's content blocks as received, thinking blocks and signatures included.
  Claude Opus 5.5 checks that its earlier thinking blocks come back unchanged.
- **After a server-side fallback**, the API requires these blocks before the
  last `fallback` block to be left out: `thinking`, `redacted_thinking` and
  `tool_use`. The `fallback` block itself stays where it was. `EchoContent`
  does this, and `ToolCalls` only answers calls after that point. Both are
  covered by `EchoLeavesOutWhatCameBeforeAFallback`.
- **A failed turn is rolled back.** On a network failure, an HTTP error, a
  mid-stream error, a refusal (`stop_reason: "refusal"`) or Stop:
  - the turn's messages and entries are removed;
  - the question goes back into the box;
  - a red or grey line says what happened.

  So what the panel shows is always what Claude will see next. A partial
  answer before a refusal is discarded, not shown as if it were complete.
- **Errors never leave a spinner** (the lesson of #12).
  `assistant::DescribeHttpError` turns each status into one sentence:
  - 401: replace the key;
  - 429: wait;
  - 529: overloaded;
  - 400: the API's own message.

  A network error says which kind (DNS, connect or TLS). A closed connection
  with tool calls pending ends the turn instead of waiting for results that
  will never come.

### Read-only tools (issue #14)

| Tool | Runs | Needs |
|---|---|---|
| `list_schemas`, `list_objects`, `describe_table`, `get_ddl` | The catalog calls the object tree uses | Schema only |
| `explain` | `ExplainStatements` on a guarded query | Schema only |
| `run_read_only_query` | One guarded query, up to 50 rows | Schema and data |

They run on the **metadata connection**. So the assistant works while a user
query runs, and never touches the user's transaction. Two layers keep a query
read-only.

**1. The Core guard, `assistant::CheckReadOnlyQuery`.** Nothing else reaches
the server. It accepts exactly one statement that `Classify` calls a query,
and it rejects:

- **MySQL executable comments, `/*! … */`.** The lexer sees a comment, but the
  server runs its contents. MySQL DDL commits implicitly, so a `DROP` hidden
  in one would get past a READ ONLY transaction. Multi-statements are off on
  the MySQL connection, so a second statement cannot be smuggled in either.
- **Any `INTO`.** `SELECT … INTO OUTFILE` writes a file on the server.

**2. The engine's read-only mode**, wrapped around the statement:

| Engine | Read-only mode |
|---|---|
| MySQL | `START TRANSACTION READ ONLY` … `ROLLBACK` |
| SQLite | `PRAGMA query_only = ON` … `OFF` |
| Oracle | `SET TRANSACTION READ ONLY` … `ROLLBACK`, with ODPI's commit-on-success switched off for the duration, since it would end the read-only transaction at once |

Oracle's `explain` is the exception. `EXPLAIN PLAN FOR` writes to PLAN_TABLE,
which a read-only transaction forbids. It runs without the read-only
transaction and is rolled back. The query itself is guarded and never
executed.

Each tool call has a 30-second watchdog that cancels through
`Connection::Cancel`, the Stop button's path. Results are capped at 16,000
characters, and cells at 200 characters. Tests against SQLite cover the guard,
the row cap and switching read-only mode off again:
`AssistantQueriesAreReadOnlyAndCapped`.

### Settings and privacy (issue #15)

- **The key** is `AssistantKey` in `HKCU\Software\HarborfellSQL`,
  DPAPI-encrypted the same way as connection passwords.
  - It is read from the registry for each request rather than kept in
    memory.
  - It is wiped from the request headers after sending.
  - **Test** calls `GET /v1/models`, which uses no tokens.
- **The access level** is a per-profile `Assistant` value. It is absent until
  chosen, so an untouched profile follows its environment: Off for Production
  Schema only for the rest. `App::AssistantAccess`
  reads the saved profile rather than the copy taken at connect, so changing
  the level takes effect on the open connection at once.
- **Usage** sums the `usage` figures the API reports: input plus cache reads
  and writes, and output. The panel shows the conversation's total; Settings
  shows the month's (`AssistantTokensIn` / `AssistantTokensOut`, reset when
  the month changes). The app shows tokens, not money, because prices change
  and the API reports tokens.
- **Logging.** One line per request: model, HTTP status, stop reason, token
  counts, duration and the API's `request-id` (for support). Never the key,
  and never prompt or reply text.
- **Conversations are not saved.** They live with the editor tab and go when
  the app closes.

## Database code in git (issue #17)

### Shape

The split follows the house rule that Core holds pure logic:

| Where | What |
|---|---|
| `Core\Code.cpp` | Paths, file names, extensions, the comparison and the deploy rewrite. No I/O, so `CodeTests.cpp` covers it with no database and no git. |
| `Data\Git.cpp` | Runs `git.exe`. |
| Each engine | `Connection::Source(object, body)`. |
| `Session::LoadSource` | Fetches the source on the metadata connection. |
| `UI\CodeTabs.cpp` and `SourceControlPage.cpp` | The UI. |

A code tab is an ordinary editor tab with a `CodeLink`. Everything a tab
already does (Save, run, history, the Production confirmation) applies to it
unchanged.

### Why spawn git.exe rather than link libgit2

- Credentials are the deciding reason. Pushing to a real remote needs the
  user's Git Credential Manager, SSH agent, `includeIf` configs and hooks.
  git.exe already does all of that, and libgit2 would have to re-implement or
  forgo it.
- Every call sets these:

  | Setting | Why |
  |---|---|
  | `GIT_TERMINAL_PROMPT=0` | A missing credential fails instead of hanging on an invisible prompt. |
  | `LC_ALL=C` | Messages are parseable. |
  | `-c core.quotepath=off` | Non-ASCII file names come back as UTF-8, not octal escapes. |
  | `CREATE_NO_WINDOW` | No console window flashes up. |
  | A timeout (2 minutes, 5 for network operations) | A hung git can't hold the worker forever. |
- stdout and stderr are read on separate threads, because a full pipe
  deadlocks a child that writes a lot to the other one.
- **The machine this was written on has git 2.18 (2018).** It has no `git
  switch` and no `--pathspec-from-file`. So switching uses `checkout` /
  `checkout --track`, and commit passes paths as arguments, in batches under
  the 32K command-line limit, with `:(literal)` pathspec magic so a file
  called `*.sql` is not a glob. If the paths do not fit in one `commit`
  command, the commit takes the index as staged rather than failing.
- All git work runs on one worker thread, one job at a time, because two gits
  fight over `index.lock`. Results come back to the window through
  `WM_APP_CALLBACK`. A `generation` number discards answers about a folder
  the connection no longer uses.

### Paths

- Layout: `<git folder>\<schema>\<kind folder>\<name>.<ext>`.
- Object names can hold anything a quoted identifier can, including `\`, `:`
  and `CON`. So `EncodeFileName` escapes what Windows forbids as `%XX` (and
  `%` itself), plus a trailing dot or space and reserved device names. A plain
  name maps to itself.
- **Oracle case.** Oracle stores unquoted names in upper case, but people name
  files `do_it.prc`. A file name read back is upper-cased when the upper-case
  form is a valid bare identifier, so `do_it.prc` is `DO_IT`. A name that
  only a quoted identifier could be keeps its case.
- **Extensions** are per engine and per kind, in
  `HKCU\...\SQLClient\CodeExt.<Engine>.<Kind>`. An empty value means the
  defaults and is not stored, so better defaults in a later version reach
  everyone who never changed them.

### What "the same" means

The database never hands back exactly what was deployed:

| Engine | What it gives back |
|---|---|
| Oracle | `ALL_SOURCE` drops `CREATE OR REPLACE`. Views come from `DBMS_METADATA`, which rewrites the header. |
| MySQL | `SHOW CREATE` adds `DEFINER=` and `ALGORITHM`/`SQL SECURITY` clauses. |
| SQLite | Keeps the text, but not a trailing `;`. |

`Normalize` therefore compares:
- the first CREATE statement only, split with the editor's own splitter, so
  `DELIMITER` and Oracle's `/` are understood;
- with its head replaced by a canonical `KIND NAME` (for views, everything up
  to the first top-level `AS`);
- with line endings, trailing whitespace and blank lines at either end
  dropped.

Everything else, including comments inside the body, counts as a difference.
That is deliberate: a comment is code.

**Known gap: MySQL views.** MySQL stores a view as its own rewritten,
fully-qualified `SELECT`. A hand-written view file and the server's text
differ even when they mean the same thing. The banner will say *Differs*, and
**Use database version** is the way to adopt the server's spelling. A real fix
would compare parse trees, which is out of scope.

### Deploying (Sync)

`DeployStatements` turns the file into what to run:

| Case | Rewrite |
|---|---|
| Oracle `CREATE` | Gains `OR REPLACE`, so grants survive. |
| MySQL views | Gain `OR REPLACE`. |
| MySQL routines, triggers and events; every SQLite object | Preceded by `DROP ... IF EXISTS`, unless the file's previous statement already drops it. |
| Unqualified names | Qualified with the schema folder, so a file deploys to its own schema whatever the session's default. SQLite `main` is left alone. |

Sync deploys the file as saved, not the tab: "the current git branch version"
is what is on disk, so a dirty tab asks to save first. It runs through
`StartRun`, so the Production confirmation, Messages and History all apply.

SQLite DDL is transactional. With autocommit off, a sync waits in the
session's transaction, and the comparison (on the metadata connection) cannot
see it until Commit. Rather than show a stale *Differs*, the tab is marked
`uncommitted`. The banner offers Commit and Rollback, and `TransactionEnded`
compares again.

### Creating a repository and exporting into it

- **Create repository** runs `git init` in the picked folder, then
  `git symbolic-ref HEAD refs/heads/main`. git 2.18 has no `--initial-branch`,
  and before the first commit HEAD is only a name, so this renames the branch.
  A folder already inside a working copy is not re-initialised: a nested
  repository would hide its files from the outer one.
- **Export** (`Session::ExportCode`) runs on the metadata connection, so the
  editor keeps working.
  - It lists every code object in the ticked schemas first, so that progress
    can say "n of total".
  - It reads each object with the same `Connection::Source` the comparison
    uses, so a freshly exported file compares as *Matches*.
  - It writes each file where `CandidatePaths` says: an existing file under
    any of the kind's extensions is overwritten, otherwise a new file gets the
    first extension.
  - Files are UTF-8 without a BOM, with CRLF line ends, as the editor saves
    them.
  - Writing the files happens in Data, next to the reads, rather than shipping
    every object's text to the UI thread to write. The UI only gets progress
    events.
  - A failure on one object (a privilege, an invalid package) is collected and
    reported, and the export carries on.
- **Default schema selection.** The session's own schema is ticked to start
  with, not every schema: on Oracle, "all" would include SYS, SYSTEM and the
  other system schemas.

### The built-in connection was removed (2026-12-20)

The app used to offer a built-in MySQL connection from a machine-wide registry
key. On request, every connection is
now entered by the user:
- `ConnectionProfile::builtIn` and the profile store's per-user overrides for
  it are gone.
- The HKLM reader moved to `SQLClient.Tests`, which still uses it to find a
  MySQL server for read-only tests, and skips without it.
- The retired connection's leftover per-user key is deleted when settings move to
  the new name (issue #60), so an upgraded install doesn't show a nameless connection.
### Bugs found while building it

- **A dangling reference.** `const ExtensionList& e = CodeExtensions()[kind];`
  bound a reference into a temporary `Extensions` that died at the semicolon.
  Code tabs then quietly fell back to "no git folder". It is a copy now.
- **`SourceLoaded` left the state at Loading**, and `EvaluateCode` returns
  early for Loading, so the banner said *Comparing…* for ever. It now leaves
  Loading before evaluating.

## Several connections at once (2026-12-21)

Each open connection is a `Workspace` (App.h). It holds:

- the session;
- the editor tabs;
- the object tree and schema browser;
- the git state;
- the transaction state.

App keeps a list of workspaces and a pointer, `ws_`, to the one on screen.

**Why properties, not a rewrite.** About 560 places across the UI read this
state as `app.docs`, `current`, `git.folder` and so on. Each of those names is
now an MSVC `__declspec(property)` (`SQC_WORKSPACE_FIELD`) that forwards to
`ws_`.

The alternative was a regex rewrite. That risked silent mistakes: a local
variable with the same name as a field would quietly capture a rewritten use,
and the result would still compile. The build is already MSVC-only.

The setter returns the field, because the code chains assignments
(`connected = connecting = false`).

**Acting on a workspace that isn't on screen.** `WorkspaceScope` makes another
workspace active for the length of a block. Three things use it:

- **Session events.** Every session posts `WM_APP_SESSION` with its workspace
  id, and `OnSessionEvents` handles the events as that workspace. A run that
  finishes on a background connection fills in its own tab.
- **Git answers.** Generations are unique across workspaces
  (`nextGitGeneration_`), and `ApplyGit` applies an answer to the workspace
  that asked for it. Dropping answers for workspaces not on screen would have
  left that workspace saying "Pushing…" for ever, because `RefreshGit` does
  nothing while `busy` is set.
- **Saving and restoring tabs.**

If a scoped block removes the workspace that was on screen (adoption, below),
the scope doesn't restore a dangling pointer.

**Tabs on disk.** Each connection's tabs are saved in
`%LOCALAPPDATA%\HarborfellSQL\Tabs\<profile id>\`.

The unconnected workspace's tabs stay directly in `Tabs\`, which is where every
tab was saved before this change. An existing install's tabs therefore come back
as unconnected tabs.

The first connection to open adopts the unconnected tabs. It takes the ones
with content, drops its own blank starter tab first, and saves itself to disk
**before** the old folder is emptied.

That ordering was a bug found in testing. Tabs are otherwise written only on a
clean close, so the first version lost every adopted tab when the process was
killed.

**Lifecycle.**

- **Connect:** opening a profile that's already open reconnects it in place,
  with its tabs, as Connect always did.
- **Failed connect:** the connection is dropped from the panel, and its tabs
  stay saved.
- **Disconnect:** asks first if there are uncommitted changes, then saves the
  tabs and removes the workspace.
- **The last connection closing:** brings back an unconnected workspace.
- **Closing the app:** names every connection that holds uncommitted changes.

**The panel's own clicks.** Switching and disconnecting are deferred to the end
of the frame. The rest of the page has already read the old workspace's tabs,
and half a frame drawn from each workspace would be wrong.

The row's × uses the editor tabs' fix from 0.1.2: the row stands aside while the
pointer is over the button.

The panel is issue #19. It shipped in 0.1.5, before the issue was written.

### Resizing and the collapsed strip (issue #20)

**Resizing.** The connections panel and the Objects panel each have a drag
handle in the 12px gap to their right (`LeftSplitter` in EditorPage.cpp). Their
widths are saved as `ConnectionsWidth` and `TreeWidth`.

The first version capped each panel at a share of the window, one at a time.
With both panels wide and the assistant open, the editor was squeezed until its
result-tab labels ran into each other. The cap is now joint: the editor keeps
420px plus whatever the assistant takes, and the two panels share the rest.

The cap is applied when painting, not written into the setting. The first
version wrote it back, so opening the app in a narrow window permanently lost
the width chosen in a wide one.

**Saving on release: an old bug.** No splitter had ever saved its width when a
drag ended. That included the assistant and editor/results splitters, which
were only saved by some later, unrelated save. `Ui::Behavior` clears `active` on
release, so asking afterwards "was this handle the one let go?" never says yes.
Every splitter now reads `ui.active == id` before calling `Behavior`.

**Vertical names.** Collapsed, each connection is a side tab with its name
running down it, as Visual Studio's collapsed tool windows are
(`Ui::TextVertical`, which rotates 90° about the box's corner). The first
collapsed version showed two-letter initials. Those told too little: "Panel
test A" and "Panel test B" were both "PT". The tab is measured in the bold
face, because the active tab is drawn in it; measured in the regular face, the
active name was cut short.

## Parts of packages and types in the tree (issue #22)

`Connection::Members` lists a package's or type's parts. It is the one catalog
call that isn't pure virtual: only Oracle has packages and types, and the
other engines would each need an empty override.

**Where the parts come from.**

- **Specification and body:** `ALL_OBJECTS`, with `STATUS`. A body that doesn't
  compile is marked, which is often why someone opens the package.
- **A package's routines:** `ALL_PROCEDURES`, ordered by `SUBPROGRAM_ID`, which is
  the order of declaration. That view lists only what the specification
  declares, so private routines stay hidden, as they would from a caller.
- **Signatures:** `ALL_ARGUMENTS`. `DATA_LEVEL = 0` leaves out the fields of
  record arguments. `POSITION = 0` is a function's return value. A routine with
  no parameters has one row without an `ARGUMENT_NAME`. Overloads are matched on
  `NVL(OVERLOAD, '0')`.
- **A type's parts:** `ALL_TYPE_ATTRS`, `ALL_TYPE_METHODS` (with
  `ALL_METHOD_PARAMS` minus the implicit `SELF`, and `ALL_METHOD_RESULTS`), and
  `ALL_COLL_TYPES` for a VARRAY's or nested table's element type.

**Loading.** Parts are fetched the first time an object is opened, on the
metadata connection, like the schema's objects. Opening and closing again
doesn't re-query. Refresh does: the open objects stay open, show their old
parts until the new ones arrive, and are forgotten if the object has gone.

**Opening.** On an object row, only the chevron opens it. A click elsewhere
selects, and a double-click inserts the name, as before. Opening on a single
click would have broken that Toad habit: the double-click's first click would
open the package and its second would close it again.

## Self-update (2026-12-21, issue #18)

This is a port of a C# self-updater used by earlier desktop apps. It isn't a fresh
design, because that code took several rounds of real bugs to get right:

- **The MSI is copied to local disk first.** Drive letters are per logon
  session, and the elevated msiexec has none mapped. Run against `S:\...`, it
  fails with 1619 (Accounts #45), while the unelevated app sees S: fine.
- **The local copy is checked against the manifest's SHA-256.** A mismatch
  means the release is still being written. The copy is deleted, and no
  installer is started.
- **The relaunch watcher starts before waiting on msiexec.** Restart Manager,
  or the installer's `util:CloseApplication`, can close the app mid-install.
  The watcher reopens the exe only once it reports the new FileVersion. A stable
  folder, or an unlocked file, doesn't prove the swap has finished.

Reading the manifest and comparing versions live in `SQLClient.Core\Update.cpp`,
and `UpdateTests.cpp` covers them. The file IO, hashing (BCrypt), msiexec and
the watcher are in `SQLClient.UI\SelfUpdate.cpp`.

The startup check runs on its own thread, so a slow or unmounted S: never holds
up the window.

Tested by hand with `SQC_UPDATE_ROOT` pointing at a fake 9.9.9 manifest:

- the prompt appears;
- a wrong checksum is refused and the copy deleted;
- the computed hash matches `Get-FileHash`.

The elevated install and the relaunch can only be tested with a real newer
release. The first update that exercises them will be from 0.1.4 to whatever
follows it.

## Instances (2026-12-21, issue #23)

Before this, every connection carried its own host, port, service, file and
git folder. Two logins to one Oracle database (ACME and SYSTEM on the test server) each
needed the git folder set, and could disagree about it. An instance is now the
server, and owns the address and the git folder; a connection is a login on an
instance.

**Storage.** Instances live under `HKCU\Software\HarborfellSQL\Instances\{guid}`.
A connection stores its instance's id in an `Instance` value. It also keeps
writing its own Engine, Host, Port, Service, File and GitFolder, copied from
the instance on every save and rewritten on every connection when the instance
changes (`ProfileStore::SaveInstance`). Two reasons:

- 0.1.6 and earlier still read those values, so going back a version (or the
  installed copy running beside a debug build) keeps working.
- Everything downstream (the drivers, `Describe`, the git code) still reads a
  `ConnectionProfile`. `ApplyInstance` fills it from the instance on load, so
  none of that code had to learn about instances.

The instance is the source of truth: `Load` re-applies it over the copies, so a
copy edited by an older version is overwritten the next time this one starts.

**Migration.** `AssignInstances` (in Core, so it's testable without the
registry) runs on every `Load`, not as a one-off upgrade step. A connection
whose `Instance` names nothing known (never set, or its instance deleted) is
matched by `InstanceKey` to an existing instance or makes a new one. So
migration, a deleted instance, and a connection saved by 0.1.6 after this
version ran are all the same case. The first connection to make an instance
gives it its git folder; a matched instance with no git folder takes the
connection's.

`InstanceKey` lower-cases and trims, and takes only what identifies the server
for that engine: SQLite the file; MySQL host and port; Oracle host, port and
service. Port counts only with a host, because an empty-host Oracle service is
a TNS alias or a descriptor and the port means nothing.

**A bug found by migrating real profiles.** The MySQL profile for anvil had a
stale `Service` of "dbserver" left from when the dialog's engine had been
switched. `InstanceFromConnection` copied it, and the MySQL instance described
itself as anvil/dbserver. It now copies only the fields the engine uses.

**The dialog.** Host, port, service, file and git folder became one **Instance**
dropdown, filtered to the engine. "New instance…" brings back the address
fields (and an optional name) so a first connection still takes one screen;
on save it joins a matching instance instead of duplicating it. The git folder
is on the Instances page only. The Source control panel's "Use existing folder"
and "Create repository" write it to the instance (`SetProfileGitFolder`).

Rejected: keeping a git folder on the connection as an override. Nobody had a
use for two logins on one server mapping to different repositories, and an
override brings back the per-connection setting the issue asked to remove.

Tested in the app against copies of the real profiles: three connections
became two instances, the git folders moved, and a new app_test connection
created through the dropdown joined dbserver and connected. The registry and tabs
were restored from a backup afterwards.
## When DBMS_METADATA is broken (2026-12-21, issue #25)

the test server's `SYS.DBMS_METADATA` body is invalid (ORA-04063; `DBMS_STATS` is missing
too). That is a damaged dictionary install, fixed by a DBA with `utlrp.sql` or
`catproc.sql`, but it's common enough on old or hand-built databases that the
app shouldn't stop working because of it.

- **View code** came only from `DBMS_METADATA.GET_DDL`, because `ALL_VIEWS.TEXT`
  is just the query. When `GET_DDL` fails, `ViewScriptFromDictionary` rebuilds
  the same shape from `ALL_VIEWS` and `ALL_TAB_COLUMNS`: `CREATE OR REPLACE FORCE
  VIEW "OWNER"."NAME" (cols) AS <text>;`. The git comparison ignores the
  `CREATE ... VIEW` header, so a file saved from either path compares the same.
  A view missing from `ALL_VIEWS` gives empty text, as ORA-31603 does.
- **Table DDL** (Show DDL, the schema browser) still needs `DBMS_METADATA`.
  Rebuilding a table's DDL by hand means columns, constraints, indexes,
  partitioning and storage, which is the package's whole job. That isn't worth
  it for a broken database. `OracleCatalogAndDdl` fails on the test server for this
  reason, and only for this reason.
## Source control in the dock (2026-12-21, issue #27)

Source control was a page. Committing what a save to git had changed meant
leaving the editor, and coming back lost your place. It now sits in the
SQL editor's right-hand dock as a second tab beside the assistant, as VS
Code's side bar does.

- **One dock, two tabs, rather than a second panel.** The editor already gives
  up width to the connections panel, the object tree and the assistant; a
  fourth column would leave it unusable on a laptop. The tabs share one width
  (`AssistantWidth`, kept under its old name) and one shown/hidden state.
- **`DockVisible` replaced `AssistantVisible`**, reading the old value as its
  default, so an upgrade keeps the dock as it was. `DockTab` remembers which
  tab was open. Without an API key the assistant has no trace (issue #15), so
  the dock is source control alone and its header is a title, not tabs.
- **Shortcuts:** Ctrl+Shift+G for source control, as in VS Code, beside the
  assistant's Ctrl+Shift+A. Either one hides the dock when its own tab is
  showing, and otherwise switches to it.
- **Opening the tab re-reads the folder** (`RefreshGit(false)`, no fetch), so
  files saved since the last read appear without pressing Refresh.
- **Layout for a 280px column.** The page's wide rows became a stack, in this
  order:
  - branch, Pull and Push;
  - the message and Commit;
  - the changes, one line each.

  A row puts the file name first and its folder dimmed after it. A full path
  reads "HR\procedure\..." on every row and nothing else. The status is a
  letter, with the word in the tooltip. Export and New branch are sections that
  open on demand, because they're occasional and would push the list down.
  Export stays open while an export runs, so its progress can't be hidden.
  (Export has since moved to a page of its own; see the next section. New
  branch moved into the branch dropdown, issue #29.)

## Database export page (2026-12-21, issue #28)

Export used to be a section of the Source control panel that wrote straight
into the git folder. Two things were wrong with that:

- it overwrote files before anyone saw what had changed;
- its changes landed among whatever was being edited in the folder, so the
  database's drift and the user's own edits came out as one list.

Now the export goes to a temporary folder
(`%TEMP%\HarborfellSQL\Export\<pid>\<n>`), the page compares that with the
branch, and only ticked differences are copied in.

- **What it's compared with: the branch's commit, not the working copy.** The
  request was "the git version in the current branch", and what is committed is
  what other people have. `git::CommittedFiles` lists HEAD under the instance
  folder (`ls-tree -r -z --full-name`, the prefix stripped here rather than
  relying on ls-tree's cwd-relative paths) and reads every wanted blob with a
  single `cat-file --batch`. One process per file took seconds on a schema of a
  few hundred objects. `git::Run` writes stdin and reads stdout on separate
  threads, so a long request can't deadlock on a full pipe.
- **Uncommitted edits are flagged, not compared.** A row whose file shows in
  `git status` is marked, and copying over it asks first. Otherwise the copy
  would silently discard someone's work.
- **The temp export uses the git folder's file names.** `ExportCode` gained
  `lookIn`: an object's existing file is looked for there, and the temp file
  gets the same relative path. Without it, a hand-made `do_it.sql` would
  compare as "only in git" beside a new `DO_IT.prc`.
- **Paths match case-insensitively** (`CompareExport` in Core), and a
  difference carries the branch's spelling, so copying writes over the file
  that's there. NTFS doesn't care about case; the export names files after the
  object (upper case on Oracle).
- **"The same"** means equal ignoring line endings, a BOM, trailing blanks and
  trailing blank lines, or `SameCode`, which is the code tabs' rule. Without
  the first, autocrlf makes every file differ. Without the second, a
  hand-written header that Oracle hands back as `CREATE OR REPLACE EDITIONABLE`
  would be offered as a change nobody wants.
- **Line endings on copy follow the file on disk, not the commit.** With
  `core.autocrlf` (Git for Windows' default) every committed copy is LF while
  the files on disk are CRLF. Judging by the commit would rewrite CRLF files
  as LF. The first version did; the `CommittedFiles` test caught it on a
  machine with autocrlf. A new file gets CRLF, as the editor writes.
- **Deleting is opt-in.** "Only in git" rows start unticked. Objects the export
  couldn't read (a privilege, an invalid package) are dropped from the list
  rather than shown as "only in git": a failed read is not evidence of a drop.
- **A cancelled export compares nothing.** Half an export would make
  everything not yet reached look dropped.
- **The comparison runs on the git worker**, queued behind any pull or push,
  and its answer finds its own workspace by id, like the other git answers.
- **Temporary folders**: the previous export is removed when a new one starts,
  and the process's whole folder when the app exits (`RemoveExportFolders`), which also clears folders left by copies that were killed or crashed.
  Each process has its own folder, so two copies of the app never delete each
  other's.
## Accent

The accent is amber (`#B45309` on light). It is a proposal in issue #2,
picked because green, blue, grey and teal are already taken by the other
apps. Changing it means editing the palette literals in two places:

- `Build\NewAppIcon.ps1` (then re-run it), and the matching `Rgb` literals in
  `DrawAppMark` (`SQLClient.UI\App.cpp`);
- `kAccent*` in `SQLClient.UI\Theme.cpp`.

The environment colours (Development green, Test blue, Production `#C62828`)
are separate, and are the same in every theme.

## The application icon (2026-12-22, issue #80)

Replaced by a harbour-and-fell cylinder in issue #137 (see "A new icon for Harborfell"); this
section describes the log, and how the icon is made, which is unchanged.

- The placeholder was a plain amber database cylinder. The icon is now a cut log of
  ironbark standing on end. The furrowed bark is the side and the amber heartwood, with
  growth rings, is the top. It keeps the cylinder silhouette, so it still reads as a
  database tool. A leaf and a bark-texture tile were considered too; both lost the
  "database" reading, and a leaf at 16px is just a blob.
- Detail is added per size, not scaled. At 16px (the title bar and a small taskbar) it is
  only the silhouette. The pale band comes in at 20px; the furrows and rings come in at
  32px. A furrowed 16px frame was tried, and the furrows only made the side look grey.
- The bark is a mid brown (`#7C5433`), not the near-black of real ironbark. Near-black was
  invisible against a dark taskbar; the mid brown separates from both a black and a white
  background.
- `Assets\AppIcon.svg` is the vector master the issue asked for, for the website and a
  favicon. It is written by the same script from the same numbers as the .ico, rather than
  hand-drawn and rasterised: System.Drawing has no SVG renderer, and a hand-kept SVG beside
  a script-drawn .ico would drift. So edit the script, not the SVG.
- The furrows and band are clipped to the log's outline. Unclipped, the band's stroke stood
  out past both sides. The clip path's `FillMode` is Winding: under the default even-odd
  rule, the overlap of the side rectangle and the bottom ellipse dropped out of the clip.
- The Start Menu shortcut now names the icon (`Icon="AppIcon.ico"`). It looked right before,
  because Windows took the exe's icon, but the issue asked for the icon to be set there.

## Build quirks

- **`Build\NewAppIcon.ps1` needs PowerShell 7.** Windows PowerShell 5.1 leaves
  `$PSScriptRoot` empty when a parameter default is evaluated, so the default
  `-OutFile` fails to bind. DiskSpaceMap's copy of the script has the same
  limit.
- **The output folder is `out\`, not `build\`.** On Windows, `build\` is the
  same folder as the `Build\` scripts folder (paths are case-insensitive).

## Branch dropdown (2026-12-21, issue #29)

The branch button opened a native menu (`TrackPopupMenuEx`) at the mouse
position. That is right for a right-click menu, but from a button it read as
detached from it. A menu can only list, so creating a branch needed its own
section lower in the panel.

It is now drawn by the app (`PaintBranchFlyout`, in SourceControlPanel.cpp),
dropping from the button at least as wide as it, opening upwards when there is
no room below. Its box filters the branches; a name that matches none offers
**Create branch**, as GitHub's picker does, which replaced the New branch
section.

What a native menu did for free had to be done by hand:

- **Keyboard.** `BranchFlyoutKey` takes Up/Down/Enter/Escape before anything
  else, swallows F-keys and Ctrl shortcuts (no running SQL or closing tabs from
  under it), and lets editing keys through to the box.
- **Mouse.** It is modal like a menu: while it is open, `PaintFrame` hides the
  mouse from the page and title bar, so a click outside only closes it.
  Hover moves the highlight only when the mouse actually moves, or a resting
  mouse would undo every arrow key.
- **Closing.** On a click outside, Escape, a pick, the window losing focus, a
  dialog opening, or the button not being drawn (dock hidden, page left).

After review, the other menus moved to an app-drawn component too (issue
#30, next section).

## App-drawn menus (2026-12-21, issue #30)

After the branch dropdown was reviewed, the seven remaining native menus moved
to one component, `App::ShowMenu` (Menus.cpp):

- right-click menus, opening at the mouse: schema tree objects, the editor,
  the results grid, History rows, Database export rows;
- dropdowns, opening under their control at its width: the schema browser's
  schema picker and the connect dialog's instance picker.

Each call site now builds a list of `MenuItem`s (label, a right-aligned hint
such as a shortcut, ticked, enabled, and an action) instead of numbering
commands and switching on what `TrackPopupMenuEx` returned.

- **Modal by layer, not by hiding the mouse.** The branch dropdown hides the
  mouse from the page while it is open. A menu instead takes input layer 3,
  above the dialogs' 1 and 2, so it also works over the connect dialog. A
  click outside it only closes it.
- **Actions run after the menu closes**, deferred, where the native menu ran
  them synchronously inside the call. So a menu whose items point at a tab or
  a result set is closed when those can go away: a new run clears the
  results, a tab closes, or a workspace is removed.
- **Not reproduced:** mnemonics (none of the old menus had any) and
  screen-reader announcements, which no control in this custom-drawn window
  has either.

## Per-user install (2026-12-21, issue #31)

Every install and every self-update raised a UAC prompt, because the package
installed per machine into Program Files, as the house standard says. For this
app that bought nothing: its settings, tabs and logs are all per user already
(HKCU and %LOCALAPPDATA%). So this app is a documented exception to installing
per machine.

- **Package.wxs.** `Scope="perUser"`, installing to
  `%LOCALAPPDATA%\Programs\Harborfell SQL`, where per-user desktop apps go
  (VS Code's user installer, among others). In a user's profile, Windows
  Installer wants an HKCU value as each component's key path (ICE38) and a
  `RemoveFolder` for each folder created (ICE64), so the exe is no longer its
  own key path. ICE91 is suppressed in the wixproj: it warns about all-users
  installs, which this package never does. The built MSI's summary Word Count
  has bit 8 set ("elevation not required"), which is what stops the prompt.
- **Self-update** runs msiexec without `runas`. The local copy of the MSI stays,
  although the reason for it (an elevated msiexec can't see mapped drives) no
  longer applies; the checksum is checked against that copy.
- **The move from 0.1.11.** A per-user package can't see or remove a
  per-machine install: `FindRelatedProducts` searches only the package's own
  context. Both stay installed, with two Start Menu entries, the old one opening
  the old version. On start, the per-user app looks for a per-machine install
  with the same UpgradeCode (`MsiEnumRelatedProducts`, then
  `MsiGetProductInfoEx` in the machine context). If it finds one, it offers to
  remove it with one elevated `msiexec /x`. It only does this when it is itself
  the per-user install (under `FOLDERID_UserProgramFiles`), never from a
  development build.
- **A trap in that removal.** The old package's `util:CloseApplication` asks
  every running `SQLClient.UI.exe` to close, by name, which includes the
  per-user app asking for the removal. While the `msiexec /x` runs, the app
  ignores WM_CLOSE.
- **0.1.11's own updater** still elevates (`runas`) and runs the new per-user
  MSI. That installs it for the same user, but its relaunch watcher waits for
  the *Program Files* exe to change version, which never happens. So after
  that one update the app closes and doesn't reopen; start it from the Start
  Menu. It then offers to remove the old copy.
## Caption buttons drawn twice (2026-12-21, issue #32)

The minimise/maximise/close glyphs looked doubled. The window extends its DWM frame over the
whole client area (-1 margins, for the Mica backdrop), and DWM still draws its own caption
buttons in that glass, a few pixels from the ones `PaintCaptionButtons` draws. Proved by a
build that skipped our glyphs: Windows' buttons were still on screen. Fix: create the window
without `WS_SYSMENU`, so DWM draws no caption buttons. Alt+F4 still closes the window. Only the
Alt+Space menu is lost, which the app never used. Rejected: dropping ours for DWM's, whose
size and hover would not match the title bar. DiskSpaceMap creates its window the same way
and likely has the same issue.

## Schema browser tabs (2026-12-21, issues #33, #34, #35)

The object panel's Columns / Indexes / DDL switch became a tab strip. Each engine and object
type now gets its own list of tabs (`DetailTabsFor` in Core). A tab an engine can't answer is
left out rather than shown empty.

- **One loader, per-engine SQL.** `LoadObjectDetail` (Data) runs a tab: the script for
  Source, Body and DDL, the top rows for Data, and otherwise the engine's `DetailQueries`.
  Those are a list, most capable first. The first query that succeeds wins, so a query that
  needs a newer server or a DBA view can fall back to a plainer one. A server error comes
  back as text on the tab, never as `MetadataFailed`, so one unreadable tab doesn't blank
  the panel. `LoadTableDetails` now also catches a DDL failure for the same reason: the test server's
  broken `DBMS_METADATA` (issue #25) used to lose the columns with it.
- **Oracle traps found against dbserver:**
  - aliases over 30 characters fail with ORA-00972 before 12.2;
  - LONG columns (`SEARCH_CONDITION`, `HIGH_VALUE`, `COLUMN_EXPRESSION`) can be selected
    but not wrapped in `NVL` or put in a `UNION`;
  - `ALL_AUDIT_POLICIES` is a public synonym over a view that isn't there, so the
    auditing fallbacks drop one source at a time instead of all at once.
- **MySQL has no dependency catalog.** Used by is a `LIKE` search of view, routine,
  trigger and event definitions. Views are searched for the backquoted name, which is exact
  because MySQL stores views rewritten. The other definitions are plain text, so a
  mention in a comment counts.
- **SQLite** gets sizes from `dbstat`, now compiled in (`SQLITE_ENABLE_DBSTAT_VTAB`).
- **Grids are the results grid.** Each tab keeps a `ResultSet` in a `std::map`, whose
  nodes keep their addresses, because the grid menu holds a pointer to it. `ShowObject`
  closes any open menu before it clears the map.
- **Tests:**
  - every tab of every object type on SQLite;
  - read-only on the house MySQL server: tabs of objects that already exist, nothing
    created;
  - on the Oracle test schema: creates `SQC_T_D*` objects, checks every tab, then drops
    them.
- **Report an Issue (#35)** opens `issues/new/choose` in the browser. The page needs a
  GitHub login with access to the private repository.
- **Grid column widths.** The results grid's width estimate (characters × average width) cut
  short upper-case values, which is all of Oracle's dictionary. Values within two characters
  of a column's longest are now measured with DirectWrite, at most eight per column. This
  helps the editor's results too.

## Monitor: Sessions and Locks (2026-12-21, issue #48)

**Shared code.** The pages reuse the schema browser's tab machinery rather than
having their own.
- `Connection::MonitorQueries` returns `DetailQuery` lists, most capable first,
  exactly like `DetailQueries`.
- `LoadMonitor` runs them through the same `RunFirst` fallback loop. That loop
  was factored out of `LoadObjectDetail` for this.
- The UI keeps each page's grid as a `BrowsedDetail`, so the results grid,
  copy, the grid menu and double-click-to-open come for free.

**Which connection.** Both pages run on the metadata connection. The usual
reason to open Locks is that your own query is stuck, and that query holds the
query worker.

**Oracle.**
- `V$SQLAREA`, not `V$SQL`, supplies a session's statement text. `V$SQL` has
  one row per child cursor and repeated the session.
- A TX lock names no object. A session waiting for one records the object in
  `V$SESSION.ROW_WAIT_OBJ#`, which is what the Locks page joins on for waiters.
  That gives "who is stuck on ORDERS" rather than a bare transaction id.
- `DBA_OBJECTS` is tried first and `ALL_OBJECTS` second.
- The app_test login has no `V$` privileges. Its test checks that the refusal
  comes back as an ORA- error in the grid's `error` field, not as an exception.

**MySQL.**
- MySQL 8 removed `INNODB_LOCKS`. MariaDB never had `performance_schema.data_locks`.
- MariaDB's `INNODB_LOCKS` lists a lock only while someone waits for it. So the
  fallback is one row per open transaction, joined to what it waits for and
  who blocks it. That also answers "who left a transaction open".

**Auto-refresh.**
- The interval is a setting (`MonitorRefreshSeconds`, 0 = off).
- A 1-second timer runs only while a Monitor page is showing with auto-refresh
  on. The page compares the grid's `loadedAt` with the interval.
- An idle app never polls the server.
- A refresh keeps the grid's scroll and selection when the column count is
  unchanged. Otherwise every 5-second reload would throw the user back to the top.

**Menu.** Monitor is a group header, not a page. Its open/closed state is
remembered (`NavMonitorOpen`). When the group is closed over the page on
screen, the header takes the selected look.

## Kill session (2026-12-21, issue #59)

**Where the session comes from.** The monitor queries declare which column holds the session
id and, on Oracle, the serial#: `DetailQuery::sessionColumn` / `serialColumn`, set next to the
link columns. They are not found by column name.
- Oracle's Locks query gained a Serial# column for this, which moved its object columns one
  to the right.
- `KillStatement` lets only digits into the SQL, because the values are grid cell text.
  Oracle needs both values, since a SID alone is reused by the next login.

**Offering the command.** A menu item captures the session (`App::KillTarget`), not the row
number. With auto-refresh on, the grid can reload between opening the menu and clicking the
item, and the same row number would then be another session. The confirmation captures the
statement for the same reason.

**Running it.**
- On the metadata connection, like the pages. Kill exists for the case where the user's own
  query is blocked on the query worker.
- Before running, it asks the server for its own id (`OwnSessionQuery`) and refuses to kill
  the connection the page reads through.
- Failures come back as a `Killed` event with the server's words; the page refreshes either way.

**Oracle details.**
- `IMMEDIATE` is always used. Without it, a session in a long call is only marked KILLED and
  keeps its locks until the call returns, which defeats the purpose.
- Cancel uses `ALTER SYSTEM CANCEL SQL` (18c and later). An older server answers with its own
  error.

**Tests.**
- MySQL KILL is never run in tests: the only MySQL server is the house one.
- Oracle's statements are proved to parse by aiming them at the test's own second
  connection with serial# 0. app_test has no ALTER SYSTEM, so the server answers ORA-01031,
  which is not a syntax error.

## Renamed to Ironbark SQL (2026-12-21, issue #60)

The app is going public and open source, and it gets its own name. Every mention of the
former name has gone from the product and the source, with one exception:
`SQLClient.UI\FormerName.cpp`. It has to name the old registry key and folder to move a
user's things out of them.

**The move.** It runs first thing in `wWinMain`, before anything reads settings.
- **Settings.** `RegCopyTreeW` merges the old key into `HKCU\Software\IronbarkSQL`, and then
  the old key is deleted. So "the old key still exists" is the whole test for "not moved
  yet". The new key can't serve as that test: the installer writes its own two values
  there before the app first starts. A failed copy leaves the old key, and the next start
  copies again.
- **Installer components.** Their key paths moved, so they got new GUIDs.
- **Passwords.** Saved passwords and the assistant key are DPAPI blobs bound to the Windows
  user, not to the key they sit in, so they still decrypt after the move.
- **Tabs and history.** The folder moves with a single `MoveFileExW`. It is on the same
  volume, so this is a rename: all or nothing.
  The screen test showed the rename fails when an older copy is still running: it holds
  `history.db` open. Meanwhile the new copy creates an empty `history.db` of its own. So the
  folder is then merged file by file, and whatever is still in use stays behind. A
  `FormerNameMovePending` value under the new key records that the move did not finish.
  - While that value is set, the next start lets the **old** files win clashes. The real
    history replaces the empty one, and the replaced file's `-wal`/`-shm`/`-journal` files
    are deleted, so a stale journal is not replayed into it.
  - Without the value, a clash keeps the new file.
- **Clean-up.** The empty parent key and folder are removed, but only if nothing else
  lives there.

**Upgrades.**
- The installer keeps its UpgradeCode, so 0.1.15 upgrades in place. The exe keeps its
  name, so the installer's CloseApplication still finds a running copy.
- Copies of 0.1.15 read the old update share. So `BuildAndPackage.ps1 -AlsoPublishTo
  <old share>` publishes this one release there as well. The old path is typed on the
  command line, not written in the script.

**Tests.** The MySQL tests used to read a hard-coded organisation registry key. Now the
environment variable `SQC_TEST_MYSQL_KEY` names the key. Setting it once per machine keeps
the password in the registry and off every command line.

**Not renamed.** The repository, the CMake projects (`SQLClient.*`) and the exe
(`SQLClient.UI.exe`) keep their working names. None of them carries the former name.

## The assistant and git (2026-12-21, issues #62 and #63)

**Out of credit (#62).** An API account with no credit gets a plain 400
`invalid_request_error`, not a 402 and not an error type of its own. Only the
message tells it apart ("Your credit balance is too low..."), so it is matched
loosely on "credit balance".

The API's own text sends people to "Plans & Billing". That reads as the claude.ai
subscription page, which sells usage credits the API doesn't use. Someone bought
those and still got the error. So the app now says plainly that API credit is
separate from a Pro or Max plan and is bought with "Add funds" in the Claude
Console, and the error carries a button to the Console. The button opens the
Console's front page on purpose: billing has moved out of the Console's
Settings once already, and a deep link that moves again ends on a 404.

**Git tools (#63).** The assistant has the git folder of the connection's
instance, the same folder the Source control panel shows.

- **Reads** (status, log, diff, a file at a commit, fetch) run on the git worker
  straight away.
- **Changes** (commit, push, pull, create branch, switch branch) each open a
  dialog first. Once approved, they go through the same `git::` calls as the
  panel's buttons, and the panel refreshes the same way. Declining goes back to
  Claude as an answer, not an error, and the system prompt tells it not to retry
  unasked.

What keeps it inside its box:

- **Arguments.** Every argument reaches git.exe as an argument, so each one is
  checked first. A revision can't start with `-`, can't contain `:` or
  whitespace, and can't be a range. A path is relative, has no `..`, no drive,
  no wildcards and no pathspec magic.
- **The folder.** log, diff and show always run with a pathspec inside the
  instance folder, so another instance's files in a shared repository are never
  read. `git show rev:./path` is relative to that folder, not to the repository
  root.
- **External programs.** diff and show pass `--no-ext-diff --no-textconv`, so a
  program configured in the repository doesn't run on Claude's behalf.
- **Personal data.** Author names go to Claude only at "Schema and data", and
  email addresses never.
- **Commits.** A commit can name only files that are actually changed. They are
  matched against a fresh status, which is then committed by its own paths.

Things the screen test changed:

- **Fresh status.** The commit first worked from the panel's cached status, which
  is only as fresh as the panel's last refresh. A file changed outside the app
  made it say "nothing to commit" while `git_status` (which reads fresh) showed
  the change. Every change operation now takes a fresh snapshot before its
  dialog opens.
- **Edit first.** A text box inside the dialog doesn't work, because the dialog
  swallows the editing keys. Commit messages can also run to several lines. So
  the commit dialog shows the message and the files read-only, with three
  buttons:
  - **Commit**;
  - **Edit first**, which puts the message and exactly those files, ticked, into
    the panel's commit box;
  - **Cancel**.

  The dialog gained an optional third button for this. With three buttons,
  Escape presses the third.
- **Enter.** A dialog can now open by itself while the user is typing in the
  chat. So Enter doesn't press the dialog's main button in its first 0.6
  seconds; an Enter meant for the chat box must not approve a push.
- **One dialog at a time.** A second dialog would replace the first, and the call
  waiting on the first would never be answered, so a second request is refused.
- **Late approvals.** An approval that arrives after the turn was stopped does
  nothing (`ToolWaiting`).

Left out on purpose: force-push, reset, rebase, merge and deleting a branch.
Each can lose work, and asking the user to do them in their own git costs
little. The screen test also showed Claude unable to read a file that was never
committed, so `git_show_file` with an empty revision reads the file as it is on
disk. Comparing git with the database came later (issue #67).

## Git approval levels, the code status chip and the scroll bounce (2026-12-21, issues #64, #65 and #66)

**Approval levels (issue #64).** Approving every commit Claude made became a
chore. A single on/off switch was too coarse: a commit is local and easy to
undo, but a push reaches other people. So there are three levels, in
`assistantGitApproval`:

- **Ask every time** (0, the default);
- **Commit freely** (1): commit, create branch and switch branch run at once;
  push and pull still ask;
- **Don't ask** (2).

Two cases always ask, whatever the level:

- **Production connections.** This matches the confirmation for DML and DDL.
- **A commit when a tab with unsaved changes holds one of its files.** The
  commit takes the file on disk, so the user would otherwise commit something
  other than what they see.

The system prompt tells Claude which changes run without asking. Otherwise it
tends to say "I'll ask you to approve…" when nothing will appear.

**Status chip (issue #65).** The "Differs from the database" banner sat above
the editor. It came and went as the comparison ran while typing, and each time
it pushed the text down a row, so the user lost their place. The status now
lives in the tab row, which is always there anyway:

- a chip beside the tabs, holding a mark, a title and action buttons;
- a coloured mark on each code tab, so a tab that isn't active still shows its
  state.

The row is narrow when both side panels are open, so the chip steps down:

1. a named primary button, the title and the icons;
2. without the title;
3. icons only;
4. the mark alone, which opens a menu of the same actions.

The tabs are guaranteed about 120 px each (at most 200 px in all) before the
chip takes any room.

The screen test also found an old bug that the chip only made more likely. When
the tabs overflowed, the strip always started at the first tab, so the active
tab could be off the end with nothing visible to click. The strip now starts
late enough for the active tab to be drawn.

**Scroll bounce (issue #66).** The Source control panel, Settings and
Connections pages kept their scroll offset unclamped until the next layout
pass. A wheel at the end pushed the offset past the content for one frame, so
it was drawn there and then snapped back, which looked like a bounce. Each
page now clamps the offset straight after the wheel, using the content height
from the previous frame. The screen test compared frames while wheeling past
the end and found 0 differing pixels.

## The assistant compares git with the database (2026-12-21, issue #67)

Before this, Claude could read git and the schema, but comparing the two meant calling
`get_ddl` and `git_show_file` per object and judging the difference itself. That was slow,
and it disagreed with the app: the database rewrites the `CREATE` header and adds `DEFINER`,
so Claude would call objects different that the code tabs said matched.

`git_compare_database(schema, object)` is the Database export page's comparison, reused:

1. The session's metadata connection exports the schema into a temporary folder under the
   export root, with the git folder as `lookIn`. Each object's file therefore comes out under
   the name and extension the folder already uses.
2. On the git worker, `CompareCodeWithGit` (Data/AssistantGit.cpp) reads that folder and
   `git::CommittedFiles`, then runs `code::CompareExport`. The rules are the same as the
   page's, so the two can't disagree.
3. The temporary folder is removed.

Decisions:

- **One schema per call.** It is the connection's default schema when none is given. On
  Oracle "every schema" includes the system ones, and a tool call that takes minutes helps
  nobody.
- **Against the last commit, like the page.** That is what other people have. Files with
  uncommitted edits are listed too, and their copy in the folder is compared with the
  database. The usual question is "I edited it: does the database have my version yet?".
- **Each line says what it means, not just the facts.** The first screen test edited a file
  outside the object (a comment after the `/`), which the comparison rightly ignores. The
  line said only "the folder's copy matches the database", and Claude concluded the commit
  was out of date, although the commit matched as well. Each case now spells out its
  meaning, such as "the edit is in neither the database nor the commit".
- **Read-only, so no approval.** Making the two match stays with the user, from the code tab
  or the Database export page.
- **Objects whose source couldn't be read are counted but not listed as "only in git".**
  The page treats them the same way: a missing export is not evidence of a dropped object.
- **ExportFinished routing.** The session event goes to `OnAssistantCompareEvent` first,
  keyed by request id in `Workspace::assistantCompares`. The page's own export never sees
  Claude's.

Tested on screen against the test server's ACME schema (37 objects) with a throwaway copy of the
repository, in three states: all match, an uncommitted edit, and a committed difference.

## Lost keys after Ctrl+N, locks as an open transaction, anchored header menus (2026-12-21, issues #55, #54 and #53)

**Lost keys after Ctrl+N (issue #55).** A new tab's editor takes the keyboard when a frame
draws it. After Ctrl+N the next frame waited for `WM_PAINT`, and Windows delivers paint
messages after queued input. Characters typed in that gap went to the old focus, or were
dropped when nothing was focused, as on the Monitor page where #55 was seen. The first F9 then
ran a tab that had nothing in it yet. Two changes fix it:

- Every handled shortcut runs a frame at once (`FrameNow`), so the new editor exists and holds
  the keyboard before the next `WM_CHAR` arrives.
- Ctrl+N releases the keyboard from wherever it was, the search box or the chat input
  included. Ctrl+N means "let me type a query".

**Locks as an open transaction (issue #54).** The session only marked a transaction dirty
after a modifying statement. `LOCK TABLE` and `SELECT ... FOR UPDATE` change nothing, but their
locks block other sessions until Commit or Rollback. So the header said "no open transaction"
while the Locks page showed a TM lock. The fix:

- `sqc::HoldsLocks` recognises those statements from lexed tokens, so a comment or a string
  saying "for update" doesn't count.
- The session tracks `locked_` beside `dirty_`. The UI gets `pendingChanges` (either one) and
  `locksOnly`: the prompts stay the same, only the words change ("an open transaction holding
  locks").
- MySQL's `LOCK TABLES` is deliberately left out. Those locks aren't transactional, since
  `UNLOCK TABLES` releases them and COMMIT doesn't, so offering Commit would mislead.
- SQLite has no row locks, so its `FOR UPDATE` counts for nothing.
- The Oracle test on the test server checks the whole sequence: locks only, then a real change, then
  rollback, then `FOR UPDATE`.

**Anchored header menus (issue #53).** `PageHeader` reported which command was clicked but
not where its button was. It can now return the button's rectangle, and the Monitor's
auto-refresh menu drops from its button. That is the only header command that opens a menu.
The other menus without an anchor are right-click menus, which belong at the mouse.

## Find and replace in the SQL editor (2026-12-22, issue #83)

- The searching is in Core (`Find.cpp`), on offsets into `TextBuffer::GetText()`. Whole word,
  regex groups, wrap-around and replace-all are tested there (`FindInEditorText`,
  `FindNextAndReplace`). The UI's `EditorFind.cpp` only keeps the bar's state and turns
  matches into selections.
- One bar for the app, not one per tab. It searches the tab that is showing and keeps its text
  when the tab changes, as in Toad and Notepad.
- **Replace all is a single `TextBuffer::Replace`**, from the first match to the end of the
  last, so one Ctrl+Z undoes it. One `Replace` per match would have been one undo step each.
- **Whole word treats `$` and `#` as word characters.** Without them, searching for `V` as a
  word stopped inside `V$SESSION`, and `SID` inside `SID#`.
- **A selection taken from the editor is escaped when Regex is on.** Otherwise selecting
  `v$session` and pressing Ctrl+F searched for "v" at a line end.
- **The bar overlays the editor.** It doesn't push the editor down. Issue #65 took a
  text-moving banner out of the code tabs, and the bar opens and closes too often to move the
  text each time. Two things make the overlay work:
  - `EditorView::overlay` gives the mouse over the bar to the bar, so clicking a button doesn't
    move the caret.
  - `EditorView::topInset` starts the text below the bar while it is open, as VS Code does. The
    first screen test showed why: the selected match was on line 1, right under the bar.
- **Matches are drawn only for the revision they were found in.** The editor handles the
  keystroke after the page has updated the matches, so for one frame the offsets are stale and
  would tint the wrong text.
- **Narrow layout.** Below 500 px, the options and the count move to a row of their own. Beside
  an open assistant panel the editor is about 330 px wide. With everything on one row, the find
  box collapsed over the options and pushed `.*` off the bar (seen in the first screen test).
- **Typing in the box selects the first match from where the search began** (`origin`). Each
  letter then refines the same place instead of skipping ahead. When the user moves the caret
  themselves, the origin moves with it.
- Replace with nothing selected first goes to the match, and the next press replaces it, so
  nothing is replaced unseen.

## The Connections page in groups (2026-12-22, issue #81)

- Both tabs' forms are in titled groups (`FormGroup`, PageCommon.cpp): a title, what the group
  is for beside it, and a rule. The long "label · explanation" hints the fields had are
  mostly gone, because the group says it once. Groups that don't apply to the engine are
  left out (Security on Oracle, Sign-in on SQLite) rather than shown empty.
- Oracle has no Security group. The app has no TLS setting for it: an Oracle client's
  encryption is configured in sqlnet.ora, outside the app. An empty group would suggest
  there was something to set.
- Instances got the Connections tab's frame: the same margins, Delete in the title row, and a
  fixed footer with the primary button on the right. Before, its buttons followed the last
  field, so they moved when the engine changed.
- Narrow windows: the engine and environment chips wrap instead of clipping, and Test
  connection drops its words (icon and tooltip) before it would run under Cancel. Both were
  found at 1000 px wide, and both were there before the regrouping.
- The groups cost about 120 px of height, so at the default size the Connections form now
  scrolls for MySQL with the assistant on. The spacing was tightened once (gap 8, header 36)
  to keep that small. A two-column form at wide sizes was considered and dropped: the fields
  stop reading top to bottom, and Tab order would zigzag.

## Grants, synonyms and schema commands (2026-12-22, issues #46, #47)

- **Grant without a picker.** The issue asked for a grantee picker and privilege checkboxes.
  The grants ship as the common sets (SELECT; read and write; EXECUTE) and ask for the grantee
  as text, using the same Prompt then confirmation as every other action. Anything finer is
  Open in editor away. A picker needs a dialog with a list, and a catalog read of users and
  roles (or mysql.user, often not readable). It's worth doing if people ask, not as the first
  cut. `InputKind::Grantee` takes PUBLIC or a name on Oracle; on MySQL, user@host, where a
  missing host is `%`, as GRANT reads it.
- **Revoke takes what the catalog says**, so nothing typed is trusted. The privilege must be
  letters and spaces only. A MySQL grantee must already be in the `'user'@'host'` form
  information_schema writes; anything else gives no action rather than a statement. MySQL's
  "whole schema" rows revoke `ON schema.*`, and its routine rows `ON PROCEDURE` / `FUNCTION`.
- **Schema DDL** runs as one query on the metadata connection (`SchemaDdlQuery`). A
  `WITH FUNCTION` wraps `DBMS_METADATA.GET_DDL`, so the transforms can be set per call:
  REF_CONSTRAINTS off, so the foreign keys come in their own section after every table
  exists, then back on. The DDL tab shares that session and must still show a table's foreign
  keys; the Oracle test checks it does. An object the function can't read becomes a
  `-- type name: error` line in the script, not a failed export. It answers through
  `QueryResult`, so its request numbers start at 2^40, clear of the call dialog's.
- **Schema actions** use the same framework with an object that has only a schema. `followUp`
  opens a query once the action succeeds: Recompile lists what is still invalid, which the
  issue asked for. That list goes to an editor tab, so the per-object actions are not on its
  rows. A filtered view in the browser itself would be the way to get them.
- MySQL has no schema commands beyond the export. Analyzing every table would be a loop over
  information_schema in a procedure the app would have to create.

## Table, constraint and index actions (2026-12-22, issues #43, #44)

- **Constraints are not objects** in the browser's model, so they get their own target,
  `ConstraintInfo` (table, name, kind), and `ActionsForConstraint`. The UI reads it from a
  Constraints or Referential row by column name ("Constraint", "Type", "Direction"), not by
  position. A "Referenced by" row's key belongs to the other table, the one the row names.
  The action runs against that table, so the browser reloads it and the tab shows the new
  status.
- **Primary and unique keys with foreign keys pointing at them.** The issue asked for a
  warning before a disable or drop that would fail. Looking the references up first means a
  second catalog round trip for every menu. Instead the effect says so, and the
  "with foreign keys" variant (CASCADE) sits next to it. The Oracle test checks that the
  plain disable really is refused and that the cascade works.
- **Results that matter.** CHECK / OPTIMIZE / REPAIR / ANALYZE TABLE answer with a report,
  and a count is only its answer, so `resultInEditor` sends them to a new editor tab, where the
  result shows. `readOnly` ones (count, CHECK) skip the confirmation, since nothing changes.
- **Blocks that read the catalog when they run.** Rebuilding unusable indexes and switching
  the referencing foreign keys are PL/SQL loops over ALL_INDEXES / ALL_CONSTRAINTS, not
  statements listed when the menu opened, so they act on what is true at run time. The
  confirmation still shows the whole block.
- **Generated DML** is in Core (`GenerateStatement`) and tested per dialect. SQLite runs the
  output for real in the test: unbound `?` are NULL there, which shows it parses.
- Not done: comments on columns. They need a column target in the Columns tab; they go with
  the next round of tab-row actions.

## Trigger, compile and sequence actions (2026-12-22, issues #42, #45)

Added to `actions::ActionsFor`, so the tree, the object list, a detail tab's rows and the
Actions dropdown all have them at once.

- **Values first.** `Action::input` (Integer, Name) makes the UI ask before the confirmation,
  and `WithInput` writes the answer over `{input}` in the statements. The confirmation then
  shows the exact SQL that runs, as every other action does. Only digits get into an Integer.
  A Name is upper-cased and left unquoted when it is a plain Oracle identifier, since quoting
  "new_name" would make it case-sensitive. MySQL and SQLite names are always quoted.
- **Several rows.** `ActionsForMany` keeps the action ids every selected object has, and joins
  their statements, run with stop-on-error. Mixed types give nothing. Actions that ask for a
  value are left out, because one restart value for three sequences is a slip, not a feature.
- **Compile errors.** ORA-24344 (success with compilation errors) was already turned into a
  failure for CREATE. `CompileErrors` now reads `ALTER <type> name COMPILE [SPECIFICATION|BODY]`
  too, and for a package's plain COMPILE it reads both parts. Body lines are labelled, since
  the two parts number lines separately.
- **Used by in the confirmation.** The list is loaded fresh when the dialog opens. A Used by tab
  loaded minutes ago is not trusted, and the object may not be the browsed one. The session's
  Detail event is matched against `usedByWait`, as well as the browsed object, and the note is
  updated if the same dialog is still open.
- **Refresh.** An action on a row of the open object's tab, such as a trigger in its table's
  Triggers tab, now reloads the open object. Before, only an action on the object itself did,
  so a disabled trigger kept showing ENABLED. It reloads only when the Schema browser is the
  page in use, because ShowObject navigates there.
- MariaDB sequences take `RESTART WITH n`; Oracle takes `RESTART START WITH n` (18c+). The
  older increment-and-back trick was rejected: it changes the sequence twice behind the user's
  back, and races other sessions taking numbers.

## Schema browser actions (2026-12-21, issue #41)

The framework that #42 to #47 build on. Core's `sqc::actions::ActionsFor(engine, object)` lists
what can be done to an object and builds each action's SQL. It is pure, so the tests cover
every engine. An action the engine doesn't have is not in the list, rather than offered and
failing: MySQL can't drop an index without knowing its table, and SQLite has no procedures.

The UI side is `SQLClient.UI/ObjectActions.cpp`:

- **Where actions are offered.** Actions are appended to the object menu, so the schema list
  and the editor's object tree get them. They also go first in a detail tab's row menu, via
  `DetailRowObject`, which `OpenDetailRow` now shares, and in an Actions dropdown beside the
  object's name.
- **The confirmation.** It shows the effect in plain words, then the SQL in the editor font,
  with Run, Open in editor and Cancel. The words come first because "DROP TABLE x" is easy to
  read past, and "every row in it" is not.
- **Production.** The second confirmation (issue #9) follows Run, as it does for the editor.
- **Running.** An action runs on the session's query connection, like the editor, so it waits
  its turn, stops with Ctrl+Break and goes to History. It is its own run (`objectAction`, keyed
  by run id), not a tab. We considered running it in the active tab, which would have given
  messages for free, but a drop made from the schema browser shouldn't wipe the results the
  user has open in the editor. `HandleEvent` gives the run's events to `OnObjectActionEvent`
  first, keeping only what the run says about the transaction.
- **Afterwards.** The tree reloads. An object that is gone stops being shown; otherwise its
  details reload. The schema browser's caption says how it went, and a failure opens a message
  with the error and the SQL.
- **Destructive actions.** They come last in a menu, after a separator, and have a red button.

Drop is the first action: one statement on every engine, so it exercises the whole path. It
doesn't add CASCADE or PURGE. On Oracle a dropped table stays in the recycle bin, and the
confirmation says so.

The screen test turned up a dialog problem. The first version put the effect text and the SQL
in one monospace message. The effect then read like code, and the box, sized by counting line
breaks, cut off the SQL that the effect text had wrapped down past the bottom. `DialogState`
now has a `note`, shown as prose above the monospace box, and the box is measured with
wrapping on. Ctrl+C in the dialog still copies only the SQL.

## The assistant changing the database (2026-12-22, issue #69)

Until now the assistant could only read and propose SQL. Asked to create a function, it wrote
the function and told the user to run it. The user wanted the experience of an agent with
an Oracle MCP connection: it makes the change itself, with an autopilot setting like Claude
Code's mode picker.

**Two settings, each doing one job.** The connection's assistant level gains **Full access**
as its fourth step. That level is the ceiling, and it is chosen deliberately in the connect
dialog. The chat's **mode** (Read only, Ask, Auto data, Auto) is the everyday choice, and
each profile remembers its own (`AssistantMode` in the profile's key; the default is Ask). We
considered a single setting with more steps. It was rejected because it would make
"switch to Auto for this task" and "this connection may never be changed" the same click.

**The app decides, not Claude.** `CheckStatement` (Core) reads one statement's words, using
the lexer, so comments and literals don't count. It classifies the statement as Read, Data,
Structure, Code or Destructive. `ApprovalReason` combines that with the mode, the environment,
the pending transaction and autocommit. Whatever it returns is the dialog's first line. The
system prompt only describes the rules, so Claude can tell the user what will happen; a
prompt is not where a safety rule can live. The user's choices for the rules that always ask:

- **COMMIT** always asks, so the last checkpoint is always the user's.
- **Destructive statements** always ask: DROP, TRUNCATE, ALTER ... DROP, CREATE OR REPLACE
  TABLE, and DELETE or UPDATE without WHERE.
- **Production** asks for every change.

Two more cases follow from "commit is the user's":

- **DDL while changes are pending** asks, because Oracle and MySQL commit them first.
- **A change with autocommit on** asks, because it would commit itself.

So no mode ever commits without the user.

**What the word scan can't see.** A block is checked for COMMIT, ROLLBACK, DROP, TRUNCATE
and dynamic SQL (EXECUTE IMMEDIATE, DBMS_SQL), any of which makes it ask. A CALL of a
procedure can't be looked into, and Auto runs it. The README says so. Creating code is not
running it: a `CREATE OR REPLACE PROCEDURE` whose body commits is Structure, not risky.

**Where it runs.** Statements run on the session's query connection, as the editor's do:
same transaction, History, Ctrl+Break, and Stop in the chat cancels. This is the same path the
schema browser actions take (issue #41). The run's events go to `OnAssistantRunEvent`, not to
a tab. We considered running in the chat tab's editor as if the user had pressed F9, which
would have filled the grid for free. It was rejected: it would replace what the user has open
there, and it would make a run Claude started look like one the user started.

**One at a time.** `run_statement`, `commit` and `rollback` calls queue in the workspace
(`assistantWrites`) and go one at a time. Each may need the dialog, and the session runs one
thing at a time anyway. A call made while the user's own statement is running is answered
"busy" rather than waiting, so Claude can say so.

**What Claude gets back:** up to 50 rows, the rows affected, or the error. Oracle compile
errors come with the error, from the warning path `OracleConnection` already had. The result
also says whether the transaction now holds uncommitted changes or locks.

## The assistant never changes Production (2026-12-22, issue #70)

Issue #69 treated Production as "every change asks". The user's rule is stronger: the
assistant never changes a Production database. Changes reach Production only as
change-request scripts in git (issue #71), deployed by their own DevOps runner with SQL*Plus,
independent of Harborfell.

So `EffectiveAccess` caps Full access at Schema and data while the profile is Production. The
change tools are then never offered there, and the connect dialog offers only three levels.
The stored value is kept: a connection taken off Production gets its Full access back, and
marking a connection Production can never leave the assistant able to change it.
`StartAssistantWrite` also refuses on Production, so a call that arrives anyway (an old
conversation, a stale tool list) still does nothing. The approval rules for Production in
`ApprovalReason` are left in place as a third layer.

## Change-request scripts (2026-12-22, issue #71)

The user's rule: a database changes only through scripts kept in git, so that what ran on
Test is exactly what their DevOps runner later runs on Production with SQL*Plus. On an Oracle
connection whose instance has a git folder, `run_statement` is therefore not offered at all.
Four tools replace it (`ToolGroup::ChangeScripts`, `SQLClient.UI/ChangeScriptTools.cpp`):
`set_change_request`, `write_object_file`, `write_step` and `run_step`. Commit and rollback
stay.

- **Code is never in a step.** The user maintains code in the object files (`ACME\function\
  X.fnc`), and a DDL step names them with `@@../../../ACME/function/X.fnc`. `write_step`
  refuses a `CREATE` of any code kind and an `@@` to anything that isn't an object file, or
  to one that doesn't exist yet.
- **Read as SQL*Plus reads it** (`SQLClient.Core/ChangeScripts.cpp`). The line-based parser
  sees SQL*Plus commands only between statements. It decides whether a statement is still
  open from the lexer, not by looking at the line: a `;` ends SQL, but inside a PL/SQL unit
  (as `IsPlSqlBlock` says) only a `/` line does. Three things SQL*Plus would do differently
  from the editor are refused rather than run another way: a `/` straight after a `;`-ended
  statement (SQL*Plus runs the buffer again), a blank line inside a SQL statement (SQL*Plus
  ends the statement there unless `SQLBLANKLINES` is on), and an unterminated last
  statement (SQL*Plus never runs it). `CONNECT`, `HOST`, `!` and `$` are refused outright.
  Formatting commands (`SET`, `PROMPT`, `WHENEVER`, ...) are skipped; `SET TRANSACTION`,
  `SET ROLE` and `SET CONSTRAINTS` are SQL.
- **Whose file it is.** Writing files doesn't ask: the database hasn't changed, and the Source
  control page shows every write. What protects the user's work is that a file with
  uncommitted changes the assistant didn't make, or one open with unsaved edits, is never
  overwritten. The set of files the assistant wrote lives in memory per connection. We
  considered persisting it, but a file the user then edits by hand would still look like the
  assistant's. After a restart the user commits (or discards) first.
- **Running a step.** `ExpandScript` follows the includes (depth 8, no cycles, never outside
  the instance root), and `CheckScript` folds every statement's `CheckStatement` into one.
  The approval is then the same `ApprovalReason` as `run_statement`. A `COMMIT` in the step
  is a risk, so a DML step always asks: the commit stays the user's. The run uses
  `stopOnError`, as `WHENEVER SQLERROR EXIT` would. Claude gets one line per statement with
  its file and line, and Oracle's compile errors on a failure. Afterwards a separate tracked
  run puts `CURRENT_SCHEMA` back where the user had it.
- **Rejected:** letting `run_step` take SQL text and writing the file as it runs. Then the
  file and what ran could differ by the time the user looks, and the point of the design is
  that they can't.

Found screen-testing:

- The API takes at most 20 `strict` tools. Before this change the full set was exactly 20;
  with the four new tools it was 23, and every request failed with a 400. The six read-only
  git tools are no longer strict: their inputs are paths and revisions, and
  `ValidateToolInput` checks every call in the app anyway. A test keeps the count at 20 or
  fewer.
- `NextAssistantWrite` runs from `Defer`, after the frame, and didn't invalidate. With
  `run_statement` the session's events always repainted soon after. The file tools answer at
  once, so the window showed nothing new for minutes, including an open `run_step` dialog.
  An unseen dialog's Run button could still be clicked, and in testing one was, by a click
  aimed elsewhere. It now invalidates after every write it starts.

## Change requests: a branch each, their files a click away (2026-12-22, issue #72)

- **`_Scripts` is no schema.** `code::ParsePath` is what the Database export page,
  `git_compare_database` and the code-tab lookups all use to say which file is which object.
  Before this, a step file missed the layout only because `2026\1234` isn't a kind folder; a
  3-part `_Scripts\view\x.vw` would have been read as schema `_Scripts`. It now refuses
  `_Scripts` (`code::kScriptsFolder`, which `scripts::kFolder` is) outright.
- **A branch per change request, offered.** `set_change_request` asks, when the current
  branch isn't `cr/<id>`, whether to create it from HEAD or to switch to it (a local branch, or
  one tracking `origin/cr/<id>`). The tool isn't answered, and the write queue doesn't move,
  until the git operation finishes, so every file the following calls write lands on the
  branch the user chose. The folder is looked up only after the switch, because an existing
  change request's folder may exist only on its branch. Declining is remembered per change
  request for the session. We considered creating the branch without asking. Rejected: the
  user's runner deploys from what they merge, so how branches are used is their workflow, not
  the app's. And Claude is told to leave change-request branches to the app, so it doesn't
  also call `git_create_branch`.
- **Opening a change request's files.** The subtitle segment opens a menu. It lists the
  steps, sorted by name and so in run order, then the object files those steps `@@`. These
  are read from the steps themselves, not from the in-memory set of files Claude wrote, so
  the list holds after a restart. Then the folder, then every change request in `_Scripts`
  (newest year first), to make one active without asking Claude.

## The chat box: two lines, with the mode and model under it (2026-12-22, issue #73)

The access/mode chip and the line with the model, the chat's tokens and the change request
moved from the panel's header to a footer under the chat box. The mode is what the next
question runs under, so it now sits beside where the user types it. The header keeps the
dock's tabs, New chat and hide. The mode menu opens above the chip, because the menu flips
when there is no room below.

The chat box shows two lines. `Ui::TextBox` gained a `wrap` mode instead of the assistant
getting a box of its own, so the caret, selection, clipboard and focus rules stay shared.
In wrap mode the text wraps to the box's width and scrolls vertically, Up and Down move a
line at the same x, and the selection is drawn per line from `HitTestTextRange`. It shows
whole lines only: the visible height is rounded down to a number of lines, and the scroll
moves a line at a time. The first try showed a third line cut in half at the top. Every
other box stays single-line.

Screen-testing it, the test driver's own ordering got in the way: it sends `-Keys` before
`-Type`, so an Up "after" typing was really pressed before it. The same thing explains an
Enter that "didn't send" in the #71 test. The driver also brings the test instance to the
front, and the user's typing once landed in it: keep driver calls few and short.

## The connect dialog becomes the Connections page (2026-12-22, issue #74)

The connect dialog (issue #5) had grown: the assistant's access row, the instance picker and a
new instance's host, service and name fields made it about 640 high, taller than a small
window, and beside it the Connections page only listed the same profiles as cards with
Connect, Edit and Delete. The two are now one page: the saved list on the left, marked when
a connection is open, and the chosen one's form beside it, laid out like the Instances page.
Everything that opened the dialog (the start, the title bar's pill, the Connections panel's
+, a page's Connect button, the assistant's Connection settings) opens the page.
Connections is first in the left menu, because a session starts there.

What the dialog did by being a dialog is now done explicitly:

- **Going back.** Connect, Cancel and Escape return to the page it was opened from (the
  editor at start). Cancel and Escape drop the edits: the next visit loads what is saved.
- **Keys.** Enter connects, Escape goes back and Tab moves through the fields, but only
  while the search box doesn't have the keys. Every other key goes on to the app's
  shortcuts, as it does on any page. The dialog swallowed all of them.
- **Focus.** The rule that released a text box's focus when the dialog closed now runs
  when the page goes away. Otherwise typing in the editor afterwards went nowhere.
- **Input layer 1**, which was the dialog's, is unused. Menus stay on 3 and the message
  dialog on 2.
- **The selection is kept by id**, not list index, and found again every frame. Profiles
  reload under a page that stays on screen (a delete, a connect saving the last-used one).

The fields scroll between the title row and the footer, with a thin bar. Hit-tests ignore
clips (`Ui::Hovered` only checks the rectangle), so while the fields are drawn the mouse
is hidden unless it is over their area. The list does the same. This also fixes #68: in a
short window, the dialog's form ran under its footer, and a click on Connect flipped the
Remember password switch drawn behind it.

Delete, and Disconnect for an open connection, moved from the old cards to the form's
title row, away from Connect. A double-click in the list connects, as Toad's login list
does.

## Instances becomes a tab of the Connections page (2026-12-22, issue #75)

The left menu has one **Connections** entry. The page has two tabs, Connections and
Instances, drawn at the page title's size where the title was (`PaintConnectionTabs`). They
are still two `Page` values. Each keeps its own state and layout, and every link that went to
the Instances page (Manage instances..., Source control's Instance settings) still works
unchanged, landing on the tab. A tab component that owned both pages was considered and
dropped, because it would have rewired both pages for no visible gain.

`Navigate` remembers the tab in `HKCU\Software\HarborfellSQL\ConnectionsTab`, whatever way it
was reached: tab, menu or link. With nothing stored it is Instances, as asked. The menu entry
and the app's start open the remembered tab. The start still prepares the connection form,
so a click on the Connections tab finds it ready. Explicit "connect" routes (the title bar's
pill, the panel's +, a page's Connect button) still go to the Connections tab. Switching
tabs isn't leaving: Connect and Escape still go back to the page the Connections page was
opened from, never to the other tab.

## The terminal (2026-12-22, issue #36)

A console program runs under the Windows pseudo-console (ConPTY), and the app draws what it
prints. There are three parts:

- **`sqc::term::Screen`** (`SQLClient.Core/Terminal.*`) is the cell grid, the scrollback and
  the VT/ANSI parser. It is pure, so the tests feed it byte streams. ConPTY doesn't pass a
  program's own escape sequences through: conhost keeps the console buffer and re-renders it
  as VT. What arrives is a small, regular set: cursor positioning, erase, SGR, CR LF to
  scroll, the window title. A captured startup shows `?9001h` (win32-input-mode),
  `?1004h` (focus events), `?25l/h`, `2J`, `H`, `X`, the OSC 0 title, and LFs at the bottom
  to scroll. The parser covers that and the common xterm sequences full-screen tools use
  (scroll regions, the alternate screen, insert and delete). It ignores what it doesn't know
  instead of printing it. Bytes are UTF-8, and a sequence or character split across pipe
  reads is carried over.
- **`TerminalSession`** (`SQLClient.UI/TerminalSession.*`) owns the pseudo-console, the
  process and two threads:
  - A reader drains the output pipe, and a watcher waits on the process. Both post
    `WM_APP_TERMINAL` once per batch, using the same pending-flag pattern as the session's
    events. They share only a `shared_ptr` block, so closing a tab mid-read is safe.
  - ConPTY is looked up with `GetProcAddress`. Its SDK declarations are behind an
    `NTDDI_VERSION` this build doesn't set, and the lookup lets an older Windows say
    "not available" instead of failing to start the app.
  - When the program exits, the pseudo-console is closed. ConPTY holds the output pipe open
    until then, so without that the reader never ends.
  - Closing a tab destroys the session. Closing the pseudo-console ends the shell. A program
    that ignores that is terminated after a second, rather than left running with no console.
    Screen-tested: stopping the app by PID, and closing it normally, both left no pwsh or
    conhost behind.
- **`TerminalPanel.cpp`** draws the screen and handles input:
  - Drawing uses the editor's mono font, one run per colour and weight, each placed at its own
    column so a fallback glyph can't push a line out of line. Palette 0-15 is Campbell
    (Windows Terminal's default).
  - Keys: `HandleShortcut` gives a focused terminal every key ahead of the app's shortcuts.
    Only a menu or a dialog comes first, and `TerminalFocused` is false while one is up, so
    the dialog's Enter isn't also typed. Characters come from `WM_CHAR` (so layouts and dead
    keys work, and Ctrl+letter is already its control code). Arrows, Home/End and F-keys become
    xterm sequences with the modifier parameter (PSReadLine's Ctrl+Left/Right word moves need
    it). Backspace sends DEL and Ctrl+Backspace BS, as Windows Terminal does. Alt
    combinations go back to Windows, so Alt+F4 and Alt+Space work.

Terminals belong to the app, not to an editor tab or a connection: a shell's working
directory and history shouldn't vanish when you switch tabs. Full page gives the terminal
the editor's whole work area, past the object tree and the dock.

Screen-testing: my test driver's Shift+Page Up sends a non-extended VK_PRIOR, which Windows
treats as Shift+Numpad 9 and releases Shift for, so the key arrived without Shift. Scrollback
was tested with the wheel instead. A real keyboard's Page Up is an extended key and keeps
Shift.

Done here beyond #36's list (with #39 left for the rest): several terminals as tabs, the
wheel and Shift+Page Up scrollback, and resize. Selection and copy, find, rename, restart and
clickable paths are #39. Profiles are #37.

## Terminal profiles (2026-12-22, issue #37)

A profile is a name, a program, arguments and a start folder (`sqc::term::Profile`, in
Core). The built-in ones aren't configured, they're found: `TerminalChoices` looks each
program up every time the menu opens, with `SearchPathW` for a bare name (which also checks
the app's folder and System32, as CreateProcess does) and `GetFileAttributes` for a path.
That is seven lookups, so a client installed while the app is running is offered without a
restart. Windows PowerShell and cmd are given System32 paths, so a PATH that has lost them
doesn't hide them.

- SQL*Plus starts with `/nolog`, so it doesn't prompt for a login nobody asked for. Starting
  it already logged in is #38.
- sqlcmd is a plain client, because there is no SQL Server engine to connect it to.
- The program is always quoted on the command line: unquoted, CreateProcess tries
  `C:\Program` before `C:\Program Files\...`. Arguments go as typed.
- `QuoteArgument` (the CommandLineToArgvW rules, tested) is there for #38, which builds
  logins.

The user's profiles are stored in `HKCU\Software\HarborfellSQL\TerminalProfiles\1, \2...`, in
the order added. They are rewritten whole on each save, so removing one leaves no gap. They
are saved separately from the other settings because Settings edits them a keystroke at a
time.

A slip worth recording: the key path was written through a Perl edit script, and Perl's
`q~...~` quoting turns a doubled backslash into one. The C++ string then held `\I` and `\T`,
which MSVC reads as plain letters, so the profiles went to a stray key,
`HKCU\SoftwareHarborfellSQLTerminalProfiles` (found and deleted when the screen test showed
nothing saved). Check backslashes in edits made that way.

## A client logged in to the connection (2026-12-22, issue #38)

"Open in SQL*Plus / mysql / sqlite3" starts the active connection's own client in a terminal
tab, already logged in. `sqc::term::ConnectedClient` (Core, tested) builds the command line;
`App::OpenConnectedClient` starts it.

**The password.** It must not be on the command line, which every process can read from the
process list. The environment was the other option the issue named (MYSQL_PWD for mysql). It
was rejected: MySQL 8 deprecates MYSQL_PWD, the user's other processes can read the
environment too, and SQL*Plus has no equivalent. Instead both clients are started with the
password left off, so they ask for it. When the line the cursor is on ends with "password:"
(`IsPasswordPrompt`), the app types the password and Enter, once. The pending password is
dropped after 30 seconds, so a prompt that comes later (a CONNECT the user types) is not
answered with it. SQL*Plus gets `-L` (one attempt): without it, a wrong password makes it ask
for the user name again, and nothing would answer. Checked on the test server: the sqlplus process's
command line is `sqlplus.exe -L "acme@\"//dbserver.example.com:1521/dbserver\""`, and the tab
reached `SQL>`, logged in.

**SQL*Plus and the slash.** SQL*Plus 12.1 reads the logon `user@//host:port/service` with the
`/` as the user/password separator. With `//` it prints its usage and exits. Without `//` it
connects to the wrong service (ORA-12504). The connect identifier has to be in SQL*Plus's own
double quotes, `user@"//host:port/service"`, which then need escaping for the Windows command
line. A user name of `sys as sysdba` (the connection form's own hint) becomes `sys@...` with
`AS SYSDBA` after it.

## Terminal selection, find, links, rename and restart (2026-12-22, issue #39)

**Line numbers.** A selection and the find matches have to stay on their text while the
program keeps writing. Screen counts every line pushed into the history (`pushed_`), so
`TopLineNumber()` plus an index gives a number that stays with the line. A line that has
dropped off the top of the history returns null from `LineByNumber`. Selection text, word
picking, find and link detection are in Core (`SelectedText`, `WordAt`, `FindAll`,
`LinkAt`), with tests.

**Keys.**
- Ctrl+C copies when there is a selection and is still the program's interrupt when there is
  none, as in Windows Terminal.
- Find is Ctrl+Shift+F, not Ctrl+F as the issue first said. Ctrl+F belongs to the program:
  forward a character in bash and PSReadLine's Emacs mode, a page forward in less.

**Right-click is a menu, not paste.** Windows Terminal and conhost paste on right-click. In a
client logged in to a database, a paste that runs at once is too easy to do by accident. A
multi-line paste into a database client asks first for the same reason: SQL*Plus has no
bracketed paste and runs each line as it arrives.

**Links never run anything.** A Ctrl+click on a path opens a script in the editor, and opens
a folder in Explorer. Any other file is shown in Explorer with the file selected
(`shell::Reveal`). A path is only text a program printed, and ShellExecute on it would run a
program.

**The Enter that leaked.** The screen test found that Enter in the rename box renamed the
tab, then also ran an empty line in the shell. The box acts on WM_KEYDOWN and hands the
keyboard back to the terminal, and the WM_CHAR that follows then went to the program.
`terminalSwallowChar` drops that one character, for Enter and for Escape (rename and find).
The fix was built and tested, but not checked on screen: the desktop was locked by then.

## Running the editor's tab in the client (2026-12-22, issue #40)

"Run in SQL*Plus / mysql / sqlite3" runs the tab with the connection's own client, for
scripts that need it (SET, SPOOL, @ in SQL*Plus; DELIMITER, SOURCE in mysql).

**Which file.** A saved, unchanged tab runs from its own path, so the script's relative
includes (`@@` in SQL*Plus) resolve from its folder. A tab with unsaved changes runs from a
copy in `%TEMP%\HarborfellSQL`. Running the saved file would run something other than what is
on screen, and saving it unasked would change a file in the user's repository.

**When to type it.** The command waits for the client's prompt (`IsClientPrompt`: `SQL>`,
`mysql>`, `MariaDB [db]>`, `sqlite>`, with nothing typed after it). A new terminal is still
logging in when the command is ready, and SQL*Plus would read `@file` typed then as the
password. After a minute without a prompt (a failed login, a busy client) the command is
dropped and the terminal says so, rather than typing it later into something else.

**Quoting.** `RunFileCommand` builds each client's command:
- SQL*Plus takes `@"path"`. Checked with SQL*Plus 12.1, unconnected (`/nolog`), on a path
  with spaces.
- mysql's `source` reads the rest of the line as the name, quotes included, and a backslash
  there is an escape, so the path goes with forward slashes and unquoted. A path with spaces
  will not work in mysql. The temp copy's folder has none.
- sqlite3 takes `.read 'path'`.

**Send selection to terminal** types the selection into the terminal shown, then Enter. The
Enter goes after the bracketed-paste end marker, not inside it: inside, PSReadLine takes it
as a line break in the line being edited, and nothing runs.

## Monitor: this app's own sessions, and the column order (2026-12-22, issues #56, #57)

**The problem.** The Sessions page listed the monitor's own browsing connection, and every
connection this app had open looked like anyone else's, as did the user locks (`UL`) its Oracle
sessions held. You could not tell.

**How a connection is known to be ours.** Each process makes one tag,
"Harborfell SQL <pid>@<COMPUTERNAME>" (`ThisAppTag`, Engines.cpp), and every connection carries it:

- Oracle: `dpiConn_setClientInfo` right after connecting; `dpiConn_setModule` to "Harborfell SQL".
  Both ride on the next round trip, which is the server-version call. `V$SESSION.CLIENT_INFO`
  then matches the tag exactly. `PROGRAM` was rejected: it is the exe name, the same for two
  copies of the app on one machine and for nothing set by us.
- MySQL/MariaDB: connection attributes (`MYSQL_OPT_CONNECT_ATTR_ADD`): `program_name` and
  `harborfell_instance`. They are read from `performance_schema.session_connect_attrs`, which
  is off on some servers; the sessions query with the attribute subquery is tried first, then
  the same columns without it, then `SHOW FULL PROCESSLIST` (the existing `RunFirst` chain).
- The pid and computer are both in it so two copies of the app, or the same login from two
  machines, are each "this app" only to themselves.

**The monitor's own connection** is filtered in SQL (`CONNECTION_ID()`, `SYS_CONTEXT('USERENV',
'SID')`), not marked: it is always there, always idle, and can never be what you are looking for.

**Hiding** is client side: the rows whose "This app" cell is "Yes" are removed after loading,
and counted for the footer. Doing it in SQL would have doubled the query list for no gain.

**Column order (#57).** Oracle Sessions now reads SID, User, This app, Status, Blocked by,
Waiting on, In this state, Statement, then the identifying columns, Serial# last; the kill code
finds Serial# by `serialColumn`, so moving it cost nothing. Auto-sized grid columns are capped
by `GridState::maxAutoWidth` (240 on Monitor pages, 380 elsewhere), and the cut-off statement
is shown whole in a wrapped box under the Sessions grid, rather than as a tooltip that would
need hovering.

**Tests.** MySqlMonitorViewsReadOnly opens a second connection and checks it is listed and
marked while the monitoring one is not (read only on the house server). OracleMonitorViews
skips without V$ access; with it (#58) it checks the same, then takes a table lock on a
second connection and checks the Locks page sees it come and go.

## The PL/SQL debugger (2026-12-22, issues #49, #50)

**DBMS_DEBUG, not DBMS_DEBUG_JDWP.** Oracle recommends JDWP. There, the database connects
back to the client and speaks the Java Debug Wire Protocol. The app would have to be a JDWP
server, and a DBA would have to grant the database a network ACL to each user's machine
before anyone could debug. DBMS_DEBUG uses two ordinary sessions. It has been deprecated
since 12.2 but is still shipped, is valid on the test server (19c), and is what Toad uses. Everything
above `OracleDebugger` talks in `Stop` and `Step`, so JDWP could go in underneath later.

**Answers through out-binds.** DBMS_DEBUG answers in OUT parameters and PL/SQL records,
which no client can bind. Each call is therefore an anonymous block (Core's `sqc::debug`)
that unpacks the record into VARCHAR2 out-binds, read by `OracleConnection::RunBlock`.
Reasons and unit types are turned into words inside the block, using DBMS_DEBUG's own
constant names, so none of its numbers is written into the app.

**Two sessions and a thread.** The target session runs `INITIALIZE` and `DEBUG_ON`, then the
user's block on a thread of its own: that call blocks for as long as the code is stopped. The
debugger session `ATTACH`es and drives it. Every command (`SYNCHRONIZE`, `CONTINUE`) waits
for the next stop, so in the window each one runs on its own thread too, and the answer comes
back through WM_APP_CALLBACK.

**Things found on the test server:**
- *DEBUG_OFF hangs.* Under DEBUG_ON every PL/SQL call the target makes runs under the
  debugger, `begin dbms_debug.debug_off; end;` included. With the debugger detached, it
  waits at its first line for good. A run therefore ends by committing or rolling back (OCI
  calls, not PL/SQL) and then closing the target session, which ends its debugging. So one
  `OracleDebugger` is good for one run.
- *A failed block never stops.* A block that fails before it reaches the debugger (one that
  does not compile, PLS-00201) gives SYNCHRONIZE nothing to wait for, and the call would sit
  out DBMS_DEBUG's timeout. `Wait` watches the target's thread and breaks the debugger's call
  once the target has ended.
- *A run that never stops* (a loop with no breakpoint) leaves the debugger's session busy
  waiting. Stop then breaks the target's call (`Interrupt`), and the waiting command comes
  back with the end.
- *The end of a run* is reported as `knl_exit`.
- *The user's block ran straight through.* An anonymous block is compiled when it runs, so
  without debug information it has no lines to stop on. The target sets
  `PLSQL_DEBUG = TRUE` before the run. That parameter is deprecated, but it is the only way
  to compile an anonymous block with debug information, and Toad sets it too.
- *Step into skipped lines.* `break_any_call` alone stops only at the next call. Step into
  is `break_next_line + break_any_call`: the next line or the next call, whichever comes
  first. Oracle also stops on a block's DECLARE and BEGIN lines.
- *A stop carries no unit type.* `runtime_info.program.libunittype` comes back NULL. The
  namespace (body or not) is read instead, and the type is looked up in ALL_OBJECTS on the
  debugger's session, which is idle at a stop. The result is cached per object. The type is
  what finds the right code tab to show.
- *Stop is not a failure.* The aborted call fails with ORA-06543 ("execution aborted"), or
  ORA-01013 after a break. When the user chose Stop, that error is not reported.

**The transaction.** The target runs with autocommit off. At the end the user chooses Commit
or Roll back, and Escape rolls back. The question is asked only when the client library says
a transaction is open (`dpiConn_getTransactionInProgress`). That check needs no round trip
and no PL/SQL, so it is safe on a session that is still being debugged. When the client
cannot say, the app asks: a needless question costs less than lost work.

**Lines.** DBMS_DEBUG numbers lines as ALL_SOURCE does: line 1 is the line with
`PROCEDURE x`. A code tab may have a comment header above its CREATE, so breakpoints are
kept by source line, and `SourceStartLine` finds the tab's offset each frame. An anonymous
block's lines count from the line its BEGIN or DECLARE is on in the SQL tab. EXEC and CALL
are wrapped as BEGIN, the call, END, so the call's line 2 maps to the EXEC line.

**Starting from a SQL tab.** A run starts from a block that calls the code, not from the
code tab: the code needs arguments, and the Execute/Debug dialog that builds the call is
issue #51 (below). Without breakpoints the run stops on the block's first line rather than running
straight through, so it always shows where it is.

## Execute and Debug a routine (2026-12-22, issue #51)

**The dialog writes a block; the tab runs it.** Execute and Debug both put an anonymous
block in a new SQL tab, then run it there or debug it. The alternative was to bind the
arguments and call the routine out of sight. That would need OUT binds per type, and it
would leave nothing to look at afterwards. As a block, the call is visible, can be edited
(one value changed, a record filled in by hand) and run again, and it goes into History
like anything else.

**Getting values back without binds.** The block ends with
`OPEN c FOR SELECT ret_value AS "Return value", p_out AS "P_OUT" FROM dual;
DBMS_SQL.RETURN_RESULT(c);`, and each ref cursor is returned the same way. The editor
already shows implicit results (issue #16), so OUT values arrive as an ordinary grid. SQL
has no BOOLEAN on 19c, so a BOOLEAN OUT is turned into 'TRUE'/'FALSE' in PL/SQL first. A
record or collection can't be selected from dual, so it is declared and left out, with a
comment in the block saying so.

**Named notation.** The call passes `NAME => local` for each argument. An argument left
at its declared default is simply not passed, which positional notation can't do for one
in the middle. Locals take the arguments' own names, so the block reads like the call. The
exception is a name that matches the schema, package or routine: `ACME NUMBER` would make
`"ACME"."PKG"."F"` resolve ACME to the local, so such a local is renamed `v_ACME`.

**ALL_ARGUMENTS has no row for a routine without arguments, from 18c on.** Before 18c, a
row with no name and no data type stood for such a routine. On the test server (19c), a package's
no-argument procedure was missing from the dialog. Those routines now come from
ALL_PROCEDURES: the subprograms with no argument rows, matched on `object_id` and
`subprogram_id`, added to the query in the old row shape. The Oracle test has such a
procedure.

**Its own query on the metadata connection.** The arguments are read through a new
`Session::Query` on the metadata connection. So opening the dialog neither waits behind
nor disturbs a run in the editor's session, and it never touches that session's
transaction.

## The debug panel (2026-12-22, issue #52)

**Finding the locals.** DBMS_DEBUG reads a variable by name (GET_VALUE) but has no call that
lists the names in scope. `debug::ScopeAt` scans the unit's source (from ALL_SOURCE, whose
lines are DBMS_DEBUG's) to find them. It tracks PROCEDURE/FUNCTION headers, DECLARE ...
BEGIN ... END nesting, and CASE ... END. IF and LOOP are not counted, so END IF and END LOOP
close nothing. It then asks GET_VALUE for every name in the open blocks. The scan is meant
to be generous: a name it offers by mistake comes back "no such variable" (result 3) and is
dropped. A FOR loop's index is offered for the whole routine, and Oracle answers for it only
inside the loop.

**One out-bind per value.** The first version answered every variable in one VARCHAR2 out-bind,
raised to 32767 bytes. That failed every block with PLS-00382: a VARCHAR2 bind over 4000 bytes
goes to the server as a LONG, and assigning a number to it is the wrong type. RunBlock is back
at 4000. ValuesBlock now gives each variable its own out-bind, at most 25 per round trip.

**Package state** is read through a `program_info` handle naming the package (namespace
`pkgspec_or_toplevel` or `pkg_body`), not a frame. The variables are a package's
declarations outside every routine, in the specification and the body.

**DBMS_OUTPUT while stopped.** The buffer is in the target session, which is busy inside the
user's call. `DBMS_DEBUG.EXECUTE` runs code there, in the session's global context (frame -1,
the only one it supports), and binds the answer to a `dbms_debug_vc2coll`. Each stop reads
what is new, 12 lines of 300 characters a round so the answer fits 4000 bytes.

**DBMS_OUTPUT after the end.** Once the call has ended, EXECUTE waits for good, as DEBUG_OFF
did (issue #49). It hung the first test. The fix uses the same behaviour on purpose. While the
debugger is still attached, the target runs a GET_LINES block of its own on a thread. That
block runs under the debugger like any other, so it waits at its first line. The debugger
picks it up with SYNCHRONIZE and runs it to the end, and the lines come back as that call's
out-binds (`OracleDebugger::FinalOutput`). Closing the session would lose them.

**Watches are names.** `v_total * 10` comes back as error 28 from GET_VALUE. EXECUTE could
evaluate it, but only in the global context, which can't see a frame's locals. So a watch is
whatever GET_VALUE takes: a variable, `rec.field`, `tab(3)`, `pkg.var`. The panel says that
instead of showing the code.

**The Debug dock tab is never saved.** While it shows, Settings saves the tab and visibility
from before the run. Without that, adding a watch mid-run (which saves) wrote DockTab=2, and
that reads back as the assistant.

## Conditional and hit-count breakpoints (2026-12-22, issue #77)

DBMS_DEBUG has no conditions of its own, so the client implements them. At each stop on a
breakpoint that has options, `OracleDebugger::ContinueWith` evaluates the condition and, if
it doesn't hold or the hit count isn't reached, runs on. That costs a round trip per pass, so
a breakpoint in a loop of a million passes is slow. It can still be stopped: Interrupt ends
it like any other run.

**How a condition is evaluated.** GET_VALUE takes names only, and EXECUTE runs only in the
target's global context, which can't see the stopped frame's locals (both found in #52). So
the names in the condition are read with GET_VALUE, then replaced by literals:
- numbers as they are;
- TRUE and FALSE as they are;
- NULL for a null value;
- anything else quoted as text.

The result is evaluated on the debugger's own session, as
`case when (e) then 'Y' when not (e) then 'N' else 'U' end`. NULL doesn't stop, as an IF
wouldn't.

Names are found with the lexer. They are identifiers, dotted ones whole. Keywords, quoted
strings and function calls (an identifier followed by "(") are left alone, and so is a name
the frame doesn't have (SYSDATE, a package constant), for PL/SQL to resolve. Known gaps:
- A date compares as its text in the session's format.
- A collection element (`tab(i)`) is read as a call, not a value.

**A typo stops.** If the condition can't be evaluated, the run stops there and the bar says
why. Running past would hide the mistake and the stop the user wanted.

**Only Run passes over stops.** A step (F10, F11) that lands on a breakpoint line has done
what was asked, so it stops whatever the condition.

**Hits are counted per run, by breakpoint number,** only when the condition held (as in
Visual Studio). Editing a breakpoint's options resets its count.

**Saved format.** Each object's line gains optional extra fields `line:hitCount:condition`,
with tab, newline and backslash escaped. A save from 0.1.36 or earlier has no such fields and
loads as before. Removing a breakpoint drops its options, so adding it again gives a plain one.

**The dialog takes text now.** `App::Prompt` adds a text box to the ordinary dialog. While
it's open, the dialog's key handling passes every key but Enter and Escape to the box. The
plain dialog swallows them all, which is right for a question and wrong for a field.

## Records and collections in the Debug panel (2026-12-22, issue #78)

What DBMS_DEBUG does with them, found on the test server (19c):
- **Records.** GET_VALUE on a whole record returns 3, "no such variable", so the panel used
  to drop records along with names that weren't in scope. Their fields read fine
  (`R.A`, `E.OBJECT_NAME`).
- **Collections.** GET_VALUE on a whole collection returns 18, and 40 when the collection is
  NULL.
- **Element indexes.** GET_INDEXES gives an index-by table's keys as they are. For a nested
  table or varray it counts from 0, while PL/SQL counts from 1: indexes 0 and 1 are `N(1)`
  and `N(2)`.
- **String keys.** GET_INDEXES returns 8 for a table indexed by VARCHAR2. Its elements still
  read by key (`RT('k1').A`), but there is no way to list the keys.

**So the panel needs each variable's declared type.** The scope scan now records the type
text after each name it collects (the parameter mode, CONSTANT, NOT NULL and the default
are left out). `LocalTypes` reads the source's TYPE ... IS RECORD / TABLE OF / VARRAY
declarations; a package body also gets its specification's. Anything else goes to the
dictionary, cached per run:
- `%ROWTYPE` from ALL_TAB_COLUMNS. The unit's own schema is tried first.
- A package's types from ALL_PLSQL_TYPES, then ALL_PLSQL_TYPE_ATTRS or ALL_PLSQL_COLL_TYPES
  (12.1+).
- Schema types from ALL_TYPES, then ALL_TYPE_ATTRS or ALL_COLL_TYPES.

Built-in scalar names are never looked up. `x%TYPE` follows another variable's declared
type, and is taken as a scalar if it names a column.

**Classification.** A record keeps its row (result 3 becomes 0, "record, N fields"). A
collection makes one GET_INDEXES call to count its elements. A string-keyed one becomes a
plain row that says to watch it by key.

When the type can't be found, a collection's indexing is guessed from the indexes: 0 first
means a nested table or varray. An index-by table whose first key is 0 would be misread,
but only when its type isn't known.

**Expansion is by name.** DebugRun keeps a set of open names ("R", "T(3)"). Each inspection
asks `Locals(frame, expanded)`, which inserts each open variable's children right after it,
read in the same round trips. So what's open stays open from stop to stop. Closing is done
locally, without a round trip, and leaves the inner names in the set so they reopen as they
were. A record or collection row isn't editable; its fields are, through the same SET_VALUE
assignment (`T(3).A := 99;`, checked on screen).

**Not covered:**
- A cursor's `%ROWTYPE` (shown as a record with no fields).
- A FOR loop's record.
- Package variables and watches, which still show the GET_VALUE result.
- Elements past the first 200, which get a "N more" row.

## Nothing internal in a public build (2026-12-22, issue #102)

Once the installers went on harborfell.com, a review extracted all 31 of them (`msiexec /a`,
no install) and read every string in the exe, as ASCII and as UTF-16. None had a credential,
key, hostname or IP address. All of them did have:

- **The build machine's profile path.** `%USERPROFILE%\...\out\release\_deps\mariadbcc-src\
  libmariadb\secure\win_crypt.c` came from a `__FILE__` in MariaDB Connector/C. The fix is
  `/d1trimfile:` for the binary and source roots, in the top-level CMakeLists, so it reaches
  the FetchContent targets too. Only that one `__FILE__` survives LTCG, and it now reads
  `\_deps\mariadbcc-src\...`.
- **The former product name**, from FormerName.cpp (the settings move of issue #60). It is
  deleted, with its tests. Copies older than 0.1.16 now need 1.0.0 as a stepping stone.
- **The release share's path**, the update check's root. The check now reads
  `https://harborfell.com/latest.json` with WinHTTP, and downloads the installer from the site.
  - From the internet the manifest's SHA-256 is required. TLS proves which server answered,
    not what that server was given; the checksum is what ties the file to the release.
  - `File` must be a plain relative path on the site (`update::InstallerUrl`: letters, digits
    and `._-` segments only). A tampered manifest can't point the download at another host.
  - `SQC_UPDATE_ROOT` still names a folder for testing. It is an environment variable rather
    than a setting, so no path is ever compiled in.
  - The site uploads `latest.json` last, uncached, after the installer it names.
- **The private repo's URL**, from Report an Issue. It is now `https://harborfell.com/feedback/`,
  so issue #101's choice of tracker only changes a page.
- **The owner's schema name**, as the example in the assistant's tool descriptions. It is now
  `SALES`.

**The guard.** `Build\Test-PublicBinary.ps1` runs in the release on the exe (before packaging)
and on the MSI (before archiving), and a hit stops the release.
- Its generic patterns (profile paths, UNC shares, private IPs, key material, the private repo)
  are safe to keep in source.
- The internal names live in `%APPDATA%\HarborfellSQL-Release\public-denylist.txt`, outside the
  repo, so the list doesn't itself publish what it protects.

Two patterns were dropped after false hits:
- A bare `-----BEGIN ... PRIVATE KEY-----` header. MariaDB's TLS code carries it as a constant
  to recognise key files, so the guard looks for a key's base64 body (`MII...`) instead.
- Any non-C: drive path. WiX's custom actions carry their own CI paths (`D:\a\wix\...`), so the
  release share is matched by the deny list instead.

The website build has the same guard over `dist/`, with its deny list in a repository secret.

## The MCP server (2026-12-23, issue #98)

AI agents on the same computer, such as Claude Code, can read the connections
the user switches on for them, using the in-app assistant's read-only tools.

- **Transport: stdio, through a helper, to a named pipe.** An agent starts a
  local MCP server as a child process and talks to it over stdin and stdout.
  The app, though, is a window the user already has open, holding the
  connections and passwords. So the helper only relays: `SQLClient.UI.exe
  --mcp` speaks MCP (Core's `Mcp.cpp`, pure and tested) and sends each call to
  the running app over a named pipe (Data's `McpHost.cpp`). A localhost HTTP
  server was the alternative and was rejected. Any local process, including a
  browser page that can reach localhost, could find a port, and DNS rebinding
  attacks on local servers are well known. A pipe has a DACL instead.
- **One exe, not two.** A WIN32-subsystem exe still inherits the agent's
  redirected stdio handles, so `--mcp` is handled at the top of `wWinMain`
  before any window or COM. The installer stays one file, and the agent's
  command is simply the installed exe's path.
- **The pipe's security.**
  - The DACL is `D:P(A;;GA;;;<user SID>)`: only this user.
  - Windows gives it the default medium integrity label, so a sandboxed
    low-integrity process can't open it, and nor can an app container, which
    the DACL doesn't name.
  - It refuses remote clients.
  - It is created with `FILE_FLAG_FIRST_PIPE_INSTANCE`, and its name includes
    the user's SID.
  - The helper opens it at identification level and checks that the server
    process runs as the same user before writing anything. Another account
    therefore can't squat the name to collect queries or feed back false
    results.
- **The app doesn't trust the helper.** The helper is a program any process of
  this user can start, and anyone of this user can also write to the pipe
  directly. So the app checks every call again:
  - the connection is switched on;
  - the access is `Cap(EffectiveAccess)`, never above Schema and data;
  - `ValidateToolInput` passes;
  - the tool is in the `Database` group.

  `RunAssistantTool` then applies the read-only guard and the engine's
  read-only transaction, as it does for the assistant.
- **Connections.** The pipe thread opens its own connection per profile (keyed
  on id plus `Describe()`, so an edited profile reconnects) and never shares a
  workspace's session. It drops the connection after any failed call, because
  `RunAssistantTool` turns a dead connection into error text like any other
  database error. A profile that asks for its password each time is refused;
  the app never prompts on an agent's behalf.
- **Several instances.** The first instance holds the pipe. The others retry
  every 3 seconds, so one takes over when the first closes.
- **Not yet.** Write tools, and per-call approval in the app. Adding them is a
  smaller step than taking them away, and Production writes stay blocked
  (issue #70) whatever is added.

## SSH tunnels (2026-12-23, issue #94)

- **Windows' ssh.exe, not libssh2.** Compiling an SSH library into the exe
  would make SSH and its crypto our code to keep patched. Windows' OpenSSH
  Client is maintained and updated by Microsoft, and keys, the agent and
  `~/.ssh/config` work as they do at a prompt. The cost is that ssh.exe has no
  API, so everything goes through its command line, environment and exit.
- **Passwords go through SSH_ASKPASS.** ssh runs this same exe (UI or tests),
  forced with `SSH_ASKPASS_REQUIRE=force`. `RunSshAskpassIfAsked` at the top of
  every `main` answers from `HARBORFELL_SSH_SECRET`. That is the secret encrypted
  with DPAPI for this user, so ssh's environment never holds it as plain text.
  The helper answers only a prompt that mentions a password or passphrase, and
  never a yes/no host-key question. Verified against dbserver: ssh logs
  `read_passphrase: requested to askpass`.
- **Detecting "up".** OpenSSH opens local forwards only after it has
  authenticated, so the tunnel is up when ssh's pid is listening on the port,
  read from `GetExtendedTcpTable`. Probing with connect() was rejected. A
  refused connect to a loopback port takes about 2 seconds on Windows (SYN
  retries), and it can't tell ssh from another program on the port. If ssh
  exits first, the SSH leg failed, and its stderr (drained by a thread, so ssh
  never blocks on a full pipe) says why.
- **Host keys.** The app keeps its own known_hosts under `%LOCALAPPDATA%`, with
  `StrictHostKeyChecking=accept-new`: a key is trusted on first use and refused
  if it changes. ssh reads the path as a config word, so it has forward slashes
  and an 8.3 folder name if the profile path has a space.
- **Lifetime.** `Connection::keepAlive` holds a `shared_ptr` to the tunnel, so
  a session's metadata and editor connections share one, and it closes with the
  last of them. Tunnels are cached by SSH login and target. ssh runs in a job
  object with `KILL_ON_JOB_CLOSE`, so it dies with the app even after a crash.
- **Not root.** the test server's sshd refused root by password
  (`PermitRootLogin prohibit-password`, the RHEL and Oracle Linux default). The
  client looked fine: askpass returned the right password. A dedicated
  unprivileged account is the right setup anyway.
- **Known limits.** A TNS alias can't be tunnelled, since it doesn't name a
  host and port to forward. The terminals connect directly. While a tunnel is
  open, any local process can connect to its port, as with any `ssh -L`; the
  database login is still required.

## SQL Server (2026-12-23, issue #115)

- **ODBC, through odbc32.** Microsoft's ODBC Driver for SQL Server is the
  supported client. It does TLS, Windows authentication and Azure's
  redirects, and Windows' own ODBC layer loads it, so the exe ships nothing new.
  Speaking TDS ourselves was rejected (TLS-in-TDS and login negotiation are a
  project of their own), and so were the OLE DB providers. The app picks the
  newest "ODBC Driver NN for SQL Server". The old "SQL Server" driver (no TLS
  1.2) and Native Client (unsupported) are ignored, so a machine with only
  those is told to install the real one.
- **Autocommit off is IMPLICIT_TRANSACTIONS, not SQL_AUTOCOMMIT_OFF.** With
  the ODBC attribute, Driver 17 runs a `BEGIN TRANSACTION` at once and again
  after every commit and rollback. `@@TRANCOUNT` was 1 straight after a
  Rollback (probed on the test server's 2022: `@@OPTIONS & 2` was 0, so it isn't
  implicit transactions). InTransaction could never tell a session with changes
  from one without, and the pending-changes marker would never clear. T-SQL's
  `SET IMPLICIT_TRANSACTIONS ON` opens a transaction only when a statement
  needs one, and `SELECT @@TRANCOUNT` doesn't open one (checked). Commit and
  Rollback are the T-SQL statements. That also ends a `BEGIN TRANSACTION` the
  user typed, which ODBC's SQLEndTran leaves alone under autocommit.
- **GO and batches.** GO is a Delimiter token when it is alone on its line, as
  Oracle's `/` is, so a GO in a string or comment is nothing. T-SQL's block
  mode reuses the splitter's PL/SQL path. `TsqlBlockStart` decides from the
  first words: `DECLARE`, `IF`, `WHILE`, `BEGIN` (but not `BEGIN TRAN`), and
  CREATE/ALTER of a procedure, function or trigger. Those must reach the
  server whole: a variable lives for one batch, and a routine must be alone in
  its batch. Everything else splits at `;` as on the other engines. That keeps
  F9 on one statement useful, which SSMS's "everything to GO" isn't.
- **Results.** Every cell is fetched as UTF-16 text in pieces, so
  NVARCHAR(MAX) and XML come whole and decimals stay exact (no double). Binary
  is fetched 64 bytes at first: when the driver gives the total length, the
  rest is never read. A batch answers with one result per row count or result
  set, and Session's NextResult loop already walks them. Abandon cancels the
  statement (SQLCancel, then close), which ends the batch as a killed MySQL
  query does.
- **Messages.** The driver prefixes every message with
  `[Microsoft][ODBC Driver 17 for SQL Server][SQL Server]`, which is stripped.
  SQLSTATE 01000 messages are PRINT and low-severity RAISERROR output, kept for
  TakeServerOutput, except 5701 and 5703, which every connect and USE produce.
- **Schemas.** The app's schema is a SQL Server schema within the
  connection's database (profile.schema, labelled Database). The login's
  default schema can't be changed per session, so UseSchema does nothing and
  CurrentSchema is `SCHEMA_NAME()`. Role schemas (id 16384 and up) are left out
  of the list.
- **Assistant and MCP.** SQL Server has no read-only transaction. The Core
  check refuses anything that isn't a read, and what it passes runs under
  implicit transactions and is always rolled back. T-SQL DDL is transactional,
  so even a `SELECT ... INTO` that got past the check would be undone. The
  test tries that one.
- **Not yet.** The table designer, schema compare and ER diagram say so and
  open nothing, rather than write another engine's SQL. Explain with
  statistics is off. Grid edits use N'' literals and 0x binary, import makes
  NVARCHAR and DATETIME2 columns, and generated MERGE ends with the `;` T-SQL
  requires.

## Instances own the address (2026-12-23, issue #116)

A connection used to carry its own engine chips and, under **New instance…**, its
own host, port, service and file fields. The Instance dropdown listed only the
chosen engine's instances. So with MySQL pre-selected, a user with only Oracle
and SQL Server instances saw an empty list. The connection form now holds no
address at all: the dropdown lists every instance (engine and address beside
each), picking one sets the engine, and **New instance…** opens the Instances
tab. `forConnection` remembers who asked: Add instance calls
`ReturnToConnectionWithInstance`, and Cancel goes back with nothing chosen.

- **Automatic names.** `DefaultInstanceName` is now `host | Engine | port`,
  plus `| service` for Oracle. The old rule used the service, else the host,
  else `host:port`. So an Oracle and a SQL Server instance on one box were both
  "dbserver". Two databases on one server only differ by port or service, so both
  belong in the name. The host's first label is enough to tell machines apart in
  a list; an IP address is kept whole, since its first octet says nothing.
- **Unique names.** `UniqueInstanceName` adds " (2)", " (3)" to an automatic
  name. A typed duplicate is refused on Save rather than suffixed: someone who
  typed a name meant that name. `RenameOldDefaultInstanceNames` runs on load and
  renames an instance only if its name still equals what the old rule would
  have made. Anything else was typed and is kept.
- **Engine 3 read back as MySQL.** ProfileStore clamped the stored engine with
  `engine <= 2`, so in 1.0.22 a saved SQL Server connection and its instance
  became MySQL on the next start. Found while doing this; both reads now accept
  3, and `SqlServerProfilesAndInstancesReloadAsSqlServer` covers it.
- **Clip is not a hit test.** On the Instances form, Cancel and Add instance
  ignored clicks once the form was taller than its body. `Ui::PushClip` only
  clips drawing, and the first widget under a press becomes active, so fields
  scrolled under the footer took the press. The Connections form already hid
  the mouse from its fields outside their rectangle; the Instances form now
  does the same. Any future scrolling region needs it too.
- **No ClaimFocus from a menu item.** The menu item runs while the menu's input
  layer is current. Starting the new instance from it directly left the form
  half-initialised for that frame, so the item defers it.

## The SQL Server database in use (2026-12-23, issue #117)

A SQL Server login with no Database lands in its default database: master, for
sa. Master's empty dbo then looked like a schema with no data, and nothing said
which database the tree was showing.

- `Connection` gained `CurrentDatabase`, `Databases` and `UseDatabase`. They
  default to nothing, because MySQL's databases are its schemas and Oracle's
  PDBs are services: neither has a database level above its schemas.
- A session has two connections, so a switch has to move both.
  `Session::UseDatabase` posts a USE to each worker. Each worker remembers the
  database it is in (`queryDatabase_` and `metaDatabase_`, never `profile_`,
  which the UI thread reads), so a connection reopened after a drop goes back
  into it. The saved profile is not changed: the switch belongs to this
  session.
- A `USE` typed in the editor moves only the query connection. RunFinished
  carries `DB_NAME()`, and the App moves the metadata connection after it, so
  the tree and the editor never disagree for longer than one run.
- `SwitchDatabase` ignores the database the session is already in. Nothing
  would answer to clear the tree's loading state, and it would stay on
  "Loading..." for ever.

## The table designer on SQL Server (2026-12-23, issue #119)

- **Defaults are constraints, mostly with names the server made up.** A
  column with a default can't be dropped, and can't have its type changed,
  until the default is dropped. Carrying default names in the model would mean
  a ColumnInfo field that only SQL Server fills. Instead, each statement that
  touches a default is one batch: it finds the name in
  `sys.default_constraints`, drops it, runs the ALTER COLUMN in between if
  there is one, and adds the new default under `COALESCE(@df, DF_table_col)`.
  A default made again keeps its name, and the test checks that a named one
  (`sqc_df_qty`) survives.
- **`EXEC (...)` takes only literals and variables.** My first version put
  `QUOTENAME(@df)` inside the EXEC and got "Incorrect syntax near
  'QUOTENAME'". The statement is now built in `@sql` first.
- **The primary key** is dropped by the name `sys.key_constraints` gives, in
  the same way, and added back under the loaded `keyName`. `FromCatalog`
  keeps that name for SQL Server, as it does for Oracle.
- **Unique constraints** come out of `TableIndexes` as unique indexes, and
  DROP INDEX refuses them. Their type now says `UNIQUE CONSTRAINT`, so the
  model marks them `constraint` (as SQLite's autoindexes are). They are then
  dropped and added with ALTER TABLE ... CONSTRAINT.
- **Renames** use `sp_rename`, which wants the new name bare. A column rename
  comes before any default batch for that column, because those look the
  column up by its new name.
- **Refused, not attempted:** adding or removing IDENTITY, and changing a
  computed column (`extra` starting `AS `). SQL Server can do neither in
  place.
- **Not loaded on any engine:** the table's own comment (issue #127). It can
  be replaced but not seen.

## Schema compare on SQL Server (2026-12-23, issue #120)

Schema compare is the designer's Alter, so most of it came with #119. Three
things were particular to SQL Server.

- **GO between statements.** The designer's default and key batches each
  `DECLARE @df` or `@pk`. Two of them in one batch fail with "The variable
  name has already been declared", and the editor sends a DECLARE batch whole,
  up to its GO. So on SQL Server, `Join` ends every statement with `;\nGO`.
- **Brackets in matching.** `Squeeze` ignored `"` and `` ` `` but not `[ ]`,
  so a check written `([qty]>=(0))` would never have matched a user-written
  `qty >= 0` from another source. Brackets are now ignored too.
- **A bare REFERENCES is dbo, not the table's schema.** SQL Server resolves an
  unqualified table name in the login's default schema. A foreign key from
  `sales.child` to `parent` therefore pointed at `dbo.parent`, or nowhere.
  This bug came in with #119, whose test ran in dbo and so could not see it.
  The round-trip test between two non-dbo schemas caught it. `ForeignKeySql`
  now qualifies a bare reference with the table's own schema on SQL Server.

Also: a change to IDENTITY(seed, step) or to a computed column's expression now
counts as a column change (`DefinedExtra`). Alter then refuses it, instead of
compare calling the tables the same.

## SQL Server plans (2026-12-23, issue #121)

- Estimates moved from `SHOWPLAN_TEXT` (one text column, which the tree could not read) to
  `SHOWPLAN_ALL`: a row per operator with NodeId/Parent, estimated rows, row size and subtree
  cost. Actual plans use `SET STATISTICS PROFILE ON`, which adds Rows and Executes to the same
  columns. `STATISTICS XML` has more (time per operator on 2016+), but needs an XML reader
  for what these columns already say; logged here in case per-step time is ever wanted.
- The profile is a result set *after* the query's own, so the query's rows have to be read.
  The session's fetch limit used to `Abandon` the cursor at the limit, and on SQL Server that
  throws away the rest of the batch, profile included. `RunOptions::drainPastLimit` reads on
  to the end and drops the rows. The server produces every row either way, or the counts
  would not be true.
- Explain runs never stop on an error. The last statement switches SHOWPLAN or PROFILE off
  again, and must run even if the query failed, or the connection would go on explaining
  (or profiling) everything after it.
- A batch's statements each number their nodes from 1, so Parse keys a node by
  StmtId * 100000 + NodeId.

## SQL Server Execute dialog (2026-12-23, issue #122)

- The Oracle dialog and model (`sqc::call`) are reused, with a dialect on the Routine; the call
  is a T-SQL batch beginning with DECLARE, which the splitter keeps whole, so the tab runs
  again with F9 as it stands.
- `sys.parameters.has_default_value` is only ever set for CLR routines: for T-SQL it is 0
  even when the header says `@x int = 5`. The query returns OBJECT_DEFINITION once (on the
  first row) and `TsqlHasDefault` reads the header with the lexer: the first mention of the
  parameter is its declaration, and an `=` at its own paren level before the next `,` (or
  AS/RETURNS/WITH) is a default. Strings in a default (`N'a, b'`) are single tokens, so their
  commas do not end it. An encrypted routine has no definition: no defaults are known, and
  the argument has to be given.
- T-SQL OUTPUT parameters are in/out, so they get mode "OUTPUT", which counts as both In()
  and Out(): the box takes a starting value.
- Functions take positional arguments only; a default is passed as the keyword DEFAULT
  rather than left out. Table-valued parameters are always optional (omitted = empty), so
  they are marked defaulted and declared, never typed into.

## sqlcmd from a SQL Server connection (2026-12-23, issue #123)

- The issue proposed passing the password in SQLCMDPASSWORD. Not done: the environment of
  a process is readable by the user's other processes, the reason the other clients don't
  use MYSQL_PWD either. sqlcmd -U with no -P prompts "Password: " (captured from ODBC 17's
  sqlcmd), which IsPasswordPrompt already recognises, so the app types it there.
- SSL: only -N (encrypt) and -C (trust the certificate) are used, the switches sqlcmd 17,
  18 and the go-sqlcmd all take. Disabled still passes -C, because sqlcmd 18 encrypts by
  default and would refuse a self-signed certificate. Checked against dbserver:
  encrypt_option TRUE with -N -C, FALSE with -C alone.
- -I, because sqlcmd defaults QUOTED_IDENTIFIER OFF and ODBC (so the editor) has it ON: a
  script that runs in the editor would otherwise misread "x" as a string in the terminal.
- Run this tab in sqlcmd types `:r "file"`, Enter, then `GO`: :r only reads the file into
  the batch.
- Before this, a SQL Server connection's "Open in" item read programs.front() from an empty
  list (ConnectedClient had no SQL Server case).
- No client goes through the connection's SSH tunnel; that is true of all four.

## SQL Server change requests (2026-12-23, issue #124)

- Tried on sqlcmd 15 before designing: `:r inc.sql` in `steps\main.sql`, run as
  `sqlcmd -i steps\main.sql` from the folder above, read the `inc.sql` in the *working*
  folder, not the one next to the step. There is no `@@`. So include lines are relative to
  the instance root, and the runner has to start there. The alternative, a `$(ROOT)`
  variable passed with -v, would make every step fail when run by hand without it.
- No session schema in T-SQL: object files must be `CREATE OR ALTER schema.name`, checked
  against the schema folder. The header parser now keeps the schema part, unquotes
  `[brackets]` and takes `PROC` for PROCEDURE.
- SQL Server stores ANSI_NULLS and QUOTED_IDENTIFIER with each module, and sqlcmd defaults
  QUOTED_IDENTIFIER OFF. The step preamble sets both ON. Verified with real sqlcmd without -I:
  `OBJECTPROPERTY(..., 'ExecIsQuotedIdentOn') = 1` for the procedure it made through `:r`.
- DML steps are wrapped in BEGIN/COMMIT TRANSACTION (unless they have their own). With
  `sqlcmd -b`, the failing batch exits the session and the server rolls back; verified, the
  table kept its 2 rows. In the app, stopOnError leaves the transaction open, which the
  tool's result reports as uncommitted changes.
- Batches are sent whole (one Item per batch), as sqlcmd sends them; the DDL/DML checks
  split each batch to classify its statements. `Classify` now knows T-SQL's `BEGIN TRAN`,
  which it took for a block before.
- The step schema restore after run_step is Oracle-only. On SQL Server, the session's
  default schema is not the schema the user is browsing.

## ER diagram: lines round tables, PK+FK marks (2026-12-23, issue #126)

Two faults in the first ER diagram. A column that was both key and foreign
(order_line.order_id) showed only PK, because the mark was one slot chosen by
an if/else. And a line from a table in layer 0 to one in layer 2 was a single
S-curve, which went straight through whatever sat in layer 1.

- **Marks.** `er::MarkWidth(table)` is 30, or 50 when any column is both; PK
  draws at +8 and FK at +28, and names start after the mark width. The dialog,
  the SVG and the width calculation all use the same function, so the boxes
  cannot disagree about where the text starts.
- **Tightening.** Layers come from the longest path, which puts every table
  with no parents in layer 0, so `product` ended up two columns left of
  `order_line` and its line had to cross `orders`. After layering, a parentless
  table moves to one left of its nearest child (processed right to left, so a
  chain tightens in one pass).
- **Slots.** This is the usual Sugiyama dummy-node method. Each layer a link
  passes through gets a slot node 6 px tall that takes part in the barycentre
  ordering like a table, so the sweeps place the gap where it crosses least.
  The link is then routed as S-curves into and out of each slot, with straight
  pieces across the column. A route is 1+3k points (k cubic pieces), and the
  dialog draws the arrowhead on the last piece and the crow's foot on the
  first.
- Test: `ErDiagramLinksGoRoundTables` checks that no route segment enters a
  box other than its own ends, on the shop schema and on a chain a<-b<-c<-d
  with d->a, which needs two slots.

## Table comment in the designer (2026-12-24, issue #127)

`TableColumns` returns each column's comment, but nothing returned the table's,
so `design::FromCatalog` always left `Table::comment` empty. In the designer an
existing comment was invisible. Typing one replaced it, but an empty box
compared equal to the empty loaded value, so a comment could never be removed.
Schema compare had the same gap: both sides were always empty, so "The table's
comment differs" could never fire.

- `design::TableCommentQuery` and `ReadTableComment` follow the
  ForeignKeysQuery / ReadForeignKeys pattern:
  - MySQL: `information_schema.TABLES.TABLE_COMMENT`.
  - Oracle: `ALL_TAB_COMMENTS`.
  - SQL Server: `fn_listextendedproperty` for `MS_Description`, cast from
    sql_variant.
  - SQLite: an empty query, so nothing is asked.
- The designer runs the query alongside the column, foreign key and check
  queries. The column answer rebuilds `before` from `FromCatalog`, so it
  carries the comment across, as it already did for foreign keys and checks.
  The answers can arrive in any order.
- `Session::LoadDesigns`, which schema compare reads, asks for it too.

## Settings in two columns (2026-12-24, issue #114)

Settings now uses the `CardFlow` sub-cards that #112 gave the Connections and
Instances forms. Each group is a card, two to a row from about 900 px wide, and
the page uses the full width up to 1600 px. Before this, every setting was a
full-width card of its own, in one column capped at 1000 px.

- **Rows in a card.** A row is the icon, the title, a wrapped description and
  the control. The rows in a card are separated by a rule rather than each
  being a card.
  - A half-width card can't always fit the control beside the text: a 336 or
    420 px segmented control would leave the description a sliver. So the
    control goes beside the text only if the text keeps at least 200 px, and
    under it otherwise.
  - Descriptions use `CaptionWrap` with `MeasureHeight`, so row heights follow
    the text instead of a fixed 68 px.
- **Order.** Both cards in a row take the taller one's height, so the
  two-column order pairs groups of similar size: Appearance and About,
  Running SQL and Editor, Assistant and Terminal. Code files, the tallest,
  goes last on its own. In one column the order is the old one, with About
  last.
- **Terminal profiles.** A profile's four fields go two to a line when the
  card has 520 px for them, and one to a line otherwise.
- **SQL Server.** Code files gained a SQL Server tab. `Settings::kCodeEngines`
  is 4, and the value names already went by engine name
  ("CodeExt.SQL Server.View"), so nothing stored before changes meaning. The
  About row lists SQL Server too.

## Collapsed panel strips (2026-12-24, issues #128, #129, #130)

With both left panels collapsed and nothing connected, the editor page showed
two narrow columns that did not explain themselves.

- **The Connections strip (#128).** Its card held only the expand and +
  buttons. It now writes **No Connection** where the side tabs would be, with
  the same `TextVertical` as the tabs and in `textSecondary`, so it reads as a
  label and not as a tab to click.
- **The Object panel (#129, #130).** It was not a strip at all: just a bare
  subtle button at `left - 8`, inside the 12 px gap after the Connections
  strip, on the page background. So it looked like a darker half of the
  Connections strip, and nothing named it.
  - It is now a 48 px card strip (`kTreeStripW`), drawn the way the collapsed
    Connections panel is: card fill, card stroke, the toggle at the top and
    **Object Panel** down it.
  - It keeps the 12 px gap on both sides that the expanded tree has.
  - The whole strip below the toggle is a hit area that shows the tree, which
    is a bigger target than the 28 px button was.
  - The editor's space budget counts the strip's 48 px when the tree is
    hidden. It used to count 0.

## Settings profiles (2026-12-24, issue #131)

`HARBORFELL_SQL_PROFILE=<name>` runs the app against
`HKCU\Software\HarborfellSQL-<name>`, `%LOCALAPPDATA%\HarborfellSQL-<name>` and
`%ProgramData%\HarborfellSQL-<name>`.

- **Why.** The website's screenshots needed a copy showing only a demo
  connection, taken while the everyday copy was running.
  - The rejected way was swapping the everyday key and tabs folder out from
    under that running copy and back. Whatever it saved in the meantime would
    have been lost.
  - Screen tests had also been exporting and diffing the real key, and copying
    the tabs, around every run. A profile makes that unnecessary.
- **One place.** `AppPaths` (Data) holds the locations. Before this, six places
  spelled them out: Settings, ProfileStore, ClaudeClient (the API key),
  HistoryStore, the SSH known-hosts file, the tabs folder and the log. Each
  now asks AppPaths.
- **Read once.** The environment variable is read once and kept in a
  function-local static, so a profile cannot change mid-run.
- **Name check.** A name that is not 1 to 32 letters, digits and dashes is
  ignored, rather than becoming part of a registry path or folder name.
- **Left alone.** The export folder under `%TEMP%` is already one per running
  copy, so it did not change.

## The collapsed right-hand panel (2026-12-24, issue #133)

Hidden, the Assistant & Source Control dock used to be one 28 px icon button per tab, at the
window's right edge on the page background. Source control's icon (U+E895) is the sync arrows,
so with no API key the strip was a lone button that read as "refresh", and it looked nothing like
the collapsed Connections and Object panels opposite (issues #128-#130). It is now the same 48 px
card strip as theirs: the toggle at the top, the name down it, a hover fill and a click anywhere
showing the dock, 12 px from the editor. Showing it reopens the tab it had last (Assistant only
if a key is set; a running debug session's tab if one is live; otherwise Source control). The
left panels' space sum counted 24 px for the hidden dock and now counts the strip and its gap.

## Publishing the source (2026-12-24, issue #134)

The source goes public for free code signing (#61): SignPath Foundation signs only open-source
projects, built by CI from their public repository. Decided with the owner:

- **MIT licence.** Nothing proprietary is built into the app. MariaDB Connector/C is LGPL-2.1
  and linked statically, which an open repository satisfies (anyone can rebuild against a
  changed copy). ODPI-C is UPL-1.0 or Apache-2.0, and SQLite is public domain. The Oracle
  client and the ODBC driver are the user's own installs, loaded at run time.
  `THIRD-PARTY-NOTICES.txt` is generated from the fetched libraries' licence files, not typed.
- **Snapshots, not history.** The 272 private commits name the house servers, the owner's
  schema, the release share and the former name all the way through. Rewriting them was not
  worth the risk of missing one. So `davidkenIre/harborfell-sql` starts from one scrubbed
  commit, and `Build\Publish-Source.ps1` adds one per release. Work, issues and history stay
  in the private repository. Issue numbers in comments are therefore the private tracker's.
- **The scrub.** House server names, the owner's schema and test login and the owner's
  surname in test data were renamed to neutral names (`dbserver`, `anvil`, `ACME`,
  `app_test`, `Novak`). Each new name was checked to be unused first: the obvious ones
  (`SALES`, `shop`, `branch`) already meant something in the same tests. A plain `\b` rename
  missed `01_DKEN_DDL.sql`, because `_` is a word character; the tests caught one such case.
  The release share is no longer in the source: `-ArchiveRoot` defaults to a path read from
  `%APPDATA%\HarborfellSQL-Release\archive-root.txt`, beside the deny list.
- **One guard.** `Test-PublicBinary.ps1` now takes many files, and `Publish-Source.ps1` runs
  it over every exported file. Running it on source found false positives the binary scan
  never meets: escaped backslashes inside words looked like network shares (the pattern now
  needs a share to start after a space, a quote or the start of the text), the GitHub handle
  matched the owner's name entry, and the `SQC_TEST_*` variable names matched the test
  login entry (now matched in lower case only, in the deny list).

## Which updates to offer (2026-12-24, issue #132)

Settings > About > Updates offers every build (the default), new minor or major versions, major
versions only, or never. `update::ShouldOffer` decides it in Core, beside `IsNewer`, by the first
version field that went up, and never offers a downgrade at any level. 1.5.0 is not newer
than 2.0.0, even though its Minor field is larger. **Never** returns before the check's thread
starts, so no request is made at all. That came forward from "later" because of code signing
(#61): SignPath's terms ask that software sending anything to a server the user did not choose
say so in its privacy statement and let the user turn it off. The update check is the only such
request. The assistant talks only to the API whose key the user entered.

## Renamed to Harborfell SQL (2026-12-24, issue #136)

"Ironbark" turned out to be an established software name: Ironbark Software (an ERP vendor,
Brisbane, since the 1980s) and several other Ironbark companies. The new name was picked before
the code signing application (#61), which is filed under the product's name.

**Choosing it.** Candidates went through, in order: the plain `.com` unregistered (the .com
registry's own RDAP, `rdap.verisign.com/com/v1/domain/<name>`, a 404 meaning free); the GitHub
user name and repository search; npm, NuGet, PyPI and crates.io; other domains; then web
searches for any product, company or trade mark. Real words (Sextant, Capstan) and short
invented ones (Kelvo, Tavlo, Querra) all had a taken `.com`, and most had software of the same
name - Querra was a macOS database client. Compounds of two real words were the only names
that passed everything. The domain is `harborfell.com`; the product is Harborfell SQL.

**The move.** `FormerName.cpp` is back, from the first rename (#60, deleted in #102), naming
the old key and folders:
- `HKCU\Software\IronbarkSQL` is merged into `HarborfellSQL` and deleted, exactly as before.
- Two folders now: `%LOCALAPPDATA%\IronbarkSQL` (tabs, history, known_hosts) and the log folder
  `%ProgramData%\IronbarkSQL`. Each moves in one rename if it can, else entry by entry.
- It follows the profile suffix: `IronbarkSQL-x` moves to `HarborfellSQL-x` for a copy run with
  `HARBORFELL_SQL_PROFILE=x`.
- It runs before the log's first write, so the log folder can still move in one rename; its
  report is logged straight after the "starting" line.

**Renamed with it.**
- The profile variable is `HARBORFELL_SQL_PROFILE`; the SSH askpass variables are
  `HARBORFELL_SSH_*`.
- The MySQL connection attribute is now `harborfell_instance`. It only marks this process's own
  connections, so old and new copies never needed to recognise each other's.
- The MCP pipe is `HarborfellSQL-mcp-<SID>`, and the server name `harborfell-sql`.
- The installer has new component GUIDs, because their key paths moved. The UpgradeCode is the
  same through both renames, so 1.1 upgrades in place.
- The install folder is `Programs\Harborfell SQL`. An AI agent set up with the old exe's path
  for `--mcp` has to be pointed at the new one once.
- The update check and Report an Issue use `harborfell.com`.

**The first update.** A 1.1 copy updates itself with a watcher script that waits for its own
exe, `Programs\Ironbark SQL\SQLClient.UI.exe`, to report the new version, then starts it. The
1.2 package installs to `Programs\Harborfell SQL` and removes the old folder. So the watcher
would give up after two minutes, and the app would stay closed after the update. Old copies
can't be changed, so two things cover it:
- **The package starts the app** at the end of the install, but only when it replaces Ironbark
  SQL. AppSearch reads the old install's `InstallFolder` value before RemoveExistingProducts
  deletes it, and that value is the condition. Later updates are reopened by the new app's own
  watcher, as before.
- **The app waits, up to 10 s, for the old copy to exit** before moving anything. It does this
  only while there is something under the old name. A self-updating 1.1 copy closes only after
  msiexec has finished, and saves its tabs and settings under the old name as it closes.
  Moving first would leave that last save behind. Old copies are found by their image path
  (`\Ironbark SQL\`): the exe kept its name.
- There was no Windows Sandbox or spare user to run a real 1.1.4-to-1.2 upgrade on. The first
  real one is the developer's own installed copy.

**Found on the way.** The SSH environment filter compared a hand-counted 12 characters, the
length of `IRONBARK_SSH`. After a plain text rename it would have matched only the first 12
characters of `HARBORFELL_SSH`. The lengths now come from the literals.

**Not renamed.** The icon was still the cut log of #80 when 1.2.0 shipped; issue #137 replaced
it (next section). The CMake projects and the exe keep their working names, as before.

## A new icon for Harborfell (2026-12-24, issue #137)

The cut ironbark log (issue #80, above) meant nothing once the product was Harborfell SQL.
The new mark keeps the database cylinder and draws the name on its side: Harborfell is a
harbour under a fell. A sky-blue band, a fell with two summits, harbour water below it, and
the amber lid on top. The section on #80 still holds for how the icon is made: detail added
per size rather than scaled, the SVG written by the same script, colours that hold on both
taskbars.

- **Chosen from four drafts**, shown at 16 to 48px on dark and light: a lighthouse whose tower
  is striped like a database, a fell on a rounded tile, this one, and a harbour seen from above
  with two breakwater arms. The lighthouse's beams turned to noise below 32px. The tile read
  best at every size but said nothing about databases, and its dark tile vanished on a dark
  taskbar. The harbour arms lost their water lines when small.
- **The shore is an arc parallel to the rim**, so the water reads as the inside of the
  cylinder and not a flat stripe across it. The first version put the shore's centre at 11 on
  the 16-unit grid; the water was then a strip under the shoreline and the fell read as a
  brown bowl. At 9.8, with the fell's flanks raised to meet it, the water takes the lower
  third of the side.
- **The curves are sampled polygons**, not arcs, in both the script and `DrawAppMark`
  (App.cpp), so the title bar draws the 16px form from the same points with one polygon fill
  (`Ui::FillPolygon`, added for it). The constants are repeated in the two places, with a
  comment in each.
- **Per size:** 16px is sky, fell, water and lid. The pale shoreline comes in at 20px and the
  ring on the lid at 32px, as the band and rings did on the log.
- **Two PowerShell traps in the script.** `return , $pts` kept a point list wrapped, so
  `@(a) + @(b)` joined two lists rather than their points. A typed `PointF[]` returned bare is
  unrolled into objects, after which `Graphics.DrawLines` cannot pick its `PointF[]` overload
  (`FillPolygon` happened to cope, which hid it until the 20px frame).
## Public bug reports and feature requests (2026-12-24, issue #101)

Report an Issue had led nowhere public: first to this private repository's issue chooser (a 404
for anyone else), then to a "coming soon" page on the website. The issue weighed a separate
public feedback repository, a form on the website posting to a small API, an email address, and
a hosted board such as Canny.

The separate feedback repository was the recommendation while the source was private, because
it gave the public a tracker without exposing the code. By the time it was decided, the source
was already public as harborfell-sql (issue #134), so that repository became the front door
itself:

- **Issue forms** (`.github/ISSUE_TEMPLATE`): a bug report asks for the version, Windows, the
  database and the steps; a feature request asks for the task before the solution. Blank issues
  are off, so every report has those fields. The forms live here and reach the public repository
  with each release's snapshot (`Build\Publish-Source.ps1` refuses commits made there directly).
  They apply to this private repository's web form too, which only matters when filing an issue
  in the browser; `gh issue create` is unaffected.
- **Discussions** for questions and loose ideas, and **private vulnerability reporting** for
  security (`SECURITY.md`), so neither lands in a public issue.
- **Triage:** an accepted public issue gets a private work item naming it, and the public one a
  status label (`planned`, `in progress`, `released`) until it is closed with the version.
- **Not chosen:** the website form needs spam protection and something to maintain, and replies
  only by email; email alone has no de-duplication or voting and draws spam; a hosted board is
  another account and service to depend on. All of them would also need a GitHub-free route that
  nobody has asked for yet.
## Tables in the git folder, for comparing only (2026-12-24, issue #111)

Issue #95 asked for schema compare between two connections or between a connection and the git
folder. The git half had nothing to compare against, because tables were kept out of the folder
(issue #17). Two ways were weighed:

- **Export table files and diff them as text**, the one chosen. The Database export page writes
  each table's `CREATE TABLE` to `<SCHEMA>\table\<NAME>.sql`, from the same generator schema
  compare already uses (`compare::TableFile`). Schema compare gets a "Git folder" target, and
  `compare::CompareWithFiles` sets what the generator writes now against each file.
- **Export, diff, and write an ALTER script from the file**, not done. Making a script from a
  file means parsing `CREATE TABLE` back into the designer's model, for four dialects, including
  every way a person might hand-write one. The connection-to-connection compare gets its model
  from the catalog and needs none of that.

Decisions that came with it:

- **Unqualified files.** The file names neither its schema nor its own schema's tables in foreign
  keys. That way a file committed from DEV is the same file for LIVE, and comparing a schema with
  another schema's folder works. A test checks that DEV and LIVE write identical text.
- **Not a code kind.** `ParsePath` still returns nothing for `table\`, so no code tab, sync,
  deploy or assistant tool ever takes a table file for code. Tables have their own helpers,
  `TablePath` and `ParseTablePath`, and a fixed `.sql` extension, because there is nothing to
  choose per kind when nothing is deployed.
- **Export page only.** `ExportCode` takes `tables`, and only the Database export page passes it.
  The assistant's `git_compare_database` stays about code.
- **Working copy, not HEAD.** The compare reads the files on disk, so files just copied in by the
  export count before they are committed. The export page itself still compares with HEAD, as
  before (issue #28).
- **The text is the comparison.** A hand-edited file differs even when it means the same table.
  Normalising SQL to avoid that would be the parser again. The way to settle it is to export and
  copy the generated file.
## Oracle TNS aliases and external logins (2026-12-24, issue #140)

An alias already worked when typed into the service field with no host: the client resolves it.
What was missing was everything around that. Nobody could see which aliases there were or what
they pointed at, there was no way to bring a whole tnsnames.ora in, a wallet login still needed a
password, and an SSH tunnel refused aliases.

- **Parsing is ours; resolving stays the client's.** `tns::Parse` reads the file only to list
  aliases, show where each one points, and give an SSH tunnel a host. The connect string the
  client gets is still the alias, so LDAP naming, `NAMES.DEFAULT_DOMAIN` and anything else the
  client does keep working. An instance imported from the file stores the alias, not the address
  it resolves to today.
- **The search order is the client's**: `TNS_ADMIN` in the environment, the registry's
  `KEY_*\TNS_ADMIN`, `ORACLE_HOME` and each home's `network\admin`, then the folder of the
  `oci.dll` on PATH. A folder counts only if it holds a tnsnames.ora, because full-client homes
  often have an empty `network\admin`. `IFILE` is followed relative to the including file, at
  most 8 deep and never into a file already read.
- **The client never sees a changed TNS_ADMIN.** Found writing the test: setting `TNS_ADMIN` in
  the test process, even before the first connect loaded oci.dll, still gave ORA-12154. SQL*Plus
  with the same file and the variable set in its parent connected. The 12.1 client here takes
  the environment the process started with. So the alias connect test
  (`OracleConnectsThroughATnsAlias`) needs the runner to set `TNS_ADMIN` and
  `SQC_TEST_TNS_ALIAS`, and skips otherwise. Finding the file, which is the app's own code, is
  tested in-process with a temporary `TNS_ADMIN`, and needs no server.
- **The external login uses `/` as the user, not a new setting.** This is SQL*Plus's own
  spelling, the same convention as `sys as sysdba` in that field, and SQL Server's "no user means
  Windows sign-in". It needs no profile schema change, and `Describe()` already gives `/@alias`.
  `ConnectionProfile::ExternalSignIn` answers "is there no password to ask for" for both engines,
  so the MCP host's check covers both. ODPI-C's `externalAuth` does the rest. There is no wallet
  or OS-authenticated account on the test server, so this path is tested only as far as the
  terminal command line and the profile rule.
- **An SSH tunnel with an alias** takes the alias's first address with a host. It can only
  forward one port, so failover addresses can't be followed. A descriptor typed in the service
  field is still refused, with a message saying to enter the host.
## SSH terminal (2026-12-24, issue #113)

Asked for after the SSH tunnel (#94). The built-in profile follows sqlcmd's pattern (#109),
because ssh likewise has nothing useful to do without a target.

- **Two kinds of target.** The current connection's instance's tunnel server is one, with its
  user, port and key file (`SshTargetFor`). A typed `[user@]host[:port]` is the other, and the
  last one is remembered. Agent sign-in needs nothing from the app. A saved password, or a key's
  passphrase, is typed at the prompt, as the database clients' passwords are (#38). It is never
  put on the command line and never in the environment.
- **A stricter prompt check for SSH.** `IsPasswordPrompt` accepts any line ending in
  "password:". The secret waits up to 30 seconds, long enough to answer a first host-key
  question, and by then the shell may already be the server's, where `passwd`'s
  "Current password:" would get it. So an SSH tab uses `IsSshSecretPrompt`, which accepts only
  ssh's own "user@host's password:" and "Enter passphrase for key '...':".
- **Host keys stay with ssh.** The terminal uses the user's own `known_hosts`, as ssh in Windows
  Terminal would, so a first connection asks in the tab. In the screen test, the question was
  answered "no" so that the test wrote nothing to the user's file. That showed the launch, the
  host check and the remembered host. A sign-in all the way through wasn't run, because it would
  have meant trusting the test server's key in the user's own `known_hosts`, or saving the test
  password in a profile.
## GitHub Copilot as the assistant's provider (2026-12-24, issue #105)

The owner decided that the assistant has one provider at a time, chosen by the user, and never
uses both.

- **ACP, not the Copilot SDK.** The issue's research found GitHub's Copilot SDK, which drives the
  Copilot runtime over a JSON-RPC protocol of its own and has no C++ SDK. Installing the CLI
  (1.0.129) showed a second route: `copilot --acp`, the Agent Client Protocol, which
  `copilot help acp` documents for editors such as Zed and JetBrains. ACP is an open standard
  published at agentclientprotocol.com, so the app speaks that. The SDK's wire protocol is the
  SDK's own business. Not checked: how long GitHub keeps `--acp` stable across CLI versions. The
  app checks the protocol version at `initialize` and stops with a clear message when it
  differs.
- **Tools through MCP.** ACP has no way for a client to offer tools of its own, but it does let
  the client name MCP servers for a session. The server is the app's own exe started with
  `--chat-tools <pipe>`, which relays each call to the running app over a named pipe. The pipe
  is shut as the issue #98 pipe is: only the user's SID, local clients only, the client checked
  to be the same user, plus a random part in its name. Each chat has a random 128-bit token,
  passed in the helper's environment rather than on its command line. A call is run only for a
  chat whose question is in progress. In the app the call goes through `DispatchToolCall`, the
  same code as Claude's tool_use blocks, so the access levels, modes, approvals and the
  Production rule are shared code, not copied rules.
- **Copilot's own tools are hidden, not refused.** In the first probe, without a tool list, the
  model listed powershell, view, apply_patch, web_fetch, task, skill and more. Some built-in
  reads run without asking the client, so answering permission requests alone would not have
  been enough. `--available-tools` with only the app's tool names left exactly those. The
  permission answers are a second line of defence: allow once for a call whose `tool_call`
  update named the app's server, refuse anything else, and never "always allow".
- **The whole tool set, checked per call.** Copilot reads tools/list once, when the session
  opens, while Claude's list is built for each request. So Copilot gets every tool, and
  `copilot::Offered` refuses a call the chat's current access, mode, git folder and scripts
  wouldn't offer, with the reason. The screen test showed this on a Schema only connection:
  Copilot tried `run_read_only_query`, was told the connection allows schema only, and said so.
- **Context with the message.** ACP has no system prompt. The app's `SystemPrompt` goes in front
  of a question, marked as coming from the app, only when it differs from the last one sent.
  Unchanged, it would cost tokens on every question.
- **History stays with Copilot.** The runtime owns the conversation. A failed or stopped turn
  can't be taken back as it is for Claude, so the panel keeps it: what it shows is what Copilot
  will remember. If Copilot exits, the next question opens a new session, and the panel says it
  starts with no memory of the chat.
- **A bug the tests caught.** The first version looped over `ToolDefinitions(...).Items()`. That
  is a range-for over a member of a temporary, which C++20 doesn't keep alive, so the tool list
  came out empty. It now holds the value in a local first.

## The VS Code extension (2026-12-28, issue #142)

A version of the app inside VS Code: `SQLClient.VSCode` (TypeScript) in front of
`SQLClient.Server` (this repo's Core and Data, without a window).

- **A process of our own, not a rewrite.** Rewriting in TypeScript on Node's drivers would run on
  Linux and macOS, but every engine quirk these notes record would have to be found again, and
  then kept in step in two languages. A native Node addon would save the process, but a crash in
  a database driver would take down VS Code's extension host, and every other extension with it.
- **JSON-RPC, one message per line.** As the MCP helper does. LSP's `Content-Length` framing buys
  nothing when no message can contain a raw newline. Offsets are UTF-16 indices, which JavaScript
  and Windows' `wchar_t` share. A Linux build would have to translate them.
- **Order.** Three things had to be kept in order, and each has a test:
  - Both of a session's workers can drain its events, so draining and sending share one lock.
  - A run's reply is sent before its events, under the same lock.
  - In the extension both can still arrive in one chunk, before the code awaiting the reply
    continues. `RunStore` keeps the early events until the run is known.
- **Which request a metadata event answers.** The events don't say, and `MetadataFailed` doesn't
  even say what failed. One worker answers them in the order asked, one event each, so the
  server keeps a queue. A new `Session` call that emits two events, or none, would break that.
- **Production is asked about by the server.** `run` answers `needsConfirmation` until it is sent
  again with `confirmed`, so no command added to the extension can forget. It asks about more
  than the app does: also statements `Classify` doesn't know, such as T-SQL's `IF ... DELETE`.
- **Connections are not shared with the app.** The extension has its own, with passwords in
  SecretStorage, and imports the app's once on request. Two programs writing the same registry
  keys would overwrite each other. The server runs under the settings profile `vscode` (issue
  #131), so its `known_hosts` is separate too.
- **Closing rolls back.** The server ends when its stdin closes, which happens even if VS Code is
  killed. It gives its sessions 5 seconds to close, then ends the process: one stuck in a network
  timeout must not leave it running.
- **Not there yet:** plan tree, grid editing, PL/SQL debugger, table designer, schema compare,
  monitor, and any platform but Windows x64.

## Installing the VS Code extension from Settings (2026-12-28, issue #144)

- **VS Code does the installing.** The app runs `code.cmd --install-extension` and reads what it
  prints. Rejected: putting the `.vsix` in the MSI, which would be older than the Marketplace's
  from the first extension release on, and a `vscode:extension/...` link, which only opens a page
  and never says whether it worked.
- **A button, not a prompt at startup.** Most users of the app don't use VS Code, and the first
  start can already have an update or a migration to ask about.
- **`cmd.exe` is unavoidable here.** `FindCopilot` refuses `.cmd` wrappers because their arguments
  would be parsed by cmd. `code.cmd` is the only supported way in, and the arguments are two
  constants of our own, so there is nothing for cmd to misread. Its path is quoted with `/s`.
- **The known install folders before PATH.** Editors built on VS Code can put their own `code` on
  PATH, and they install from a different marketplace.
- **Asked on every visit to Settings.** It takes under half a second, off the UI thread, and the
  extension may have been added or removed in VS Code since.
- **Testing it.** VS Code honours `VSCODE_EXTENSIONS`, so an empty folder there makes the
  extension look missing without touching the real one.
