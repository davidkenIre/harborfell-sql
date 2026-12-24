-- Harborfell SQL: Oracle test schema (issue #21)
--
-- Builds a full set of test objects and data in the schema you connect as, for
-- trying the app by hand: the grid (every common type, nulls, Unicode, long and
-- wide rows), the object tree and schema browser, Explain (a 250k-row partitioned
-- table with indexes), Stop (slow and CPU-bound procedures), git export and
-- compare (packages, types, triggers), and error display (objects that compile
-- with errors on purpose, procedures that raise).
--
-- Run it as the schema owner, from sqlplus:
--     sqlplus acme/<password>@dbserver.example.com:1521/DBSERVER @TestData\Oracle\test-schema.sql
--
-- Re-runnable. It drops only the objects named in the list below, never anything
-- else in the schema. The data is generated from a fixed random seed, so every run
-- produces the same rows.
--
-- Written for 19c, but kept to what COMPATIBLE=11.2.0 allows, because the test server runs with
-- that setting: identity columns there fail with ORA-00406. So keys come from sequences
-- and BEFORE INSERT triggers (the 11g way), there is no FETCH FIRST and no IS JSON.
-- DBMS_SESSION.SLEEP (18c) is a package, not a language feature, so COMPATIBLE does not
-- stop it.
-- Every non-ASCII literal goes through UNISTR. The file stays ASCII, so a client's
-- NLS_LANG cannot mangle it on the way in.

set define off
set sqlblanklines on
set serveroutput on size unlimited
set feedback on
whenever sqlerror continue

prompt === Dropping the objects this script owns ===

begin
    for o in (
        select object_name, object_type
          from user_objects
         where object_type in ('TABLE', 'VIEW', 'SEQUENCE', 'PACKAGE', 'PROCEDURE', 'FUNCTION', 'TYPE')
           and object_name in (
               'REGIONS', 'COUNTRY_CODES', 'EMPLOYEES', 'CUSTOMERS', 'CUSTOMER_CONTACTS', 'PRODUCTS',
               'ORDERS', 'ORDER_LINES', 'SALES_HISTORY', 'DATATYPE_SAMPLES', 'WIDE_TABLE', 'DOCUMENTS',
               'AUDIT_LOG', 'SESSION_SCRATCH', 'EMPTY_TABLE', 'Mixed Case Table', 'TEMP_FOR_BROKEN_V',
               'CUSTOMER_SUMMARY_V', 'ORDER_DETAILS_V', 'MONTHLY_SALES_V', 'EMPLOYEE_HIERARCHY_V',
               'TOP_CUSTOMERS_V', 'BROKEN_V',
               'PRODUCT_SEQ', 'EMPLOYEE_SEQ', 'INVOICE_SEQ', 'CUSTOMER_SEQ', 'CONTACT_SEQ',
               'ORDER_SEQ', 'DOCUMENT_SEQ', 'AUDIT_SEQ',
               'CUSTOMER_API', 'ORDER_API', 'REPORTING', 'TEST_TOOLS', 'BROKEN_PKG',
               'ARCHIVE_OLD_ORDERS', 'BROKEN_PROC', 'GET_CUSTOMER_TOTAL', 'FORMAT_EIRCODE',
               'MONTHLY_SALE_TAB', 'MONTHLY_SALE_T', 'PHONE_LIST_T', 'MONEY_LIST_T', 'ADDRESS_T')
         order by decode(object_type, 'TABLE', 1, 'VIEW', 2, 'PACKAGE', 3, 'PROCEDURE', 3, 'FUNCTION', 3,
                                      'SEQUENCE', 4, 'TYPE', 5),
                  -- collection types before the object types they hold
                  case when object_name like '%\_TAB' escape '\' or object_name like '%LIST\_T' escape '\' then 0 else 1 end)
    loop
        begin
            execute immediate 'drop ' || o.object_type || ' "' || o.object_name || '"'
                || case o.object_type when 'TABLE' then ' cascade constraints purge'
                                      when 'TYPE'  then ' force' end;
            dbms_output.put_line('dropped ' || lower(o.object_type) || ' ' || o.object_name);
        exception when others then
            dbms_output.put_line('could not drop ' || o.object_name || ': ' || sqlerrm);
        end;
    end loop;
end;
/

prompt === Types ===

create or replace type address_t as object (
    street    varchar2(100),
    town      varchar2(60),
    county    varchar2(40),
    eircode   varchar2(8),
    country   varchar2(2),
    member function one_line return varchar2,
    map member function sort_key return varchar2
);
/

create or replace type body address_t as
    member function one_line return varchar2 is
    begin
        return street || ', ' || town || ', Co. ' || county
            || case when eircode is not null then ' ' || eircode end
            || ' (' || country || ')';
    end;

    map member function sort_key return varchar2 is
    begin
        return country || '|' || county || '|' || town || '|' || street;
    end;
end;
/

create or replace type phone_list_t as varray(5) of varchar2(30);
/

create or replace type money_list_t as table of number(12,2);
/

create or replace type monthly_sale_t as object (
    month_start  date,
    region_code  varchar2(3),
    quantity     number,
    amount       number(14,2)
);
/

create or replace type monthly_sale_tab as table of monthly_sale_t;
/

prompt === Sequences ===

create sequence product_seq start with 1000 increment by 1 nocache;
create sequence employee_seq start with 100 increment by 1 nocache;
create sequence invoice_seq start with 1 increment by 1 maxvalue 99999 cycle cache 20;
create sequence customer_seq start with 1 increment by 1 cache 100;
create sequence contact_seq start with 1 increment by 1 cache 100;
create sequence order_seq start with 1 increment by 1 cache 100;
create sequence document_seq start with 1 increment by 1 nocache;
create sequence audit_seq start with 1 increment by 1 cache 100;

prompt === Tables ===

create table regions (
    region_id    number(4)     constraint regions_pk primary key,
    region_code  char(3)       not null constraint regions_code_uk unique,
    name         varchar2(60)  not null,
    country      varchar2(2)   default 'IE' not null,
    created_at   date          default sysdate not null
);
comment on table regions is 'Sales regions. Small, static lookup table.';
comment on column regions.region_code is 'Three-letter code shown on reports.';

-- Index-organized: the whole table lives in its primary key index.
create table country_codes (
    iso2        varchar2(2)   constraint country_codes_pk primary key,
    iso3        varchar2(3)   not null,
    name        varchar2(80)  not null,
    eu_member   char(1)       default 'N' not null constraint country_codes_eu_ck check (eu_member in ('Y', 'N'))
) organization index;
comment on table country_codes is 'Index-organized table (no heap).';

create table employees (
    employee_id     number(6)     constraint employees_pk primary key,
    manager_id      number(6)     constraint employees_manager_fk references employees (employee_id),
    region_id       number(4)     constraint employees_region_fk references regions (region_id),
    full_name       varchar2(100) not null,
    job_title       varchar2(60)  not null,
    hire_date       date          not null,
    salary          number(9,2)   constraint employees_salary_ck check (salary > 0),
    commission_pct  number(4,3)   constraint employees_commission_ck check (commission_pct between 0 and 0.5)
);
comment on table employees is 'Staff, with a self-referencing manager hierarchy.';
comment on column employees.manager_id is 'NULL for the managing director.';

create table customers (
    customer_id    number         constraint customers_pk primary key,
    region_id      number(4)      not null constraint customers_region_fk references regions (region_id),
    first_name     varchar2(60)   not null,
    last_name      varchar2(60)   not null,
    email          varchar2(200)  not null,
    phone          varchar2(30),
    status         varchar2(10)   default 'ACTIVE' not null
                                  constraint customers_status_ck check (status in ('ACTIVE', 'DORMANT', 'CLOSED')),
    credit_limit   number(12,2)   default 1000,
    date_of_birth  date,
    notes          varchar2(4000),
    created_at     timestamp      default systimestamp not null,
    updated_at     timestamp
);
comment on table customers is 'About 2,000 generated customers, plus a few with non-ASCII names.';
comment on column customers.credit_limit is 'In euro. NULL means no limit.';
create unique index customers_email_uk on customers (lower(email));
create index customers_name_ix on customers (last_name, first_name);
create index customers_region_ix on customers (region_id);

-- Object and collection columns: the grid has to show something sensible for them.
create table customer_contacts (
    contact_id    number        constraint customer_contacts_pk primary key,
    customer_id   number        not null constraint customer_contacts_cust_fk references customers (customer_id),
    address       address_t,
    phones        phone_list_t,
    is_primary    char(1)       default 'N' not null constraint customer_contacts_primary_ck check (is_primary in ('Y', 'N'))
);
comment on table customer_contacts is 'Object-type (ADDRESS_T) and VARRAY (PHONE_LIST_T) columns.';

create table products (
    product_id     number(8)       constraint products_pk primary key,
    sku            varchar2(20)    not null constraint products_sku_uk unique,
    name           nvarchar2(120)  not null,
    category       varchar2(30)    not null,
    unit_price     number(10,2)    not null constraint products_price_ck check (unit_price >= 0),
    weight_kg      binary_double,
    discontinued   char(1)         default 'N' not null constraint products_discontinued_ck check (discontinued in ('Y', 'N')),
    description    clob
);
comment on table products is 'Product catalogue. Names are NVARCHAR2; description is a CLOB.';
create bitmap index products_category_bix on products (category);

create table orders (
    order_id      number         constraint orders_pk primary key,
    customer_id   number         not null constraint orders_customer_fk references customers (customer_id),
    employee_id   number(6)      constraint orders_employee_fk references employees (employee_id),
    order_date    date           not null,
    status        varchar2(10)   default 'NEW' not null
                                 constraint orders_status_ck check (status in ('NEW', 'PAID', 'SHIPPED', 'CANCELLED')),
    shipped_at    timestamp with time zone,
    total_amount  number(14,2)   default 0 not null,
    invoice_no    varchar2(12)
);
comment on table orders is 'About 10,000 orders. TOTAL_AMOUNT is kept up to date by ORDER_LINES_TOTAL_TRG.';
create index orders_customer_ix on orders (customer_id);
create index orders_date_status_ix on orders (order_date, status);

-- No ON DELETE CASCADE on purpose. The compound trigger on ORDER_LINES updates ORDERS,
-- and a cascade from a delete on ORDERS would make that a mutating-table error
-- (ORA-04091). Deleting an order that still has lines raises ORA-02292 instead, which
-- is a realistic error to try in the grid.
create table order_lines (
    order_id      number         not null constraint order_lines_order_fk references orders (order_id),
    line_no       number(3)      not null,
    product_id    number(8)      not null constraint order_lines_product_fk references products (product_id),
    quantity      number(6)      not null constraint order_lines_qty_ck check (quantity > 0),
    unit_price    number(10,2)   not null,
    discount_pct  number(5,2)    default 0 constraint order_lines_discount_ck check (discount_pct between 0 and 100),
    constraint order_lines_pk primary key (order_id, line_no)
);
create index order_lines_product_ix on order_lines (product_id);

-- The big one: 250,000 rows, interval-partitioned by month, for Explain and scrolling.
create table sales_history (
    sale_id      number         not null,
    sale_date    date           not null,
    product_id   number(8)      not null,
    region_id    number(4)      not null,
    quantity     number(6)      not null,
    amount       number(12,2)   not null,
    channel      varchar2(10)   not null
)
partition by range (sale_date) interval (numtoyminterval(1, 'MONTH'))
(partition p_before_2023 values less than (date '2023-01-01'));
comment on table sales_history is '250,000 rows, interval-partitioned by month.';
create index sales_history_date_ix on sales_history (sale_date) local;
create index sales_history_product_ix on sales_history (product_id, sale_date) local;

create table datatype_samples (
    sample_id        number(4)                    constraint datatype_samples_pk primary key,
    label            varchar2(40)                 not null,
    c_char           char(10),
    c_varchar2       varchar2(200),
    c_nvarchar2      nvarchar2(200),
    c_integer        number(10),
    c_decimal        number(12,4),
    c_number         number,
    c_float          binary_float,
    c_double         binary_double,
    c_date           date,
    c_timestamp      timestamp(6),
    c_timestamp_tz   timestamp(6) with time zone,
    c_timestamp_ltz  timestamp(6) with local time zone,
    c_interval_ym    interval year(3) to month,
    c_interval_ds    interval day(3) to second(3),
    c_raw            raw(32),
    c_clob           clob,
    c_nclob          nclob,
    c_blob           blob,
    c_json           varchar2(4000),  -- JSON text; no IS JSON check under COMPATIBLE 11.2
    c_long_text      varchar2(4000)
);
comment on table datatype_samples is 'One row per edge case: nulls, extremes, Unicode, whitespace, long values, time zones.';

create table documents (
    document_id   number         constraint documents_pk primary key,
    title         varchar2(200)  not null,
    mime_type     varchar2(100)  not null,
    body          clob,
    content       blob,
    created_at    timestamp      default systimestamp not null
);
comment on table documents is 'Large CLOB and BLOB values (up to about 1 MB).';

create table audit_log (
    audit_id      number         constraint audit_log_pk primary key,
    table_name    varchar2(30)   not null,
    action        varchar2(6)    not null constraint audit_log_action_ck check (action in ('INSERT', 'UPDATE', 'DELETE')),
    key_value     varchar2(100)  not null,
    old_values    varchar2(4000),
    new_values    varchar2(4000),
    changed_by    varchar2(128)  default user not null,
    changed_at    timestamp      default systimestamp not null
);
comment on table audit_log is 'Written by CUSTOMERS_AUDIT_TRG.';

create global temporary table session_scratch (
    id      number,
    note    varchar2(200)
) on commit preserve rows;
comment on table session_scratch is 'Global temporary table: rows are private to the session.';

create table empty_table (
    id          number constraint empty_table_pk primary key,
    name        varchar2(50),
    created_at  date
);
comment on table empty_table is 'Has no rows, on purpose.';

-- Quoted identifiers: mixed case, spaces and reserved words.
create table "Mixed Case Table" (
    "Id"            number constraint "Mixed Case Table PK" primary key,
    "Order"         varchar2(20),
    "select"        varchar2(20),
    "Column With Spaces" varchar2(40),
    plain_column    varchar2(20)
);
comment on table "Mixed Case Table" is 'Quoted identifiers: mixed case, spaces, reserved words.';

prompt === Wide table (80 columns) ===

declare
    l_sql varchar2(32767) := 'create table wide_table (id number constraint wide_table_pk primary key';
begin
    for i in 1 .. 80 loop
        l_sql := l_sql || ', col_' || to_char(i, 'FM000') ||
                 case mod(i, 4) when 0 then ' number(10,2)' when 1 then ' varchar2(30)'
                                when 2 then ' date' else ' varchar2(100)' end;
    end loop;
    execute immediate l_sql || ')';
    execute immediate q'[comment on table wide_table is '80 columns, for horizontal scrolling.']';
end;
/

prompt === Triggers ===

create or replace trigger products_bi
before insert on products
for each row
when (new.product_id is null)
begin
    :new.product_id := product_seq.nextval;
end;
/

create or replace trigger employees_bi
before insert on employees
for each row
when (new.employee_id is null)
begin
    :new.employee_id := employee_seq.nextval;
end;
/

create or replace trigger customers_bi
before insert on customers
for each row
when (new.customer_id is null)
begin
    :new.customer_id := customer_seq.nextval;
end;
/

create or replace trigger customer_contacts_bi
before insert on customer_contacts
for each row
when (new.contact_id is null)
begin
    :new.contact_id := contact_seq.nextval;
end;
/

create or replace trigger documents_bi
before insert on documents
for each row
when (new.document_id is null)
begin
    :new.document_id := document_seq.nextval;
end;
/

create or replace trigger audit_log_bi
before insert on audit_log
for each row
when (new.audit_id is null)
begin
    :new.audit_id := audit_seq.nextval;
end;
/

create or replace trigger customers_bu
before update on customers
for each row
begin
    :new.updated_at := systimestamp;
end;
/

create or replace trigger customers_audit_trg
after update or delete on customers
for each row
declare
    -- UPDATING is a PL/SQL predicate: it cannot appear inside the INSERT's SQL, so both
    -- values are worked out here first.
    l_action varchar2(6);
    l_new    varchar2(4000);
begin
    if updating then
        l_action := 'UPDATE';
        l_new := 'status=' || :new.status || ' credit_limit=' || :new.credit_limit || ' email=' || :new.email;
    else
        l_action := 'DELETE';
    end if;
    insert into audit_log (table_name, action, key_value, old_values, new_values)
    values ('CUSTOMERS', l_action, to_char(:old.customer_id),
            'status=' || :old.status || ' credit_limit=' || :old.credit_limit || ' email=' || :old.email,
            l_new);
end;
/

create or replace trigger orders_biu
before insert or update on orders
for each row
begin
    if inserting and :new.order_id is null then
        :new.order_id := order_seq.nextval;
    end if;
    if :new.order_date is null then
        :new.order_date := sysdate;
    end if;
    if :new.status = 'SHIPPED' and :new.shipped_at is null then
        :new.shipped_at := systimestamp;
    end if;
    if :new.status in ('PAID', 'SHIPPED') and :new.invoice_no is null then
        :new.invoice_no := 'INV' || to_char(invoice_seq.nextval, 'FM00000');
    end if;
end;
/

-- Recalculates ORDERS.TOTAL_AMOUNT once per statement for every order it touched.
-- It is a compound trigger because a row trigger on ORDER_LINES cannot sum ORDER_LINES
-- (ORA-04091, mutating table).
create or replace trigger order_lines_total_trg
for insert or update or delete on order_lines
compound trigger
    type id_set is table of boolean index by pls_integer;
    g_ids id_set;

    after each row is
    begin
        if inserting or updating then
            g_ids(:new.order_id) := true;
        end if;
        if deleting or updating then
            g_ids(:old.order_id) := true;
        end if;
    end after each row;

    after statement is
        l_id pls_integer := g_ids.first;
    begin
        while l_id is not null loop
            update orders o
               set o.total_amount = (select nvl(sum(l.quantity * l.unit_price * (1 - nvl(l.discount_pct, 0) / 100)), 0)
                                       from order_lines l
                                      where l.order_id = l_id)
             where o.order_id = l_id;
            l_id := g_ids.next(l_id);
        end loop;
        g_ids.delete;
    end after statement;
end order_lines_total_trg;
/

-- Disabled on purpose, so the tree shows a disabled trigger.
create or replace trigger employees_salary_cap_trg
before insert or update of salary on employees
for each row
begin
    if :new.salary > 250000 then
        raise_application_error(-20010, 'Salary above the 250,000 cap for ' || :new.full_name);
    end if;
end;
/
alter trigger employees_salary_cap_trg disable;

prompt === Data: regions, countries, employees ===

insert into regions (region_id, region_code, name, country) values (1, 'DUB', 'Dublin', 'IE');
insert into regions (region_id, region_code, name, country) values (2, 'COR', 'Cork', 'IE');
insert into regions (region_id, region_code, name, country) values (3, 'GAL', 'Galway', 'IE');
insert into regions (region_id, region_code, name, country) values (4, 'LIM', 'Limerick', 'IE');
insert into regions (region_id, region_code, name, country) values (5, 'BEL', 'Belfast', 'GB');
insert into regions (region_id, region_code, name, country) values (6, 'LON', 'London', 'GB');
insert into regions (region_id, region_code, name, country) values (7, 'PAR', 'Paris', 'FR');
insert into regions (region_id, region_code, name, country) values (8, 'NYC', 'New York', 'US');

insert into country_codes values ('IE', 'IRL', 'Ireland', 'Y');
insert into country_codes values ('GB', 'GBR', 'United Kingdom', 'N');
insert into country_codes values ('FR', 'FRA', 'France', 'Y');
insert into country_codes values ('DE', 'DEU', 'Germany', 'Y');
insert into country_codes values ('ES', 'ESP', 'Spain', 'Y');
insert into country_codes values ('IT', 'ITA', 'Italy', 'Y');
insert into country_codes values ('NL', 'NLD', 'Netherlands', 'Y');
insert into country_codes values ('US', 'USA', 'United States', 'N');
insert into country_codes values ('CA', 'CAN', 'Canada', 'N');
insert into country_codes values ('JP', 'JPN', 'Japan', 'N');

declare
    type name_list is table of varchar2(100);
    l_names name_list := name_list(
        'Brendan Kavanagh', 'Fiona Healy', 'Declan Burke', 'Orla Nolan', 'Ronan Fitzgerald',
        'Clodagh Brennan', 'Kevin Dunne', 'Sinead Power', 'Barry Hayes', 'Maeve Foley',
        'Colm Delaney', 'Deirdre Daly', 'Peter Carroll', 'Louise Kenny', 'Eamon Whelan',
        'Gillian Farrell', 'Tomas Hogan', 'Una Keane', 'Alan Molloy', 'Nora Lawlor',
        'Paul Moran', 'Rachel Byrne', 'Mark Kinsella', 'Helen Duffy', 'Shane Corcoran');
    l_md      number;
    l_manager number;
begin
    insert into employees (employee_id, manager_id, region_id, full_name, job_title, hire_date, salary, commission_pct)
    values (1, null, 1, l_names(1), 'Managing Director', date '2008-03-03', 185000, null)
    returning employee_id into l_md;

    -- Four regional managers under the MD, then sales reps under each manager.
    for i in 2 .. 25 loop
        if i <= 5 then
            insert into employees (manager_id, region_id, full_name, job_title, hire_date, salary, commission_pct)
            values (l_md, i - 1, l_names(i), 'Regional Manager',
                    date '2010-01-01' + i * 97, 95000 + i * 2500, 0.05);
        else
            select min(employee_id) + mod(i, 4) into l_manager
              from employees where job_title = 'Regional Manager';
            insert into employees (manager_id, region_id, full_name, job_title, hire_date, salary, commission_pct)
            values (l_manager, 1 + mod(i, 8), l_names(i),
                    case when mod(i, 5) = 0 then 'Account Manager' else 'Sales Representative' end,
                    date '2014-06-01' + i * 113, 42000 + mod(i * 1777, 30000), 0.08 + mod(i, 5) / 100);
        end if;
    end loop;
end;
/

prompt === Data: products ===

declare
    type str_list is table of varchar2(40);
    l_categories str_list := str_list('Hardware', 'Software', 'Peripherals', 'Networking', 'Storage', 'Services');
    l_adjectives str_list := str_list('Basic', 'Standard', 'Pro', 'Ultra', 'Compact', 'Enterprise', 'Mini', 'Max');
    l_nouns      str_list := str_list('Laptop', 'Monitor', 'Keyboard', 'Router', 'Drive', 'Licence',
                                      'Dock', 'Cable', 'Switch', 'Support Plan', 'Headset', 'Webcam');
    l_cat  varchar2(40);
    l_name varchar2(120);
begin
    dbms_random.seed(20261221);
    for i in 1 .. 150 loop
        -- Collection methods (.count) are PL/SQL only; inside the INSERT they raise
        -- PLS-00425, so every value is worked out before it.
        l_cat := l_categories(1 + mod(i, l_categories.count));
        l_name := l_adjectives(1 + mod(i, l_adjectives.count)) || ' ' || l_nouns(1 + mod(i * 7, l_nouns.count)) || ' ' || i;
        insert into products (sku, name, category, unit_price, weight_kg, discontinued, description)
        values ('SKU-' || to_char(i, 'FM00000'),
                l_name,
                l_cat,
                round(dbms_random.value(4.99, 2499), 2),
                case when l_cat in ('Software', 'Services') then null else round(dbms_random.value(0.05, 12), 3) end,
                case when mod(i, 17) = 0 then 'Y' else 'N' end,
                case when mod(i, 3) = 0 then
                    'Product ' || i || ' in ' || l_cat || '. ' || rpad('Lorem ipsum dolor sit amet. ', 600, 'Lorem ipsum dolor sit amet. ')
                end);
    end loop;
end;
/

-- A few products with non-ASCII names (NVARCHAR2).
insert into products (sku, name, category, unit_price, weight_kg)
values ('SKU-U0001', unistr('Caf\00E9 Cr\00E8me Espresso Machine'), 'Hardware', 349.00, 7.5);
insert into products (sku, name, category, unit_price, weight_kg)
values ('SKU-U0002', unistr('M\00FCnchen Stra\00DFe Edition Keyboard'), 'Peripherals', 89.95, 0.9);
insert into products (sku, name, category, unit_price, weight_kg)
values ('SKU-U0003', unistr('\65E5\672C\8A9E\30AD\30FC\30DC\30FC\30C9 (Japanese keyboard)'), 'Peripherals', 99.00, 1.1);
insert into products (sku, name, category, unit_price, weight_kg)
values ('SKU-U0004', unistr('Rocket Launch Kit \D83D\DE80'), 'Services', 1999.00, null);

prompt === Data: customers (about 2,000) ===

declare
    type str_list is table of varchar2(60);
    l_first str_list := str_list('Aoife', 'Ciara', 'Niamh', 'Saoirse', 'Sean', 'Padraig', 'Cian', 'Oisin',
                                 'Emma', 'Jack', 'Liam', 'Sophie', 'James', 'Grace', 'Conor', 'Siobhan',
                                 'Eoin', 'Roisin', 'Daniel', 'Mary', 'Fionn', 'Aisling', 'Darragh', 'Caoimhe');
    l_last  str_list := str_list('Murphy', 'Kelly', 'O''Sullivan', 'Walsh', 'Smith', 'O''Brien', 'Byrne',
                                 'Ryan', 'O''Connor', 'O''Neill', 'Reilly', 'Doyle', 'McCarthy', 'Gallagher',
                                 'Doherty', 'Novak', 'Lynch', 'Murray', 'Quinn', 'Moore', 'Mac Giolla Phadraig');
    l_fn varchar2(60);
    l_ln varchar2(60);
    l_r  number;
begin
    dbms_random.seed(4242);
    for i in 1 .. 2000 loop
        l_fn := l_first(1 + mod(i * 7, l_first.count));
        l_ln := l_last(1 + mod(i * 13, l_last.count));
        l_r  := dbms_random.value;
        insert into customers (region_id, first_name, last_name, email, phone, status, credit_limit,
                               date_of_birth, notes, created_at)
        values (1 + mod(i * 3, 8), l_fn, l_ln,
                lower(replace(replace(l_fn || '.' || l_ln, '''', ''), ' ', '')) || i || '@example.com',
                case when mod(i, 9) = 0 then null
                     else '+353 8' || mod(i, 10) || ' ' || to_char(1000000 + mod(i * 7919, 8999999)) end,
                case when l_r < 0.80 then 'ACTIVE' when l_r < 0.95 then 'DORMANT' else 'CLOSED' end,
                case when mod(i, 25) = 0 then null else round(dbms_random.value(500, 50000), -2) end,
                case when mod(i, 6) = 0 then null else date '1950-01-01' + trunc(dbms_random.value(0, 20000)) end,
                case when mod(i, 10) = 0 then 'Prefers email. Called on ' || to_char(date '2025-01-01' + mod(i, 300), 'DD Mon YYYY') || '.' end,
                timestamp '2022-01-01 09:00:00' + numtodsinterval(dbms_random.value(0, 1700), 'DAY'));
    end loop;
end;
/

-- Customers whose names need Unicode (fadas, other scripts, an apostrophe, a long name).
insert into customers (region_id, first_name, last_name, email, status, credit_limit, notes)
values (3, unistr('Gr\00E1inne'), unistr('\00D3 Se\00E1'), 'grainne.osea@example.com', 'ACTIVE', 5000,
        unistr('Name has fadas: Gr\00E1inne \00D3 Se\00E1.'));
insert into customers (region_id, first_name, last_name, email, status, credit_limit)
values (1, unistr('Se\00E1n'), unistr('Mac Giolla Ph\00E1draig'), 'sean.macgp@example.com', 'ACTIVE', 12000);
insert into customers (region_id, first_name, last_name, email, status, credit_limit)
values (7, unistr('Fran\00E7ois'), unistr('L\00E9v\00EAque'), 'francois.leveque@example.com', 'DORMANT', 3000);
insert into customers (region_id, first_name, last_name, email, status, credit_limit)
values (8, unistr('\5C71\7530'), unistr('\592A\90CE'), 'yamada.taro@example.com', 'ACTIVE', 8000);
insert into customers (region_id, first_name, last_name, email, status, credit_limit)
values (6, unistr('\0394\03B7\03BC\03AE\03C4\03C1\03B7\03C2'), unistr('\03A0\03B1\03C0\03B1\03B4\03CC\03C0\03BF\03C5\03BB\03BF\03C2'),
        'dimitris.papadopoulos@example.com', 'ACTIVE', 4000);
insert into customers (region_id, first_name, last_name, email, status, credit_limit, notes)
values (2, 'Bartholomew-Maximilian', rpad('Featherstonehaugh-', 60, 'Cholmondeley-'), 'long.name@example.com', 'ACTIVE', null,
        rpad('A very long note. ', 3990, 'A very long note. '));

-- Some updates, so AUDIT_LOG (via CUSTOMERS_AUDIT_TRG) has rows.
update customers set status = 'CLOSED', credit_limit = 0 where mod(customer_id, 97) = 0;
update customers set credit_limit = credit_limit * 1.1 where region_id = 3 and mod(customer_id, 11) = 0;

prompt === Data: customer contacts (object and VARRAY columns) ===

declare
    type str_list is table of varchar2(40);
    l_towns    str_list := str_list('Swords', 'Ballincollig', 'Salthill', 'Castletroy', 'Lisburn', 'Camden', 'Montmartre', 'Brooklyn');
    l_counties str_list := str_list('Dublin', 'Cork', 'Galway', 'Limerick', 'Antrim', 'London', 'Paris', 'New York');
    l_country  str_list := str_list('IE', 'IE', 'IE', 'IE', 'GB', 'GB', 'FR', 'US');
    l_r        pls_integer;
begin
    for c in (select customer_id, region_id from customers where mod(customer_id, 10) = 1) loop
        l_r := c.region_id;
        insert into customer_contacts (customer_id, address, phones, is_primary)
        values (c.customer_id,
                address_t(c.customer_id || ' Main Street', l_towns(l_r), l_counties(l_r),
                          case when l_country(l_r) = 'IE' then 'D' || to_char(10 + mod(c.customer_id, 80)) || ' X' || mod(c.customer_id, 999) end,
                          l_country(l_r)),
                case mod(c.customer_id, 3)
                    when 0 then phone_list_t('+353 1 555 0' || mod(c.customer_id, 1000))
                    when 1 then phone_list_t('+353 1 555 0100', '+353 87 555 0199', '+44 20 7946 0000')
                    else null
                end,
                'Y');
    end loop;
end;
/

prompt === Data: orders and order lines (about 10,000 orders) ===

-- The total-amount trigger is switched off for the bulk load and the totals are set in
-- one UPDATE afterwards: otherwise it would run one UPDATE per inserted line.
alter trigger order_lines_total_trg disable;

declare
    type num_list is table of number;
    l_customers num_list;
    l_reps      num_list;
    l_products  num_list;
    l_prices    num_list;
    l_order     number;
    l_status    varchar2(10);
    l_date      date;
    l_r         number;
    l_p         pls_integer;
    l_customer  number;
    l_rep       number;
    l_price     number;
    l_product   number;
    l_shipped   timestamp with time zone;
begin
    dbms_random.seed(777);
    select customer_id bulk collect into l_customers from customers order by customer_id;
    select employee_id bulk collect into l_reps from employees where job_title in ('Sales Representative', 'Account Manager') order by employee_id;
    select product_id, unit_price bulk collect into l_products, l_prices from products order by product_id;

    for i in 1 .. 10000 loop
        l_r := dbms_random.value;
        l_date := trunc(sysdate) - trunc(dbms_random.value(0, 1000)) + dbms_random.value(0.33, 0.75);
        l_status := case when l_r < 0.05 then 'CANCELLED'
                         when l_date > sysdate - 10 then case when l_r < 0.5 then 'NEW' else 'PAID' end
                         when l_r < 0.10 then 'PAID'
                         else 'SHIPPED' end;
        -- Picked before the INSERT: collection methods cannot be used inside SQL (PLS-00425).
        l_customer := l_customers(1 + trunc(dbms_random.value(0, l_customers.count)));
        l_rep := case when mod(i, 12) = 0 then null else l_reps(1 + trunc(dbms_random.value(0, l_reps.count))) end;
        l_shipped := case when l_status = 'SHIPPED'
                          then from_tz(cast(l_date + dbms_random.value(1, 6) as timestamp), 'UTC') at time zone 'Europe/Dublin' end;
        insert into orders (customer_id, employee_id, order_date, status, shipped_at)
        values (l_customer, l_rep, l_date, l_status, l_shipped)
        returning order_id into l_order;

        for ln in 1 .. 1 + trunc(dbms_random.value(0, 5)) loop
            l_p := 1 + trunc(dbms_random.value(0, l_products.count));
            l_product := l_products(l_p);
            l_price := l_prices(l_p);
            insert into order_lines (order_id, line_no, product_id, quantity, unit_price, discount_pct)
            values (l_order, ln, l_product, 1 + trunc(dbms_random.value(0, 10)), l_price,
                    case when dbms_random.value < 0.2 then trunc(dbms_random.value(5, 30)) else 0 end);
        end loop;
    end loop;
end;
/

update orders o
   set o.total_amount = (select nvl(sum(l.quantity * l.unit_price * (1 - nvl(l.discount_pct, 0) / 100)), 0)
                           from order_lines l where l.order_id = o.order_id);

alter trigger order_lines_total_trg enable;

prompt === Data: sales history (250,000 rows) ===

insert /*+ append */ into sales_history (sale_id, sale_date, product_id, region_id, quantity, amount, channel)
select n,
       date '2023-01-01' + mod(ora_hash(n, 4294967295, 1), 1460) + mod(n, 24) / 24,
       p.product_id,
       1 + mod(ora_hash(n, 7, 3), 8),
       1 + mod(ora_hash(n, 19, 4), 20),
       round((1 + mod(ora_hash(n, 19, 4), 20)) * p.unit_price * (0.9 + mod(n, 20) / 100), 2),
       case mod(ora_hash(n, 9, 5), 4) when 0 then 'WEB' when 1 then 'PHONE' when 2 then 'STORE' else 'PARTNER' end
  from (select (a.n - 1) * 500 + b.n as n
          from (select level n from dual connect by level <= 500) a,
               (select level n from dual connect by level <= 500) b) g
  join (select product_id, unit_price, row_number() over (order by product_id) - 1 as rn,
               count(*) over () as cnt
          from products) p
    on p.rn = mod(ora_hash(g.n, 1000003, 2), p.cnt);
commit;

prompt === Data: datatype samples ===

insert into datatype_samples (sample_id, label, c_char, c_varchar2, c_nvarchar2, c_integer, c_decimal, c_number,
       c_float, c_double, c_date, c_timestamp, c_timestamp_tz, c_timestamp_ltz, c_interval_ym, c_interval_ds,
       c_raw, c_clob, c_nclob, c_blob, c_json, c_long_text)
values (1, 'Typical values', 'ABC', 'Plain ASCII text', unistr('Gr\00E1inne'), 42, 1234.5678, 3.14159265358979,
       1.5, 2.718281828459045, date '2026-12-21', timestamp '2026-12-21 14:30:15.123456',
       timestamp '2026-12-21 14:30:15.123456 Europe/Dublin', timestamp '2026-12-21 14:30:15.123456',
       interval '1-6' year to month, interval '2 03:04:05.678' day to second,
       hextoraw('DEADBEEF'), 'A short CLOB.', unistr('A short NCLOB with a fada: \00E9.'), hextoraw('89504E470D0A1A0A'),
       '{"id": 1, "name": "widget", "tags": ["a", "b"], "price": 9.99}', 'Short text.');

insert into datatype_samples (sample_id, label) values (2, 'All NULLs');

insert into datatype_samples (sample_id, label, c_char, c_varchar2, c_integer, c_decimal, c_number, c_float, c_double,
       c_date, c_timestamp, c_timestamp_tz, c_interval_ym, c_interval_ds, c_raw)
values (3, 'Minimums and negatives', 'A', '-', -9999999999, -99999999.9999, -1e-130,
       -binary_float_infinity, -1.7976931348623157e308d,
       date '0001-01-01', timestamp '0001-01-01 00:00:00', timestamp '0001-01-01 00:00:00 +00:00',
       interval '-999-11' year(3) to month, interval '-999 23:59:59.999' day(3) to second(3), hextoraw('00'));

insert into datatype_samples (sample_id, label, c_char, c_varchar2, c_integer, c_decimal, c_number, c_float, c_double,
       c_date, c_timestamp, c_timestamp_tz, c_interval_ym, c_interval_ds, c_raw)
values (4, 'Maximums', 'ZZZZZZZZZZ', rpad('Z', 200, 'Z'), 9999999999, 99999999.9999, 9.99999999999999999999e125,
       binary_float_nan, binary_double_infinity,
       date '9999-12-31', timestamp '9999-12-31 23:59:59.999999', timestamp '9999-12-31 23:59:59.999999 +14:00',
       interval '999-11' year(3) to month, interval '999 23:59:59.999' day(3) to second(3),
       hextoraw('FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF'));

insert into datatype_samples (sample_id, label, c_varchar2, c_nvarchar2, c_clob, c_nclob, c_json)
values (5, 'Unicode',
       unistr('Gr\00E1inne \00D3 Se\00E1, Stra\00DFe, \0394\03B7\03BC\03AE\03C4\03C1\03B7\03C2'),
       unistr('\65E5\672C\8A9E \D55C\AD6D\C5B4 \0627\0644\0639\0631\0628\064A\0629 \D83D\DE00 \D83C\DDEE\D83C\DDEA'),
       unistr('CLOB: caf\00E9, na\00EFve, \20AC100, \2018quotes\2019'),
       unistr('NCLOB: \4E2D\6587 \D83D\DC4D'),
       unistr('{"greeting": "Dia duit", "city": "Baile \00C1tha Cliath"}'));

insert into datatype_samples (sample_id, label, c_char, c_varchar2, c_long_text)
values (6, 'Whitespace and quotes', '  x  ',
       '  leading and trailing spaces  ',
       'Tab:' || chr(9) || 'end. Newline:' || chr(10) || 'second line. CRLF:' || chr(13) || chr(10) ||
       'third line. Quotes: '' and " and `. Looks like SQL: ''; drop table customers; --');

insert into datatype_samples (sample_id, label, c_varchar2, c_long_text)
values (7, 'Long values', rpad('Two hundred characters. ', 200, 'Two hundred characters. '),
       rpad('Four thousand characters. ', 4000, 'Four thousand characters. '));

insert into datatype_samples (sample_id, label, c_integer, c_decimal, c_number, c_float, c_double, c_date, c_interval_ds)
values (8, 'Zeros', 0, 0, 0, 0, -0d, date '1970-01-01', interval '0 00:00:00' day to second);

insert into datatype_samples (sample_id, label, c_timestamp_tz, c_timestamp_ltz, c_varchar2)
values (9, 'Time zones', timestamp '2026-10-25 01:30:00 Europe/Dublin', timestamp '2026-03-29 00:30:00 -05:00',
       'Around the 2026 daylight-saving changes');

insert into datatype_samples (sample_id, label, c_number, c_double, c_float, c_decimal)
values (10, 'Precision', 1/3, 0.1d + 0.2d, 0.1f, 0.0001);

-- Row 7's CLOB and BLOB, about 1 MB each, built here because a literal cannot be that long.
declare
    l_clob clob;
    l_blob blob;
    l_line varchar2(100) := 'This line is repeated to make a large CLOB. ';
begin
    update datatype_samples set c_clob = empty_clob(), c_blob = empty_blob() where sample_id = 7
    returning c_clob, c_blob into l_clob, l_blob;
    for i in 1 .. 23000 loop
        dbms_lob.writeappend(l_clob, length(l_line), l_line);
    end loop;
    for i in 1 .. 4096 loop
        dbms_lob.writeappend(l_blob, 256, utl_raw.copies(hextoraw(to_char(mod(i, 256), 'FM0X')), 256));
    end loop;
end;
/

prompt === Data: documents, wide table, mixed case, scratch ===

declare
    l_body clob;
    l_blob blob;
begin
    for d in 1 .. 12 loop
        insert into documents (title, mime_type, body, content)
        values ('Document ' || d || case when mod(d, 4) = 0 then ' (empty body)' end,
                case mod(d, 3) when 0 then 'application/pdf' when 1 then 'text/plain' else 'text/html' end,
                case when mod(d, 4) = 0 then null else empty_clob() end,
                empty_blob())
        returning body, content into l_body, l_blob;
        if l_body is not null then
            for i in 1 .. d * 200 loop
                dbms_lob.writeappend(l_body, 60, rpad('Document ' || d || ', paragraph ' || i || '.', 59) || chr(10));
            end loop;
        end if;
        dbms_lob.writeappend(l_blob, 8, hextoraw('255044462D312E37'));  -- "%PDF-1.7"
    end loop;
end;
/

declare
    l_sql varchar2(32767);
begin
    for r in 1 .. 500 loop
        l_sql := 'insert into wide_table values (' || r;
        for c in 1 .. 80 loop
            l_sql := l_sql || ', ' ||
                case mod(c, 4)
                    when 0 then to_char(round(r * c / 7, 2))
                    when 1 then '''R' || r || 'C' || c || ''''
                    when 2 then 'date ''2026-01-01'' + ' || mod(r * c, 365)
                    else case when mod(r + c, 7) = 0 then 'null'
                              else '''Row ' || r || ', column ' || c || ' has a somewhat longer value''' end
                end;
        end loop;
        execute immediate l_sql || ')';
    end loop;
end;
/

insert into "Mixed Case Table" ("Id", "Order", "select", "Column With Spaces", plain_column)
values (1, 'first', 'yes', 'has spaces', 'plain');
insert into "Mixed Case Table" ("Id", "Order", "select", "Column With Spaces", plain_column)
values (2, 'second', 'no', null, 'plain');
insert into "Mixed Case Table" ("Id", "Order", "select", "Column With Spaces", plain_column)
values (3, 'third', null, 'more spaces', null);

commit;

prompt === Views ===

create or replace view customer_summary_v as
select c.customer_id,
       c.first_name || ' ' || c.last_name as customer_name,
       r.name as region,
       c.status,
       count(o.order_id) as order_count,
       nvl(sum(case when o.status <> 'CANCELLED' then o.total_amount end), 0) as lifetime_value,
       max(o.order_date) as last_order_date
  from customers c
  join regions r on r.region_id = c.region_id
  left join orders o on o.customer_id = c.customer_id
 group by c.customer_id, c.first_name, c.last_name, r.name, c.status;
comment on table customer_summary_v is 'One row per customer with order totals.';

create or replace view order_details_v as
select o.order_id, o.order_date, o.status,
       c.first_name || ' ' || c.last_name as customer_name,
       e.full_name as sales_rep,
       l.line_no, p.sku, p.name as product_name, l.quantity, l.unit_price, l.discount_pct,
       round(l.quantity * l.unit_price * (1 - l.discount_pct / 100), 2) as line_total
  from orders o
  join customers c on c.customer_id = o.customer_id
  left join employees e on e.employee_id = o.employee_id
  join order_lines l on l.order_id = o.order_id
  join products p on p.product_id = l.product_id;

create or replace view monthly_sales_v as
select trunc(s.sale_date, 'MM') as month_start,
       r.region_code,
       s.channel,
       sum(s.quantity) as quantity,
       sum(s.amount) as amount
  from sales_history s
  join regions r on r.region_id = s.region_id
 group by trunc(s.sale_date, 'MM'), r.region_code, s.channel;

create or replace view employee_hierarchy_v as
select level as depth,
       lpad(' ', (level - 1) * 4) || full_name as org_chart,
       employee_id, manager_id, job_title,
       sys_connect_by_path(full_name, ' / ') as reporting_line
  from employees
 start with manager_id is null
connect by prior employee_id = manager_id
 order siblings by full_name;

create or replace view top_customers_v as
select *
  from (select s.*, row_number() over (order by s.lifetime_value desc, s.customer_id) as rank_no
          from customer_summary_v s
         where s.lifetime_value > 0)
 where rank_no <= 50;

-- Left invalid on purpose: the table under it is dropped straight after.
create table temp_for_broken_v (id number, name varchar2(20));
create or replace view broken_v as select id, name from temp_for_broken_v;
drop table temp_for_broken_v purge;

prompt === Standalone procedures and functions ===

create or replace function format_eircode(p_eircode in varchar2) return varchar2
deterministic
is
    l_clean varchar2(20) := upper(replace(p_eircode, ' '));
begin
    if l_clean is null or length(l_clean) <> 7 then
        return p_eircode;
    end if;
    return substr(l_clean, 1, 3) || ' ' || substr(l_clean, 4);
end format_eircode;
/

create or replace function get_customer_total(p_customer_id in number) return number
is
    l_total number;
begin
    select nvl(sum(total_amount), 0)
      into l_total
      from orders
     where customer_id = p_customer_id
       and status <> 'CANCELLED';
    return l_total;
end get_customer_total;
/

create or replace procedure archive_old_orders(
    p_before    in  date,
    p_dry_run   in  boolean default true,
    p_count     out number)
is
begin
    select count(*) into p_count from orders where order_date < p_before and status = 'CANCELLED';
    if not p_dry_run then
        delete from order_lines where order_id in (select order_id from orders where order_date < p_before and status = 'CANCELLED');
        delete from orders where order_date < p_before and status = 'CANCELLED';
    end if;
    dbms_output.put_line(case when p_dry_run then 'Would archive ' else 'Archived ' end || p_count || ' cancelled orders.');
end archive_old_orders;
/

-- Compiles with errors on purpose (no such column), so the tree shows an invalid procedure.
create or replace procedure broken_proc is
    l_value number;
begin
    select no_such_column into l_value from customers where rownum = 1;
end broken_proc;
/

prompt === Packages ===

create or replace package customer_api as
    -- Customer operations. The spec carries a constant, an exception, a record type and
    -- overloads, so the package viewer has something in each section.
    c_default_credit constant number := 1000;
    e_customer_closed exception;
    pragma exception_init(e_customer_closed, -20100);

    type customer_rec is record (
        customer_id  customers.customer_id%type,
        full_name    varchar2(121),
        status       customers.status%type
    );

    function get_name(p_customer_id in number) return varchar2;
    function get_customer(p_customer_id in number) return customer_rec;

    function create_customer(
        p_first_name in varchar2,
        p_last_name  in varchar2,
        p_email      in varchar2,
        p_region_id  in number default 1) return number;

    procedure set_status(p_customer_id in number, p_status in varchar2);
    procedure set_status(p_email in varchar2, p_status in varchar2);

    procedure list_by_region(p_region_code in varchar2, p_rows out sys_refcursor);
end customer_api;
/

create or replace package body customer_api as

    function get_name(p_customer_id in number) return varchar2 is
        l_name varchar2(121);
    begin
        select first_name || ' ' || last_name into l_name from customers where customer_id = p_customer_id;
        return l_name;
    exception
        when no_data_found then
            return null;
    end get_name;

    function get_customer(p_customer_id in number) return customer_rec is
        l_rec customer_rec;
    begin
        select customer_id, first_name || ' ' || last_name, status
          into l_rec
          from customers
         where customer_id = p_customer_id;
        return l_rec;
    end get_customer;

    function create_customer(
        p_first_name in varchar2,
        p_last_name  in varchar2,
        p_email      in varchar2,
        p_region_id  in number default 1) return number
    is
        l_id number;
    begin
        insert into customers (region_id, first_name, last_name, email, credit_limit)
        values (p_region_id, p_first_name, p_last_name, p_email, c_default_credit)
        returning customer_id into l_id;
        return l_id;
    end create_customer;

    procedure set_status(p_customer_id in number, p_status in varchar2) is
        l_current customers.status%type;
    begin
        select status into l_current from customers where customer_id = p_customer_id for update;
        if l_current = 'CLOSED' and p_status <> 'CLOSED' then
            raise_application_error(-20100, 'Customer ' || p_customer_id || ' is closed and cannot be reopened.');
        end if;
        update customers set status = p_status where customer_id = p_customer_id;
    end set_status;

    procedure set_status(p_email in varchar2, p_status in varchar2) is
        l_id number;
    begin
        select customer_id into l_id from customers where lower(email) = lower(p_email);
        set_status(l_id, p_status);
    end set_status;

    procedure list_by_region(p_region_code in varchar2, p_rows out sys_refcursor) is
    begin
        open p_rows for
            select c.customer_id, c.first_name, c.last_name, c.email, c.status
              from customers c
              join regions r on r.region_id = c.region_id
             where r.region_code = upper(p_region_code)
             order by c.last_name, c.first_name;
    end list_by_region;

end customer_api;
/

create or replace package order_api as
    function place_order(p_customer_id in number, p_employee_id in number default null) return number;
    procedure add_line(p_order_id in number, p_product_id in number, p_quantity in number, p_discount_pct in number default 0);
    procedure ship(p_order_id in number);
    procedure cancel(p_order_id in number, p_reason in varchar2 default null);
    function line_totals(p_order_id in number) return money_list_t;
end order_api;
/

create or replace package body order_api as

    procedure require_status(p_order_id in number, p_allowed in varchar2) is
        l_status orders.status%type;
    begin
        select status into l_status from orders where order_id = p_order_id for update;
        if instr(',' || p_allowed || ',', ',' || l_status || ',') = 0 then
            raise_application_error(-20200, 'Order ' || p_order_id || ' is ' || l_status || '; expected one of ' || p_allowed || '.');
        end if;
    end require_status;

    function place_order(p_customer_id in number, p_employee_id in number default null) return number is
        l_id number;
    begin
        insert into orders (customer_id, employee_id, order_date, status)
        values (p_customer_id, p_employee_id, sysdate, 'NEW')
        returning order_id into l_id;
        return l_id;
    end place_order;

    procedure add_line(p_order_id in number, p_product_id in number, p_quantity in number, p_discount_pct in number default 0) is
        l_price  products.unit_price%type;
        l_line   number;
    begin
        require_status(p_order_id, 'NEW');
        select unit_price into l_price from products where product_id = p_product_id and discontinued = 'N';
        select nvl(max(line_no), 0) + 1 into l_line from order_lines where order_id = p_order_id;
        insert into order_lines (order_id, line_no, product_id, quantity, unit_price, discount_pct)
        values (p_order_id, l_line, p_product_id, p_quantity, l_price, p_discount_pct);
    exception
        when no_data_found then
            raise_application_error(-20201, 'Product ' || p_product_id || ' does not exist or is discontinued.');
    end add_line;

    procedure ship(p_order_id in number) is
    begin
        require_status(p_order_id, 'PAID');
        update orders set status = 'SHIPPED' where order_id = p_order_id;
    end ship;

    procedure cancel(p_order_id in number, p_reason in varchar2 default null) is
    begin
        require_status(p_order_id, 'NEW,PAID');
        update orders set status = 'CANCELLED' where order_id = p_order_id;
        dbms_output.put_line('Cancelled order ' || p_order_id || case when p_reason is not null then ': ' || p_reason end);
    end cancel;

    function line_totals(p_order_id in number) return money_list_t is
        l_totals money_list_t;
    begin
        select round(quantity * unit_price * (1 - discount_pct / 100), 2)
          bulk collect into l_totals
          from order_lines
         where order_id = p_order_id
         order by line_no;
        return l_totals;
    end line_totals;

end order_api;
/

create or replace package reporting as
    -- Pipelined: select * from table(reporting.monthly_sales(2025));
    function monthly_sales(p_year in number) return monthly_sale_tab pipelined;
    function region_share(p_region_code in varchar2, p_year in number) return number;
end reporting;
/

create or replace package body reporting as

    function monthly_sales(p_year in number) return monthly_sale_tab pipelined is
    begin
        for r in (select trunc(s.sale_date, 'MM') as month_start, g.region_code,
                         sum(s.quantity) as quantity, sum(s.amount) as amount
                    from sales_history s
                    join regions g on g.region_id = s.region_id
                   where s.sale_date >= to_date(p_year || '-01-01', 'YYYY-MM-DD')
                     and s.sale_date <  to_date((p_year + 1) || '-01-01', 'YYYY-MM-DD')
                   group by trunc(s.sale_date, 'MM'), g.region_code
                   order by 1, 2)
        loop
            pipe row (monthly_sale_t(r.month_start, r.region_code, r.quantity, r.amount));
        end loop;
        return;
    end monthly_sales;

    function region_share(p_region_code in varchar2, p_year in number) return number is
        l_region number;
        l_all    number;
    begin
        select sum(case when g.region_code = upper(p_region_code) then s.amount end), sum(s.amount)
          into l_region, l_all
          from sales_history s
          join regions g on g.region_id = s.region_id
         where extract(year from s.sale_date) = p_year;
        return round(100 * l_region / nullif(l_all, 0), 2);
    end region_share;

end reporting;
/

create or replace package test_tools as
    -- Helpers for trying the app's Stop button, error display and DBMS_OUTPUT.
    --   exec test_tools.sleep_for(60);                   -- waits, using no CPU
    --   exec test_tools.burn_cpu(30);                    -- busy loop
    --   select test_tools.slow_value(level) from dual connect by level <= 600;   -- about 0.1 s a row
    --   exec test_tools.raise_error(1);                  -- 1..5: different errors
    --   exec test_tools.print_lines(200);                -- DBMS_OUTPUT
    procedure sleep_for(p_seconds in number);
    procedure burn_cpu(p_seconds in number);
    function slow_value(p_value in number, p_delay in number default 0.1) return number;
    procedure raise_error(p_kind in pls_integer default 1);
    procedure print_lines(p_count in pls_integer default 20);
end test_tools;
/

create or replace package body test_tools as

    procedure sleep_for(p_seconds in number) is
    begin
        dbms_output.put_line('Sleeping for ' || p_seconds || ' s from ' || to_char(systimestamp, 'HH24:MI:SS.FF3'));
        dbms_session.sleep(p_seconds);
        dbms_output.put_line('Woke at ' || to_char(systimestamp, 'HH24:MI:SS.FF3'));
    end sleep_for;

    procedure burn_cpu(p_seconds in number) is
        l_end   timestamp := systimestamp + numtodsinterval(p_seconds, 'SECOND');
        l_count pls_integer := 0;
        l_x     number := 0;
    begin
        while systimestamp < l_end loop
            for i in 1 .. 10000 loop
                l_x := mod(l_x + i * 7, 1000003);
            end loop;
            l_count := l_count + 1;
        end loop;
        dbms_output.put_line('Ran ' || l_count || ' rounds.');
    end burn_cpu;

    function slow_value(p_value in number, p_delay in number default 0.1) return number is
    begin
        dbms_session.sleep(p_delay);
        return p_value;
    end slow_value;

    procedure level_three(p_kind in pls_integer) is
        l_n number;
        l_s varchar2(3);
    begin
        case p_kind
            when 1 then raise_application_error(-20001, 'A user-defined error from TEST_TOOLS.');
            when 2 then l_n := 1 / 0;
            when 3 then select customer_id into l_n from customers where customer_id = -1;
            when 4 then l_s := 'too long';
            else select customer_id into l_n from customers;
        end case;
    end level_three;

    procedure level_two(p_kind in pls_integer) is
    begin
        level_three(p_kind);
    end level_two;

    procedure raise_error(p_kind in pls_integer default 1) is
    begin
        -- Two levels down, so the error carries a PL/SQL call stack.
        level_two(p_kind);
    end raise_error;

    procedure print_lines(p_count in pls_integer default 20) is
    begin
        for i in 1 .. p_count loop
            dbms_output.put_line('Line ' || i || ' of ' || p_count || case when mod(i, 10) = 0 then unistr(' \2014 milestone \2713') end);
        end loop;
    end print_lines;

end test_tools;
/

-- The spec compiles, the body does not (a missing semicolon and an unknown name), so the
-- tree shows a valid spec with an invalid body.
create or replace package broken_pkg as
    procedure do_something;
end broken_pkg;
/

create or replace package body broken_pkg as
    procedure do_something is
    begin
        dbms_output.put_line('never runs')
        undeclared_procedure;
    end do_something;
end broken_pkg;
/

prompt === Statistics ===

-- Optional. On the test server the body of SYS.DBMS_STATS is missing (ORA-04067), so this only
-- reports that and carries on: the data is complete without statistics, Explain just
-- estimates from dynamic sampling instead.
begin
    dbms_stats.gather_schema_stats(ownname => user, cascade => true);
exception
    when others then
        dbms_output.put_line('Statistics not gathered: ' || sqlerrm);
end;
/

prompt === Summary ===

set feedback off
column object_type format a20
column status format a10
select object_type, status, count(*) as objects
  from user_objects
 where object_type in ('TABLE', 'VIEW', 'INDEX', 'SEQUENCE', 'PACKAGE', 'PACKAGE BODY', 'PROCEDURE',
                       'FUNCTION', 'TRIGGER', 'TYPE', 'TYPE BODY')
 group by object_type, status
 order by object_type, status;

column table_name format a25
-- Counted, not read from NUM_ROWS: that is empty when statistics could not be gathered.
select 'REGIONS' as table_name, count(*) as row_count from regions union all
select 'COUNTRY_CODES', count(*) from country_codes union all
select 'EMPLOYEES', count(*) from employees union all
select 'CUSTOMERS', count(*) from customers union all
select 'CUSTOMER_CONTACTS', count(*) from customer_contacts union all
select 'PRODUCTS', count(*) from products union all
select 'ORDERS', count(*) from orders union all
select 'ORDER_LINES', count(*) from order_lines union all
select 'SALES_HISTORY', count(*) from sales_history union all
select 'DATATYPE_SAMPLES', count(*) from datatype_samples union all
select 'WIDE_TABLE', count(*) from wide_table union all
select 'DOCUMENTS', count(*) from documents union all
select 'AUDIT_LOG', count(*) from audit_log union all
select 'Mixed Case Table', count(*) from "Mixed Case Table" union all
select 'EMPTY_TABLE', count(*) from empty_table;

prompt Expected INVALID: BROKEN_V (view), BROKEN_PROC (procedure), BROKEN_PKG (package body).
prompt Done.
