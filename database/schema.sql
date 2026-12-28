-- Written by scripts\database-test.ps1. For reading only; change database\migrations.
--
-- PostgreSQL database dump
--


-- Dumped from database version 18.7
-- Dumped by pg_dump version 18.7

SET statement_timeout = 0;
SET lock_timeout = 0;
SET idle_in_transaction_session_timeout = 0;
SET transaction_timeout = 0;
SET client_encoding = 'UTF8';
SET standard_conforming_strings = on;
SELECT pg_catalog.set_config('search_path', '', false);
SET check_function_bodies = false;
SET xmloption = content;
SET client_min_messages = warning;
SET row_security = off;

--
-- Name: add_arrays(bigint[], bigint[]); Type: FUNCTION; Schema: public; Owner: -
--

CREATE FUNCTION public.add_arrays(a bigint[], b bigint[]) RETURNS bigint[]
    LANGUAGE sql IMMUTABLE STRICT PARALLEL SAFE
    AS $$
    SELECT array_agg(coalesce(x, 0) + coalesce(y, 0) ORDER BY i)
    FROM unnest(a, b) WITH ORDINALITY AS pairs(x, y, i)
$$;


--
-- Name: create_log_partitions(integer, integer); Type: FUNCTION; Schema: public; Owner: -
--

CREATE FUNCTION public.create_log_partitions(days_ahead integer, keep_days integer) RETURNS void
    LANGUAGE plpgsql
    AS $$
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


--
-- Name: refuse_change(); Type: FUNCTION; Schema: public; Owner: -
--

CREATE FUNCTION public.refuse_change() RETURNS trigger
    LANGUAGE plpgsql
    AS $$
BEGIN
    RAISE EXCEPTION '% cannot be changed', TG_TABLE_NAME;
END $$;


--
-- Name: sum_arrays(bigint[]); Type: AGGREGATE; Schema: public; Owner: -
--

CREATE AGGREGATE public.sum_arrays(bigint[]) (
    SFUNC = public.add_arrays,
    STYPE = bigint[]
);


SET default_tablespace = '';

--
-- Name: access_logs; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.access_logs (
    at timestamp with time zone NOT NULL,
    node_name text NOT NULL,
    start_id bigint NOT NULL,
    seq bigint NOT NULL,
    node_role text NOT NULL,
    client inet,
    method text NOT NULL,
    url text NOT NULL,
    status smallint NOT NULL,
    sent_bytes bigint NOT NULL,
    duration_ms real NOT NULL,
    cache_result text,
    CONSTRAINT access_logs_node_role_check CHECK ((node_role = ANY (ARRAY['origin'::text, 'edge'::text, 'router'::text])))
)
PARTITION BY RANGE (at);


SET default_table_access_method = heap;

--
-- Name: api_keys; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.api_keys (
    id bigint NOT NULL,
    user_id bigint NOT NULL,
    name text NOT NULL,
    prefix text NOT NULL,
    key_hash bytea NOT NULL,
    permissions text[] NOT NULL,
    created_at timestamp with time zone DEFAULT now() NOT NULL,
    expires_at timestamp with time zone,
    last_used_at timestamp with time zone,
    revoked_at timestamp with time zone,
    CONSTRAINT api_keys_key_hash_check CHECK ((length(key_hash) = 32)),
    CONSTRAINT api_keys_name_check CHECK (((length(name) >= 1) AND (length(name) <= 100)))
);


--
-- Name: api_keys_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.api_keys ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.api_keys_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: audit_logs; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.audit_logs (
    id bigint NOT NULL,
    at timestamp with time zone DEFAULT now() NOT NULL,
    user_id bigint,
    user_email text NOT NULL,
    api_key_id bigint,
    client inet,
    action text NOT NULL,
    target text DEFAULT ''::text NOT NULL,
    succeeded boolean NOT NULL,
    detail jsonb DEFAULT '{}'::jsonb NOT NULL
);


