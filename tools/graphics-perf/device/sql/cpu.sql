WITH totals AS (
  SELECT p.name AS process, COUNT(*) AS runnable_slices,
         SUM(MIN(s.ts + s.dur, w.hi) - MAX(s.ts, w.lo)) AS cpu_ns
  FROM sched s
  JOIN thread t ON t.utid = s.utid
  JOIN process p ON p.upid = t.upid
  CROSS JOIN capture_window w
  WHERE s.dur > 0 AND w.hi > w.lo AND s.ts < w.hi AND s.ts + s.dur > w.lo
    AND (p.name = 'surfaceflinger' OR p.name LIKE '%/surfaceflinger' OR p.name IN (@apps@))
  GROUP BY p.name
)
SELECT process, runnable_slices AS running_slices, cpu_ns / 1e6 AS scheduled_cpu_ms,
       cpu_ns / NULLIF((SELECT COUNT(*) FROM display_frames) * 1e6, 0) AS cpu_ms_per_display_token
FROM totals
UNION ALL SELECT 'unavailable', 0, NULL, NULL WHERE NOT EXISTS (SELECT 1 FROM totals);
