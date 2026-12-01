-- Air-quality monitor storage schema for Supabase (Postgres).
-- Run once in the Supabase dashboard: SQL Editor -> New query -> paste -> Run.
-- Safe to re-run.
--
-- Sensor values are stored in a JSONB column, so adding/removing sensors on
-- the device never needs a schema change. Keys are unit-suffixed
-- (co2_ppm, pm2_5_ugm3, temp_c ...).

-- ---------------------------------------------------------------------------
-- readings
-- ---------------------------------------------------------------------------
create table if not exists public.readings (
    id           bigint generated always as identity primary key,
    device_id    text        not null,
    boot_id      text        not null,          -- random per device boot
    seq          integer     not null,          -- sample counter since boot
    measured_at  timestamptz not null,          -- when the sensors were read
    received_at  timestamptz not null default now(),
    data         jsonb       not null,
    -- a retried upload may send a row twice; this makes inserts idempotent
    unique (device_id, boot_id, seq)
);

create index if not exists readings_device_time_idx
    on public.readings (device_id, measured_at desc);

-- ---------------------------------------------------------------------------
-- Device authentication
--
-- The Pico uses the project's *publishable/anon* key, which is public by
-- design. On its own that key may do nothing here. A device may only INSERT
-- rows for its own device_id, and only when it sends the matching secret in
-- the `x-device-token` HTTP header. Only a SHA-256 hash of each token is
-- stored. Nobody can read, change or delete rows with the public key.
-- ---------------------------------------------------------------------------
create table if not exists public.device_tokens (
    device_id   text primary key,
    token_hash  text not null,                  -- hex sha256 of the token
    created_at  timestamptz not null default now()
);
alter table public.device_tokens enable row level security;  -- no policies: API can't touch it
revoke all on public.device_tokens from anon, authenticated;

create or replace function public.device_token_ok(p_device_id text)
returns boolean
language sql
stable
security definer
set search_path = ''
as $$
    select exists (
        select 1
        from public.device_tokens t
        where t.device_id = p_device_id
          and t.token_hash = encode(sha256(convert_to(coalesce(
                nullif(current_setting('request.headers', true), '')::json ->> 'x-device-token',
                ''), 'UTF8')), 'hex')
    );
$$;
revoke all on function public.device_token_ok(text) from public;
grant execute on function public.device_token_ok(text) to anon, authenticated;

alter table public.readings enable row level security;
drop policy if exists "devices insert own readings" on public.readings;
create policy "devices insert own readings" on public.readings
    for insert to anon, authenticated
    with check (public.device_token_ok(device_id));
-- Postgres also applies SELECT policies to INSERT ... ON CONFLICT / RETURNING
-- (which PostgREST uses), so a device may see its own rows, with its token.
drop policy if exists "devices see own readings" on public.readings;
create policy "devices see own readings" on public.readings
    for select to anon, authenticated
    using (public.device_token_ok(device_id));

revoke all on public.readings from anon, authenticated;
grant insert (device_id, boot_id, seq, measured_at, data) on public.readings to anon, authenticated;
-- ON CONFLICT (device_id, boot_id, seq) needs SELECT on those columns.
-- Without a valid device token the SELECT policy above returns zero rows.
grant select (device_id, boot_id, seq) on public.readings to anon, authenticated;

-- Register a device (run once per board, with the same token as
-- AQM_DEVICE_TOKEN in its secrets.h):
--
--   insert into public.device_tokens (device_id, token_hash)
--   values ('aqm-01', encode(sha256('change-me-to-a-long-random-string'::bytea), 'hex'))
--   on conflict (device_id) do update set token_hash = excluded.token_hash;

-- ---------------------------------------------------------------------------
-- Optional: device status for the MQTT bridge (bridge/aqm_bridge.py)
-- ---------------------------------------------------------------------------
create table if not exists public.devices (
    device_id   text primary key,
    status      text,
    last_seen   timestamptz not null default now()
);
alter table public.devices enable row level security;

-- ---------------------------------------------------------------------------
-- Convenience views. security_invoker = true makes them obey the RLS of
-- `readings`. Without it, a view would expose every row through the public key.
-- ---------------------------------------------------------------------------
create or replace view public.readings_flat with (security_invoker = true) as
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

-- "Is my monitor alive?" - there is no MQTT last-will with direct upload,
-- so look at when each device last reported.
create or replace view public.device_last_seen with (security_invoker = true) as
select device_id,
       max(measured_at)                         as last_measured_at,
       max(received_at)                         as last_received_at,
       now() - max(received_at)                 as silent_for,
       count(*) filter (where received_at > now() - interval '1 day') as readings_24h
from public.readings
group by device_id;

-- To read the data from a public dashboard with the publishable key, allow it
-- explicitly (otherwise only the dashboard / service key can read):
--   grant select on public.readings to anon;
--   create policy "public read" on public.readings for select to anon using (true);

-- Example: hourly averages for the last 7 days
-- select device_id, date_trunc('hour', measured_at) as hour,
--        avg((data->>'co2_ppm')::real) as co2_ppm
-- from public.readings
-- where measured_at > now() - interval '7 days'
-- group by 1, 2 order by 2;

-- Storage estimate: 1 row / 30 s ~= 2 900 rows/day ~= 1 M rows/year per device,
-- roughly 300 MB/year. The Supabase free tier has 500 MB, so for long-term use
-- either upgrade or prune / downsample old rows, e.g. with pg_cron:
-- select cron.schedule('prune-readings', '0 3 * * *',
--   $$delete from public.readings where measured_at < now() - interval '180 days'$$);
