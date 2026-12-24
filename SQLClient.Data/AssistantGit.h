#pragma once

// The assistant's git tools (issue #63), for the git folder of the connection's instance: the
// folder the Source control panel shows.
//
// Claude sees the repository only through this folder. Paths are relative to it, and every
// command takes a pathspec inside it. In a repository shared by several instances, another
// instance's files and history are never read. Arguments were checked by
// assistant::ValidateToolInput before they get here, so none can pass as a git option.
//
// Only the read tools run here. The ones that change the repository (commit, push, pull and
// the branch tools) go through the same git:: calls as the panel's buttons, once the user has
// approved them (UI/AssistantGit.cpp).
//
// Everything blocks: call it on the git worker.

#include <string>
#include <vector>

#include "AssistantTools.h"
#include "Code.h"
#include "Git.h"

namespace sqc {

ToolOutcome RunGitReadTool(const std::wstring& folder, const assistant::ToolCall& call, assistant::Access access);

// A change's path relative to the git folder, with forward slashes, as Claude sees it. Change
// paths are relative to the repository's root; prefix is RepoInfo::prefix.
std::string FolderRelative(const git::Change& change, const std::wstring& prefix);

// git_status's text: branch, remote, changes. Also what a commit's confirmation lists.
std::string DescribeGitStatus(const git::RepoInfo& info, const std::vector<git::Change>& changes);

// git_compare_database (issue #67): the database's code against the git folder's branch.
//
// The UI has the session export the schema into `exported` (a temporary folder, with the git
// folder as lookIn, exactly as the Database export page does), then calls this on the git
// worker. It is the page's comparison - code::CompareExport against git::CommittedFiles - so
// Claude, the page and the code tabs never disagree about what "differs" means.
//
// Against the branch's commit, as the page compares, because that is what other people have.
// A file with uncommitted edits is flagged, and its working copy is compared with the
// database too: "I edited it, does the database have my version yet?" is the usual question.
struct CodeComparison {
    std::wstring folder;    // the instance's git folder
    std::wstring exported;  // the temporary folder the export wrote
    std::wstring schema;    // the one schema exported
    std::wstring object;    // only this object (any of its kinds), case-insensitive; empty for all
    EngineKind engine = EngineKind::MySql;
    Dialect dialect = Dialect::MySql;
    code::Extensions extensions;
    std::vector<std::string> failed;  // ExportFinished's names: "SCHEMA.NAME: why"
};
ToolOutcome CompareCodeWithGit(const CodeComparison& c);

}  // namespace sqc
