#pragma once

// Offering the VS Code extension from the app (issue #144): what to ask VS Code's own command
// line, and how to read its answers. Pure, so the tests need no VS Code; running it is
// SQLClient.Data's VsCodeCli.h.

#include <string>
#include <string_view>
#include <vector>

namespace sqc::vscode {

// The Marketplace registered the publisher as "HarborFell". VS Code compares ids without case
// and prints this one in lower case.
inline constexpr const wchar_t* kExtensionId = L"harborfell.harborfell-sql";
inline constexpr const wchar_t* kMarketplaceUrl =
    L"https://marketplace.visualstudio.com/items?itemName=HarborFell.harborfell-sql";

// The version of `id` in the output of  code --list-extensions --show-versions  (one
// publisher.name@version a line, sometimes among Node's warnings). Empty: not installed.
std::wstring InstalledVersion(std::string_view listOutput, std::wstring_view id = kExtensionId);

// Why an install failed, from the output of  code --install-extension : the first line that
// says so rather than the last, which only repeats that it failed.
std::wstring InstallError(std::string_view output);

// The command line that has cmd.exe run a .cmd file. /s makes cmd strip exactly the outer pair
// of quotes, so a folder with spaces or an & in its name survives. The arguments are the app's
// own constants and must need no quoting: cmd would act on an & or a % in them.
std::wstring CmdCommandLine(const std::wstring& cmdExe, const std::wstring& script, const std::vector<std::wstring>& args);

}  // namespace sqc::vscode
