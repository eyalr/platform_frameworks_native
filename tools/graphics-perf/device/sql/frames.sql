SELECT CASE WHEN w.hi <= w.lo THEN 'empty_window'
            WHEN COUNT(f.display_frame_token) = 0 THEN 'unavailable'
            ELSE 'recorded' END AS status,
       (w.hi - w.lo) / 1e9 AS window_s,
       COUNT(f.display_frame_token) AS sf_display_tokens,
       AVG(f.end_ts - f.ts) / 1e6 AS mean_frame_span_ms
FROM capture_window w LEFT JOIN display_frames f ON 1;
