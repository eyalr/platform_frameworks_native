CREATE VIEW capture_window AS
SELECT start_ts + @trim_start@ AS lo, end_ts - @trim_end@ AS hi
FROM trace_bounds;

CREATE VIEW display_frames AS
SELECT f.display_frame_token, MIN(f.ts) AS ts, MAX(f.ts + f.dur) AS end_ts
FROM actual_frame_timeline_slice f
JOIN process p ON p.upid = f.upid
CROSS JOIN capture_window w
WHERE (p.name = 'surfaceflinger' OR p.name LIKE '%/surfaceflinger')
  AND f.display_frame_token >= 0 AND (f.surface_frame_token IS NULL OR f.surface_frame_token = 0)
  AND f.dur > 0
GROUP BY f.upid, f.display_frame_token
HAVING MIN(f.ts) >= MIN(w.lo) AND MAX(f.ts + f.dur) <= MAX(w.hi);
