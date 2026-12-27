WITH overlaps AS (
  SELECT s.dur,
         CASE WHEN s.dur >= 0 THEN MIN(s.ts + s.dur, w.hi) ELSE w.hi END
             - MAX(s.ts, w.lo) AS overlap_ns
  FROM slice s
  JOIN process_track pt ON pt.id = s.track_id
  JOIN process p ON p.upid = pt.upid
  CROSS JOIN capture_window w
  WHERE (p.name = 'surfaceflinger' OR p.name LIKE '%/surfaceflinger')
    AND s.name = 'ExpensiveRendering'
    AND w.hi > w.lo AND s.ts < w.hi
    AND (s.dur < 0 OR s.ts + s.dur > w.lo OR (s.dur = 0 AND s.ts = w.lo))
)
SELECT COUNT(*) AS observed_slices,
       COUNT(CASE WHEN dur >= 0 THEN 1 END) AS complete_slices,
       SUM(CASE WHEN dur >= 0 THEN overlap_ns END) / 1e6 AS complete_overlap_ms,
       COUNT(CASE WHEN dur < 0 THEN 1 END) AS incomplete_slices,
       SUM(CASE WHEN dur < 0 THEN overlap_ns END) / 1e6 AS incomplete_elapsed_to_window_end_ms,
       CASE WHEN COUNT(*) > 0 THEN 'observed' ELSE 'no_matching_slices' END AS status
FROM overlaps;
