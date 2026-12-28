-- Checks the rules of the schema on an empty database; changes nothing.
-- Run it with scripts\database-test.ps1.
\set ON_ERROR_STOP on
SET client_min_messages = warning;
BEGIN;

CREATE FUNCTION pg_temp.must_fail(statement text, reason text) RETURNS void LANGUAGE plpgsql AS $$
BEGIN
    BEGIN
        EXECUTE statement;
        SET CONSTRAINTS ALL IMMEDIATE;
    EXCEPTION WHEN OTHERS THEN
        IF SQLERRM NOT LIKE '%' || reason || '%' THEN
            RAISE EXCEPTION 'expected "%", got "%": %', reason, SQLERRM, statement;
        END IF;
        RETURN;
    END;
    RAISE EXCEPTION 'was accepted: %', statement;
END $$;
CREATE FUNCTION pg_temp.must_be(what text, actual anyelement, expected anyelement) RETURNS void
LANGUAGE plpgsql AS $$
BEGIN
    IF actual IS DISTINCT FROM expected THEN
        RAISE EXCEPTION '%: expected %, got %', what, expected, actual;
    END IF;
END $$;

SELECT pg_temp.must_be('permissions of ' || r.name, count(*), expected)
FROM (VALUES ('admin', 10::bigint), ('operator', 8), ('viewer', 4)) AS v(role, expected)
JOIN roles r ON r.name = v.role JOIN role_permissions rp ON rp.role_id = r.id
GROUP BY r.name, expected;

INSERT INTO users (email, display_name, password_hash, role_id)
VALUES ('Ann@example.com', 'Ann', '$argon2id$test', (SELECT id FROM roles WHERE name = 'admin'));
SELECT pg_temp.must_fail($$INSERT INTO users (email, display_name, password_hash, role_id)
    VALUES ('ann@EXAMPLE.com', 'x', '$argon2id$x', 1)$$, 'users_email_key');
SELECT pg_temp.must_fail($$INSERT INTO users (email, display_name, password_hash, role_id)
    VALUES ('b@example.com', 'x', 'plain text', 1)$$, 'password_hash');

INSERT INTO edge_nodes (name, host, port) VALUES ('edge-1', 'edge1', 8081), ('edge-2', 'edge2', 8082);
SELECT pg_temp.must_fail($$INSERT INTO edge_nodes (name, host, port) VALUES ('bad name', 'h', 1)$$, 'name');
SELECT pg_temp.must_fail($$INSERT INTO edge_nodes (name, host, port) VALUES ('c', 'h', 70000)$$, 'port');
SELECT pg_temp.must_fail($$UPDATE edge_nodes SET weight = 0$$, 'weight');

SELECT pg_temp.must_fail($$INSERT INTO purge_orders (kind) VALUES ('url')$$, 'check constraint');
SELECT pg_temp.must_fail($$INSERT INTO purge_orders (kind, target) VALUES ('all', '/')$$, 'check constraint');
INSERT INTO purge_orders (kind, target) VALUES ('path', '/images/');
INSERT INTO purge_deliveries (order_id, edge_id) SELECT p.id, e.id FROM purge_orders p, edge_nodes e;
UPDATE purge_deliveries SET delivered_at = now()
WHERE edge_id = (SELECT id FROM edge_nodes WHERE name = 'edge-1');
SELECT pg_temp.must_be('open purges', count(*), 1::bigint) FROM purge_deliveries WHERE delivered_at IS NULL;

INSERT INTO cache_policies (name, position, path_prefix) VALUES ('a', 1, '/a'), ('b', 2, '/b');
UPDATE cache_policies SET position = 3 - position;  -- Swaps both.
SET CONSTRAINTS ALL IMMEDIATE;
SELECT pg_temp.must_be('first policy', name, 'b') FROM cache_policies WHERE position = 1;
SELECT pg_temp.must_fail($$UPDATE cache_policies SET position = 1$$, 'position');

SELECT pg_temp.must_be('sum of arrays', sum_arrays(a), '{5,7,9}'::bigint[])
FROM (VALUES ('{1,2,3}'::bigint[]), (NULL), ('{4,5,6}')) AS v(a);

SELECT create_log_partitions(2, 7);
SELECT create_log_partitions(2, 7);  -- Again, as every hour.
SELECT pg_temp.must_be('partitions', count(*), 8::bigint) FROM pg_inherits i
WHERE i.inhparent IN ('access_logs'::regclass, 'error_logs'::regclass);
INSERT INTO access_logs (at, node_name, start_id, seq, node_role, method, url, status, sent_bytes, duration_ms)
VALUES (now(), 'edge-1', 1, 1, 'edge', 'GET', '/', 200, 10, 0.5);
-- The same batch delivered twice is stored once.
INSERT INTO access_logs (at, node_name, start_id, seq, node_role, method, url, status, sent_bytes, duration_ms)
VALUES (now(), 'edge-1', 1, 1, 'edge', 'GET', '/', 200, 10, 0.5) ON CONFLICT DO NOTHING;
SELECT pg_temp.must_be('log entries', count(*), 1::bigint) FROM access_logs;
CREATE TABLE access_logs_20200101 PARTITION OF access_logs FOR VALUES FROM ('2020-01-01 00:00+00') TO ('2020-01-02 00:00+00');
SELECT create_log_partitions(2, 7);
SELECT pg_temp.must_be('old partition', to_regclass('access_logs_20200101')::text, NULL::text);

INSERT INTO audit_logs (user_email, action, succeeded) VALUES ('ann@example.com', 'edge.create', true);
SELECT pg_temp.must_fail('DELETE FROM audit_logs', 'cannot be changed');
SELECT pg_temp.must_fail($$UPDATE audit_logs SET action = 'x'$$, 'cannot be changed');
DELETE FROM users;
SELECT pg_temp.must_be('audit records', count(*), 1::bigint) FROM audit_logs;

ROLLBACK;
\echo All schema checks passed.
