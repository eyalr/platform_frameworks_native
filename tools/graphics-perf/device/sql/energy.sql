WITH requested(rail) AS (@rail_values@),
samples AS (
  SELECT t.name, t.id, c.ts, c.value,
         LAG(c.value) OVER (PARTITION BY t.id ORDER BY c.ts, c.id) AS previous
  FROM counter c JOIN counter_track t ON c.track_id = t.id CROSS JOIN capture_window w
  WHERE c.ts BETWEEN w.lo AND w.hi AND t.name IN (@rails@)
),
spans AS (
  SELECT name, id, MIN(ts) AS lo, MAX(ts) AS hi, COUNT(*) AS samples,
         SUM(CASE WHEN value < previous THEN 1 ELSE 0 END) AS resets,
         SUM(value - previous) AS energy_uj
  FROM samples GROUP BY name, id
),
rails_with_tokens AS (
  SELECT s.*, (SELECT COUNT(*) FROM display_frames f
                WHERE f.ts >= s.lo AND f.end_ts <= s.hi) AS display_tokens
  FROM spans s
)
SELECT CASE
         WHEN r.rail IS NULL THEN 'no_rails_selected'
         WHEN s.id IS NULL THEN 'unavailable'
         WHEN s.samples < 2 OR s.lo = s.hi THEN 'insufficient_samples'
         WHEN s.resets > 0 THEN 'counter_reset'
         ELSE 'recorded'
       END AS status,
       r.rail, s.id AS track_id, s.samples, s.resets, (s.hi - s.lo) / 1e9 AS sample_window_s,
       CASE WHEN s.samples >= 2 AND s.hi > s.lo AND s.resets = 0 THEN s.energy_uj / 1000.0 END AS energy_mj,
       s.display_tokens,
       CASE WHEN s.samples >= 2 AND s.hi > s.lo AND s.resets = 0
            THEN s.energy_uj / NULLIF(s.display_tokens, 0) END AS energy_uj_per_display_token
FROM requested r LEFT JOIN rails_with_tokens s ON r.rail = s.name;