--
-- Name: audit_logs_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.audit_logs ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.audit_logs_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: bandwidth_metrics; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.bandwidth_metrics (
    resolution_s integer NOT NULL,
    node_name text NOT NULL,
    bucket_start timestamp with time zone NOT NULL,
    node_role text NOT NULL,
    sent_bytes bigint NOT NULL,
    CONSTRAINT bandwidth_metrics_node_role_check CHECK ((node_role = ANY (ARRAY['origin'::text, 'edge'::text, 'router'::text]))),
    CONSTRAINT bandwidth_metrics_resolution_s_check CHECK ((resolution_s = ANY (ARRAY[10, 60, 3600]))),
    CONSTRAINT bandwidth_metrics_sent_bytes_check CHECK ((sent_bytes >= 0))
);


--
-- Name: cache_policies; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.cache_policies (
    id bigint NOT NULL,
    name text NOT NULL,
    "position" integer NOT NULL,
    path_prefix text NOT NULL,
    edge_ttl_seconds integer,
    browser_ttl_seconds integer,
    bypass boolean DEFAULT false NOT NULL,
    enabled boolean DEFAULT true NOT NULL,
    CONSTRAINT cache_policies_browser_ttl_seconds_check CHECK (((browser_ttl_seconds >= 0) AND (browser_ttl_seconds <= 31536000))),
    CONSTRAINT cache_policies_edge_ttl_seconds_check CHECK (((edge_ttl_seconds >= 0) AND (edge_ttl_seconds <= 31536000))),
    CONSTRAINT cache_policies_name_check CHECK (((length(name) >= 1) AND (length(name) <= 100))),
    CONSTRAINT cache_policies_path_prefix_check CHECK (((path_prefix ~~ '/%'::text) AND (length(path_prefix) <= 1024)))
);


--
-- Name: cache_policies_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.cache_policies ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.cache_policies_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: cdn_configurations; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.cdn_configurations (
    version bigint NOT NULL,
    settings jsonb NOT NULL,
    comment text DEFAULT ''::text NOT NULL,
    created_by bigint,
    created_at timestamp with time zone DEFAULT now() NOT NULL,
    CONSTRAINT cdn_configurations_settings_check CHECK ((jsonb_typeof(settings) = 'object'::text))
);


--
-- Name: cdn_configurations_version_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.cdn_configurations ALTER COLUMN version ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.cdn_configurations_version_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: edge_nodes; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.edge_nodes (
    id bigint NOT NULL,
    name text NOT NULL,
    host text NOT NULL,
    port integer NOT NULL,
    region text DEFAULT ''::text NOT NULL,
    weight integer DEFAULT 1 NOT NULL,
    desired_state text DEFAULT 'enabled'::text NOT NULL,
    created_at timestamp with time zone DEFAULT now() NOT NULL,
    updated_at timestamp with time zone DEFAULT now() NOT NULL,
    CONSTRAINT edge_nodes_desired_state_check CHECK ((desired_state = ANY (ARRAY['enabled'::text, 'disabled'::text, 'maintenance'::text]))),
    CONSTRAINT edge_nodes_host_check CHECK ((host ~ '^[A-Za-z0-9._:-]{1,253}$'::text)),
    CONSTRAINT edge_nodes_name_check CHECK ((name ~ '^[A-Za-z0-9._-]{1,64}$'::text)),
    CONSTRAINT edge_nodes_port_check CHECK (((port >= 1) AND (port <= 65535))),
    CONSTRAINT edge_nodes_region_check CHECK ((length(region) <= 64)),
    CONSTRAINT edge_nodes_weight_check CHECK (((weight >= 1) AND (weight <= 100)))
);


