-- Everything the management platform keeps permanently. The API server runs
-- migrations in order at start, each in one transaction, and records them in
-- schema_migrations. Never edit a migration that has been released; add another.
-- Needs PostgreSQL 15 or later.

-- ---------------------------------------------------------------- access rights

CREATE TABLE roles (
    id          smallint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name        text NOT NULL UNIQUE CHECK (name ~ '^[a-z][a-z0-9_-]{1,31}$'),
    description text NOT NULL DEFAULT ''
);

CREATE TABLE permissions (
    name        text PRIMARY KEY,
    description text NOT NULL
);

CREATE TABLE role_permissions (
    role_id    smallint NOT NULL REFERENCES roles ON DELETE CASCADE,
    permission text     NOT NULL REFERENCES permissions ON DELETE CASCADE,
    PRIMARY KEY (role_id, permission)
);

CREATE TABLE users (
    id              bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    email           text NOT NULL CHECK (length(email) <= 254 AND email LIKE '_%@_%'),
    display_name    text NOT NULL CHECK (length(display_name) BETWEEN 1 AND 100),
    password_hash   text NOT NULL CHECK (password_hash LIKE '$argon2id$%'),
    role_id         smallint NOT NULL REFERENCES roles,
    enabled         boolean NOT NULL DEFAULT true,
    -- Raised to end all sessions, for example after a password change.
    session_epoch   integer NOT NULL DEFAULT 0,
    preferences     jsonb NOT NULL DEFAULT '{}' CHECK (jsonb_typeof(preferences) = 'object'),
    created_at      timestamptz NOT NULL DEFAULT now(),
    last_login_at   timestamptz
);
CREATE UNIQUE INDEX users_email_key ON users (lower(email));

-- Only hashes of tokens and keys are stored: a leaked database opens no door.
CREATE TABLE password_resets (
    token_hash bytea PRIMARY KEY CHECK (length(token_hash) = 32),
    user_id    bigint NOT NULL REFERENCES users ON DELETE CASCADE,
    expires_at timestamptz NOT NULL,
    used_at    timestamptz
);

CREATE TABLE api_keys (
    id           bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    user_id      bigint NOT NULL REFERENCES users ON DELETE CASCADE,
    name         text NOT NULL CHECK (length(name) BETWEEN 1 AND 100),
    prefix       text NOT NULL,  -- Shown in lists, so that a key can be recognised.
    key_hash     bytea NOT NULL UNIQUE CHECK (length(key_hash) = 32),
    -- Never more than the permissions of the user, which are checked as well.
    permissions  text[] NOT NULL,
    created_at   timestamptz NOT NULL DEFAULT now(),
    expires_at   timestamptz,
    last_used_at timestamptz,
    revoked_at   timestamptz
);
CREATE INDEX api_keys_user ON api_keys (user_id);

-- --------------------------------------------------------------- infrastructure

