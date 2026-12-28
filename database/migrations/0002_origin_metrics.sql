-- Requests from edges to each origin, per minute. Kept for a day: they only answer how
-- an origin has been doing lately. Totals over longer periods are in traffic_metrics.
CREATE TABLE origin_metrics (
    origin_name  text NOT NULL,
    edge_name    text NOT NULL,
    bucket_start timestamptz NOT NULL,
    requests     bigint NOT NULL CHECK (requests >= 0),
    failures     bigint NOT NULL CHECK (failures >= 0),
    PRIMARY KEY (origin_name, edge_name, bucket_start)
);
CREATE INDEX origin_metrics_time ON origin_metrics (bucket_start);