--
-- Name: edge_nodes_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.edge_nodes ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.edge_nodes_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: error_logs; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.error_logs (
    at timestamp with time zone NOT NULL,
    node_name text NOT NULL,
    start_id bigint NOT NULL,
    seq bigint NOT NULL,
    level text NOT NULL,
    category text NOT NULL,
    message text NOT NULL,
    CONSTRAINT error_logs_category_check CHECK ((category = ANY (ARRAY['origin'::text, 'cache'::text, 'edge'::text, 'server'::text]))),
    CONSTRAINT error_logs_level_check CHECK ((level = ANY (ARRAY['info'::text, 'warning'::text, 'error'::text, 'critical'::text])))
)
PARTITION BY RANGE (at);


--
-- Name: node_events; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.node_events (
    id bigint NOT NULL,
    at timestamp with time zone DEFAULT now() NOT NULL,
    node_name text NOT NULL,
    kind text NOT NULL,
    detail text DEFAULT ''::text NOT NULL,
    CONSTRAINT node_events_kind_check CHECK ((kind = ANY (ARRAY['online'::text, 'offline'::text, 'degraded'::text, 'maintenance'::text, 'config_applied'::text, 'config_rejected'::text])))
);


--
-- Name: node_events_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.node_events ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.node_events_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: origin_metrics; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.origin_metrics (
    origin_name text NOT NULL,
    edge_name text NOT NULL,
    bucket_start timestamp with time zone NOT NULL,
    requests bigint NOT NULL,
    failures bigint NOT NULL,
    CONSTRAINT origin_metrics_failures_check CHECK ((failures >= 0)),
    CONSTRAINT origin_metrics_requests_check CHECK ((requests >= 0))
);


--
-- Name: origin_servers; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.origin_servers (
    id bigint NOT NULL,
    name text NOT NULL,
    host text NOT NULL,
    port integer NOT NULL,
    priority integer DEFAULT 100 NOT NULL,
    enabled boolean DEFAULT true NOT NULL,
    connect_timeout_ms integer DEFAULT 3000 NOT NULL,
    read_timeout_ms integer DEFAULT 15000 NOT NULL,
    stale_if_error_ms integer DEFAULT 3600000 NOT NULL,
    created_at timestamp with time zone DEFAULT now() NOT NULL,
    updated_at timestamp with time zone DEFAULT now() NOT NULL,
    CONSTRAINT origin_servers_connect_timeout_ms_check CHECK (((connect_timeout_ms >= 1) AND (connect_timeout_ms <= 3600000))),
    CONSTRAINT origin_servers_host_check CHECK ((host ~ '^[A-Za-z0-9._:-]{1,253}$'::text)),
    CONSTRAINT origin_servers_name_check CHECK ((name ~ '^[A-Za-z0-9._-]{1,64}$'::text)),
    CONSTRAINT origin_servers_port_check CHECK (((port >= 1) AND (port <= 65535))),
    CONSTRAINT origin_servers_priority_check CHECK (((priority >= 0) AND (priority <= 1000))),
    CONSTRAINT origin_servers_read_timeout_ms_check CHECK (((read_timeout_ms >= 1) AND (read_timeout_ms <= 3600000))),
    CONSTRAINT origin_servers_stale_if_error_ms_check CHECK (((stale_if_error_ms >= 1) AND (stale_if_error_ms <= 3600000)))
);


--
-- Name: origin_servers_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.origin_servers ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.origin_servers_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: password_resets; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.password_resets (
    token_hash bytea NOT NULL,
    user_id bigint NOT NULL,
    expires_at timestamp with time zone NOT NULL,
    used_at timestamp with time zone,
    CONSTRAINT password_resets_token_hash_check CHECK ((length(token_hash) = 32))
);


--
-- Name: permissions; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.permissions (
    name text NOT NULL,
    description text NOT NULL
);


--
-- Name: purge_deliveries; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.purge_deliveries (
    order_id bigint NOT NULL,
    edge_id bigint NOT NULL,
    delivered_at timestamp with time zone,
    last_error text
);


