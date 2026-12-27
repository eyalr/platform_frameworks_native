WITH totals AS (
  SELECT t.id AS track_id, t.name AS track_name, COUNT(*) AS samples
  FROM counter c JOIN counter_track t ON c.track_id = t.id CROSS JOIN capture_window w
  WHERE c.ts BETWEEN w.lo AND w.hi AND (t.name LIKE 'power.%' OR LOWER(t.name) LIKE '%rail%' OR t.name IN (@rails@))
  GROUP BY t.id, t.name
)
SELECT * FROM totals
UNION ALL SELECT NULL, 'unavailable', 0 WHERE NOT EXISTS (SELECT 1 FROM totals);
