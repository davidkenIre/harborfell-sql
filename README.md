# Harborfell SQL

**Harborfell SQL** is a Windows desktop SQL client in the spirit of Toad: it
connects to a database, lets you write and run SQL in an editor, and shows the
results in a grid below it. It supports **MySQL** (and MariaDB, which speaks the
same protocol), **SQLite**, **Oracle** and **SQL Server**.

It is a native Win32 app written in C++, drawn with Direct2D in the style of Windows 11
Task Manager, with an amber accent. The repository and its projects keep the working
name `SQLClient`; the product is Harborfell SQL (issues #60 and #136).

**Formerly Ironbark SQL.** Version 1.2 renamed the app (issue #136). Updating from Ironbark
SQL is an ordinary update: the first start moves your settings, saved connections and
passwords, tabs, history and logs to the new name, and the app installs to
`%LOCALAPPDATA%\Programs\Harborfell SQL`. If you set up an AI agent to run the app's MCP
helper, point it at the exe's new path once.

The source is at [github.com/davidkenIre/harborfell-sql](https://github.com/davidkenIre/harborfell-sql),
under the [MIT licence](LICENSE.txt). The libraries built into the app keep their own
licences, listed in [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt). Downloads are at
[harborfell.com](https://harborfell.com). Code comments cite work items by number
(`issue #60`): they are in the project's own tracker, which is not public.

**Bugs, ideas and questions.** Report a bug or ask for a feature through the forms on the
public repository's [issues](https://github.com/davidkenIre/harborfell-sql/issues/new/choose),
and ask questions in its [Discussions](https://github.com/davidkenIre/harborfell-sql/discussions).
The app's **Report a bug or ask for a feature** link leads there too. Those issues have their own numbers, apart
from the ones in code comments. Security problems are reported privately: see
[SECURITY.md](SECURITY.md).

## What it does

**Connecting.** The app opens on the **Connections** page, first in the left
menu. It has two tabs, **Instances** and **Connections**, and opens on the one
last shown (Instances the first time). The Connections tab has the saved
connections on the left, marked when open, and the selected one's settings
beside them. Select one and **Connect** (or Enter, or a
double-click); **Cancel** or Escape goes back to the page you came from, the
edits dropped. **New connection** starts a blank one; **Delete** and, for an
open one, **Disconnect** are on its title row. The title bar's connection pill,
the Connections panel's **+** and a page's **Connect** button all open its Connections tab.

- Every connection is one you enter yourself: a user and password on an
  **instance**, typed in on this page. The app reads no connection from the machine registry.
- Each connection is tagged **Development**, **Test** or **Production**, and the
  tag colours it everywhere. A Production connection draws a red rule across
  the window and asks before any INSERT, UPDATE, DELETE or DDL runs.
- An **instance** is the server itself: a MySQL or SQL Server host and port,
  an Oracle host, port and service, or a SQLite file. A connection holds no
  address of its own. Pick its instance from the **Instance** dropdown. The
  dropdown lists every instance with its engine and address, and picking one
  picks the engine too. Several connections (ACME and SYSTEM on one Oracle
  database, say) share one instance and its git folder.
  - **New instance…** opens a blank instance on the Instances tab. **Add
    instance** brings you back to the connection with the new instance chosen;
    Cancel brings you back with nothing chosen.
  - **Manage instances…** opens the Instances tab.
- MySQL instances take host and port; the connection adds user, password
  (saved encrypted for the Windows user), default schema and TLS (Disabled /
  Preferred / Required).
- SQLite instances take a file, and the connection can create it if it doesn't
  exist.
- Oracle instances take host, port (1521) and service name; the connection adds
  user, password and an optional default schema. Leave the host empty to use the
  service field as a tnsnames.ora alias or a full connect descriptor. Type
  `sys as sysdba` as the user for an administrative login. Oracle needs a
  64-bit Oracle Client: see Prerequisites.
  - **TNS aliases** (issue #140). **TNS alias** beside the service field lists
    the aliases in the Oracle client's tnsnames.ora and fills one in, emptying
    the host. The line under the field says what the alias resolves to, or that
    the file doesn't have it. **Import from tnsnames.ora** on the Instances tab
    adds an instance for each alias that doesn't have one yet. The instance keeps
    the alias, not the address, so a change to tnsnames.ora applies as it does for
    SQL*Plus.
  - The file is found where the client looks for it: `TNS_ADMIN` in the
    environment, then each Oracle home's `TNS_ADMIN` in the registry, then
    `network\admin` under `ORACLE_HOME` and each Oracle home, then beside the
    `oci.dll` on PATH (Instant Client). `IFILE` includes are followed. The app
    only reads the file. The client takes `TNS_ADMIN` from the environment the
    app started with, so after changing it, restart the app.
  - **Wallet and OS logins.** Type `/` as the user (or `/ as sysdba`) for the
    client's external login: `/@alias` with a wallet (Secure External Password
    Store), or an OS-authenticated `OPS$` user. Leave the password empty;
    nothing is stored. The SQL*Plus terminal profile does the same.
  - **SSH with an alias.** Through an SSH tunnel, an alias goes to its first
    address's host and port and its service name. A full connect descriptor
    can't: enter the host instead.
- SQL Server instances take host and port (1433), or `server\instance` for a
  named instance found through SQL Browser. The connection adds user and
  password (leave the user empty to sign in as your Windows account), the
  **Database** to open, and encryption: Off, Preferred (encrypted, the server's
  certificate not checked, since most have a self-signed one) or Required
  (encrypted and checked). SQL Server needs Microsoft's ODBC Driver 17 or 18
  for SQL Server: see Prerequisites.
  - With no Database set, a login opens its own default database (`master`
    for `sa`). The database in use is shown beside **Objects**, on the
    connection's line in the Connections panel and in the editor's caption.
    Click it to switch to another database the login can open. The tree, the
    editor and the schema browser all move together, and running `USE name`
    in the editor does the same. The saved connection keeps its own Database.
- **Test connection** checks a profile without connecting to it.
- The form fills the width of the page. It is made of cards: **Identity**
  (name, environment), **Server** (the instance), **Sign-in** (user, password, whether it is remembered, default
  schema), **Security** (MySQL's TLS; Oracle's comes from its client's
  sqlnet.ora), **Claude assistant** and **Other AI agents (MCP)**. The cards sit
  two to a row when the window is wide enough, and one above another when it
  isn't. Test connection, Cancel,
  Save and Connect stay in a footer under the form; Delete is in the title row,
  away from Connect.

**Instances.** The Connections page's **Instances** tab lists every instance with its engine,
address, the number of connections using it and its git folder. Select one to
edit its name, address or git folder; a change applies to every connection on
it. **New instance** adds one before any connection uses it. The form is laid
out like a connection's, in cards: **Identity**, **Location**, **SSH tunnel**
and **Source control**, with Cancel and Save in the footer. **Delete**, in the title row, is offered
only for an instance no connection uses.

Instance names are unique. Leave the name empty and one is made from the host,
engine and port, with Oracle's service after them: `dbserver | Oracle | 1521 |
ORCLPDB1`, `dbserver | SQL Server | 1433`, `accounts.db | SQLite`. Two databases on
one server, on different ports or services, therefore get different names. A
host's domain is dropped (`dbserver.example.com` is `dbserver`), but an IP address is
kept whole. If the name is already taken, " (2)" is added. A name you type that
another instance already has is refused. Instances named by earlier versions,
after their service, host or file, are renamed this way the first time the app
starts; names you typed yourself are kept. Connections saved before
instances existed are grouped automatically the first time the app starts:
connections to the same server share one instance, which takes the git folder
the first of them had.

**SQL Server.** SQL Server 2016 and later, through Microsoft's ODBC driver
(issue #115).

- The app's *schema* is a SQL Server schema (`dbo`, `sales`...) inside the
  connection's database. The object tree lists the database's own schemas, and
  in each its tables, views, procedures, functions, triggers, sequences and
  indexes. A table's DDL is put together from the catalog: columns, keys,
  checks, foreign keys and indexes. Code shows its CREATE as it was written.
- The editor reads T-SQL: `[bracketed]` names, `N'...'` strings, `@variables`
  and `#temp` tables. `GO` alone on a line ends a batch, as in SSMS. A count
  after it (`GO 5`) is accepted and ignored. A batch that must go to the server
  whole goes as one statement up to the next `GO`, with its semicolons: one
  that starts with `DECLARE`, `BEGIN` ... `END`, `IF` or `WHILE`, and
  `CREATE`/`ALTER` of a procedure, function or trigger.
- `PRINT` output follows the statement in Messages, as DBMS_OUTPUT does on
  Oracle.
- Autocommit off is T-SQL's `IMPLICIT_TRANSACTIONS`: a transaction opens with
  the first statement that needs one, and Commit and Rollback end it, along
  with any `BEGIN TRANSACTION` you typed.
- The ER diagram, the table designer, schema compare, the Execute dialog and
  the assistant's change requests (run by sqlcmd) work on SQL Server.
  Schema compare ends each statement of its script with `GO`, so the script
  runs in the editor as it is.
- Explain and Explain with statistics work on SQL Server. See **Explain plan** below.

**SSH tunnel.** A MySQL, Oracle or SQL Server server that only its own network can see can
be reached through an SSH server that can see it. Set this up on the instance's
**SSH tunnel** group, and every connection to that instance goes through it.

- Turn the tunnel on and give the SSH server, its port and the user name. The
  instance's **Host** then means the database as the SSH server sees it. Use
  `127.0.0.1` if the database runs on the SSH server itself.
- Sign in with the **SSH agent** (the keys in Windows' OpenSSH agent, or ssh's
  defaults in `%USERPROFILE%\.ssh`), a **key file** (with its passphrase if it
  has one), or a **password**. Passwords and passphrases are stored encrypted
  for your Windows account (DPAPI), like connection passwords.
- The tunnel uses Windows' own OpenSSH client (`ssh.exe`), which is installed
  with Windows 10 1809 and later. Your `~/.ssh/config` applies to it, so
  settings such as ProxyJump work. A new server's host key is trusted the first
  time and refused if it ever changes. The app keeps its own `known_hosts` file
  and leaves yours alone.
- **Test connection** checks the tunnel first, then says which part failed:
  "SSH to … failed", or "SSH tunnel open; the database said …".
- The tunnel opens when the first connection needs it, is shared by the rest,
  and closes with the last of them, or when the app exits.
- An instance that names its database by TNS alias can't use a tunnel. Give it
  a host, port and service name instead. The command-line terminals (sqlplus
  and the others) connect directly, not through the tunnel.

**Several connections at once.** The **Connections** panel, left of the object
tree, lists every open connection:

- Each connection has its own editor tabs, object tree and transaction, and
  its instance's git folder. Click a connection to switch to it; its tabs and tree replace the
  other's.
- A query keeps running on its own connection while you work on another. The
  panel shows which connections are running and which hold uncommitted
  changes.
- The **×** on a row disconnects it, asking first if it holds uncommitted
  changes, and **+** opens another connection.
- The chevron collapses the panel to a strip of side tabs, one per connection,
  with its name written down the tab and its environment colour along the edge.
  With nothing open, the strip reads **No Connection**.
- The Objects panel's chevron hides it to a strip of the same kind, reading
  **Object Panel**. Click anywhere on the strip to show the panel again.
- Hidden, the assistant and source control panel on the right becomes the same
  kind of strip, reading **Assistant & Source Control** (or **Source Control**
  with no API key). A click on it shows the panel on the tab it was last on.
- Drag the right edge of the connections panel or the Objects panel to resize
  it, as with the assistant panel. The widths are remembered. Together the
  panels always leave the editor at least 420px, so in a narrow window they
  shrink first.
- A connection's tabs are saved with it and come back the next time you open
  it. Tabs typed before any connection is open go to the first one you open.

**The SQL editor.**

- Tabs survive a restart, unsaved ones included.
- Syntax highlighting and a line gutter.
- Ctrl+/ toggles comments; Ctrl+Shift+U and Ctrl+U change case.
- **Find and replace** (Ctrl+F, Ctrl+H, also on the right-click menu) opens a bar
  over the top of the editor. Every match is tinted, and the count says which
  one is selected ("3 of 12").
  - Enter or F3 goes to the next match, Shift+Enter or Shift+F3 to the previous,
    and both wrap round. F3 with the bar shut searches again for the last text.
  - **Aa** matches case. **ab** matches whole words, where `$` and `#` count as
    part of a name, so `V` is not found inside `V$SESSION`. **.\*** is a regular
    expression: `$1` in the replacement is its first group.
  - Text selected on one line is what to find. Select several lines first to
    search only inside them, or turn on the selection button.
  - **Replace** replaces the selected match and moves to the next; Enter in the
    replace box does the same. **Replace all** is one edit, so one Ctrl+Z undoes it.
  - Escape or the close button shuts the bar.
- Open and save `.sql` files.

| Key | Action |
|---|---|
| F9 or Ctrl+Enter | Execute the statement at the caret, or the selection |
| F5 or Ctrl+Shift+Enter | Run the whole tab as a script |
| Shift+F9 | Explain the statement at the caret |
| Ctrl+Shift+F9 | Explain with statistics: run the query and show what each step did |
| Ctrl+Shift+F | Format the selection, or the whole tab |
| Ctrl+Space | Code completion: names and keywords that fit at the caret |
| Ctrl+Break | Stop |
| Ctrl+K | Search tables, views, routines and columns |
| Ctrl+F / Ctrl+H | Find / find and replace in the tab |
| F3 / Shift+F3 | Next / previous match |
| Ctrl+Shift+A | Show or hide the assistant (once Claude or GitHub Copilot is set up) |
| Ctrl+Shift+G | Show or hide the Source control panel |
| Ctrl+N / Ctrl+O / Ctrl+S / Ctrl+W | New / open / save / close tab |
| Middle-click a tab, or click its close button | Close that tab, without switching to it first |

**Explain plan.** Shift+F9 shows the plan of the statement at the caret as a
tree of steps, each under the step it feeds. Each step shows its operation,
object, cost, estimated rows and predicates, as far as the engine gives them.
Click the chevron to fold a step away. The selected step's predicates are shown
in full under the tree.

- A bar shows each step's own share of the whole: of its cost in an estimate,
  or of its time when the query was run. The steps with the largest share are
  drawn in amber.
- **Explain with statistics** (Ctrl+Shift+F9, the editor's right-click menu, or
  **Run with statistics** above a plan) runs the query to its last row. The
  rows stay on the server and are not fetched. It then shows the actual rows,
  time, starts and (on Oracle) buffer gets of each step beside the estimate.
  An actual row count ten times off the estimate is drawn in amber: that is
  usually why a plan is bad.
  - It is for queries only. A statement that changes data, or a `SELECT ... FOR
    UPDATE`, is refused rather than run.
  - Oracle: the query runs with the `gather_plan_statistics` hint, and the
    figures are read from `V$SQL_PLAN_STATISTICS_ALL`, which needs
    `SELECT_CATALOG_ROLE` or `SELECT ANY DICTIONARY`. Nothing from the Tuning or
    Diagnostics Packs is used.
  - MySQL 8.0.18 and later use `EXPLAIN ANALYZE`; MariaDB uses `ANALYZE`.
    SQLite keeps no run statistics, so the command is greyed out there.
  - SQL Server: the query runs under `SET STATISTICS PROFILE ON`, which gives
    the actual rows and executions of each step, but no time per step. The
    shares are therefore of cost. Here the query's rows do come back, as a tab
    in front of the plan: the server only sends the profile after the last
    row. Rows past the fetch limit are read and dropped, not kept. The plan's
    tab is the one shown.
- **Show as grid** shows the rows the engine answered with, as before; **Show
  as tree** goes back. Copy and Export take those rows. A plan the tree can't
  read is shown as a grid.
- The plan comes from `PLAN_TABLE` on Oracle, `EXPLAIN FORMAT=TREE` on MySQL
  8.0.16 and later, classic `EXPLAIN` on MariaDB and older MySQL (one row per
  table), and `EXPLAIN QUERY PLAN` on SQLite.

**Code completion.** A list of what fits at the caret opens under the word
being typed. After FROM, JOIN, UPDATE or INTO it offers the schema's tables,
views and routines, and the schemas. After `alias.` or `table.` it offers that
table's columns, working out the aliases from the statement. After `package.`
it offers the package's procedures and functions, and after `schema.` that
schema's objects. In a select list or a WHERE clause it offers the statement's
columns, then keywords and functions. Typing narrows the list; Up and Down
choose; Tab or Enter inserts; Escape closes. An Oracle name stored in capitals
goes in lower case when that is how you are typing; a name that needs quotes
gets them. Names come from the object tree's lists, and a table's columns are
fetched the first time they are needed. A table created in an uncommitted
transaction is not offered until it is committed, because the names are read
on a separate connection. The list opens by itself after a "." and after two
letters of a name; turn that off with *Complete as you type* in Settings, and
Ctrl+Space still opens it.

**Variables.** Before Execute, Run script or Explain, the editor looks for
variables in what is about to run. If it finds any, it asks for all of their
values in one dialog. The tab remembers the values for next time, until it
closes; they are never saved.

- *Bind variables* are sent to the server as values, never pasted into the
  text, so a quote in one is just a character. Choose Text, Number, Date
  (`YYYY-MM-DD`, optionally with `HH:MI[:SS]`) or NULL for each.
  - Oracle: `:name`.
  - SQLite: `:name`, `$name`, `@name`, `?` and `?3`.
  - MySQL: `?`, through the server's `PREPARE` and `EXECUTE USING`.
- MySQL `@var` user variables belong to the script, which sets them itself, so
  they are never asked for.
- *Substitution variables* (Oracle, as in SQL*Plus): `&name` and `&&name` are
  replaced with the text given before the statement runs. A `.` straight after
  the name ends it (`&prefix._log`). `SET DEFINE OFF` and `SET DEFINE ON` in a
  script turn substitution off and on for the statements after them, and are
  never sent to the server.
- Variables in comments are ignored. So are `:new` and `:old` in a `CREATE
  TRIGGER`, and anything else in a `CREATE` or `ALTER`.
- Runs that come from elsewhere (syncing a code file, the Execute dialog, the
  assistant) run as written, without asking.

**Formatting.** Ctrl+Shift+F, or *Format SQL* on the editor's right-click menu,
lays out the selection or the whole tab:

- Each clause (SELECT, FROM, WHERE, ...) starts a line, and joins line up
  with FROM.
- List items, and the AND / OR conditions of WHERE, HAVING and ON, go on lines
  one step in.
- Subqueries are indented inside their parentheses.
- PL/SQL and MySQL routine blocks are indented by their BEGIN / END,
  IF / END IF, LOOP / END LOOP, CASE and EXCEPTION structure.

Strings, quoted names and comments are never changed. SQL*Plus lines such as
`SET DEFINE OFF` are left as they are. Blank lines between statements are kept;
blank lines inside a statement are removed, because a blank line ends the
statement F9 runs.

The only things that change are whitespace and the case of keywords (and of
names, if you ask). The formatter checks its own result before using it: if
anything else would differ, the text is left alone and the status bar says so.
One Ctrl+Z undoes it.

Set keyword case, name case, indent, comma position and AND / OR line breaks
under *Settings → Editor*. Name case defaults to *As written*, because MySQL
table names can be case-sensitive.

**Transactions** work as Toad's do:

- Autocommit is **off** by default, so a mistake can be rolled back.
- The caption shows when changes are uncommitted; **Commit** or **Rollback**
  ends them.
- `LOCK TABLE` and `SELECT ... FOR UPDATE` (and MySQL's `FOR SHARE`) change
  nothing, but their locks block other sessions until Commit or Rollback. The
  caption then says *open transaction holding locks*. MySQL's `LOCK TABLES`
  isn't counted: Commit doesn't release those locks, `UNLOCK TABLES` does.
- Closing the app or disconnecting with either one open asks first.

**Results.**

- Each result set gets a grid: NULL in italics, numbers right-aligned,
  resizable columns.
- Copy as tab-separated text (Ctrl+Shift+C adds headers) or as INSERT
  statements.
- **Export** writes the rows to a file: CSV, Excel (.xlsx), JSON, XML, a
  Markdown or HTML table, or INSERT statements. Pick the format by the file
  type in the Save dialog. The schema browser's Data tab exports the same way,
  and there the INSERTs name the table; elsewhere they say `table_name`. If the
  fetch limit cut the result short, Export offers to run the query again and
  write every row. Excel keeps numbers past 15 digits (long ids) as text, so
  they are not rounded.
- Fetching stops at the fetch limit (default 1,000 rows, set in Settings), and
  the status bar says when more rows were left. **Fetch more** and **Fetch all**
  above the grid then get the rest. They run the query again with a higher
  limit, because the cursor is closed at the limit rather than held open. They
  are offered only for a query, on a tab with one result.
- **Sort and filter** the fetched rows without running the query again. The
  button at the right of a column header sorts ascending, then descending,
  then back to the order fetched; NULLs go last. **Filter rows** keeps the rows
  with a value containing the text, ignoring case. Copy and Export then take
  the rows as shown.
- **Record** shows the current row as a list of column names and values, for
  rows too wide to read across. The arrows step through the rows.
- Select more than one cell, and the status bar shows their count, plus the
  sum, average, minimum and maximum of the numeric ones.
- **The value viewer.** Double-click a cell, or press Enter, to see its value
  in full. JSON and XML are laid out with indentation (Text shows them as
  stored). A BLOB that holds a PNG, JPEG, GIF, BMP, ICO, TIFF or WebP image
  shows the picture, and Hex shows any value as a hex dump. The header gives
  the column's type and the value's size. **Copy** copies what is shown.
  **Save to file** writes the value as it is stored: the bytes, or the text
  as UTF-8.
  - The grid shows only the first bytes of a binary value, as hex with its
    size. The viewer reads the whole value from the table by the row's key, on
    the tab's own connection, so a value saved but not yet committed reads as
    saved. That needs a single-table query with the table's key, the same
    check Edit makes. Otherwise the viewer shows the start of the value and
    says why. Text values (CLOB, TEXT) are fetched whole.
  - While editing, **Load from file** puts a file into the cell: as bytes for
    a binary column, or as UTF-8 text otherwise. Save above the grid then
    writes it. Bytes typed into a binary cell are written as hex, such as
    `0x48656C6C6F`. Files are limited to 16 MB. On Oracle a binary value is
    limited to 2,000 bytes, because grid edits write values into the
    statement rather than as bind variables. Long text has no such limit: it
    goes as `TO_CLOB` pieces.
- **Edit data in place.** **Edit** above the grid makes the rows of a
  single-table query editable. *Edit data* on a table in the object tree, or in
  the schema browser, opens the table's rows already editable. Double-click a
  cell, or press F2 or Enter, to change it. Enter keeps the value, Esc drops it,
  and Tab moves to the next column. Ctrl+0 sets NULL. **Row** adds a row, and
  **Delete** (or the Delete key) marks the selected rows. Delete again unmarks
  them. Changed cells are amber, new rows green and rows to delete red.
  **Save** lists the UPDATE, INSERT and DELETE statements, then runs them in
  the tab's own transaction and runs the query again. Nothing is permanent
  until you Commit; Rollback undoes it. On a Production connection, Save asks
  first, like any other change. **Revert** puts the rows back as fetched.
  - Rows are found by the table's primary key. Without one, Edit uses a
    unique index on NOT NULL columns, then Oracle's `ROWID` or SQLite's
    `rowid` if the query selects it. Otherwise Edit says what to add. It also
    explains why a join, GROUP BY, DISTINCT or UNION result cannot be edited.
  - Every key column must be in the result. Columns that are not the table's
    own (expressions, aliases of other columns) are shown but cannot be edited.
  - Values are written as typed: a number into a numeric column, quoted text
    otherwise, so the server converts dates and the like as it would in SQL.
  - While there are edits, sorting, filtering and Fetch more are off. The edits
    are kept by row number.
  - A save stops at its first failing statement and the edits come back. The
    statements before it are still in the transaction, so Rollback before
    saving again.
- **Messages** lists each statement's outcome.
- On Oracle, what a statement or script writes with `DBMS_OUTPUT.PUT_LINE`
  (on SQL Server, `PRINT`) follows its line in Messages (double-click it to see every line). A failing
  statement shows its output too. Turn this off with *Show DBMS_OUTPUT* in
  Settings. A line longer than 2,000 bytes is cut short, and output past about
  1 MB from one statement is dropped, with a note saying so.
- **Run script as text.** Run script (F5) on a tab of several statements
  shows one **Output** tab in place of a grid for each result, the way SQL*Plus
  prints a script: each statement echoed after `SQL>`, its rows as a text table
  (up to 1,000 rows), "N rows updated." for DML, errors, DBMS_OUTPUT and the
  time taken, in order. Double-click a table to open that result in a grid in a
  new tab; it is not run again. Copy copies the whole log. Execute (F9), and a
  script of one statement, keep the grid. Turn this off with *Run script shows
  text output* in Settings.

**Importing a file.** Load a CSV or Excel file into a table. Right-click a
schema in the object tree and choose *Import a file into a new table…*, or
right-click a table and choose *Import data…*.
- **Reading the file.** CSV, tab-separated and `.xlsx` files are read.
  - For CSV, the delimiter is found for you (comma, semicolon, tab or bar);
    you can also pick one.
  - The file may be UTF-8, UTF-16 or the ANSI code page Excel's "CSV" uses.
  - For Excel, pick the sheet. Dates come in as dates, even when stored as
    Excel's day numbers.
  - *First row is names* says whether the first row holds column names.
  - *Dates* says how to read dates like `03/04/2024`: D/M/Y or M/D/Y.
    ISO dates (`2024-04-03`) are read either way.
  - The first 200 rows show in a preview.
- **A new table** gets one column for each column of the file. Each name comes
  from the file's header, and each type is guessed from the column's values:
  - whole numbers, decimals, dates, dates with times, or text sized to the
    longest value;
  - a number with a leading zero, such as a ZIP code, stays text.

  You can change a name or a type, or switch a column off to leave it out.
- **An existing table** takes each file column whose name matches one of its
  columns. Change any match with the column's button. A table column given
  nothing gets its default.
- **Loading.** Rows go in as multi-row INSERTs (500 at a time; 100 on Oracle),
  in the tab's own transaction.
  - When an INSERT fails, its rows are tried one at a time. The rest still
    load, and each refused row is listed with its row number and the server's
    reason (*Show refused rows*).
  - With autocommit off, *Commit* chooses when to commit: at the end, every
    1,000 rows, or not at all. Not at all leaves the rows for Commit or
    Rollback on the toolbar.
  - *Cancel import* stops after the current batch.
  - On a Production connection, Import asks first.

**Terminal.** The **+** after the result tabs opens a terminal. It lists the
profiles found on this machine: PowerShell 7, Windows PowerShell, Command Prompt,
Git Bash (from Git for Windows, never WSL's `bash.exe`), the database clients
SQL*Plus (started with `/nolog`), sqlcmd, mysql and sqlite3, SSH, and the coding CLIs
Claude Code and GitHub Copilot CLI, each shown only when installed. A CLI installed
with npm is a `.cmd` wrapper, which runs through `cmd.exe /d /s /c`; closing the tab
ends it and the program it started. sqlcmd can't start unconnected, and the
built-in sqlcmd is for a server you have no connection to, so it asks for
the server, written as connections are named: `server` signs in with your Windows
login (`-E`), `user@server` with a SQL Server login (`-U`; sqlcmd asks for the
password, which is never put on the command line). The last server that reached
sqlcmd's prompt is remembered, and the menu also offers "sqlcmd on another server".
A sqlcmd that exits without logging in says how to pick a server.

**SSH** (issue #113) opens a shell on a server with Windows' own OpenSSH
client (`System32\OpenSSH\ssh.exe`, else an `ssh.exe` on PATH), the one the SSH
tunnel uses. When the connection's instance has an SSH tunnel, the menu offers
**SSH to** that server, with the instance's user, port and key file. A password
or key passphrase saved with the tunnel is typed at ssh's own prompt (`user@host's
password:` or `Enter passphrase for key`) and at no other, and never put on the
command line. **SSH…** asks for `[user@]host[:port]`, remembers the last one, and
leaves the password to you. Host keys are ssh's business: a new server asks to be
trusted in the terminal, and the answer goes to your own `known_hosts`.

Your own profiles come after them. A
terminal starts in its profile's folder, else the connection's git folder, else
your home folder. It is a real console, hosted with the Windows
pseudo-console (ConPTY), so command-line tools behave as they do in Windows
Terminal: colours, line editing, prompts.

- Each terminal is a tab beside Messages, and they stay open while you switch
  editor tabs or connections. The button on the right shows the terminal full page,
  over the object tree and the dock, and back.
- Click in it to type. While it has the keyboard it gets nearly every key, F5
  and Ctrl+N included, as in Windows Terminal. Ctrl+V pastes. Click elsewhere to
  give the keyboard back to the app.
- Drag to select, double-click to select a word, Shift+click to extend.
  Ctrl+C copies when there is a selection, and interrupts the program when
  there is none. Escape clears the selection.
- Pasting several lines into a database client (SQL\*Plus, mysql, sqlite3, sqlcmd)
  asks first, because each line runs as it arrives.
- **Ctrl+Shift+F** finds in the output and the scrollback. Enter goes to the
  older match, Shift+Enter to the newer one. It is not Ctrl+F because shells
  and `less` use that key.
- Paths and URLs in the output are underlined under the mouse; Ctrl+click opens
  them. A script (.sql, .pkb...) opens in the editor, a folder in Explorer, and
  any other file is shown in Explorer rather than run.
- Right-click the terminal or its tab for Copy, Paste, Select all, Find,
  Rename, Restart and Close. Double-click a tab to rename it. Restart starts
  the same program again in the same tab, and a connected client logs in again.
- The mouse wheel or Shift+Page Up / Page Down scroll back through the output.
  **Settings → Terminal → Scrollback** sets how many lines are kept (10,000 by
  default). Typing returns to the end.
- The terminal resizes with the panel, and full-screen tools redraw to fit.
- Closing a terminal's tab ends its program, asking first if it is still
  running. Closing the app asks once for all of them.
- **Settings → Terminal** says which built-in profiles were found, and adds your
  own: a name, a program (a full path or a name on PATH), arguments and an
  optional start folder. Use it for SQLcl, psql, Git Bash or a script.
- **Open in SQL\*Plus / mysql / sqlite3 / sqlcmd** starts the connection's own client
  already logged in. It is first in the **+** menu, and on right-click of the
  title bar's connection pill or a connection in the connections panel. The
  password is never on the command line, where any process can read it: the
  app types it at the client's own `Enter password:` prompt. The tab is named
  for the connection and drawn in its environment colour. On a Production
  connection it asks first, because what you type there runs without the
  editor's checks. A user name like `sys as sysdba` logs in `AS SYSDBA`.
  - sqlcmd opens on the connection's server, in the database the editor is
    in, so a database chosen with the picker carries over. A connection with
    no user signs in with your Windows login (`-E`). Encryption follows the
    connection's SSL setting: Preferred encrypts without checking the
    certificate (`-N -C`), and Required checks it (`-N`). `-I` turns
    `QUOTED_IDENTIFIER` on, as it is in the editor.
  - None of the clients go through the connection's SSH tunnel. They connect
    to the server directly.
- **Run in SQL\*Plus / mysql / sqlite3 / sqlcmd** (the editor's right-click menu, and
  **Run this tab in…** in the **+** menu) runs the whole tab with the
  connection's own client, for what only the client understands: SET, SPOOL and
  @ in SQL\*Plus, DELIMITER and SOURCE in mysql, `:setvar` and `:r` in sqlcmd. It
  uses `@file`, `source file`, `.read file` or `:r file` then `GO` in the connection's terminal, opening one if needed and
  waiting for the client's prompt. A saved, unchanged file runs from its own
  path, so its relative includes work. Unsaved changes run from a copy in the
  temp folder, because the app won't save your file without being asked.
  Production asks first.
- **Send selection to terminal** (the editor's right-click menu) types the
  selected text into the terminal shown, then Enter.

**Browsing.**

- An object tree sits beside the editor; double-clicking a name inserts it.
- On Oracle, a package or type opens (with its chevron) to its parts:
  - the specification and body, with a body that doesn't compile marked **invalid**;
  - a package's procedures and functions, with their signatures, overloads included;
  - a type's attributes and methods with their data types, or a collection's element type.

  Double-clicking the specification or body opens its code; double-clicking a
  package routine inserts it as `schema.package.routine`.
- The **Schema browser** lists a schema's objects. The type picker under the
  schema narrows the list to one type (Tables, Views, Procedures, Packages...),
  with a count for each. With all types shown, the list has a heading per type;
  clicking a heading picks that type.
- The chosen object's details are tabs, and which tabs depend on its type and
  the database:

  | Object | Tabs |
  |---|---|
  | Table | Columns, Data, Indexes, Constraints, Referential (both directions), Triggers, Partitions, Stats / size, Grants, Synonyms, Used by, Auditing, DDL |
  | View | Columns, Data, Triggers, Uses, Used by, Grants, Synonyms, Errors, Properties, DDL |
  | Procedure, function | Source, Arguments, Errors, Uses, Used by, Grants, Synonyms, Properties |
  | Package | Source, Body, Arguments, Errors, Uses, Used by, Grants, Synonyms, Properties |
  | Type | Source, Body, Attributes, Methods, Errors, Uses, Used by, Grants, Synonyms, Properties |
  | Trigger, index, sequence, event | the tabs that apply to them |

  That is the Oracle list. MySQL has no synonyms, auditing or compile errors, and
  its **Used by** searches the stored definitions for the name, because MySQL keeps
  no dependency catalog. SQLite has no grants, partitions or stored code beyond
  triggers. A tab that doesn't apply isn't shown.
- Each tab loads when first opened. A tab the login has no privilege for shows
  the server's error and leaves the others working. On Oracle, sizes and other
  users' audit settings need DBA views: a DBA sees them, and an ordinary login
  sees what it is allowed to.
- Grid tabs are results grids: copy, Copy with headers and Export to CSV work as
  in the editor. Double-click a row of Used by, Uses, Triggers or Referential to
  open that object. The browser stays on the same tab as you move between
  objects of one type.
- **Script to editor** opens the script on screen (Source, Body or DDL) in a new
  editor tab.
- Right-click an object for Query top rows, Generate SELECT or INSERT, and Show
  DDL.
- **Actions** change the object: right-click it in the list or the object
  tree, right-click a detail tab's row that names an object (a trigger in
  Triggers, say), or use the **Actions** button beside the object's name.
  Every action works the same way:
  - A dialog says what it does in plain words and shows the exact SQL. You can
    **Run** it, **Open in editor** to change or keep it, or cancel.
  - Destructive actions have a red button.
  - On a Production connection, a second confirmation follows.
  - It runs on the editor's connection, stops with Ctrl+Break and goes to
    History, but it doesn't touch the editor's results.
  - The browser reloads afterwards, and the caption says how it went.
  - Only the actions that apply to the database are offered.

  The actions:
  - **Drop**, for every object type each database has. For code, tables and
    views the dialog also lists what uses the object, read when it opens.
  - Triggers (Oracle): **Enable**, **Disable**, **Compile**; on a table,
    **Enable all triggers** and **Disable all triggers**. MySQL and SQLite can't
    switch a trigger off, so there it is Drop only; Open code keeps its source
    a right-click away for recreating it.
  - Code and views (Oracle): **Compile**, and for a package or type also
    **Compile specification** and **Compile body**. If it doesn't compile, the
    message lists the lines in error and the Errors tab shows them.
    **Compile with debug...** is there for the debugger.
  - Sequences (Oracle, MariaDB): **Restart at...**, **Change increment...**,
    **Change cache...**. Each asks for the number first, then shows the SQL.
  - Tables: **Count rows** and MySQL's **Check table** open their answer in a
    new editor tab without asking. **Gather statistics** (Oracle) or
    **Analyze**; **Comment...**; **Copy structure as...** (an empty copy under a
    new name); **Rename...**; **Truncate...** (SQLite: **Delete all rows...**).
    Oracle also has **Shrink space**, **Move to tablespace...** (which rebuilds
    the indexes the move leaves unusable), **Rebuild unusable indexes**,
    **Enable/Disable foreign keys referencing it** (for a bulk load or a
    truncate), **Drop and purge...** and **Drop with referencing keys...**.
    MySQL has **Optimize** and **Repair**; their report opens in an editor tab.
    SQLite has **Vacuum the database**.
  - Constraints: right-click a row of the Constraints or Referential tab.
    Oracle: **Enable**, **Enable without checking rows**, **Validate**,
    **Rename...**, **Disable**, **Drop...**, and for a primary or unique key
    **Disable/Drop with foreign keys**, since a key that others point at can't be
    disabled or dropped alone. MySQL: **Drop...** in the form the kind of
    constraint needs. SQLite can't change a constraint without rebuilding the
    table, so none are offered.
  - Indexes: Oracle **Rebuild**, **Rebuild online** (Enterprise Edition),
    **Coalesce**, **Gather statistics**, **Make invisible** / **visible**,
    **Rename...**; MySQL **Rename...**; SQLite **Rebuild** (REINDEX).
  - Grants: **Grant SELECT to...**, **Grant read and write to...** (tables and
    views) and **Grant EXECUTE to...** (code) ask who to grant to: an Oracle user
    or role, or PUBLIC; a MySQL account as user@host, where just user means any
    host. For a column, WITH GRANT OPTION or another privilege, use **Open in
    editor** in the confirmation. In the Grants tab, select rows and right-click
    for **Revoke**. Oracle can't revoke a column grant on its own, so the dialog
    says it revokes the privilege on the whole object.
  - Synonyms (Oracle): **Create synonym...** and **Create public synonym...** on
    the object; **Drop synonym** on a row of its Synonyms tab.
  - Select several rows of a detail tab (Shift+click, or the row numbers) to run
    a command they all have on all of them: **Disable 3 triggers**.
  - Actions that need a value (a new name, a number, a comment) ask for it
    first, then show the SQL with the value in it. A plain Oracle name is
    upper-cased, as Oracle stores it; put it in double quotes to keep its case.
- **Table designer.** Right-click a schema in the object tree for **Create
  table…**, or a table for **Design table…**.
  - Tabs cover the columns (key, name, type, NULL, default, and a comment
    except on SQLite), the primary key and indexes, foreign keys (with ON
    DELETE), and checks.
  - The table's own comment opens as it is on the server, except on SQLite,
    which keeps none. Clearing the box removes it. Schema compare also reports
    a table comment that differs.
  - **Review SQL…** shows the statements in the usual action confirmation, so
    Open in editor and the Production prompt apply.
  - A change makes only the statements it needs: a rename is a rename, and a
    part left alone is never restated. Dropping a column has a red button.
  - The designer stays open until the change has gone through, so a refused
    change can be fixed and tried again.
  - On Oracle, MODIFY names only what changed; restating NOT NULL is an error
    there.
  - On MySQL, a new column keeps its place (FIRST / AFTER).
  - On SQL Server:
    - Renames use `sp_rename`.
    - A default is a constraint of its own. When a default changes, or is in
      the way of a type change or a dropped column, the designer looks up the
      constraint's name on the server and drops it. A default that is made
      again keeps its old name.
    - Comments are stored as `MS_Description`, as SSMS shows them.
    - New columns go at the end of the table, whatever order the designer
      shows; the review says so.
    - IDENTITY can't be added to or taken off a column in place, and a
      computed column can't be changed in place. The designer says so
      instead of trying.
  - SQLite changes little in place: adding, renaming and dropping columns,
    and indexes. Anything else, such as a type, NOT NULL, a default, the keys,
    a foreign key or a check, rebuilds the table, and the designer says so
    first. The rebuild follows SQLite's own recipe:
    - foreign keys are switched off, so dropping the old table can't cascade
      into tables that reference it;
    - the new table is created and the rows are copied, then the old table is
      dropped and the new one renamed;
    - the indexes and triggers are made again, and the whole rebuild commits;
    - it needs no uncommitted changes on the connection;
    - if it fails part way it is rolled back, and foreign keys are switched
      back on.

    A table with AUTOINCREMENT, a generated column, COLLATE, ON CONFLICT or ON
    UPDATE is not rebuilt, because the design would lose those. Change it with
    SQL instead.
- **Schema compare.** Right-click a schema for **Compare with another
  schema…**. It compares that schema's tables (the source) with a schema on
  another open connection of the same engine, or with another schema on the
  same connection (the target).
  - Open the other connection in a workspace of its own first. The target is
    picked from the open workspaces.
  - Each table shows as to create, to change, only in the target, or the
    same. The identical ones are hidden until **Show identical** is on.
  - For the selected table, the differences are listed in words, and its
    definition on each side is shown side by side with the changed lines
    marked.
  - Parts are matched by what they are, not what they're called. An index on
    the same columns, a foreign key to the same table, or a check with the
    same condition is the same part, whatever each server named it, so
    Oracle's SYS_C names never show as differences. MySQL's integer display
    widths (`int(11)` and `int`) don't count either.
  - **Open script in editor** puts the script that makes the target match
    into a new tab on the target's connection. Nothing runs from the compare
    itself. Read the script, change it if you need to, and run it the usual
    way, with the Production prompt there.
  - The script is what the table designer would write for the same change,
    including SQLite's rebuild. A table only in the target is never dropped:
    its DROP is written commented out.
  - **Against the git folder** (issue #111). When the connection has a git
    folder, the target list also has **Git folder · <schema>**: the table files
    the Database export page writes (see *Database code in git*). It is the
    target to start with when no other connection of the engine is open. Each
    table shows as differing from its file, not in git, only in git, or the
    same, with the two definitions side by side. Pick another schema's folder
    to compare, say, a test schema with what was committed from development.
  - The files are compared as text with what the table designer would write
    for the table now, so a hand-edited file shows as differing. They are read
    as they are on disk, committed or not. There is no script from a file:
    **Database export…** opens the export page for the schema instead, to bring
    the files up to date.
  - Only tables are compared. Code objects (views, routines, packages,
    triggers) are compared with git under *Database code in git*.
- **ER diagram.** Right-click a schema for **ER diagram…**, or a table for **ER
  diagram of this table…**, which shows that table and the tables it references
  or is referenced by.
  - Each table is a box of its columns, with PK and FK marked and the type at
    the right. A column that is both, such as the order column of an order
    line, shows both marks. Each foreign key is a line from its column to the
    key it references, with the arrow at the referenced table.
  - The layout puts referenced tables to the left of the tables that reference
    them, ordered so that few lines cross. A table that nothing references
    sits just left of its nearest child, rather than in the far left column. A
    line that has to cross a column of tables goes through a gap between
    them, never through a table. Tables with no foreign keys either way are
    set out in rows underneath. A key to a table in another schema is not
    drawn.
  - Drag the background to move around, and use the wheel to zoom about the
    mouse. Drag a table to move it, and click one to light up its keys.
    **Fit** shows the whole diagram; **Lay out again** undoes the moves.
  - Double-click a table to open it in the Schema browser.
  - **Save as PNG or SVG…**: the picture type chosen decides the format. A PNG
    is drawn at twice the size in a light palette, whatever the app's theme;
    an SVG is the same drawing as text, for documents and further editing.
- Right-click a table, once the browser has its columns, for **Generate UPDATE**,
  **Generate DELETE** and **Generate MERGE** (MySQL: INSERT ... ON DUPLICATE
  KEY UPDATE; SQLite: INSERT ... ON CONFLICT), keyed on the primary key, with
  `?` for the values.
- **Schema commands**: right-click a schema in the editor's object tree, or open
  the schema dropdown in the Schema browser, where they follow the list of
  schemas.
  - Oracle: **Find invalid and disabled objects** (invalid code, disabled
    triggers and constraints, constraints not validated, unusable indexes, in
    an editor tab); **Recompile invalid objects**, which then lists what is still
    invalid; **Gather schema statistics**; **Generate DDL script**, the whole
    schema as one script in a new tab, ordered so it can run: types, sequences,
    tables, indexes, foreign keys, views, code, bodies, triggers. Generating it
    takes a while on a big schema; the tab opens when it is done.
  - **Export code and tables to git...** opens the Database export page with
    only that schema ticked.
  - SQLite: **Check the database** (integrity check).
- Browsing has its own connection, so it keeps working while a long query runs.

**Monitor.** A group in the left-hand menu. Click its header to show or hide
its pages:

- **Sessions** lists who is connected: user, machine, program and status, and
  for each session what it is running or waiting for, for how long, and which
  session is blocking it. The columns that tell sessions apart come first
  (session, user, status, what it waits on, its statement); long values are
  cut at a readable width, and the selected session's whole statement is shown
  wrapped under the grid.
- **This app.** Both pages leave out the connection they read through, and
  mark this app's other connections (the query connection, a debugger's) with
  **Yes** in a **This app** column. **Hide this app** in the page header takes
  those rows out too, so a lock or wait you see is someone else's; the footer
  says how many were hidden. The choice is remembered.
  - Oracle knows them by `CLIENT_INFO`, which the app sets to
    "Harborfell SQL <process id>@<computer>"; `MODULE` is "Harborfell SQL".
  - MySQL and MariaDB know them by the connection attribute
    `harborfell_instance`, read from `performance_schema.session_connect_attrs`.
    Where that table is off, the column is still there but empty.
- **Locks** lists the locks held and the locks waited for: session, object,
  mode held and mode requested, how long, and who blocks whom, with blockers
  first. Double-click a row that names an object to open it in the Schema
  browser.
- **Top SQL** lists the statements that have cost the server most since they
  were cached (Oracle) or since the server started (MySQL): the 200 with the
  most elapsed time.
  - Columns: executions, elapsed and CPU time, time per run, buffer gets and
    disk reads (Oracle), rows examined and statements that used no index
    (MySQL).
  - Click a column's sort button to sort by it, largest first. The sort stays
    through a refresh.
  - Double-click a row, or use **Open in editor**, to open the statement in a
    new tab, where Shift+F9 explains it.
  - Oracle reads `V$SQLAREA`, with SYS's own statements left out. It does not
    use `V$SQL_MONITOR` or AWR, which need the Tuning and Diagnostics Packs.
  - MySQL reads `performance_schema.events_statements_summary_by_digest`. Each
    row is a statement shape with its literals as `?`; MySQL 8 also keeps one
    real example of it, which is what opens in the editor.
- **Refresh** reloads a page. **Auto-refresh** reloads it every 5, 10, 30 or
  60 seconds while it is on screen.
- The pages are read only, and they use the browsing connection, so they
  still answer when your own query is the one waiting on a lock.
- Privileges:
  - Oracle reads `V$SESSION` and `V$LOCK`, which need `SELECT_CATALOG_ROLE` or
    `SELECT ANY DICTIONARY`. Without it, the page shows the server's error and
    says which privilege is missing.
  - MySQL and MariaDB show all sessions only with the `PROCESS` privilege.
    Without it, you see only your own.
- Lock sources by server:
  - MySQL 8 reads `performance_schema.data_locks`.
  - MariaDB and MySQL 5.7 read the InnoDB transaction tables instead. Each open
    transaction is listed with the lock it is waiting for.
- SQLite has no server, so it has no sessions or lock table to read. The pages
  say so.
- **Kill session...** in the page header, or a right-click on a row, ends the row's session.
  The right-click menu also has **Cancel its running statement...**, which leaves the session
  connected and makes its statement fail.
  - Both ask first, show the exact statement, and say when the connection is Production.
  - Oracle runs `ALTER SYSTEM KILL SESSION 'sid,serial#' IMMEDIATE` or
    `ALTER SYSTEM CANCEL SQL` (18c and later); both need ALTER SYSTEM.
  - MySQL runs `KILL CONNECTION` or `KILL QUERY`. Without SUPER or CONNECTION_ADMIN, a
    login can end only its own threads.
  - The page refuses to kill the connection it reads through.
**History.** Every statement run is recorded with its connection, time, row
count and result. You can search the list and open any entry in the editor.

**The Claude assistant.** A chat panel on the right of the SQL editor, for help
writing, understanding and tuning SQL.

- **Setup.** Paste an Anthropic API key (from console.anthropic.com) under
  Settings → Assistant. Until a key is set, the assistant is hidden everywhere.
  The key is saved encrypted for your Windows account and is never shown again.
  Settings offers only Test, Replace and Remove.
- **Using it.** Ctrl+Shift+A shows or hides the panel. Each editor tab has its
  own conversation. Replies stream in, and Stop cancels one.
  - Right-click a selection and choose *Ask Claude about the selection*.
  - Hover over an error in Messages and click *Explain*.
  - Each SQL block in a reply has *Insert* (at the caret, as one undoable edit),
    *Replace selection* and *Copy*.
  - Nothing Claude writes runs until you press Execute, so the Production
    confirmation still applies.
- **What Claude can look at.** It reads your real schema through read-only
  tools that the app runs itself:
  - list schemas and objects;
  - describe a table;
  - get DDL;
  - explain a query;
  - with permission, run one read-only query.

  Each look appears in the chat as a line, and clicking the line shows exactly
  what was sent. Claude never gets a connection or a password. A query from
  Claude must be a single SELECT-type statement, runs in the engine's read-only
  mode, and stops after 50 rows or 30 seconds.
- **Changing the database.** At **Full access** (set per connection, below)
  Claude can also run statements itself: queries, data changes, DDL such as
  `CREATE OR REPLACE FUNCTION`, and PL/SQL blocks. It can also commit and roll
  back. Ask it to "create a function that returns the best customer" and it
  creates the function, reads any compile errors and fixes them.
  - Statements run one at a time in the editor's session, so they share your
    transaction. With autocommit off, a data change stays uncommitted until
    it is committed. Each one goes into History.
  - The chip under the chat box shows the chat's **mode**. Click it, or
    press Shift+Tab in the chat box, to change it. Each connection remembers
    its own mode, and new connections start in Ask.

    | Mode | Runs without asking |
    |---|---|
    | Read only | Nothing: Claude reads and suggests SQL, as at Schema and data |
    | Ask | Queries only. Every change opens a dialog |
    | Auto data | Queries and data changes (INSERT, UPDATE, DELETE, MERGE) |
    | Auto | Everything except the statements listed below |

  - **Never on Production.** Full access can't be chosen on a Production
    connection, and the assistant is given no way to change one. A connection
    marked Production later reads at Schema and data. Changes reach
    Production through your change-request scripts and your own deployment
    pipeline.
  - These always ask, whatever the mode:
    - DROP, TRUNCATE, ALTER ... DROP and CREATE OR REPLACE TABLE;
    - DELETE or UPDATE without a WHERE clause;
    - a PL/SQL block that commits, drops or runs dynamic SQL;
    - DDL while you have uncommitted changes, which Oracle and MySQL commit
      first;
    - any change while autocommit is on;
    - every COMMIT.
  - Rollback asks in Ask mode and on Production, and runs at once in the Auto
    modes.
  - The dialog says why it is asking and what the statement does, then shows
    the SQL exactly as it will run. **Run** runs it. **Put in editor** puts it
    into the tab for you to change or run yourself. **Decline** (Esc) tells
    Claude no.
  - Stop in the panel cancels a statement Claude is running.
  - The app reads only the statement's words. When Claude calls a procedure,
    what the procedure does inside can't be seen beforehand, and the Auto mode
    runs the call.
- **Change requests.** On an Oracle or SQL Server connection whose instance
  has a git folder, Claude changes the database only through scripts in that
  folder, the same scripts your own pipeline later runs on Production with
  SQL*Plus or sqlcmd. SQL Server's differences are listed at the end. It
  can't run a statement directly there. The line under the chat box shows which change
  request it is working in.

  ```
  <instance folder>\
    ACME\function\BEST_CUSTOMER_FUN.fnc       code lives only in its object file
    _Scripts\2026\1234\01_ACME_DDL.sql        ALTER SESSION SET CURRENT_SCHEMA = ACME;
                                              CREATE TABLE ...;
                                              @@../../../ACME/function/BEST_CUSTOMER_FUN.fnc
    _Scripts\2026\1234\02_ACME_DML.sql        ALTER SESSION SET CURRENT_SCHEMA = ACME;
                                              INSERT ...;
                                              COMMIT;
  ```

  - Give Claude the change request's ID ("change request 1234: ..."). An ID
    used before carries on in its existing folder, whatever its year.
  - When a change request starts and you aren't on its branch, the app offers
    one: **Create cr/1234** (made from where you are; uncommitted changes come
    along), or **Switch to cr/1234** if it already exists here or on the
    remote. **Stay on** keeps the current branch, and the app doesn't ask
    again for that change request while the app is open.
  - Click the change request in the line under the chat box to open its files: its
    steps in the order they run, the code files they `@@`, and its folder. The
    same menu lists the other change requests in `_Scripts`, to make one the
    active one.
  - `_Scripts` is never taken for a schema: the Database export page, the
    git comparison and the code tabs ignore it.
  - Code (views, procedures, functions, packages, types, triggers) is never
    put in a step. Claude writes the whole `CREATE OR REPLACE` into the
    object's file, and the DDL step runs it with an `@@` line. So the step
    can't drift from the code in git.
  - Each step starts with `ALTER SESSION SET CURRENT_SCHEMA`, so the
    unqualified object files land in the step's schema whoever the runner
    connects as. A DML step ends with `COMMIT;`.
  - Writing files doesn't change the database and doesn't ask. Every file
    shows on the Source control page. Claude never overwrites a file you have
    changed and not committed, or one open in a tab with unsaved edits.
  - Running a step follows the chat's mode, over every statement the step
    runs, including those in its `@@` files. A step that commits always asks.
    The dialog shows the step and the files it includes. Afterwards your
    session's schema is put back.
  - Steps are read exactly as SQL*Plus reads them. Anything SQL*Plus would
    read differently is refused when the step is written:
    - a `/` straight after a statement ended with `;`, which runs it twice;
    - a blank line inside a SQL statement, without `SET SQLBLANKLINES ON`;
    - a statement never terminated;
    - `CONNECT`, `HOST` and `!`.
  - When it works, ask Claude to commit the files; that asks as any git
    commit does.
  - The files Claude wrote are remembered only while the app is open. After a
    restart, commit them (or discard them) before Claude can change them
    again.
  - **On SQL Server** the runner is sqlcmd, and the files follow its rules:

    ```
    <instance folder>\
      sales\procedure\usp_pay_order.sql      CREATE OR ALTER PROCEDURE sales.usp_pay_order ...
                                             GO
      _Scripts\2026\1234\01_sales_DDL.sql    SET ANSI_NULLS ON;
                                             SET QUOTED_IDENTIFIER ON;
                                             GO
                                             CREATE TABLE sales.payment (...);
                                             GO
                                             :r "sales/procedure/usp_pay_order.sql"
                                             GO
      _Scripts\2026\1234\02_sales_DML.sql    (the same SETs, then)
                                             BEGIN TRANSACTION;
                                             GO
                                             INSERT ...;
                                             GO
                                             COMMIT TRANSACTION;
                                             GO
    ```

    - Run each step **from the instance folder**, with `-b` so that an error
      stops it: `sqlcmd -S server -d database -b -i
      _Scripts/2026/1234/01_sales_DDL.sql`. sqlcmd reads a `:r` path from its
      working folder, not from the step's own folder (there is no `@@`), so
      the include lines are written from the instance folder.
    - T-SQL has no session schema to set, so an object file names its schema
      (`sales.usp_pay_order`), and Claude must write it that way.
    - Each step starts with `SET ANSI_NULLS ON` and `SET QUOTED_IDENTIFIER
      ON`. SQL Server stores both with every procedure, view and function, and
      sqlcmd has `QUOTED_IDENTIFIER` off unless you pass `-I`. Without them, the
      runner could create code that behaves differently from what ran here.
    - A DML step is one transaction, unless it begins and commits its own. With
      `-b`, an error ends the session and the transaction rolls back, so nothing
      is left half done. In the app, the step stops at the error and its
      transaction stays open for you to roll back.
    - Steps are read as sqlcmd reads them: batches end at `GO` lines, and each
      batch goes to the server whole. Refused when the step is written: `GO 5`;
      a `GO` line inside a string or comment, which sqlcmd ends the batch at
      anyway; `:r` inside a batch; `:setvar` and `$(...)`, because the app
      doesn't substitute sqlcmd variables; `:connect`, `!!` and `USE`, because
      the runner decides the database.
- **Git.** When the connection's instance has a git folder, Claude can also
  work with it:
  - It can read the status, history, diffs and a file as it was at a commit,
    and fetch, without asking.
  - It can compare a schema's code in the database with the branch's last
    commit, by the same rules as the code tabs and the Database export page.
    The result lists what differs, what is only in the database or only in
    git, and files with uncommitted edits, saying whether the edited copy
    matches the database. Asked about one object, it also gets a line diff.
    Ask "which procedures differ from git?" or "is FORMAT_EIRCODE deployed?".
    The comparison changes nothing; to make the two match, use the code tab's
    buttons or the Database export page.
  - It can ask to commit, push, pull (fast-forward only), create a branch or
    switch branch. By default each request opens a dialog that says exactly
    what will happen, and nothing changes until you approve it.
  - **Settings → Git changes by Claude** chooses how much is asked:
    - **Ask every time** (the default).
    - **Commit freely**: commits, new branches and branch switches run at
      once. Push and pull still ask, because they reach the remote.
    - **Don't ask**: nothing asks.

    Whatever the setting, a Production connection always asks. A commit also
    still asks when a tab with unsaved changes holds one of its files, because
    what is committed is the file on disk, not the tab.
  - A commit's dialog shows the message and the files. **Edit first** moves
    them into the Source control panel, for you to change and commit yourself.
  - Claude only sees the instance's own folder, even in a repository shared by
    several instances. It sees author names only at "Schema and data" or above, and
    email addresses never.
  - Force-push, reset, rebase, merge and deleting branches aren't available to
    it; do those yourself.
- **If a request fails.** When the API account is out of credit, the panel says
  so and offers a button to the Claude Console. API credit is separate from a
  Claude Pro or Max subscription: buy it with **Add funds** in the Console.
- **Model and cost.** Choose Claude Opus 5.5 (the default) or Claude Sonnet 5.5,
  and an effort level (low, medium or high). The panel shows the tokens the
  conversation has used. Settings shows this month's total, from the usage
  figures the API reports.

**What leaves the machine, and when.** Nothing is sent until you ask a
question. When you do, the app sends the following to Anthropic's API
(`api.anthropic.com`):

- the conversation so far;
- the SQL you attached;
- the connection's name, engine, server version, default schema and
  environment;
- the results of the tools Claude used.

What tools may return is set **per connection**, on the Connections page:

| Level | What Claude may read | Default for |
|---|---|---|
| Off | Nothing. The panel is disabled on this connection. | Production connections |
| Schema only | Names, columns, indexes, DDL and query plans. No row data. | Development, Test and untagged connections |
| Schema and data | The schema, plus up to 50 rows from each read-only query it runs | Only when you choose it |
| Full access | All of that, and it may change the database, as far as the chat's mode allows. Not offered on Production | Only when you choose it |

A notice explains this the first time you open the panel. The app's log records
each request's model, token counts and duration, never the key and never any
prompt or reply text.

**GitHub Copilot instead of Claude** (issue #105). The assistant can use GitHub
Copilot, with your own GitHub account and Copilot plan, in place of Claude. It is
one or the other, never both: choose under Settings → Assistant → Provider.

- **Setup.** Install the GitHub Copilot CLI (`winget install GitHub.Copilot`) and
  sign in (`copilot login`, or **Sign in…** in Settings, which runs it in a
  terminal tab). The app uses the CLI you installed, found in winget's per-user
  folder or on PATH, and keeps no GitHub credential of its own: the CLI holds your
  sign-in. To sign out, run `/logout` in Copilot CLI.
- **The same panel, tools and rules.** The chat, the per-connection access levels,
  the modes, change requests, the approvals and "never changes Production" are
  the same as with Claude. Copilot asks for the app's tools, and the app checks
  and runs each one exactly as it does for Claude. Copilot's own tools (its shell,
  file reads and edits, web fetch, sub-agents) are switched off when the app
  starts it, and it runs in an empty folder of the app's.
- **What differs.** Copilot chooses the model by your account's settings, and
  each question uses requests from your Copilot plan (github.com/settings/copilot),
  so Settings shows no model, effort or token figures for it. Copilot remembers
  the conversation itself: a stopped question stays in the chat, rather than
  going back into the box as it does with Claude. Copilot keeps its own record of
  each chat in the `.copilot` folder in your user folder.
- **When something is wrong.** Not signed in: the panel says so and offers
  **Sign in to Copilot**. No Copilot on the account, or its limit reached:
  Copilot's own message is shown. Switching provider closes the open chats.

### Other AI agents (MCP)

AI agents on this computer, such as Claude Code, can read your databases through
Harborfell SQL. Harborfell SQL is a local
[MCP](https://modelcontextprotocol.io) server. The agent uses the same
read-only tools as the assistant: it can list schemas and objects, describe a
table, read DDL, explain a query, and run a read-only query.

- **Off until you switch it on, one connection at a time.** On the Connections
  page, turn on **Other AI agents (MCP)** for each connection an agent may see.
  An agent cannot see any other connection, not even its name.
- **Only reads.** The agent gets the connection's assistant access level, but
  never more than **Schema and data**. A connection set to Full access is still
  read-only to an agent, and a connection set to Off gives it nothing. Every
  query passes the assistant's read-only check, then runs in the database's own
  read-only mode. A query returns at most 50 rows.
- **On this computer, for your Windows account only.** Nothing listens on a
  network port. The agent starts `SQLClient.UI.exe --mcp`. That program passes
  each call to the running app through a named pipe. Only your account can open
  the pipe, and only from this computer. The app must be open. If it isn't,
  the agent is told to ask you to open it.
- **Every call is recorded.** Each tool call appears in **History**, marked
  *AI agent (MCP)*. The app's log also records it.
- **Passwords stay in the app.** The agent never sees a password or connection
  details. If a connection asks for its password each time, an agent cannot
  sign in to it.

To add it to Claude Code (for one project, or with `--scope user` for all of
them):

```
claude mcp add harborfell-sql -- "%LOCALAPPDATA%\Programs\Harborfell SQL\SQLClient.UI.exe" --mcp
```

That is the Command Prompt form. In PowerShell, write `$env:LOCALAPPDATA`
instead of `%LOCALAPPDATA%`. Other agents take the same command and argument in
their MCP settings, as a stdio server.

### Database code in git

Each instance can have a **git folder**: the folder, inside a git working copy,
that holds that instance's code. Set it on the Instances tab; every connection
to the instance uses it. Inside it there is a folder per schema, and under each
a folder per kind of object:

```
accounts-prod\              <- the instance's git folder
  HR\                       <- schema
    view\EMP_DETAILS.vw
    procedure\ADD_JOB.prc
    function\GET_SALARY.fnc
    trigger\EMP_AUDIT.trg
    package\spec\PAYROLL.pls
    package\body\PAYROLL.pkb
    type\spec\ADDRESS_T.tps
    type\body\ADDRESS_T.tpb
```

MySQL uses `view`, `procedure`, `function`, `trigger` and `event`. SQLite uses
`view` and `trigger` (its schema folder is `main`).

Tables are not code: nothing deploys a table from a file, because a table holds
data and making it match a file means ALTERs or a rebuild. But each table's
definition can be kept beside the code, as `<SCHEMA>\table\<NAME>.sql`, so
schema compare can show how a schema differs from what is committed (issue
#111). The file is the `CREATE TABLE` the table designer writes, without the
schema name, and the Database export page writes it. Opened in the editor it is
an ordinary file, never a code tab.

- **Opening code.** Right-click a view, procedure, function, trigger, package,
  type or event in the object tree and choose **Open code** (packages and types
  offer **Open specification** and **Open body**). The tab opens the file from
  the current branch. When there is no file yet, it shows the database's copy,
  and **Save to git** writes it to the right place.
- **Comparison.** Every code tab is compared with the database when it opens,
  after a run, and as you type. The result is a small chip in the tab row,
  beside the tabs, and never moves the editor. It carries a status mark,
  the result's name when there is room, and buttons for what you can do.
  Hover the mark for the details. In a narrow window the chip shrinks to icon
  buttons, and then to the mark alone, which opens a menu of the same actions.
  Each code tab also has a coloured mark beside its name: the accent colour for
  not committed or not in git yet, yellow for differs or not in the database,
  red for a failed comparison.
  - **Matches.** No chip; the status bar says *Matches the database · git
    main*.
  - **Differs.** **Compare** shows a line diff. **Sync database** makes the
    database match the file on this branch: it saves the tab first and runs
    through the usual path, so Production connections still ask first and the
    run goes to History. **Use database version** puts the database's text in
    the tab; that is one undoable edit, and nothing is saved until you save.
  - **Not in the database.** **Sync database** creates the object.
  - **Not committed yet.** A sync on a transactional engine (SQLite with
    autocommit off) waits for **Commit** or **Rollback**.

  The comparison ignores what the database rewrites: the `CREATE [OR REPLACE]`
  header, `DEFINER` clauses, line endings and trailing blanks.
- **Starting a repository.** With no git folder set, the Source control panel
  offers **Create repository…** and **Use existing folder…**. Create runs
  `git init` in the folder you pick, with `main` as the first branch; a folder
  that is already inside a working copy is used as it is. Either way the folder
  is saved on the connection's instance.
- **Database export.** The **Database export** page in the left-hand
  navigation brings the database's code into git without touching the git
  folder until you say so.
  1. Tick the schemas (the connection's own is ticked to start with, because
     an Oracle server also lists its system schemas) and press **Export and
     compare**. Every view, procedure, function, trigger, package and type is
     written to a temporary folder, under the same file names the git folder
     uses, and so is each table's definition, in `table` (issue #111).
  2. The page lists how the export differs from the files committed on the
     git folder's current branch: **Changed**, **Only in the database** (new
     objects) and **Only in git** (dropped from the database, or never created
     there). Differences of layout the database rewrites, such as the
     `CREATE` header and line endings, don't count. Double-click a row to see
     the differences; right-click to open either version.
  3. Tick what you want and press **Copy**. Changed and new files are written
     into the git folder, keeping each file's line endings; **Only in git**
     files are deleted, and are unticked to start with. Copying over a file
     with uncommitted edits, or deleting one, asks first.
  4. Commit the copied files in the Source control panel as usual.

  Objects that can't be read are listed and left out of the comparison, so
  their files are never offered for deletion. **Open export folder** shows the
  temporary copy; it's replaced by the next export and removed when the app
  closes.
- **Source control panel.** Source control sits in the SQL editor, in the
  panel on the right that it shares with the assistant: switch between them
  with the **Assistant** and **Source control** tabs at its top, or with
  Ctrl+Shift+A and Ctrl+Shift+G. With the panel hidden, an icon for each stays
  on the right edge. Without an API key, the panel is source control alone.
  - The top shows the instance and how far the branch is ahead of or behind its
    upstream; hover over it for the folder. **Refresh** fetches.
  - The branch button opens a dropdown of local and remote branches, with the
    current one ticked and how far it is ahead of or behind its upstream. Type
    in its box to filter them; a name that matches no branch offers **Create
    branch …**, which branches from where you are and switches to it (uncommitted
    changes come along). Up/Down, Enter and Escape work as in a menu.
    **Pull** (fast-forward only) and **Push** (publishing a new branch to
    `origin`) sit beside it. Switching or pulling reloads open code tabs that
    have no unsaved edits.
  - Write a message and press **Commit**, which takes the ticked files below
    it. Each changed file shows its name, its folder and a status letter
    (**M**odified, **N**ew, **A**dded, **D**eleted, **R**enamed);
    double-click one to open it.
  - **Compare with the database…** goes to the Database export page.
- **File extensions.** Set under **Settings → Code files**, per engine and per
  kind of object, as a comma-separated list. The first extension is used for
  new files; any of them is recognised when opening. Oracle's defaults are
  `vw`, `prc`, `fnc`, `trg`, `pls`/`pks`, `pkb`/`plb`, `tps` and `tpb`, each
  also accepting `sql`. MySQL, SQLite and SQL Server default to `sql`.
- **Git itself** is your installed `git.exe` (on PATH or in Program Files). It
  uses your own credentials (Git Credential Manager, SSH keys) and your git
  configuration. The app never asks for or stores a git password.

### PL/SQL debugger (Oracle)

Stop in Oracle procedures, functions, triggers, and package and type bodies,
step through them line by line, and see where you are. It is Oracle only:
MySQL and MariaDB have no server debugging interface, and SQLite has no stored
code.

- **What it needs.** The `DEBUG CONNECT SESSION` privilege. If it is missing,
  the app names it and gives the `GRANT` for a DBA to run. Code from another
  schema also needs `DEBUG` on that object, or `DEBUG ANY PROCEDURE`.
- **Compiled with debug.** The debugger can stop only in code compiled with
  debug information. To compile it that way, use **Compile with debug…** on the
  object's menu in the schema browser or the object tree. A run with
  breakpoints in code compiled without it offers to compile it first. The
  compile runs on the debugger's own session, so it commits nothing of yours.
- **Breakpoints.** Click the strip left of the line numbers in a code tab, or
  use **Toggle breakpoint** on the editor's menu. Breakpoints are kept per
  connection and object, by the database's own line numbers, and are saved
  between sessions.
- **Conditions and hit counts.** Right-click the breakpoint strip (or use the
  editor's menu) for **Condition…** and **Hit count…**. A condition is a PL/SQL
  test over the variables at that line, such as `i = 3` or `v_total > 100`: the
  run stops there only when it is true. With a hit count of N, it stops from the
  Nth time on, counting only the times the condition held. A breakpoint with
  either shows a white plus on its dot. A condition that can't be evaluated
  (a typo, a name that isn't there) stops the run and says why, rather than
  running past.
- **Starting a run.** The easy way is **Debug…** (below). Or write the call
  as a block in a SQL tab, for example
  `DECLARE n NUMBER; BEGIN acme.totals(4, n); END;`. You can also use `EXEC`
  or `CALL`. Put the caret in it and choose **Debug** on the editor's menu. With
  breakpoints the run goes to the first one; without, it stops on the block's
  first line.
- **Stepping.** A bar over the editor shows where the run is stopped, and the
  line is highlighted. Stepping into other code opens its code tab. The keys
  are:

  | Key | Command | What it does |
  |---|---|---|
  | F5 | Continue | Runs to the next breakpoint |
  | F10 | Step over | Goes to the next line, without going into calls |
  | F11 | Step into | Goes to the next line, into a call if there is one |
  | Shift+F11 | Step out | Runs back to the caller |
  | Ctrl+F10 | Run to cursor | Runs to the caret's line |
  | Shift+F5 | Stop | Ends the run |

  These keys drive the debugger only while a run is showing. At other times F5
  runs the script as usual.
- **The Debug panel.** While a run is going, a **Debug** tab in the dock (beside
  Assistant and Source control) shows the stop:
  - **Call stack**: innermost first. Click a caller to see its line and its
    variables.
  - **Locals**: the parameters and variables in scope, with values that
    changed at this stop highlighted. Double-click a value to change it: type a
    PL/SQL value such as `42`, `'text'` or `NULL`, then press Enter. A record or
    collection opens with a click on its name, showing its fields or elements,
    and stays open as you step. That works for local types, a package's types,
    object and collection types in the schema, and a table's `%ROWTYPE`. The
    first 200 elements are shown. A table indexed by strings can't list its
    keys: watch an element by its key instead, such as `tab('k')`.
  - **Watches**: names to read at every stop, kept between runs. A watch can be
    a variable, `rec.field`, `tab(2)` or `pkg.var`, but not an expression.
  - **Package state**: the variables of each package on the stack.
  - **Output**: DBMS_OUTPUT so far. It also goes to the Messages of the tab the
    run started from, including what the run writes after its last stop.
- **Ending a run.** If the run changed data, you choose **Commit** or **Roll
  back**. Escape rolls back. The run's changes are never committed unless you
  ask.
- **Production.** On a Production connection the app asks before starting.
  While a run is stopped, its session keeps the locks it holds, and other
  sessions that need them wait.

### Execute and Debug a routine (Oracle; Execute on SQL Server too)

**Execute…** and **Debug…** are on the menu of a procedure, a function or a
package, in the object tree and the schema browser. They are also on the
editor's menu in that object's code tab. Right-click a routine inside a package
in the tree to go straight to that routine.

The dialog lists the package's routines, and overloads appear one per entry.
Each argument gets a row:

- **IN arguments** take a value. A number is used as you type it. Text and
  dates are quoted for you. Start with `=` to give an expression instead, such
  as `=SYSDATE` or `=USER`. You can also choose **NULL**, or **Default** when
  the routine declares one; an argument left at its default is not passed at
  all.
- **BOOLEAN arguments** are TRUE, FALSE or NULL.
- **OUT values and a function's return value** come back together as one row
  of results. Each **ref cursor** comes back as a result of its own. A record,
  collection or object argument is declared but cannot be typed in or shown;
  edit the block to fill it.

**Execute** puts the call in a new SQL tab and runs it there, so you can read
it, change a value and run it again. **Debug** does the same under the
debugger. **Open in editor** only writes the call. The values you gave are
remembered per connection and routine. Enter does the main action, and
Escape closes the dialog.

**On SQL Server** a procedure or function has **Execute…** (there is no T-SQL
debugger, so no Debug). The arguments come from `sys.parameters`. The call is a
T-SQL batch: a `DECLARE` for each argument, then the call itself.

- A procedure runs as `EXEC @return_value = proc @a = @a, @b = @b OUTPUT`.
  Whatever it returns comes back first. Its return code and OUTPUT values then
  come back together as one row.
- A scalar function is `SELECT`ed, and a table-valued function is
  `SELECT * FROM`.
- Text is quoted as `N'...'` for you. An argument left at its default is left
  out of an `EXEC`. In a function call, which takes no names, it is passed as
  `DEFAULT`.
- A table-valued parameter is declared and passed empty. To give it rows,
  add `INSERT`s to the batch in the tab.

## Layout

| Folder | What it is |
|---|---|
| `SQLClient.Core` | Static library for pure logic: the SQL lexer and statement splitter, the editor's text buffer, connection profiles and the engine interface. It also holds the assistant's protocol code (JSON, the streamed-reply parser, tool definitions and the read-only guard) and the git layout, comparison and deploy rules for database code (`Code.cpp`), and the terminal's screen and VT parser (`Terminal.cpp`). No UI and no database driver headers. The tests exercise it directly. |
| `SQLClient.Data` | The engines (MySQL through MariaDB Connector/C, SQLite, and Oracle through ODPI-C) and the session that runs them on worker threads. Also the profile store, the history store, the assistant's API client (WinHTTP) and tools, and the git runner (`Git.cpp`). CMake fetches the client libraries and builds them statically. |
| `SQLClient.UI` | The app: a Win32 window drawn with Direct2D. |
| `SQLClient.Server` | The engine without a window, for the VS Code extension: Core and Data behind JSON-RPC on stdin and stdout. |
| `SQLClient.VSCode` | The VS Code extension (TypeScript). Its `README.md` is its Marketplace page. |
| `SQLClient.Tests` | A self-contained test runner (no framework dependency), run through ctest. It depends on the UI target, so a test build always builds and version-stamps the UI too. |
| `Installers\SQLClient.UI.Installer` | WiX 4 MSI. |
| `Build` | Build, release, icon and environment scripts. |
| `cmake` | `Version.cmake`, which stamps and bumps the version from `version.json`. |
| `Assets` | `AppIcon.ico` and its vector master `AppIcon.svg`, both generated by `Build\NewAppIcon.ps1`: edit the script, not the files. |
| `Docs` | `engineering-notes.md`: design decisions and their reasons. |

## Prerequisites

| Requirement | Notes |
|---|---|
| Windows 10 1809+ or Windows 11 | |
| Visual Studio 2026 or later | With the **Desktop development with C++** workload. Visual Studio 2022's compiler (MSVC 14.44) lacks `std::regex_constants::multiline`, which the find bar uses. It supplies MSVC, CMake and Ninja. `Build\VsEnvironment.ps1` finds it with `vswhere`. |
| Internet access on the first configure | CMake downloads MariaDB Connector/C, the SQLite amalgamation and ODPI-C (FetchContent) into `out\`. |
| PowerShell 7 (`pwsh`) | For `Build\NewAppIcon.ps1`. Windows PowerShell 5.1 leaves `$PSScriptRoot` empty in parameter defaults. |
| .NET SDK | Only to build the installer (`WixToolset.Sdk` is an MSBuild SDK, restored from NuGet). |
| An archive folder | Only for the release archive step: `-ArchiveRoot`, or the folder named in `%APPDATA%\HarborfellSQL-Release\archive-root.txt`, or `out\archive` by default. |
| A MySQL server | Optional. The MySQL tests (and only they: the app does not) read a MySQL login from the registry key named by the `SQC_TEST_MYSQL_KEY` environment variable (values `MySQLServer`, `MySQLUsername`, `MySQLPassword`; see `SQLClient.Tests\TestMySqlServer.h`), and only ever read from that server. They **skip**, not fail, when that key is missing or the server is unreachable. The SQLite tests need nothing. |
| Microsoft ODBC Driver 17 or 18 for SQL Server | Only to use SQL Server connections. The app finds the newest one installed and says which to install when there is none. Windows' own ODBC layer loads it, so nothing ships with the app. |
| A 64-bit Oracle Client | Only to use Oracle connections. Instant Client (Basic or Basic Light) 11.2 or later, with its folder on `PATH`. It is loaded at the first Oracle connect, so the app runs without it. Install it and restart the app if Oracle says DPI-1047. |
| An Anthropic API key | Only to use the Claude assistant. The app calls the API over HTTPS with WinHTTP, which is part of Windows, so there is nothing to install. The tests need no key and no network: canned replies stand in for the API. |
| An SSH server | Optional. The SSH tunnel test runs only when `SQC_TEST_SSH=user:password@host:port` and `SQC_TEST_ORACLE` are both set, and skips otherwise. The SSH login must be allowed to forward ports, and the SSH server must reach the database at `SQC_TEST_SSH_DBHOST` (default `127.0.0.1`). The test signs in once with a wrong SSH password on purpose. |
| A SQL Server database | Optional. The SQL Server tests run only when `SQC_TEST_MSSQL=user/password@host:port/database` is set, and skip otherwise. Point it at a throwaway database the login owns: the tests create and drop `sqc_t_*` objects in its `dbo` schema. SQL Server 2022 Developer in a container is enough. |
| An Oracle database | Optional. The Oracle tests run only when `SQC_TEST_ORACLE=user/password@host:port/service` is set, and skip otherwise. Point it at a throwaway database: the tests create and drop `SQC_T_*` objects. For trying the app by hand, `TestData\Oracle\test-schema.sql` builds a full test schema (tables of every common type, 250k rows, packages, triggers, objects broken on purpose, and helpers for Stop and error display) in whatever schema runs it. It is re-runnable. |

## Building and running

```powershell
.\Build\Build.ps1                 # Debug build + tests
.\Build\Build.ps1 -Run            # ...then launch the app
.\Build\Build.ps1 -Release        # optimised build
.\Build\Build.ps1 -NoBump         # build without advancing version.json's Build
```

The output is `out\<debug|release>\SQLClient.UI\SQLClient.UI.exe`. It is a
single self-contained exe: the CRT is linked statically.

In VS Code or Visual Studio, open the folder. The CMake presets (`debug`,
`release`) are picked up automatically.

### The VS Code extension

```powershell
.\Build\BuildExtension.ps1                    # server, extension, tests, package
.\Build\BuildExtension.ps1 -SkipVsCodeTest    # without opening a VS Code window
```

It needs Node.js 20 or later as well as the prerequisites above, and writes
`out\harborfell-sql-win32-x64-<version>.vsix`. Install that file with **Extensions: Install from
VSIX** to try it. The package holds its own copy of the engine, so the desktop app doesn't have to
be installed. The extension's version is in `SQLClient.VSCode\package.json`, apart from the app's.

To publish, sign in once with `npx vsce login <publisher>`, set the same publisher in
`package.json`, then run `npx vsce publish --packagePath <the .vsix>` in `SQLClient.VSCode`.

To debug it, set `HARBORFELL_SERVER` to a server built in `out\`, and start VS Code with
`--extensionDevelopmentPath` set to `SQLClient.VSCode`.

## Releasing

```powershell
.\Build\BuildAndPackage.ps1 -VersionMajor 1 -VersionMinor 1
```

A new Major or Minor starts at Build 1 (x.y.1). `-VersionBuild N` ships the
release as Build N instead: 1.0.0 and 1.1.0 were made with `-VersionBuild 0`.

The script:

1. pins Major and Minor;
2. builds from clean and runs the tests (a failure stops it);
3. captures the version;
4. checks that the exe reports that version, and that the exe carries nothing
   internal (`Build\Test-PublicBinary.ps1`, issue #102);
5. builds the MSI, and checks it the same way;
6. re-pins `version.json`;
7. copies the MSI to
   `<ArchiveRoot>\<version>\Harborfell SQL.Installer.msi`
   and writes `latest.json` (`Version`, `File`, `Sha256`) beside the version
   folders;
8. publishes the build to the website, https://harborfell.com (issue #100).

   The downloads page has one row per Major.Minor version, offering its newest
   build and listing its features. Each build becomes its version's download, and
   `-ReleaseHighlights` adds what it brings to that version's features:

   ```powershell
   # A build that adds something users notice
   .\Build\BuildAndPackage.ps1 -VersionMajor 1 -VersionMinor 1 `
     -ReleaseHighlights "Completes tables and columns as you type."

   # The first build of a new Major or Minor also needs the row's heading
   .\Build\BuildAndPackage.ps1 -VersionMajor 1 -VersionMinor 2 `
     -ReleaseTitle "Code completion" -ReleaseHighlights "..."
   ```

   A build of fixes needs no highlights. It runs `scripts\Publish-Release.ps1`
   from the website repo's clone (`..\harborfell.com` by default, or
   `-WebsiteRepo`), which attaches the MSI to a GitHub release on that repo,
   updates the page's data and pushes, which deploys the site. If that fails, or
   there is no clone, the release still completes with a warning. Write the
   highlights for users, not developers: what changed for them, not how.

See [Build\BUILD_AND_PACKAGE.md](Build/BUILD_AND_PACKAGE.md) for details.

The installer:

- installs per user to `%LOCALAPPDATA%\Programs\Harborfell SQL\`, so neither
  installing nor updating needs administrator rights (no UAC prompt);
- adds a shortcut to your own Start Menu;
- closes a running copy before upgrading, so `msiexec /i ... /quiet` works while
  the app is open;
- upgrades in place.

**Moving from 0.1.11 or earlier**, which installed for all users in Program
Files: the per-user version can't remove that copy itself, so on its first
start it offers to remove it. That is one UAC prompt, the last. Until it is
removed, the Start Menu has two entries, and the old one opens the old version.

### Updates

At startup the app reads `https://harborfell.com/latest.json` (since 1.0.1,
issue #102; earlier versions read the release share). If it names a newer
version than the one running, the app offers to update. If you choose
**Update**, the app:

1. downloads the MSI over HTTPS to `%TEMP%\HarborfellSQLUpdates`. It refuses a
   manifest with no SHA-256, or whose `File` points anywhere but a file on the
   site;
2. checks its SHA-256 against `latest.json`, and deletes it without running it
   if it doesn't match;
3. runs `msiexec /quiet` (no UAC prompt: the install is per user);
4. closes, saving your tabs, and a small watcher script reopens the new version
   once the install finishes. The watcher logs to
   `%TEMP%\SQLClientRelaunch-*.log`.

**Settings > About > Updates** says which updates are offered (issue #132).
- **All** (the default) offers every newer build.
- **Minor** offers only a new Major or Minor version, such as 1.1.x to 1.2.0.
- **Major** offers only a new Major version, such as 1.x to 2.0.
- **Never** turns the check off: the app then makes no request to the site at
  all.

A build held back this way is offered later, once a version that passes the
setting is out.

If the site can't be reached (offline, or blocked), the check is silent and only
logged. To try the prompt without publishing a release, set `SQC_UPDATE_ROOT`
to a folder holding a hand-made `latest.json`; the installer is then copied
from that folder instead of downloaded.

The website writes `latest.json` from its own release data, and uploads it
only after the installer it names. The release script still writes a
`latest.json` to the release share as well, for copies older than 1.0.1.

### Installing the VS Code extension from the app

**Settings > About > VS Code extension** installs the
[extension](https://marketplace.visualstudio.com/items?itemName=HarborFell.harborfell-sql)
into Visual Studio Code (issue #144). The app runs VS Code's own
`code --install-extension`, so VS Code downloads it from the Marketplace and
keeps it up to date. Nothing is installed unless you click **Install**. If VS
Code isn't found, the row links to the Marketplace page instead.

## Notes for a future reader

- **Versioning.** `version.json` (`Major`/`Minor`/`Build`) is the only source of
  the version. Every build of the UI target bumps `Build`, except with `-NoBump`
  or `-DSQC_SKIP_VERSION_BUMP=ON`. The bump happens *before* the compile, as in
  DiskSpaceMap. That way the exe and `version.json` always agree (MediaManager
  issue #45). See `cmake\Version.cmake`.
- **Where things are kept:**

  | What | Where |
  |---|---|
  | Settings and saved connections | `HKCU\Software\HarborfellSQL`; passwords are encrypted with DPAPI for the Windows user |
  | Editor tabs | `%LOCALAPPDATA%\HarborfellSQL\Tabs` |
  | Query history | `%LOCALAPPDATA%\HarborfellSQL\history.db`, a SQLite file |
  | SSH known hosts | `%LOCALAPPDATA%\HarborfellSQL\known_hosts` |
  | Logs | `%ProgramData%\HarborfellSQL\Logs`, one file a day |
- **A separate set of settings (issue #131).** Set `HARBORFELL_SQL_PROFILE=<name>`
  (letters, digits and dashes) before starting the app. It then uses
  `HKCU\Software\HarborfellSQL-<name>`, `%LOCALAPPDATA%\HarborfellSQL-<name>` and
  `%ProgramData%\HarborfellSQL-<name>` in place of the folders above, and starts
  with no connections. Use it for screenshots, demos and screen tests, so the
  everyday settings are never touched, even while the everyday copy runs:

  ```powershell
  $env:HARBORFELL_SQL_PROFILE = 'demo'; & .\out\debug\SQLClient.UI\SQLClient.UI.exe
  ```

  Delete the profile's key and folders to remove it.
- **No built-in connections.** Every connection is entered by the user; the app reads
  nothing from HKLM.
- **The former name.** Before 0.1.16 the app had another name and kept its settings
  elsewhere. 0.1.16 to 1.0.0 moved them to the places above on first start (issue
  #60). 1.0.1 no longer does (issue #102), so a copy older than 0.1.16 should be
  updated to 1.0.0 first, from the release share, and then to the current version.
- **The version** shows on the title bar as `vMajor.Minor.Build`.
- **Report a bug or ask for a feature** on the title bar (issue #35; renamed from Report
  an Issue, issue #141) opens `https://harborfell.com/feedback/`.
  It's a page on the product's site, not a tracker, so the site can point wherever
  reports go without changing the app. Since issue #101 that is the public repository's
  issue forms (`.github/ISSUE_TEMPLATE`, published with each release) and its
  Discussions; security reports use GitHub's private vulnerability reporting
  (`SECURITY.md`).
- **Public reports and the private backlog (issue #101).** A public issue that is
  accepted gets a work item here that names it ("from harborfell-sql#N"), and the public
  issue gets a status label: `planned`, `in progress`, then `released`, with a comment
  naming the version, when it is closed. The working backlog, its numbers and its
  history stay private.
- **Nothing internal ships (issue #102).** Every installer is public, so the
  release script runs `Build\Test-PublicBinary.ps1` on the exe and the MSI before
  archiving anything. A hit stops the release. It scans the files' strings for:
  - profile paths, network shares and private IP addresses;
  - keys, and the private repo's URL;
  - each regex in `%APPDATA%\HarborfellSQL-Release\public-denylist.txt`. This list
    is kept outside the repo, so internal names never appear in source.

  `/d1trimfile` (top-level `CMakeLists.txt`) keeps the build machine's paths
  out of `__FILE__`.
- **Logs** are in `%ProgramData%\HarborfellSQL\Logs\harborfellsql-yyyyMMdd.log`, one file
  per day, pruned after 30 days.
- **Work items** are GitHub issues in the private working repository, and code
  comments cite them by number (`issue #6`).
- **Publishing the source** (issue #134). The public repository,
  [harborfell-sql](https://github.com/davidkenIre/harborfell-sql), gets a snapshot
  of each release, not the working history. `Build\Publish-Source.ps1` exports
  the release commit, runs the same public check over every file, and commits
  the result as one commit in a local clone of the public repo. A hit stops it
  before anything is committed. Its CI (`.github/workflows/build.yml`) then
  builds, tests and packages that snapshot on a GitHub runner.
- **Licence**: MIT (`LICENSE.txt`). `Build\New-ThirdPartyNotices.ps1` writes
  `THIRD-PARTY-NOTICES.txt` from the fetched libraries' own licence files:
  MariaDB Connector/C (LGPL-2.1, linked statically), ODPI-C (UPL-1.0 or
  Apache-2.0) and SQLite (public domain). The installer puts both files beside
  the exe. Run the script again after changing a library's version.
