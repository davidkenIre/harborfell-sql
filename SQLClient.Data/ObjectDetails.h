#pragma once

// Loads one tab of the schema browser's object panel (issue #34) on a connection: the
// engine's catalog query for a grid tab, the object's rows for Data, its script for Source,
// Body and DDL. Never throws for a server error: a tab the login has no privilege for, or a
// catalog view an older server lacks, comes back with `error` set, so the rest of the panel
// keeps working. Lives here rather than in each engine because only the queries differ.

#include "Engine.h"

namespace sqc {

ObjectDetail LoadObjectDetail(Connection& c, const ObjectInfo& object, DetailTab tab, size_t rowLimit);

// A Monitor page's grid (issue #48): the engine's MonitorQueries, the same way. Never throws
// for a server error either: no privilege on V$SESSION comes back in error.
ObjectDetail LoadMonitor(Connection& c, MonitorView view, size_t rowLimit);

}  // namespace sqc