--
-- Name: purge_orders; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.purge_orders (
    id bigint NOT NULL,
    kind text NOT NULL,
    target text,
    requested_by bigint,
    created_at timestamp with time zone DEFAULT now() NOT NULL,
    CONSTRAINT purge_orders_check CHECK (((kind = 'all'::text) = (target IS NULL))),
    CONSTRAINT purge_orders_kind_check CHECK ((kind = ANY (ARRAY['url'::text, 'path'::text, 'all'::text]))),
    CONSTRAINT purge_orders_target_check CHECK ((length(target) <= 4096))
);


--
-- Name: purge_orders_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.purge_orders ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.purge_orders_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: role_permissions; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.role_permissions (
    role_id smallint NOT NULL,
    permission text NOT NULL
);


--
-- Name: roles; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.roles (
    id smallint NOT NULL,
    name text NOT NULL,
    description text DEFAULT ''::text NOT NULL,
    CONSTRAINT roles_name_check CHECK ((name ~ '^[a-z][a-z0-9_-]{1,31}$'::text))
);


--
-- Name: roles_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.roles ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.roles_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: traffic_metrics; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.traffic_metrics (
    resolution_s integer NOT NULL,
    node_name text NOT NULL,
    bucket_start timestamp with time zone NOT NULL,
    node_role text NOT NULL,
    requests bigint NOT NULL,
    by_status_class bigint[] NOT NULL,
    latency_sum_s double precision NOT NULL,
    latency_buckets bigint[] NOT NULL,
    cache_hits bigint DEFAULT 0 NOT NULL,
    cache_misses bigint DEFAULT 0 NOT NULL,
    cache_revalidated bigint DEFAULT 0 NOT NULL,
    cache_stale bigint DEFAULT 0 NOT NULL,
    cache_bypassed bigint DEFAULT 0 NOT NULL,
    origin_requests bigint DEFAULT 0 NOT NULL,
    origin_failures bigint DEFAULT 0 NOT NULL,
    cpu_percent real,
    memory_bytes bigint,
    CONSTRAINT traffic_metrics_by_status_class_check CHECK ((cardinality(by_status_class) = 5)),
    CONSTRAINT traffic_metrics_node_role_check CHECK ((node_role = ANY (ARRAY['origin'::text, 'edge'::text, 'router'::text]))),
    CONSTRAINT traffic_metrics_requests_check CHECK ((requests >= 0)),
    CONSTRAINT traffic_metrics_resolution_s_check CHECK ((resolution_s = ANY (ARRAY[10, 60, 3600])))
);


--
-- Name: users; Type: TABLE; Schema: public; Owner: -
--

CREATE TABLE public.users (
    id bigint NOT NULL,
    email text NOT NULL,
    display_name text NOT NULL,
    password_hash text NOT NULL,
    role_id smallint NOT NULL,
    enabled boolean DEFAULT true NOT NULL,
    session_epoch integer DEFAULT 0 NOT NULL,
    preferences jsonb DEFAULT '{}'::jsonb NOT NULL,
    created_at timestamp with time zone DEFAULT now() NOT NULL,
    last_login_at timestamp with time zone,
    CONSTRAINT users_display_name_check CHECK (((length(display_name) >= 1) AND (length(display_name) <= 100))),
    CONSTRAINT users_email_check CHECK (((length(email) <= 254) AND (email ~~ '_%@_%'::text))),
    CONSTRAINT users_password_hash_check CHECK ((password_hash ~~ '$argon2id$%'::text)),
    CONSTRAINT users_preferences_check CHECK ((jsonb_typeof(preferences) = 'object'::text))
);


--
-- Name: users_id_seq; Type: SEQUENCE; Schema: public; Owner: -
--

ALTER TABLE public.users ALTER COLUMN id ADD GENERATED ALWAYS AS IDENTITY (
    SEQUENCE NAME public.users_id_seq
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1
);


--
-- Name: access_logs access_logs_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.access_logs
    ADD CONSTRAINT access_logs_pkey PRIMARY KEY (at, node_name, start_id, seq);


--
-- Name: api_keys api_keys_key_hash_key; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.api_keys
    ADD CONSTRAINT api_keys_key_hash_key UNIQUE (key_hash);


