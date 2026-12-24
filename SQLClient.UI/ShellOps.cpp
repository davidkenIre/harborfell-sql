#include "ShellOps.h"

#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <vector>

#include "Text.h"

using Microsoft::WRL::ComPtr;

namespace shell {

namespace {

void SetFilter(IFileDialog* dialog, FileKind kind) {
    static const COMDLG_FILTERSPEC sql[] = {{L"SQL scripts (*.sql)", L"*.sql"}, {L"All files (*.*)", L"*.*"}};
    static const COMDLG_FILTERSPEC csv[] = {{L"CSV (*.csv)", L"*.csv"}, {L"All files (*.*)", L"*.*"}};
    static const COMDLG_FILTERSPEC db[] = {
        {L"SQLite databases (*.db;*.sqlite;*.sqlite3;*.db3)", L"*.db;*.sqlite;*.sqlite3;*.db3"},
        {L"All files (*.*)", L"*.*"}};
    switch (kind) {
        case FileKind::Sql:
            dialog->SetFileTypes(2, sql);
            dialog->SetDefaultExtension(L"sql");
            break;
        case FileKind::Csv:
            dialog->SetFileTypes(2, csv);
            dialog->SetDefaultExtension(L"csv");
            break;
        case FileKind::Sqlite:
            dialog->SetFileTypes(2, db);
            dialog->SetDefaultExtension(L"db");
            break;
        case FileKind::Export: {
            // Issue #92: the format follows the type chosen here (the dialog swaps the
            // extension to match), or an extension typed into the name.
            static const COMDLG_FILTERSPEC results[] = {
                {L"CSV (*.csv)", L"*.csv"},
                {L"Excel workbook (*.xlsx)", L"*.xlsx"},
                {L"JSON (*.json)", L"*.json"},
                {L"XML (*.xml)", L"*.xml"},
                {L"Markdown table (*.md)", L"*.md"},
                {L"HTML table (*.html)", L"*.html"},
                {L"SQL INSERT statements (*.sql)", L"*.sql"}};
            dialog->SetFileTypes(7, results);
            dialog->SetDefaultExtension(L"csv");
            break;
        }
        case FileKind::Import: {  // issue #91
            static const COMDLG_FILTERSPEC data[] = {{L"CSV and Excel files (*.csv;*.tsv;*.txt;*.xlsx)", L"*.csv;*.tsv;*.txt;*.xlsx;*.xlsm"},
                                                     {L"All files (*.*)", L"*.*"}};
            dialog->SetFileTypes(2, data);
            break;
        }
        case FileKind::Diagram: {  // issue #99: the type chosen decides the format
            static const COMDLG_FILTERSPEC pictures[] = {{L"PNG picture (*.png)", L"*.png"}, {L"SVG drawing (*.svg)", L"*.svg"}};
            dialog->SetFileTypes(2, pictures);
            dialog->SetDefaultExtension(L"png");
            break;
        }
        case FileKind::Value: {  // issue #97: whatever the value is; the suggested name has the extension
            static const COMDLG_FILTERSPEC any[] = {{L"All files (*.*)", L"*.*"}};
            dialog->SetFileTypes(1, any);
            break;
        }
        case FileKind::Program: {
            static const COMDLG_FILTERSPEC programs[] = {{L"Programs (*.exe;*.cmd;*.bat)", L"*.exe;*.cmd;*.bat"}, {L"All files (*.*)", L"*.*"}};
            dialog->SetFileTypes(2, programs);
            break;
        }
    }
}

std::optional<std::wstring> ResultPath(IFileDialog* dialog) {
    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item))) return std::nullopt;
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return std::nullopt;
    std::wstring result = path;
    CoTaskMemFree(path);
    return result;
}

std::wstring LastError() {
    wchar_t* message = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   GetLastError(), 0, reinterpret_cast<wchar_t*>(&message), 0, nullptr);
    std::wstring text = message ? message : L"Unknown error.";
    if (message) LocalFree(message);
    while (!text.empty() && (text.back() == L'\n' || text.back() == L'\r')) text.pop_back();
    return text;
}

