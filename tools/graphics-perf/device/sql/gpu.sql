WITH totals AS (
  SELECT COALESCE(g.name, '(unnamed)') AS stage, COUNT(*) AS slices,
         SUM(MIN(g.ts + g.dur, w.hi) - MAX(g.ts, w.lo)) AS stage_ns
  FROM gpu_slice g CROSS JOIN capture_window w
  WHERE g.dur > 0 AND w.hi > w.lo AND g.ts < w.hi AND g.ts + g.dur > w.lo
  GROUP BY g.name
)
SELECT stage, slices, stage_ns / 1e6 AS summed_stage_ms,
       stage_ns / NULLIF((SELECT COUNT(*) FROM display_frames) * 1e6, 0) AS summed_stage_ms_per_display_token
FROM totals
UNION ALL SELECT 'unavailable', 0, NULL, NULL WHERE NOT EXISTS (SELECT 1 FROM totals);
