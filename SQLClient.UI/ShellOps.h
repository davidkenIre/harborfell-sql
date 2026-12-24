#pragma once

// Thin wrappers over the Windows shell: opening a folder, the common file dialogs, and
// reading/writing the .sql and .csv files the editor and grid exchange with the disk.

#include <windows.h>

#include <optional>
#include <string>

namespace shell {

void Open(HWND owner, const std::wstring& path);
// Explorer on the folder holding path, the file selected: shown, never run (issue #39).
void Reveal(HWND owner, const std::wstring& path);

enum class FileKind { Sql, Csv, Sqlite, Program, Export, Value, Import, Diagram };  // Diagram: PNG or SVG (issue #99)  // Import: CSV or Excel (issue #91)  // Value: any file, for a cell (issue #97)  // Program: a terminal profile's (issue #37); Export: a result (issue #92)
std::optional<std::wstring> PickOpenFile(HWND owner, FileKind kind, const wchar_t* title);
std::optional<std::wstring> PickSaveFile(HWND owner, FileKind kind, const std::wstring& suggestedName);

// Reads a text file: UTF-8 (with or without BOM) or UTF-16 LE with BOM. Anything that is not
// valid UTF-8 is read as the ANSI code page, which is what an old .sql from Notepad will be.
bool ReadTextFile(const std::wstring& path, std::wstring& text, std::wstring& error);
// Writes UTF-8 without a BOM (what MySQL's own tools expect), CRLF line ends - or LF only, for
// a file in a git repository that already had them (issue #17): rewriting every line ending
// would make the whole file a change.
bool WriteTextFile(const std::wstring& path, const std::wstring& text, std::wstring& error, bool lineFeedsOnly = false);
bool WriteBytes(const std::wstring& path, const std::string& bytes, std::wstring& error);
// A file's bytes as they are (issue #97: a value loaded into a cell); false over maxBytes.
bool ReadBytes(const std::wstring& path, std::string& bytes, size_t maxBytes, std::wstring& error);

std::optional<std::wstring> PickFolder(HWND owner, const wchar_t* title, const std::wstring& start = {});

std::wstring FileName(const std::wstring& path);

}  // namespace shell