bool ValidUtf8(const std::string& s) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0 ||
           s.empty();
}

}  // namespace

void Open(HWND owner, const std::wstring& path) {
    ShellExecuteW(owner, nullptr, path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void Reveal(HWND owner, const std::wstring& path) {
    const std::wstring args = L"/select,\"" + path + L"\"";
    ShellExecuteW(owner, nullptr, L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

std::optional<std::wstring> PickOpenFile(HWND owner, FileKind kind, const wchar_t* title) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return std::nullopt;
    DWORD options = 0;
    dialog->GetOptions(&options);
    // A new SQLite database is picked here too, so the file need not exist for that kind.
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | (kind == FileKind::Sqlite ? 0 : FOS_FILEMUSTEXIST));
    SetFilter(dialog.Get(), kind);
    dialog->SetTitle(title);
    if (FAILED(dialog->Show(owner))) return std::nullopt;
    return ResultPath(dialog.Get());
}

std::optional<std::wstring> PickSaveFile(HWND owner, FileKind kind, const std::wstring& suggestedName) {
    ComPtr<IFileSaveDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return std::nullopt;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT);
    SetFilter(dialog.Get(), kind);
    if (!suggestedName.empty()) dialog->SetFileName(suggestedName.c_str());
    if (FAILED(dialog->Show(owner))) return std::nullopt;
    return ResultPath(dialog.Get());
}

bool ReadTextFile(const std::wstring& path, std::wstring& text, std::wstring& error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = LastError();
        return false;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    if (size.QuadPart > 64ll * 1024 * 1024) {
        CloseHandle(file);
        error = L"The file is larger than 64 MB; open it in a text editor instead.";
        return false;
    }
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = bytes.empty() || ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok) {
        error = LastError();
        return false;
    }
    bytes.resize(read);
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE) {
        text.assign(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / 2);
        return true;
    }
    if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
    if (ValidUtf8(bytes)) {
        text = sqc::Widen(bytes);
        return true;
    }
    const int n = MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    text.assign(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), n);
    return true;
}

bool WriteBytes(const std::wstring& path, const std::string& bytes, std::wstring& error) {
    // Write beside, then replace: a failed save (disk full, OneDrive lock) leaves the old file.
    const std::wstring temp = path + L".saving";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = LastError();
        return false;
    }
    DWORD written = 0;
    const BOOL ok = bytes.empty() || WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(file);
    if (!ok || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = LastError();
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

bool ReadBytes(const std::wstring& path, std::string& bytes, size_t maxBytes, std::wstring& error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = LastError();
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        error = LastError();
        CloseHandle(file);
        return false;
    }
    if (static_cast<unsigned long long>(size.QuadPart) > maxBytes) {
        CloseHandle(file);
        error = L"The file is larger than " + std::to_wstring(maxBytes / (1024 * 1024)) + L" MB.";
        return false;
    }
    bytes.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = bytes.empty() || ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok || read != bytes.size()) {
        error = ok ? L"The file changed while it was read." : LastError();
        return false;
    }
    return true;
}

bool WriteTextFile(const std::wstring& path, const std::wstring& text, std::wstring& error, bool lineFeedsOnly) {
    std::wstring out;
    out.reserve(text.size() + text.size() / 20);
    for (wchar_t c : text) {
        if (c == L'\r') continue;
        if (c == L'\n' && !lineFeedsOnly) out += L'\r';
        out += c;
    }
    return WriteBytes(path, sqc::Narrow(out), error);
}

std::optional<std::wstring> PickFolder(HWND owner, const wchar_t* title, const std::wstring& start) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return std::nullopt;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(title);
    if (!start.empty()) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(start.c_str(), nullptr, IID_PPV_ARGS(&folder)))) dialog->SetFolder(folder.Get());
    }
    if (FAILED(dialog->Show(owner))) return std::nullopt;
    return ResultPath(dialog.Get());
}

std::wstring FileName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

}  // namespace shell
