WITH markers(name) AS (
  VALUES ('ClientCompositionCacheHit'), ('ClientCompositionCacheMiss')
),
observed AS (
  SELECT s.name, COUNT(*) AS slice_count
  FROM slice s
  JOIN thread_track tt ON tt.id = s.track_id
  JOIN thread t ON t.utid = tt.utid
  JOIN process p ON p.upid = t.upid
  CROSS JOIN capture_window w
  WHERE (p.name = 'surfaceflinger' OR p.name LIKE '%/surfaceflinger')
    AND s.name IN (SELECT name FROM markers)
    AND s.ts >= w.lo AND s.ts < w.hi
  GROUP BY s.name
)
SELECT m.name AS marker, COALESCE(o.slice_count, 0) AS slice_count,
       CASE WHEN o.slice_count IS NOT NULL THEN 'observed' ELSE 'no_matching_slices' END AS status
FROM markers m
LEFT JOIN observed o ON o.name = m.name
ORDER BY m.name;
