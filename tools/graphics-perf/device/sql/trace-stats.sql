SELECT name, idx, severity, source, value
FROM stats
WHERE value != 0 AND (severity IN ('error', 'data_loss') OR name LIKE '%overwrite%' OR name LIKE '%discard%')
ORDER BY severity, name, idx;
