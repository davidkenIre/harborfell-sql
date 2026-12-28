// What goes over the wire to SQLClient.Server (Server.h and Server.cpp hold the other half).
// Keep the two in step; PROTOCOL changes only when an older half could not cope.

export const PROTOCOL = 1;

export type Engine = 'mysql' | 'sqlite' | 'oracle' | 'sqlserver';
export type Environment = 'none' | 'development' | 'test' | 'production';
export type ObjectType =
    'table' | 'view' | 'procedure' | 'function' | 'trigger' | 'index' | 'package' | 'sequence' | 'type' | 'event';

export interface SshSettings {
    host: string;
    port: number;
    user: string;
    auth: 'agent' | 'key' | 'password';
    keyFile: string;
    secret?: string;
}

export interface WireProfile {
    id: string;
    name: string;
    engine: Engine;
    environment: Environment;
    host: string;
    port: number;
    user: string;
    password?: string;
    schema: string;
    ssl: 'disabled' | 'preferred' | 'required';
    service: string;
    file: string;
    createIfMissing: boolean;
    savePassword?: boolean;
    ssh?: SshSettings;
}

export interface Opened { session: string; version: string; schema: string; database: string }

export interface DbObject { schema: string; name: string; type: ObjectType; detail?: string }
/** The text to insert when it is not the name: quoted, or for someone typing in lower case. */
export interface Insertable { insert?: string; insertLower?: string }
export type ObjectItem = DbObject & Insertable;
export interface ColumnItem extends Insertable { name: string; type: string; nullable: boolean; key?: string; comment?: string }
export interface MemberItem extends Insertable { name: string; detail: string }

export interface VariableValue { type: 'text' | 'number' | 'date' | 'null'; text: string }
export interface RunReply {
    run?: number;
    statements?: string[];
    needsVariables?: { key: string; name: string; bind: boolean }[];
    needsConfirmation?: { first: string; count: number };
}

/** null is NULL; an object is the start of a value too large to send whole, and its size. */
export type Cell = string | null | { text: string; size: number };
export interface Column { name: string; type: string; numeric: boolean }

export type RunEvent = { session: string; run: number; statement?: number } & (
    | { event: 'statementStarted' }
    | { event: 'resultStarted'; columns: Column[] }
    | { event: 'rows'; rows: Cell[][] }
    | { event: 'resultFinished'; count: number; limited: boolean }
    | { event: 'statementFinished'; error: boolean; message: string; affected: number; elapsed: number; output?: string[]; outputCut?: boolean }
    | { event: 'runFinished'; cancelled: boolean; pendingChanges: boolean; locksOnly: boolean; schema: string; database: string }
);

export interface TableRef { schema: string; name: string; alias: string }
export interface Analysis {
    kind: 'none' | 'keyword' | 'object' | 'column' | 'member';
    wordBegin: number;
    prefix: string;
    qualifier: string;
    outer: string;
    tables: TableRef[];
    resolved?: TableRef;
}
