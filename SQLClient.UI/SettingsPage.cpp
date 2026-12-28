#include <algorithm>
#include <array>
#include <functional>
#include <shlobj.h>

#include "App.h"
#include "AppVersion.h"
#include "ClaudeClient.h"
#include "FileLog.h"
#include "HistoryStore.h"
#include "ShellOps.h"
#include "Text.h"
#include "VsCode.h"

// Issue #114: the layout #112 gave the Connections and Instances forms. Each group is a sub-card
// from CardFlow, two to a row when the page is wide enough and one otherwise. Before this every
// setting was a full-width card of its own in one column capped at 1000 px, so a wide window was
// mostly empty and the page was a long scroll.
//
// A card is about half the width it was, so a row can no longer always hold its text and its
// control side by side: the wider segmented choices (Rows to fetch, Git changes, the API key)
// would leave the description a sliver. A row puts its control beside the text when the text
// keeps at least kMinText, and under it otherwise. Descriptions wrap rather than clip.
void PaintSettingsPage(App& app, const Rect& c) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    Settings& settings = app.settings;
    static float scroll = 0;
    static float lastContentH = 0;

    const float top = PageHeader(app, c, L"Settings", L"", {}, nullptr);
    const Rect body = D2D1::RectF(c.left, top, c.right, c.bottom);
    if (ui.Hovered(MakeId("settings.body"), body)) scroll -= ui.in.wheel * 64;
    // Clamped before drawing too, with the height the last frame measured (issue #66). Clamping
    // only after drawing drew one frame past the end on every wheel notch, then snapped back: the
    // panel bounced.
    scroll = std::clamp(scroll, 0.0f, std::max(0.0f, lastContentH - RectHeight(body)));
    ui.PushClip(body);

    const float x0 = c.left + 28;
    // The full width, up to a point: past 1600 two cards are each wider than anything in them.
    const float pageW = std::min(1600.0f, c.right - 28 - x0);
    const float y0 = top - scroll;

    CardFlow flow(app, MakeId("settings.cards"), x0, y0, pageW);
    float x = 0, y = 0, w = 0;  // the current card's content area, set by card()
    bool firstRow = true;
    auto card = [&](std::wstring_view title, std::wstring_view hint) {
        flow.Begin(x, y, w);
        y = FormGroup(app, title, hint, x, y, w);
        firstRow = true;
    };
    auto endCard = [&] { flow.End(y); };

    // A setting: icon, title and what it does, with its control beside them or under them. Rows
    // in a card are split by a rule rather than each drawn as a card, as Windows 11 groups them.
    constexpr float kMinText = 200, kIndent = 40;
    auto row = [&](wchar_t glyph, std::wstring_view title, std::wstring_view description, float controlW,
                   const std::function<void(const Rect&)>& control) {
        if (!firstRow) ui.Line(x + kIndent, y, x + w, y, t.divider);
        const float rowTop = firstRow ? y : y + 12;
        firstRow = false;
        const float tx = x + kIndent;
        const bool beside = !control || w - kIndent - controlW - 16 >= kMinText;
        const float textRight = control && beside ? x + w - controlW - 16 : x + w;
        const float descH = description.empty() ? 0 : ui.MeasureHeight(description, Font::CaptionWrap, textRight - tx);
        const float textH = 20 + (descH > 0 ? 2 + descH : 0);
        float rowH = textH, textTop = rowTop;
        Rect controlRect{};
        if (control && beside) {
            rowH = std::max(textH, 32.0f);
            textTop = rowTop + std::floor((rowH - textH) / 2);
            controlRect = MakeRect(x + w - controlW, rowTop + std::floor((rowH - 32) / 2), controlW, 32);
        } else if (control) {
            rowH = textH + 8 + 32;
            controlRect = MakeRect(tx, rowTop + textH + 8, std::min(controlW, x + w - tx), 32);
        }
        ui.Glyph(glyph, MakeRect(x + 4, textTop, 24, 20), t.text);
        ui.Text(title, D2D1::RectF(tx, textTop, textRight, textTop + 20), Font::Body, t.text);
        if (descH > 0)
            ui.Text(description, D2D1::RectF(tx, textTop + 22, textRight, textTop + 22 + descH), Font::CaptionWrap, t.textSecondary);
        if (control) control(controlRect);
        y = rowTop + rowH + 12;
    };

    auto appearance = [&] {
        card(L"Appearance", L"how the app looks");
        row(L'\uE790', L"App theme", L"Follow Windows, or always use light or dark", 264, [&](const Rect& r) {
            const std::wstring_view options[] = {L"Windows", L"Light", L"Dark"};
            const int chosen = ui.Segmented(MakeId("settings.theme"), r, options, static_cast<int>(settings.theme));
            if (chosen != static_cast<int>(settings.theme)) {
                settings.theme = static_cast<ThemeChoice>(chosen);
                app.SaveSettings();
                app.ApplyTheme();
            }
        });
        endCard();
    };

    auto runningSql = [&] {
        card(L"Running SQL", L"what F5 and F9 do");
        row(L'\uE8FB', L"Autocommit",
            L"Off (Toad's default): changes wait for Commit, so a mistake can be rolled back. Applies to the next connection.",
            120, [&](const Rect& r) {
                if (ui.Toggle(MakeId("settings.autocommit"), r, settings.autocommit)) app.SaveSettings();
            });
        row(L'\uE9D2', L"Rows to fetch", L"A query stops fetching after this many rows; the status bar says when there are more",
            336, [&](const Rect& r) {
                static const int limits[] = {500, 1000, 10000, 100000};
                const std::wstring_view options[] = {L"500", L"1,000", L"10,000", L"100,000"};
                int current = 1;
                for (int i = 0; i < 4; ++i)
                    if (settings.fetchLimit == limits[i]) current = i;
                const int chosen = ui.Segmented(MakeId("settings.fetch"), r, options, current);
                if (chosen != current) {
                    settings.fetchLimit = limits[chosen];
                    app.SaveSettings();
                }
            });
        row(L'\uE711', L"Stop a script at the first error", L"Off runs every statement and reports each failure", 120,
            [&](const Rect& r) {
                if (ui.Toggle(MakeId("settings.stop"), r, settings.stopOnError)) app.SaveSettings();
            });
        // Issue #104: SQL*Plus's way for a script; F9 on one statement keeps its grid either way.
        row(L'\uE8A1', L"Run script shows text output",
            L"F5 on several statements: one log of results as text tables, in order. Off: a grid for each result",
            120, [&](const Rect& r) {
                if (ui.Toggle(MakeId("settings.scripttext"), r, settings.scriptTextOutput)) app.SaveSettings();
            });
        // Issue #86: on by default, as in Toad and PL/SQL Developer.
        row(L'\uE8A5', L"Show DBMS_OUTPUT", L"Oracle: what a statement or script writes with DBMS_OUTPUT.PUT_LINE goes to Messages",
            120, [&](const Rect& r) {
                if (ui.Toggle(MakeId("settings.output"), r, settings.serverOutput)) app.SaveSettings();
            });
        row(L'\uE7BA', L"Confirm changes on Production connections",
            L"Ask before running INSERT, UPDATE, DELETE or DDL on a connection marked Production", 120, [&](const Rect& r) {
                if (ui.Toggle(MakeId("settings.prod"), r, settings.confirmProduction)) app.SaveSettings();
            });
        endCard();
    };

    // The SQL formatter (issue #88): what Ctrl+Shift+F does in the editor.
    auto editor = [&] {
        card(L"Editor", L"completion and formatting");
        // Issue #84: Ctrl+Space opens the list either way.
        row(L'\uE8BD', L"Complete as you type",
            L"Names and keywords offered after a \".\" and after two letters. Off: only Ctrl+Space opens the list", 120,
            [&](const Rect& r) {
                if (ui.Toggle(MakeId("settings.complete"), r, settings.completeAsYouType)) app.SaveSettings();
            });
        auto caseRow = [&](wchar_t glyph, std::wstring_view title, std::wstring_view about, const char* id, int& value) {
            row(glyph, title, about, 336, [&, id](const Rect& r) {
                const std::wstring_view options[] = {L"UPPER", L"lower", L"As written"};
                const int chosen = ui.Segmented(MakeId(id), r, options, std::clamp(value, 0, 2));
                if (chosen != value) {
                    value = chosen;
                    app.SaveSettings();
                }
            });
        };
        caseRow(L'\uE8D2', L"Format: keyword case", L"SELECT, FROM, BEGIN and the rest, when Ctrl+Shift+F formats SQL",
                "settings.fmt.kw", settings.formatKeywords);
        caseRow(L'\uE8D2', L"Format: name case",
                L"Tables and columns not in quotes. As written is safest: MySQL table names can be case-sensitive",
                "settings.fmt.id", settings.formatIdentifiers);
        row(L'\uE8E4', L"Format: indent", L"Spaces for each level of a clause, list or block", 224, [&](const Rect& r) {
            const std::wstring_view options[] = {L"2 spaces", L"4 spaces"};
            const int current = settings.formatIndent == 2 ? 0 : 1;
            const int chosen = ui.Segmented(MakeId("settings.fmt.indent"), r, options, current);
            if (chosen != current) {
                settings.formatIndent = chosen == 0 ? 2 : 4;
                app.SaveSettings();
            }
        });
        row(L'\uE8C4', L"Format: commas", L"Where the comma goes when a list is split across lines", 280, [&](const Rect& r) {
            const std::wstring_view options[] = {L"End of the line", L"Start of the next"};
            const int current = settings.formatCommaFirst ? 1 : 0;
            const int chosen = ui.Segmented(MakeId("settings.fmt.comma"), r, options, current);
            if (chosen != current) {
                settings.formatCommaFirst = chosen == 1;
                app.SaveSettings();
            }
        });
        row(L'\uE8FD', L"Format: AND and OR on lines of their own", L"In WHERE, HAVING and JOIN ... ON conditions", 120,
            [&](const Rect& r) {
                if (ui.Toggle(MakeId("settings.fmt.andor"), r, settings.formatBreakAndOr)) app.SaveSettings();
            });
        endCard();
    };

    // Code files in git (issue #17): the extensions each kind of object is saved with, per
    // engine. The first listed is what a new file gets; any listed one is recognised when
    // opening. Emptying a box (or typing the defaults) goes back to the defaults, which are
    // not stored, so a later version's better defaults reach everyone who never changed them.
    auto codeFiles = [&] {
        card(L"Code files", L"how database code is named in git");
        constexpr int kEngines = Settings::kCodeEngines;
        static int codeEngine = 0;  // Oracle, MySQL, SQLite, SQL Server: the order people asked for them in
        static const sqc::EngineKind codeEngines[kEngines] = {sqc::EngineKind::Oracle, sqc::EngineKind::MySql, sqc::EngineKind::Sqlite,
                                                              sqc::EngineKind::SqlServer};
        static std::wstring extText[kEngines][sqc::code::kKindCount];
        static TextBoxState extState[kEngines][sqc::code::kKindCount];
        static bool extLoaded = false;
        if (!extLoaded) {
            for (int e = 0; e < kEngines; ++e) {
                const sqc::code::Extensions current = settings.Extensions(codeEngines[e]);
                for (int k = 0; k < sqc::code::kKindCount; ++k) extText[e][k] = sqc::code::FormatExtensions(current.lists[k]);
            }
            extLoaded = true;
        }
        row(L'\uE943', L"Extensions",
            L"Per engine and object type, comma-separated. The first is used for new files; any of them is recognised.", 420,
            [&](const Rect& r) {
                const std::wstring_view options[] = {L"Oracle", L"MySQL", L"SQLite", L"SQL Server"};
                codeEngine = ui.Segmented(MakeId("settings.code.engine"), r, options, codeEngine);
            });
        const sqc::EngineKind engine = codeEngines[codeEngine];
        const int e = static_cast<int>(engine);
        const sqc::code::Extensions defaults = sqc::code::DefaultExtensions(engine);
        bool changed = false;
        for (int k = 0; k < sqc::code::kKindCount; ++k) {
            const auto kind = static_cast<sqc::code::Kind>(k);
            if (!sqc::code::EngineHas(engine, kind)) continue;
            const std::wstring folder = std::wstring(L"Files under  <schema>\\") + sqc::code::KindFolder(kind) + L"\\";
            row(L'\uE8A5', sqc::code::KindName(kind), folder, 240, [&](const Rect& r) {
                const std::wstring fallback = sqc::code::FormatExtensions(defaults.lists[k]);
                if (ui.TextBox(MakeId("settings.code.ext", static_cast<uint64_t>(codeEngine * 16 + k)), r, extText[codeEngine][k],
                               extState[codeEngine][k], fallback)) {
                    // Stored as typed, tidied: "TRG; .sql" is "trg, sql".
                    const auto parsed = sqc::code::ParseExtensions(extText[codeEngine][k]);
                    const std::wstring tidy = sqc::code::FormatExtensions(parsed);
                    settings.codeExtensions[e][k] = parsed.empty() || tidy == fallback ? std::wstring() : tidy;
                    changed = true;
                }
            });
        }
        if (changed) app.SaveSettings();
        row(L'\uE777', L"Reset to defaults", std::wstring(L"Put back the standard extensions for ") + sqc::EngineName(engine) + L" code",
            132, [&](const Rect& r) {
                if (ui.Button(MakeId("settings.code.reset"), r, L"Reset")) {
                    for (int k = 0; k < sqc::code::kKindCount; ++k) {
                        settings.codeExtensions[e][k].clear();
                        extText[codeEngine][k] = sqc::code::FormatExtensions(defaults.lists[k]);
                        extState[codeEngine][k] = {};
                    }
                    app.SaveSettings();
                }
            });
        endCard();
    };

    // The Claude assistant (issue #15). The key is written once and never shown again: only
    // Test, Replace and Remove act on it.
    auto assistant = [&] {
        card(L"Assistant", L"Claude or GitHub Copilot in the SQL editor");
        // Issue #64. The middle level is the one most people want: a commit or a branch stays on
        // this machine and is easy to undo; a push reaches everyone and a pull rewrites files.
        auto gitRow = [&] {
            static const wchar_t* const gitDetail[] = {
                L"The assistant asks before every commit, push, pull or branch change",
                L"Commits and branch changes run at once; push and pull still ask. Production always asks",
                L"Everything runs at once. Production always asks"};
            const int level = std::clamp(settings.assistantGitApproval, 0, 2);
            row(L'\uE8A1', L"Git changes by the assistant", gitDetail[level], 360, [&](const Rect& r) {
                const std::wstring_view options[] = {L"Ask every time", L"Commit freely", L"Don't ask"};
                const int chosen = ui.Segmented(MakeId("settings.gitapproval"), r, options, level);
                if (chosen != settings.assistantGitApproval) {
                    settings.assistantGitApproval = chosen;
                    app.SaveSettings();
                }
            });
        };
        // Issue #105: one provider at a time, never both.
        const bool copilot = settings.assistantProvider == 1;
        row(L'\uE8AB', L"Provider",
            copilot ? L"GitHub Copilot, with your own GitHub account and Copilot plan" : L"Claude, with your own Anthropic API key", 264,
            [&](const Rect& r) {
                const std::wstring_view options[] = {L"Claude", L"GitHub Copilot"};
                const int chosen = ui.Segmented(MakeId("settings.provider"), r, options, settings.assistantProvider);
                if (chosen != settings.assistantProvider) app.Defer([&app, chosen] { app.SetAssistantProvider(chosen); });
            });
        if (copilot) {
            // The user's own Copilot CLI (CopilotClient.h). Signing in is the CLI's: the app keeps
            // no GitHub credential, so there is nothing here to store, show or remove.
            const bool found = !app.copilotPath.empty();
            const std::wstring status =
                found ? L"Found: " + app.copilotPath + L". It holds your GitHub sign-in; Harborfell SQL keeps no credential."
                      : std::wstring(L"Not installed. Install it with  winget install GitHub.Copilot , then sign in.");
            const float bw = 104;
            row(found ? L'\uE756' : L'\uE7BA', L"GitHub Copilot CLI", status, found ? 2 * bw + 6 : bw, [&](const Rect& r) {
                float bx = r.left;
                if (found) {
                    if (ui.Button(MakeId("settings.copilot.signin"), MakeRect(bx, r.top, bw, 32), L"Sign in\u2026"))
                        app.Defer([&app] { app.CopilotSignIn(); });
                    if (ui.Hovered(MakeId("settings.copilot.signin"), MakeRect(bx, r.top, bw, 32)))
                        ui.Tooltip(L"Runs copilot login in a terminal tab. To sign out, run /logout in Copilot CLI.");
                    bx += bw + 6;
                }
                if (ui.Button(MakeId("settings.copilot.find"), MakeRect(bx, r.top, bw, 32), L"Look again")) {
                    app.copilotPath = sqc::FindCopilot();
                    FileLog::Write(L"Copilot CLI: %s", app.copilotPath.empty() ? L"not found" : app.copilotPath.c_str());
                }
            });
            row(L'\uE9D2', L"Usage", L"Each question uses requests from your Copilot plan; Copilot chooses the model (github.com/settings/copilot)",
                0, nullptr);
            gitRow();
            endCard();
            return;
        }
        static std::wstring keyText;
        static TextBoxState keyState;
        static bool replacing = false;
        auto saveKey = [&app] {
            const std::wstring key(sqc::TrimView(keyText));
            if (key.empty()) return;
            sqc::SaveApiKey(key);
            app.assistantKey = sqc::HasApiKey();
            app.TestAssistantKey(key);
            SecureZeroMemory(keyText.data(), keyText.size() * sizeof(wchar_t));
            keyText.clear();
            keyState = {};
            replacing = false;
            FileLog::Write(L"Assistant API key saved");
        };
        if (!app.assistantKey || replacing) {
            row(L'\uE8D7', L"Anthropic API key", L"From console.anthropic.com. Stored encrypted (DPAPI), never shown again.", 420,
                [&](const Rect& r) {
                    const float bw = replacing ? 176.0f : 84.0f;
                    const Id boxId = MakeId("settings.key");
                    ui.TextBox(boxId, MakeRect(r.left, r.top, RectWidth(r) - bw - 8, 32), keyText, keyState, L"sk-ant-\u2026", 0, true);
                    if (ui.IsFocused(boxId) &&
                        std::find(ui.in.keys.begin(), ui.in.keys.end(), static_cast<UINT>(VK_RETURN)) != ui.in.keys.end())
                        app.Defer(saveKey);
                    if (ui.Button(MakeId("settings.key.save"), MakeRect(r.right - bw, r.top, 84, 32), L"Save", 0, ButtonStyle::Accent,
                                  !sqc::IsBlank(keyText)))
                        app.Defer(saveKey);
                    if (replacing && ui.Button(MakeId("settings.key.cancel"), MakeRect(r.right - 84, r.top, 84, 32), L"Cancel")) {
                        keyText.clear();
                        replacing = false;
                    }
                });
        } else {
            const std::wstring status = app.keyTesting ? L"Testing the key\u2026"
                                        : !app.keyTestMessage.empty()
                                            ? app.keyTestMessage
                                            : L"Saved, encrypted for your Windows account. Claude is available in the SQL editor (Ctrl+Shift+A).";
            row(app.keyTestMessage.empty() || app.keyTestOk ? L'\uE8D7' : L'\uE7BA', L"Anthropic API key", status, 300,
                [&](const Rect& r) {
                    const float bw = 96;
                    if (ui.Button(MakeId("settings.key.test"), MakeRect(r.left, r.top, bw, 32), L"Test", 0, ButtonStyle::Standard,
                                  !app.keyTesting))
                        app.TestAssistantKey(sqc::LoadApiKey());
                    if (ui.Button(MakeId("settings.key.replace"), MakeRect(r.left + bw + 6, r.top, bw, 32), L"Replace")) {
                        replacing = true;
                        app.keyTestMessage.clear();
                    }
                    if (ui.Button(MakeId("settings.key.remove"), MakeRect(r.left + 2 * (bw + 6), r.top, bw, 32), L"Remove\u2026"))
                        app.Confirm(L"Remove the API key?", L"The assistant is hidden until you add a key again. Open chats are closed.",
                                    L"Remove", true, [&app] {
                                        sqc::RemoveApiKey();
                                        app.assistantKey = false;
                                        app.keyTestMessage.clear();
                                        for (auto& d : app.docs) d->chat.reset();
                                        FileLog::Write(L"Assistant API key removed");
                                    });
                });
        }
        if (app.assistantKey) {
            row(L'\uE99A', L"Model", L"Opus gives the best answers; Sonnet costs less per token", 264, [&](const Rect& r) {
                const std::wstring_view options[] = {L"Opus 5.5", L"Sonnet 5.5"};
                const int chosen = ui.Segmented(MakeId("settings.model"), r, options, settings.assistantModel);
                if (chosen != settings.assistantModel) {
                    settings.assistantModel = chosen;
                    app.SaveSettings();
                }
            });
            row(L'\uE9E9', L"Effort", L"How hard Claude works on an answer: higher is slower and uses more tokens", 264, [&](const Rect& r) {
                const std::wstring_view options[] = {L"Low", L"Medium", L"High"};
                const int chosen = ui.Segmented(MakeId("settings.effort"), r, options, settings.assistantEffort);
                if (chosen != settings.assistantEffort) {
                    settings.assistantEffort = chosen;
                    app.SaveSettings();
                }
            });
            gitRow();
            const std::wstring usage = sqc::FormatCount(settings.usageInput) + L" input (cached reads included)  \u00B7  " +
                                       sqc::FormatCount(settings.usageOutput) + L" output, as the API reported them";
            row(L'\uE9D2', L"Tokens used this month", usage, 0, nullptr);
        }
        endCard();
    };

    auto terminal = [&] {
        card(L"Terminal", L"the console programs a terminal tab can run");
        // Issue #37: the built-in profiles are found, not configured - say which were - and the
        // user's own are edited in place, one block each, saved as they are typed.
        std::wstring found;
        for (const auto& ch : app.TerminalChoices())
            if (ch.profile.builtIn) found += (found.empty() ? L"" : L", ") + ch.profile.name;
        row(L'\uE756', L"Built-in profiles", found.empty() ? std::wstring(L"None found") : L"Found on this machine: " + found, 0, nullptr);
        // Issue #39: how much output each terminal keeps to scroll back through and search.
        row(L'\uE81C', L"Scrollback", L"Lines of output each terminal keeps; older lines are dropped", 336, [&](const Rect& r) {
            static const int sizes[] = {1000, 10000, 50000, 100000};
            const std::wstring_view options[] = {L"1,000", L"10,000", L"50,000", L"100,000"};
            int current = 1;
            for (int i = 0; i < 4; ++i)
                if (settings.terminalScrollback == sizes[i]) current = i;
            const int chosen = ui.Segmented(MakeId("settings.scrollback"), r, options, current);
            if (chosen != current) {
                settings.terminalScrollback = sizes[chosen];
                app.SaveSettings();
                for (auto& term : app.terminals) term->screen.SetScrollbackLimit(static_cast<size_t>(sizes[chosen]));
            }
        });

        // A profile's four fields: two to a line when the card is wide enough for a path beside
        // a name, one to a line in a narrow card.
        auto& profiles = settings.terminalProfiles;
        static std::vector<std::array<TextBoxState, 4>> states;
        states.resize(profiles.size());
        const bool pairs = w - kIndent >= 520;
        for (size_t i = 0; i < profiles.size(); ++i) {
            sqc::term::Profile& p = profiles[i];
            ui.Line(x + kIndent, y, x + w, y, t.divider);
            y += 12;
            const float lx = x + kIndent, fw = pairs ? std::floor((w - kIndent - 16) / 2) : w - kIndent;
            const float rx = pairs ? lx + fw + 16 : lx;
            const float bw = ui.ButtonWidth(L"Browse\u2026", 0), rw = ui.ButtonWidth(L"Remove", L'\uE74D');
            auto label = [&](std::wstring_view text, float lxAt, float ly) {
                ui.Text(text, D2D1::RectF(lxAt, ly, lxAt + fw, ly + 20), Font::Caption, t.textSecondary);
            };
            bool changed = false;
            // Field n's label is at its line's top and its box 20 under it; a line is 62 tall.
            auto lineTop = [&](int n) { return y + 62.0f * (pairs ? n / 2 : n); };
            auto fx = [&](int n) { return pairs && n % 2 ? rx : lx; };
            ui.Glyph(L'\uE756', MakeRect(x + 4, y + 22, 24, 32), t.text);
            label(L"Name  \u00B7  as the menu and the tab show it", fx(0), lineTop(0));
            changed |= ui.TextBox(MakeId("tp.name", i), MakeRect(fx(0), lineTop(0) + 20, fw, 32), p.name, states[i][0], L"e.g. SQLcl");
            label(L"Program  \u00B7  a full path, or a name found on PATH", fx(1), lineTop(1));
            changed |= ui.TextBox(MakeId("tp.program", i), MakeRect(fx(1), lineTop(1) + 20, fw - bw - 8, 32), p.program, states[i][1],
                                  L"e.g. sql.exe");
            if (ui.Button(MakeId("tp.browse", i), MakeRect(fx(1) + fw - bw, lineTop(1) + 20, bw, 32), L"Browse\u2026"))
                app.Defer([&app, i] {
                    if (auto path = shell::PickOpenFile(app.Hwnd(), shell::FileKind::Program, L"Choose the program");
                        path && i < app.settings.terminalProfiles.size()) {
                        auto& prof = app.settings.terminalProfiles[i];
                        prof.program = *path;
                        if (sqc::IsBlank(prof.name)) prof.name = shell::FileName(*path);
                        app.settings.SaveTerminalProfiles();
                    }
                });
            label(L"Arguments  \u00B7  passed as typed", fx(2), lineTop(2));
            changed |= ui.TextBox(MakeId("tp.args", i), MakeRect(fx(2), lineTop(2) + 20, fw, 32), p.arguments, states[i][2], L"optional");
            label(L"Start folder  \u00B7  empty: the connection's git folder, else home", fx(3), lineTop(3));
            changed |= ui.TextBox(MakeId("tp.folder", i), MakeRect(fx(3), lineTop(3) + 20, fw - rw - 8, 32), p.folder, states[i][3],
                                  L"optional");
            if (ui.Button(MakeId("tp.remove", i), MakeRect(fx(3) + fw - rw, lineTop(3) + 20, rw, 32), L"Remove", L'\uE74D',
                          ButtonStyle::Subtle))
                app.Defer([&app, i] {
                    if (i >= app.settings.terminalProfiles.size()) return;
                    app.settings.terminalProfiles.erase(app.settings.terminalProfiles.begin() + i);
                    states.erase(states.begin() + i);
                    app.settings.SaveTerminalProfiles();
                });
            if (changed) settings.SaveTerminalProfiles();
            y = lineTop(3) + 52 + 12;
        }
        row(L'\uE710', L"Add a profile", L"Any other console program: SQLcl, psql, Git Bash, a script", 132, [&](const Rect& r) {
            if (ui.Button(MakeId("tp.add"), r, L"Add profile", L'\uE710')) {
                settings.terminalProfiles.push_back({});
                settings.SaveTerminalProfiles();
                ui.ClaimFocus(MakeId("tp.name", settings.terminalProfiles.size() - 1));
            }
        });
        endCard();
    };

    auto about = [&] {
        card(L"About", L"this copy, and what it keeps");
        row(L'\uE946', L"Harborfell SQL", std::wstring(L"Version ") + AppVersion() + L"  \u00B7  MySQL, SQLite, Oracle and SQL Server", 0,
            nullptr);
        // Issue #132. Checked at each start; Never makes no request at all.
        row(L'\uE895', L"Updates", L"Offer every build, new minor or major versions, major versions only, or never check", 300,
            [&](const Rect& r) {
                const std::wstring_view options[] = {L"All", L"Minor", L"Major", L"Never"};
                const int current = std::clamp(settings.updateLevel, 0, 3);
                const int chosen = ui.Segmented(MakeId("settings.updates"), r, options, current);
                if (chosen != current) {
                    settings.updateLevel = chosen;
                    app.SaveSettings();
                }
            });
        // Issue #144. VS Code does the installing, and the updating after that.
        {
            const VsCodeOffer& v = app.vsCode;
            const bool installing = v.busy == VsCodeOffer::Busy::Installing;
            const bool found = !v.cli.empty(), installed = !v.version.empty();
            std::wstring status;
            if (installing) status = L"Installing from the Marketplace\u2026";
            else if (!v.checked) status = L"Looking for VS Code\u2026";
            else if (!found) status = L"Run SQL inside Visual Studio Code. VS Code wasn't found on this computer";
            else if (!v.error.empty()) status = L"Not installed. " + v.error;
            else if (installed && v.justInstalled)
                status = L"Version " + v.version + L" installed. In VS Code, open Harborfell SQL in the activity bar";
            else if (installed) status = L"Version " + v.version + L" is installed. VS Code keeps it up to date";
            else status = L"Run SQL inside VS Code, on the same engine as this app. Free, from the Visual Studio Marketplace";
            row(!v.error.empty() ? L'\uE7BA' : L'\uE943', L"VS Code extension", status, 132, [&](const Rect& r) {
                if (found && !installed) {
                    if (ui.Button(MakeId("settings.vscode.install"), r, installing ? L"Installing\u2026" : L"Install", 0,
                                  ButtonStyle::Standard, v.checked && !installing))
                        app.Defer([&app] { app.InstallVsCodeExtension(); });
                } else if (ui.Button(MakeId("settings.vscode.page"), r, L"Open page")) {
                    shell::Open(app.Hwnd(), sqc::vscode::kMarketplaceUrl);
                }
                if (ui.Hovered(MakeId("settings.vscode.page"), r) && !(found && !installed))
                    ui.Tooltip(L"The extension's Marketplace page, in your browser");
            });
        }
        const std::wstring logs = FileLog::Directory();
        row(L'\uE7C3', L"Log files", logs, 132, [&](const Rect& r) {
            if (ui.Button(MakeId("settings.logs"), r, L"Open folder")) {
                SHCreateDirectoryExW(nullptr, logs.c_str(), nullptr);
                shell::Open(app.Hwnd(), logs);
            }
        });
        row(L'\uE81C', L"Query history", sqc::HistoryStore::DefaultPath(), 132, [&](const Rect& r) {
            if (ui.Button(MakeId("settings.history"), r, L"Clear\u2026"))
                app.Confirm(L"Clear query history?", L"Every statement in the History page is deleted. This can't be undone.", L"Clear",
                            true, [&app] {
                                app.history.Clear();
                                ++app.historyRevision;
                            });
        });
        endCard();
    };

    // Both cards of a row take the taller one's height, so the order pairs groups of a size:
    // the two short ones first, then Running SQL with Editor (six rows each), the assistant with
    // the terminal, and the code files (the tallest) on their own. In one column the order is the
    // page's old one, with About last.
    if (flow.Columns() == 2) {
        appearance();
        about();
        runningSql();
        editor();
        assistant();
        terminal();
        codeFiles();
    } else {
        appearance();
        runningSql();
        editor();
        codeFiles();
        assistant();
        terminal();
        about();
    }

    const float contentH = flow.Bottom() + scroll - top + 16;
    lastContentH = contentH;
    scroll = std::clamp(scroll, 0.0f, std::max(0.0f, contentH - RectHeight(body)));
    ui.PopClip();
}
