# Feature survey: Harborfell SQL against other SQL clients

December 2026, issue #82. This compares Harborfell SQL 0.1.45 with Toad for Oracle (2026 R2),
PL/SQL Developer (16), DataGrip (2026.3) and DBeaver (26.3, Community and PRO). Oracle SQL
Developer and HeidiSQL are mentioned where they set the baseline.

The competitors' columns come from their documentation, release notes and long-standing
product behaviour, not from a hands-on trial of each 2026 release. Treat a single cell as
"they are known for this", not as a tested claim.

Key: **Yes** = Harborfell has it; **Part** = some of it; **No** = missing.
T = Toad, P = PL/SQL Developer, G = DataGrip, D = DBeaver.

## Where Harborfell is already ahead

These should be kept and featured in the README, not reworked.

- **Database code in git, per instance**: compare a code tab with git when it opens, deploy,
  export a schema to the repository, and the Source control panel. Toad's Team Coding and
  PL/SQL Developer's VCS plug-in do some of this. DataGrip and DBeaver leave it to the IDE or
  the file system.
- **Assistant with change requests**: Claude reads the real schema, writes scripts into
  `_Scripts\<Year>\<CR>`, never changes Production, and works with git. Every competitor added
  an AI chat in 2025–26 (DataGrip, DBeaver, PL/SQL Developer 16). None of them ties it to
  change-request scripts and an environment-aware hard block.
- **Environment tags** that change behaviour (a confirmation before DML or DDL on
  Production), not just a colour.
- **A real console (ConPTY) in the dock**, with SQL\*Plus, mysql and sqlite3 started already
  connected. The others have a basic console or none.
- **Native and small**: Win32 and Direct2D, no JVM. DataGrip and DBeaver need Java (DBeaver
  26.3 now needs Java 25). Startup time and memory are a real selling point.

## Editor

| Feature | Harborfell | Others | Notes |
|---|---|---|---|
| Find and replace in the editor (Ctrl+F, Ctrl+H, F3, regex) | **No** | T P G D | Only the terminal has a find (Ctrl+Shift+F). This is the most conspicuous gap in the app. |
| Code completion: schemas, tables, columns (alias-aware), package members, keywords | **No** | T P G D | The object cache the tree and Ctrl+K already use has most of what it needs. |
| SQL formatter (configurable case, indent, commas) | **No** | T P G D | |
| Bind variables and substitution variables (`:id`, `&name`) prompted before a run | **No** | T P G (D) | Oracle users expect it from SQL\*Plus and Toad. |
| DBMS_OUTPUT shown after an ordinary run | **Part** | T P G D | Only the debugger collects it today. |
| Go to object from the editor (Ctrl+click or F4 on a name opens it in the browser) | **Part** | T P G D | Ctrl+K search and Used by exist. There is no jump from the caret. |
| Snippets and templates (`sel` + Tab, user-defined) | **No** | T P G D | |
| Error markers while typing (syntax, unknown object) | **No** | G (T P D) | DataGrip's inspections are the reference. Compile errors are already shown after a compile. |
| Code folding and a PL/SQL outline (procedures in a package body) | **No** | T P G D | The object tree's package members do part of the outline's job. |
| Multiple carets and column selection | **No** | G D (T) | |
| Parameter hints for routines | **No** | T P G | The Arguments tab already has the data. |

## Results

| Feature | Harborfell | Others | Notes |
|---|---|---|---|
| Edit data in the grid (update, insert, delete rows, then save or revert) | **No** | T P G D | Expected by every user of these tools. Needs a key (primary key or ROWID) and the transaction rules Harborfell already has. |
| Filter and sort the grid without re-running | **No** | T P G D | |
| Single-row (record) view for wide rows | **No** | T P G D | |
| LOB viewer and editor (CLOB text, JSON, XML, BLOB image or hex, save to a file) | **No** | T P G D | |
| Export formats: Excel, JSON, XML, Markdown, SQL INSERTs to a file | **Part** | T P G D | CSV export, and INSERTs to the clipboard. |
| Fetch the next page or all rows | **Part** | T P G D | There is a fetch limit and a notice, but no "fetch more". |
| Sum, average and count of the selected cells in the status bar | **No** | G D (T) | Cheap and much liked. |
| Pin a result and compare two results | **No** | T G D | |

## Query performance

| Feature | Harborfell | Others | Notes |
|---|---|---|---|
| Explain plan | **Yes** | T P G D | Shift+F9. |
| Plan as a tree or diagram, with cost and cardinality per step | **Part** | T P G D | |
| Actual run statistics (DBMS_XPLAN ALLSTATS LAST, autotrace, MySQL EXPLAIN ANALYZE) | **No** | T P G D | |
| Top SQL and SQL monitoring (V$SQL, V$SQL_MONITOR, performance_schema) | **No** | T (G D) | Fits beside Sessions and Locks in Monitor. |
| Tuning advice | **Part** | T | The assistant explains plans. Toad's SQL Optimizer rewrites them. |

## Schema and objects

| Feature | Harborfell | Others | Notes |
|---|---|---|---|
| Schema browser with detail tabs | **Yes** | T P G D | On a par with Toad. |
| Object actions (compile, enable/disable, rebuild, grants, synonyms) | **Yes** | T P G D | 0.1.41–0.1.43. |
| Create and alter dialogs: table designer (columns, keys, indexes) with a DDL preview | **No** | T P G D | Actions cover changes to objects that exist. Nothing creates a table or adds a column without typing DDL. |
| Schema compare and sync script, between two connections or a connection and git | **No** | T P G D | Harborfell compares code with git already. Tables, indexes and constraints are the gap. |
| ER diagram of a schema or a selection of tables | **No** | T G D | |
| Search in source across a schema (text in all views, routines, triggers) | **Part** | T P G D | Ctrl+K searches names, and MySQL's Used by searches text. |
| Users, roles and privileges editor | **Part** | T D (G) | Grant and revoke from the Grants tab. |
| Data compare between two tables or connections | **No** | T (D) | |
| Scheduler jobs (DBMS_SCHEDULER, MySQL events): list, run, enable, history | **Part** | T P D | Events are listed. |

