-- Air-quality monitor storage schema for Supabase (Postgres).
-- Run once in the Supabase dashboard: SQL Editor -> New query -> paste -> Run.
--
-- Sensor values are stored in a JSONB column, so adding/removing sensors on
-- the device never needs a schema change. Keys are unit-suffixed
-- (co2_ppm, pm2_5_ugm3, temp_c ...).

create table if not exists public.readings (
    id           bigint generated always as identity primary key,
    device_id    text        not null,
    boot_id      text        not null,          -- random per device boot
    seq          integer     not null,          -- sample counter since boot
    measured_at  timestamptz not null,          -- when the sensors were read
    received_at  timestamptz not null default now(),
    data         jsonb       not null,
    -- QoS 1 can deliver a message twice; this makes inserts idempotent
    unique (device_id, boot_id, seq)
);

create index if not exists readings_device_time_idx
    on public.readings (device_id, measured_at desc);

-- Last known state of each device (online/offline via MQTT last will).
create table if not exists public.devices (
    device_id   text primary key,
    status      text,
    last_seen   timestamptz not null default now()
);

-- Row Level Security: only the bridge (service_role key, bypasses RLS) can
-- write. Uncomment the policies if a public dashboard should read the data
-- with the anon key.
alter table public.readings enable row level security;
alter table public.devices  enable row level security;
-- create policy "public read readings" on public.readings for select using (true);
-- create policy "public read devices"  on public.devices  for select using (true);

-- Handy flat view. Add columns as you add sensors; unknown keys are simply null.
create or replace view public.readings_flat as
select
    device_id,
    measured_at,
    (data->>'temp_c')::real        as temp_c,
    (data->>'rh_pct')::real        as rh_pct,
    (data->>'co2_ppm')::real       as co2_ppm,
    (data->>'pm2_5_ugm3')::real    as pm2_5_ugm3,
    (data->>'pm10_ugm3')::real     as pm10_ugm3,
    (data->>'chip_temp_c')::real   as chip_temp_c,
    data
from public.readings;

-- Example: hourly averages for the last 7 days
-- select device_id, date_trunc('hour', measured_at) as hour,
--        avg((data->>'co2_ppm')::real) as co2_ppm
-- from readings
-- where measured_at > now() - interval '7 days'
-- group by 1, 2 order by 2;

-- Storage estimate: 1 row / 30 s ~= 2 900 rows/day ~= 1 M rows/year per device,
-- roughly 300 MB/year. The Supabase free tier has 500 MB, so for long-term use
-- either upgrade or prune / downsample old rows, e.g. with pg_cron:
-- select cron.schedule('prune-readings', '0 3 * * *',
--   $$delete from public.readings where measured_at < now() - interval '180 days'$$);