CREATE TABLE origin_servers (
    id                 bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name               text NOT NULL UNIQUE CHECK (name ~ '^[A-Za-z0-9._-]{1,64}$'),
    host               text NOT NULL CHECK (host ~ '^[A-Za-z0-9._:-]{1,253}$'),
    port               integer NOT NULL CHECK (port BETWEEN 1 AND 65535),
    -- Edges use the enabled origin with the lowest number and fall back to the next.
    priority           integer NOT NULL DEFAULT 100 CHECK (priority BETWEEN 0 AND 1000),
    enabled            boolean NOT NULL DEFAULT true,
    connect_timeout_ms integer NOT NULL DEFAULT 3000 CHECK (connect_timeout_ms BETWEEN 1 AND 3600000),
    read_timeout_ms    integer NOT NULL DEFAULT 15000 CHECK (read_timeout_ms BETWEEN 1 AND 3600000),
    stale_if_error_ms  integer NOT NULL DEFAULT 3600000 CHECK (stale_if_error_ms BETWEEN 1 AND 3600000),
    created_at         timestamptz NOT NULL DEFAULT now(),
    updated_at         timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE edge_nodes (
    id             bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name           text NOT NULL UNIQUE CHECK (name ~ '^[A-Za-z0-9._-]{1,64}$'),
    host           text NOT NULL CHECK (host ~ '^[A-Za-z0-9._:-]{1,253}$'),
    port           integer NOT NULL CHECK (port BETWEEN 1 AND 65535),
    region         text NOT NULL DEFAULT '' CHECK (length(region) <= 64),
    weight         integer NOT NULL DEFAULT 1 CHECK (weight BETWEEN 1 AND 100),
    -- What the administrator wants. Whether it is online is measured, not stored.
    desired_state  text NOT NULL DEFAULT 'enabled'
                   CHECK (desired_state IN ('enabled', 'disabled', 'maintenance')),
    created_at     timestamptz NOT NULL DEFAULT now(),
    updated_at     timestamptz NOT NULL DEFAULT now(),
    UNIQUE (host, port)
);

-- ---------------------------------------------------------------- configuration

-- Every change adds a row; the newest is in force. Earlier ones allow going back.
CREATE TABLE cdn_configurations (
    version     bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    -- Domains, routing algorithm, health check, compression, headers, methods,
    -- cache sizes. Validated by the API server against docs/platform/openapi.yaml.
    settings    jsonb NOT NULL CHECK (jsonb_typeof(settings) = 'object'),
    comment     text NOT NULL DEFAULT '',
    created_by  bigint REFERENCES users ON DELETE SET NULL,
    created_at  timestamptz NOT NULL DEFAULT now()
);

-- The matching policy with the lowest position decides.
CREATE TABLE cache_policies (
    id                  bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    name                text NOT NULL UNIQUE CHECK (length(name) BETWEEN 1 AND 100),
    position            integer NOT NULL,
    path_prefix         text NOT NULL CHECK (path_prefix LIKE '/%' AND length(path_prefix) <= 1024),
    -- Overrides what the origin says, except no-store and private. Null: follow it.
    edge_ttl_seconds    integer CHECK (edge_ttl_seconds BETWEEN 0 AND 31536000),
    browser_ttl_seconds integer CHECK (browser_ttl_seconds BETWEEN 0 AND 31536000),
    bypass              boolean NOT NULL DEFAULT false,
    enabled             boolean NOT NULL DEFAULT true,
    -- Deferrable, so that two policies can swap places in one transaction.
    CONSTRAINT cache_policies_position_key UNIQUE (position) DEFERRABLE INITIALLY DEFERRED
);

-- A purge is remembered until every edge has carried it out, also an edge that
-- was down at the time and still has the old files on its disk.
CREATE TABLE purge_orders (
    id           bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    kind         text NOT NULL CHECK (kind IN ('url', 'path', 'all')),
    target       text CHECK (length(target) <= 4096),
    requested_by bigint REFERENCES users ON DELETE SET NULL,
    created_at   timestamptz NOT NULL DEFAULT now(),
    CHECK ((kind = 'all') = (target IS NULL))
);

CREATE TABLE purge_deliveries (
    order_id     bigint NOT NULL REFERENCES purge_orders ON DELETE CASCADE,
    edge_id      bigint NOT NULL REFERENCES edge_nodes ON DELETE CASCADE,
    delivered_at timestamptz,
    last_error   text,
    PRIMARY KEY (order_id, edge_id)
);
CREATE INDEX purge_deliveries_open ON purge_deliveries (edge_id, order_id)
    WHERE delivered_at IS NULL;

-- ---------------------------------------------------------------------- metrics

-- What happened on one node during one interval, computed from the counters it
-- reports. Nodes are identified by name, so history survives their removal.
-- Totals for the CDN come from the rows of the router; adding the edges to them
-- would count every request twice.
CREATE TABLE traffic_metrics (
    resolution_s    integer NOT NULL CHECK (resolution_s IN (10, 60, 3600)),
    node_name       text NOT NULL,
    bucket_start    timestamptz NOT NULL,
    node_role       text NOT NULL CHECK (node_role IN ('origin', 'edge', 'router')),
    requests        bigint NOT NULL CHECK (requests >= 0),
    -- 1xx to 5xx.
    by_status_class bigint[] NOT NULL CHECK (cardinality(by_status_class) = 5),
    latency_sum_s   double precision NOT NULL,
    -- One count per bound of monitoring::ServerStats and one for everything slower.
    -- Percentiles of a longer period come from added histograms: percentiles
    -- themselves cannot be averaged.
    latency_buckets bigint[] NOT NULL,
    cache_hits        bigint NOT NULL DEFAULT 0,
    cache_misses      bigint NOT NULL DEFAULT 0,
    cache_revalidated bigint NOT NULL DEFAULT 0,
    cache_stale       bigint NOT NULL DEFAULT 0,
    cache_bypassed    bigint NOT NULL DEFAULT 0,
    origin_requests   bigint NOT NULL DEFAULT 0,
    origin_failures   bigint NOT NULL DEFAULT 0,
    cpu_percent     real,    -- Average; null if the node cannot measure it.
    memory_bytes    bigint,  -- Highest value.
    PRIMARY KEY (resolution_s, node_name, bucket_start)
);
CREATE INDEX traffic_metrics_time ON traffic_metrics (resolution_s, bucket_start);

CREATE TABLE bandwidth_metrics (
    resolution_s      integer NOT NULL CHECK (resolution_s IN (10, 60, 3600)),
    node_name         text NOT NULL,
    bucket_start      timestamptz NOT NULL,
    node_role         text NOT NULL CHECK (node_role IN ('origin', 'edge', 'router')),
    sent_bytes        bigint NOT NULL CHECK (sent_bytes >= 0),
    PRIMARY KEY (resolution_s, node_name, bucket_start)
);
CREATE INDEX bandwidth_metrics_time ON bandwidth_metrics (resolution_s, bucket_start);

-- Adds histograms up position by position: sum_arrays(latency_buckets).
CREATE FUNCTION add_arrays(a bigint[], b bigint[]) RETURNS bigint[]
LANGUAGE sql IMMUTABLE STRICT PARALLEL SAFE AS $$
    SELECT array_agg(coalesce(x, 0) + coalesce(y, 0) ORDER BY i)
    FROM unnest(a, b) WITH ORDINALITY AS pairs(x, y, i)
$$;
CREATE AGGREGATE sum_arrays(bigint[]) (SFUNC = add_arrays, STYPE = bigint[]);

CREATE TABLE node_events (
    id         bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    at         timestamptz NOT NULL DEFAULT now(),
    node_name  text NOT NULL,
    kind       text NOT NULL CHECK (kind IN ('online', 'offline', 'degraded', 'maintenance',
                                             'config_applied', 'config_rejected')),
    detail     text NOT NULL DEFAULT ''
);
CREATE INDEX node_events_time ON node_events (at DESC);

-- ------------------------------------------------------------------------- logs

-- One partition per day: old days are dropped whole, which is instant, instead of
-- deleting millions of rows. Create them with create_log_partitions().
CREATE TABLE access_logs (
    at           timestamptz NOT NULL,
    node_name    text NOT NULL,
    -- Number of the entry on its node since start_id, the random name of one run.
    start_id     bigint NOT NULL,
    seq          bigint NOT NULL,
    node_role    text NOT NULL CHECK (node_role IN ('origin', 'edge', 'router')),
    client       inet,
    method       text NOT NULL,
    url          text NOT NULL,
    status       smallint NOT NULL,
    sent_bytes   bigint NOT NULL,
    duration_ms  real NOT NULL,
    cache_result text,
    PRIMARY KEY (at, node_name, start_id, seq)
) PARTITION BY RANGE (at);
CREATE INDEX access_logs_status ON access_logs (status, at DESC);

CREATE TABLE error_logs (
    at        timestamptz NOT NULL,
    node_name text NOT NULL,
    start_id  bigint NOT NULL,
    seq       bigint NOT NULL,
    level     text NOT NULL CHECK (level IN ('info', 'warning', 'error', 'critical')),
    -- 'origin' for failed fetches, 'cache', 'edge' for failed edges, 'server' otherwise.
    category  text NOT NULL CHECK (category IN ('origin', 'cache', 'edge', 'server')),
    message   text NOT NULL,
    PRIMARY KEY (at, node_name, start_id, seq)
) PARTITION BY RANGE (at);
CREATE INDEX error_logs_category ON error_logs (category, at DESC);

-- Creates the partitions from yesterday to `days_ahead` days from now (UTC) and
-- drops those older than `keep_days`. The API server calls it at start and hourly.
CREATE FUNCTION create_log_partitions(days_ahead integer, keep_days integer) RETURNS void
LANGUAGE plpgsql AS $$
DECLARE
    today     date := (now() AT TIME ZONE 'UTC')::date;
    parent    text;
    day       date;
    partition text;
BEGIN
    IF days_ahead < 1 OR keep_days < 1 THEN
        RAISE EXCEPTION 'days_ahead and keep_days must be at least 1';
    END IF;
    FOREACH parent IN ARRAY ARRAY['access_logs', 'error_logs'] LOOP
        FOR offset_days IN -1..days_ahead LOOP
            day := today + offset_days;
            EXECUTE format('CREATE TABLE IF NOT EXISTS %I PARTITION OF %I FOR VALUES FROM (%L) TO (%L)',
                           parent || to_char(day, '_YYYYMMDD'), parent,
                           day::text || ' 00:00+00', (day + 1)::text || ' 00:00+00');
        END LOOP;
        FOR partition IN
            SELECT c.relname FROM pg_inherits i JOIN pg_class c ON c.oid = i.inhrelid
            WHERE i.inhparent = parent::regclass
        LOOP
            IF to_date(right(partition, 8), 'YYYYMMDD') < today - keep_days THEN
                EXECUTE format('DROP TABLE %I', partition);
            END IF;
        END LOOP;
    END LOOP;
END $$;

-- ----------------------------------------------------------------------- audit

CREATE TABLE audit_logs (
    id          bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    at          timestamptz NOT NULL DEFAULT now(),
    -- No foreign key: the record must outlive the user, unchanged.
    user_id     bigint,
    user_email  text NOT NULL,
    api_key_id  bigint,
    client      inet,
    action      text NOT NULL,  -- For example "edge.update".
    target      text NOT NULL DEFAULT '',
    succeeded   boolean NOT NULL,
    -- Old and new values, never secrets.
    detail      jsonb NOT NULL DEFAULT '{}'
);
CREATE INDEX audit_logs_time ON audit_logs (at DESC);

CREATE FUNCTION refuse_change() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
    RAISE EXCEPTION '% cannot be changed', TG_TABLE_NAME;
END $$;
CREATE TRIGGER audit_logs_append_only BEFORE UPDATE OR DELETE OR TRUNCATE ON audit_logs
    FOR EACH STATEMENT EXECUTE FUNCTION refuse_change();

-- ---------------------------------------------------------------- initial data

INSERT INTO permissions (name, description) VALUES
    ('metrics.read',  'See the dashboard and analytics'),
    ('nodes.read',    'See edges, origins and routing'),
    ('nodes.write',   'Add, change and remove edges and origins'),
    ('cache.read',    'See cache contents and settings'),
    ('cache.purge',   'Remove files from the cache'),
    ('config.read',   'See the CDN configuration'),
    ('config.write',  'Change the CDN, cache and routing configuration'),
    ('logs.read',     'Read logs, which contain visitor addresses'),
    ('users.manage',  'Manage users and their roles'),
    ('audit.read',    'Read the audit log');

INSERT INTO roles (name, description) VALUES
    ('admin',    'Everything'),
    ('operator', 'Runs the CDN, but does not manage users'),
    ('viewer',   'Sees the dashboard and settings, but changes nothing');

INSERT INTO role_permissions (role_id, permission)
SELECT r.id, p.name FROM roles r CROSS JOIN permissions p
WHERE r.name = 'admin'
   OR (r.name = 'operator' AND p.name NOT IN ('users.manage', 'audit.read'))
   OR (r.name = 'viewer' AND p.name IN ('metrics.read', 'nodes.read', 'cache.read', 'config.read'));
