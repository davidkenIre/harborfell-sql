# Harborfell SQL for VS Code

Run SQL on **MySQL**, **MariaDB**, **SQLite**, **Oracle** and **SQL Server** without leaving the editor.
It uses the same database engine as the [Harborfell SQL](https://harborfell.com) desktop app, which you don't need to install.

This is a preview, for Windows x64.

## What it does

- **Connections** in the activity bar, with schemas, tables, views, routines, packages and columns under each one.
- **Run** the statement at the caret, the selection or the whole file. Results fill a grid as they arrive, and Stop works while a query runs.
- **Transactions.** Autocommit is off by default. The status bar shows uncommitted changes until you commit or roll back.
- **Production is marked.** On a connection tagged Production, anything that may change data asks first.
- **Completion** of tables, columns, aliases and package members, and **formatting** with Format Document.
- **Variables.** Bind variables (`:name`, `?`) and Oracle's `&name` are asked for before the run.
- **SSH tunnels**, through Windows' own OpenSSH client.
- **Export** a result to CSV or JSON, or copy cells into a spreadsheet.

## Getting started

1. Open the Harborfell SQL view and choose **New connection**. If you have the desktop app, **Import** copies its saved connections.
2. Open a `.sql` file and press **Ctrl+Enter**.

| Key | Action |
|---|---|
| Ctrl+Enter or F9 | Run the statement at the caret, or the selection |
| Ctrl+Shift+Enter | Run the whole file |
| Ctrl+C / Ctrl+Shift+C in the grid | Copy cells / copy with column names |
| Enter or double-click on a cell | Open the value in an editor |

The keys work in SQL files while a connection is open.

## What you may need to install

| For | You need |
|---|---|
| MySQL, MariaDB, SQLite | Nothing else |
| Oracle | A 64-bit Oracle Client, 11.2 or later. Instant Client Basic is enough, with its folder on `PATH`. |
| SQL Server | Microsoft ODBC Driver 17 or 18 for SQL Server |

## Good to know

- Closing or reloading the VS Code window closes its connections and **rolls back uncommitted changes**.
- Passwords are kept in VS Code's secret storage, never in settings files.
- In a remote window (WSL, SSH, containers) the extension runs on your Windows computer, so databases are reached from there.
- Large text and binary values are fetched only in part. The grid marks them with an ellipsis.

## Help

Report bugs and ask for features on [GitHub](https://github.com/davidkenIre/harborfell-sql/issues).
