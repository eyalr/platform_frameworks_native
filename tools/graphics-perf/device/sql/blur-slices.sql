WITH markers(name) AS (
  VALUES ('BackgroundBlur'),
         ('KawaseBlur_ShareFinalLagEdge'),
         ('KawaseBlur_ReuseUnchangedLag'),
         ('KawaseBlur_ReuseBufferLag'),
         ('KawaseBlur_CompareFinalInput'),
         ('derived_solid_only_reuse')
),
sf_slices AS (
  SELECT s.id, s.parent_id, s.name
  FROM slice s
  JOIN thread_track tt ON tt.id = s.track_id
  JOIN thread t ON t.utid = tt.utid
  JOIN process p ON p.upid = t.upid
  CROSS JOIN capture_window w
  WHERE (p.name = 'surfaceflinger' OR p.name LIKE '%/surfaceflinger')
    AND s.dur >= 0 AND s.ts >= w.lo AND s.ts < w.hi AND s.ts + s.dur <= w.hi
    AND s.name IN (SELECT name FROM markers WHERE name <> 'derived_solid_only_reuse')
),
observed AS (
  SELECT name FROM sf_slices
  UNION ALL
  SELECT 'derived_solid_only_reuse'
  FROM sf_slices u
  WHERE u.name = 'KawaseBlur_ReuseUnchangedLag'
    AND NOT EXISTS (
      SELECT 1 FROM sf_slices b
      WHERE b.name = 'KawaseBlur_ReuseBufferLag' AND b.parent_id = u.id
    )
)
SELECT m.name AS marker, COUNT(o.name) AS slice_count,
       CASE WHEN COUNT(o.name) > 0 THEN 'observed' ELSE 'no_matching_slices' END AS status,
       CASE WHEN m.name = 'KawaseBlur_CompareFinalInput' THEN 'attempts' ELSE 'slices' END AS metric
FROM markers m
LEFT JOIN observed o ON o.name = m.name
GROUP BY m.name
ORDER BY m.name;