--
-- Name: api_keys api_keys_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.api_keys
    ADD CONSTRAINT api_keys_pkey PRIMARY KEY (id);


--
-- Name: audit_logs audit_logs_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.audit_logs
    ADD CONSTRAINT audit_logs_pkey PRIMARY KEY (id);


--
-- Name: bandwidth_metrics bandwidth_metrics_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.bandwidth_metrics
    ADD CONSTRAINT bandwidth_metrics_pkey PRIMARY KEY (resolution_s, node_name, bucket_start);


--
-- Name: cache_policies cache_policies_name_key; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.cache_policies
    ADD CONSTRAINT cache_policies_name_key UNIQUE (name);


--
-- Name: cache_policies cache_policies_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.cache_policies
    ADD CONSTRAINT cache_policies_pkey PRIMARY KEY (id);


--
-- Name: cache_policies cache_policies_position_key; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.cache_policies
    ADD CONSTRAINT cache_policies_position_key UNIQUE ("position") DEFERRABLE INITIALLY DEFERRED;


--
-- Name: cdn_configurations cdn_configurations_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.cdn_configurations
    ADD CONSTRAINT cdn_configurations_pkey PRIMARY KEY (version);


--
-- Name: edge_nodes edge_nodes_host_port_key; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.edge_nodes
    ADD CONSTRAINT edge_nodes_host_port_key UNIQUE (host, port);


--
-- Name: edge_nodes edge_nodes_name_key; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.edge_nodes
    ADD CONSTRAINT edge_nodes_name_key UNIQUE (name);


--
-- Name: edge_nodes edge_nodes_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.edge_nodes
    ADD CONSTRAINT edge_nodes_pkey PRIMARY KEY (id);


--
-- Name: error_logs error_logs_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.error_logs
    ADD CONSTRAINT error_logs_pkey PRIMARY KEY (at, node_name, start_id, seq);


--
-- Name: node_events node_events_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.node_events
    ADD CONSTRAINT node_events_pkey PRIMARY KEY (id);


--
-- Name: origin_metrics origin_metrics_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.origin_metrics
    ADD CONSTRAINT origin_metrics_pkey PRIMARY KEY (origin_name, edge_name, bucket_start);


--
-- Name: origin_servers origin_servers_name_key; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.origin_servers
    ADD CONSTRAINT origin_servers_name_key UNIQUE (name);


--
-- Name: origin_servers origin_servers_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.origin_servers
    ADD CONSTRAINT origin_servers_pkey PRIMARY KEY (id);


--
-- Name: password_resets password_resets_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.password_resets
    ADD CONSTRAINT password_resets_pkey PRIMARY KEY (token_hash);


--
-- Name: permissions permissions_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.permissions
    ADD CONSTRAINT permissions_pkey PRIMARY KEY (name);


--
-- Name: purge_deliveries purge_deliveries_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.purge_deliveries
    ADD CONSTRAINT purge_deliveries_pkey PRIMARY KEY (order_id, edge_id);


--
-- Name: purge_orders purge_orders_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.purge_orders
    ADD CONSTRAINT purge_orders_pkey PRIMARY KEY (id);


--
-- Name: role_permissions role_permissions_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.role_permissions
    ADD CONSTRAINT role_permissions_pkey PRIMARY KEY (role_id, permission);


--
-- Name: roles roles_name_key; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.roles
    ADD CONSTRAINT roles_name_key UNIQUE (name);


--
-- Name: roles roles_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.roles
    ADD CONSTRAINT roles_pkey PRIMARY KEY (id);


--
-- Name: traffic_metrics traffic_metrics_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.traffic_metrics
    ADD CONSTRAINT traffic_metrics_pkey PRIMARY KEY (resolution_s, node_name, bucket_start);


--
-- Name: users users_pkey; Type: CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.users
    ADD CONSTRAINT users_pkey PRIMARY KEY (id);


--
-- Name: access_logs_status; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX access_logs_status ON ONLY public.access_logs USING btree (status, at DESC);