## Data movement

| Feature | Harborfell | Others | Notes |
|---|---|---|---|
| Import CSV or Excel into a table (column mapping, preview, commit size) | **No** | T P G D | |
| Copy tables and data between connections (also across engines) | **No** | T G D | DBeaver's Data Transfer is the reference. |
| Export DDL and data for many objects at once | **Part** | T P G D | The Database export page writes code to git. There is no data export. |
| Test data generator | **No** | T D | Low priority. |

## Connections and engines

| Feature | Harborfell | Others | Notes |
|---|---|---|---|
| PostgreSQL | **No** | T(Data Studio) G D | The largest gap in reach. The engine interface was built for it (issue #4). The app does not offer it until it is implemented (issue #125). |
| SQL Server | **No** | G D (T) | |
| SSH tunnel to the database host | **No** | G D (T) | Common for MySQL and PostgreSQL servers that aren't exposed. |
| Read-only connection (refuse DML and DDL at the client) | **Part** | G D | Production asks first. A hard read-only switch is a small change. |
| Oracle wallet / TLS (TCPS) and Kerberos settings in the app | **No** | T P G D | Works today only through sqlnet.ora. |
| Connection folders, and import from another tool (tnsnames.ora, DBeaver, Toad) | **Part** | T G D | tnsnames.ora: alias picker, import as instances, wallet / OS logins (issue #140). No DBeaver or Toad import, no folders. |

## PL/SQL development

| Feature | Harborfell | Others | Notes |
|---|---|---|---|
| Debugger | **Yes** | T P G(no) D(PRO) | On a par with PL/SQL Developer's. |
| Unit tests (utPLSQL: run, results, coverage) | **No** | T P(plug-in) (SQL Developer) | |
| Profiler (DBMS_HPROF) with time per line | **No** | T P | |
| Code analysis rules (Toad Code Analysis style) | **No** | T | The assistant could run these on request. |

## Productivity and automation

| Feature | Harborfell | Others | Notes |
|---|---|---|---|
| Query history | **Yes** | T P G D | |
| Saved queries and favourites, shared through the git folder | **No** | T P G D | |
| MCP server, so other AI agents (Claude Code and others) can use Harborfell's connections | **No** | G D | DataGrip 2026.2 and DBeaver 26.0/26.3 added one. It suits Harborfell's assistant and safety rules well. |
| Scheduled tasks (run a script or an export nightly) | **No** | T D | Toad Automation Designer, DBeaver Tasks. |
| Command-line runner (run a script against a saved connection) | **No** | G D | DBeaver's `dbvr`. |
| Cross-database query (join tables from two connections) | **No** | G | DataGrip 2026.3, through DuckDB. Low priority. |
| Local AI models (Ollama) | **No** | P D | Claude-only is a deliberate choice. Noted, not proposed. |

## What to build, in order

The order weighs how often a user meets the gap against its cost. Items 1 to 14 have issues on
project #3; the later ones are listed here only.

1. **Find and replace in the SQL editor.** Small, and its absence is the first thing a new
   user will hit. #83
2. **Code completion.** #84
3. **Editable results grid.** #85
4. **DBMS_OUTPUT after an ordinary run**, and **bind and substitution variables**. #86, #87
5. **SQL formatter.** #88
6. **Grid filter, sort, record view, selection sum, fetch more.** #89
7. **Table designer** (create and alter, with a DDL preview). #90
8. **Import CSV and Excel into a table**, and more **export formats**. #91, #92
9. **PostgreSQL engine**, then **SSH tunnels**. #93, #94
10. **Schema compare** (connection to connection, and connection to git). #95
11. **Execution plan tree with actual statistics**, and **Top SQL** in Monitor. #96
12. **LOB viewer.** #97
13. **MCP server** for other agents. #98
14. **ER diagram.** #99
15. Later: SQL Server, utPLSQL, profiler, saved queries, scheduled tasks, CLI, data compare,
    read-only connections, snippets, error markers.

## Sources

- DataGrip: [What's New 2026.1](https://www.jetbrains.com/datagrip/whatsnew/2026-1/),
  [2026.2](https://blog.jetbrains.com/datagrip/2026/07/16/datagrip-2026-2-ai-agent-skills-mcp-tools-and-cli-commands-for-data-source-management-bundled-jdbc-drivers-and-improved-session-control/),
  [2026.3](https://blog.jetbrains.com/datagrip/2026/11/05/datagrip-2026-3-agentic-development-with-jetbrains-air-cross-database-queries-duckdb-support-and-major-ux-improvements/)
- DBeaver: [news](https://dbeaver.io/news), [release notes](https://dbeaver.com/release-notes/),
  [26.0](https://dbeaver.com/2026/03/12/dbeaver-26-0/)
- Toad for Oracle: [2026 R2 announcement](https://forums.toadworld.com/t/toad-for-oracle-2026-r2-is-now-available/61764),
  [What's new in 2026 R2](https://support.quest.com/kb/4384388/what-s-new-in-toad-for-oracle-2026-r2-)
- PL/SQL Developer: [v16.0 release](https://www.componentsource.com/product/pl-sql-developer/releases/2870496),
  [16.0.1 pre-release](https://forums.allroundautomations.com/threads/pl-sql-developer-16-0-1-pre-release-available-with-ollama-support-and-ai-language-packs.17434)