--
-- Name: api_keys_user; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX api_keys_user ON public.api_keys USING btree (user_id);


--
-- Name: audit_logs_time; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX audit_logs_time ON public.audit_logs USING btree (at DESC);


--
-- Name: bandwidth_metrics_time; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX bandwidth_metrics_time ON public.bandwidth_metrics USING btree (resolution_s, bucket_start);


--
-- Name: error_logs_category; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX error_logs_category ON ONLY public.error_logs USING btree (category, at DESC);


--
-- Name: node_events_time; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX node_events_time ON public.node_events USING btree (at DESC);


--
-- Name: origin_metrics_time; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX origin_metrics_time ON public.origin_metrics USING btree (bucket_start);


--
-- Name: purge_deliveries_open; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX purge_deliveries_open ON public.purge_deliveries USING btree (edge_id, order_id) WHERE (delivered_at IS NULL);


--
-- Name: traffic_metrics_time; Type: INDEX; Schema: public; Owner: -
--

CREATE INDEX traffic_metrics_time ON public.traffic_metrics USING btree (resolution_s, bucket_start);


--
-- Name: users_email_key; Type: INDEX; Schema: public; Owner: -
--

CREATE UNIQUE INDEX users_email_key ON public.users USING btree (lower(email));


--
-- Name: audit_logs audit_logs_append_only; Type: TRIGGER; Schema: public; Owner: -
--

CREATE TRIGGER audit_logs_append_only BEFORE DELETE OR UPDATE OR TRUNCATE ON public.audit_logs FOR EACH STATEMENT EXECUTE FUNCTION public.refuse_change();


--
-- Name: api_keys api_keys_user_id_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.api_keys
    ADD CONSTRAINT api_keys_user_id_fkey FOREIGN KEY (user_id) REFERENCES public.users(id) ON DELETE CASCADE;


--
-- Name: cdn_configurations cdn_configurations_created_by_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.cdn_configurations
    ADD CONSTRAINT cdn_configurations_created_by_fkey FOREIGN KEY (created_by) REFERENCES public.users(id) ON DELETE SET NULL;


--
-- Name: password_resets password_resets_user_id_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.password_resets
    ADD CONSTRAINT password_resets_user_id_fkey FOREIGN KEY (user_id) REFERENCES public.users(id) ON DELETE CASCADE;


--
-- Name: purge_deliveries purge_deliveries_edge_id_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.purge_deliveries
    ADD CONSTRAINT purge_deliveries_edge_id_fkey FOREIGN KEY (edge_id) REFERENCES public.edge_nodes(id) ON DELETE CASCADE;


--
-- Name: purge_deliveries purge_deliveries_order_id_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.purge_deliveries
    ADD CONSTRAINT purge_deliveries_order_id_fkey FOREIGN KEY (order_id) REFERENCES public.purge_orders(id) ON DELETE CASCADE;


--
-- Name: purge_orders purge_orders_requested_by_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.purge_orders
    ADD CONSTRAINT purge_orders_requested_by_fkey FOREIGN KEY (requested_by) REFERENCES public.users(id) ON DELETE SET NULL;


--
-- Name: role_permissions role_permissions_permission_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.role_permissions
    ADD CONSTRAINT role_permissions_permission_fkey FOREIGN KEY (permission) REFERENCES public.permissions(name) ON DELETE CASCADE;


--
-- Name: role_permissions role_permissions_role_id_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.role_permissions
    ADD CONSTRAINT role_permissions_role_id_fkey FOREIGN KEY (role_id) REFERENCES public.roles(id) ON DELETE CASCADE;


--
-- Name: users users_role_id_fkey; Type: FK CONSTRAINT; Schema: public; Owner: -
--

ALTER TABLE ONLY public.users
    ADD CONSTRAINT users_role_id_fkey FOREIGN KEY (role_id) REFERENCES public.roles(id);


--
-- PostgreSQL database dump complete
--


