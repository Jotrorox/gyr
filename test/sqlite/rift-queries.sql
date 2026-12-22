-- SQLite query samples from Jotrorox/rift at be1c3c29. See rift.LICENSE.
-- Each line contains a request, with SQLite dialect expressions expanded
-- and sample values in place of parameters. Roll back each write so that
-- later queries see the original fixture.

-- src/instance_store.rs
SELECT value FROM sequences WHERE group_name='default';
SAVEPOINT probe; INSERT INTO sequences VALUES (12,12) ON CONFLICT(group_name) DO UPDATE SET value=excluded.value; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO instances (name,node,port,phase,definition) VALUES (12,12,12,'creating',12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO login_generations (name,generation) VALUES (12,1) ON CONFLICT(name) DO UPDATE SET generation=login_generations.generation+1; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE instances SET phase=12 WHERE name='lobby' AND phase=12; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM instances WHERE name='lobby'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE instances SET node=12, port=12, definition=12 WHERE name='lobby' AND phase='ready' AND node=12; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE instances SET explicitly_stopped=1 WHERE name='lobby' AND phase='ready'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM group_states WHERE name='default'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO group_states (name,suspended,mode) VALUES (12,0,'active') ON CONFLICT(name) DO UPDATE SET suspended=excluded.suspended, mode=excluded.mode; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM node_schedules WHERE name='n2'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO node_schedules (name,schedule) VALUES (12,'cordoned') ON CONFLICT(name) DO UPDATE SET schedule=excluded.schedule; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO moved_servers (name,configured_node,configured_backend,node,port) VALUES (12,12,12,12,12) ON CONFLICT(name) DO UPDATE SET configured_node=excluded.configured_node, configured_backend=excluded.configured_backend, node=excluded.node, port=excluded.port; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM moved_servers WHERE name='lobby'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO server_states (name,phase,last_error,automatic,restart_attempts) VALUES (12,12,12,1,12) ON CONFLICT(name) DO UPDATE SET phase=excluded.phase, last_error=excluded.last_error, automatic=excluded.automatic, restart_attempts=excluded.restart_attempts; ROLLBACK TO probe; RELEASE probe;
SELECT name,phase,last_error,automatic,restart_attempts FROM server_states ORDER BY name;
SELECT name FROM moved_servers ORDER BY name;
SELECT name,suspended,mode FROM group_states ORDER BY name;
SELECT name,schedule FROM node_schedules ORDER BY name;
SELECT name,configured_node,configured_backend,node,port FROM moved_servers ORDER BY name;
SELECT name,port,phase,explicitly_stopped,definition,node FROM instances ORDER BY name;
SELECT generation FROM login_generations WHERE name='lobby';

-- src/database.rs
SAVEPOINT probe; INSERT OR IGNORE INTO rift_schema (component, version) VALUES (12, 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO rift_schema (component, version) VALUES (12, 12) ON CONFLICT(component) DO UPDATE SET version = excluded.version; ROLLBACK TO probe; RELEASE probe;
SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name = 'rift_schema';
SELECT version FROM rift_schema WHERE component = 'instances';

-- src/directory.rs
SAVEPOINT probe; INSERT INTO players (uuid, name, name_key, first_seen, last_seen, last_ip, last_server) VALUES (12, 12, 12, 12, 12, 12, 12) ON CONFLICT(uuid) DO UPDATE SET name = excluded.name, name_key = excluded.name_key, last_seen = max(players.last_seen, excluded.last_seen), last_ip = excluded.last_ip, last_server = excluded.last_server; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE players SET last_seen = max(last_seen, 12), last_server = 12 WHERE uuid = 'uuid'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE players SET language = 12 WHERE uuid = 'uuid'; ROLLBACK TO probe; RELEASE probe;
SELECT uuid,name,first_seen,last_seen,last_ip,last_server,language FROM players WHERE uuid = 'uuid';
SELECT uuid,name,first_seen,last_seen,last_ip,last_server,language FROM players WHERE name_key = 'alex' ORDER BY last_seen DESC LIMIT 1;
SELECT uuid,name,first_seen,last_seen,last_ip,last_server,language FROM players WHERE name_key LIKE 'ale%' ESCAPE '\' ORDER BY last_seen DESC, name_key LIMIT 12;
SELECT language FROM players WHERE uuid = 'uuid';

-- src/extensions/storage.rs
SAVEPOINT probe; INSERT INTO extension_entries (namespace, key, value) VALUES (12, 12, X'00') ON CONFLICT (namespace, key) DO UPDATE SET value = excluded.value; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM extension_entries WHERE namespace = 'lobby' AND key = 'key'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO entries (namespace, key, value) VALUES (12, 12, X'00') ON CONFLICT (namespace, key) DO UPDATE SET value = excluded.value; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM entries WHERE namespace = 'lobby' AND key = 'key'; ROLLBACK TO probe; RELEASE probe;
SELECT value FROM extension_entries WHERE namespace = 'lobby' AND key = 'key';
SELECT count(*), CAST(COALESCE(SUM(8 + length(CAST(namespace AS BLOB)) + length(CAST(key AS BLOB)) + length(value)), 0) AS INTEGER) FROM extension_entries WHERE namespace = 'lobby';
SELECT namespace, key, value FROM extension_entries;
SELECT namespace, key, value FROM entries;
SAVEPOINT probe; INSERT INTO entries (namespace, key, value) VALUES (12, 12, X'00'); ROLLBACK TO probe; RELEASE probe;

-- src/permissions/store.rs
SAVEPOINT probe; INSERT INTO perm_subject (kind, key, created_at) VALUES (12, 12, 12) ON CONFLICT DO NOTHING; ROLLBACK TO probe; RELEASE probe;
SELECT value FROM perm_meta WHERE key = 'revision';
SAVEPOINT probe; INSERT INTO perm_meta (key, value) VALUES (12, 12) ON CONFLICT(key) DO UPDATE SET value = excluded.value; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO perm_change (revision, at, actor, ops, reason) SELECT COALESCE(MAX(revision), 0) + 1, 12, 12, 12, 12 FROM perm_change RETURNING revision; ROLLBACK TO probe; RELEASE probe;
SELECT id FROM perm_subject WHERE kind = 0 AND key = 'uuid';
SELECT n.id, n.kind, n.key, n.value, n.priority, n.contexts, n.expires_at, n.source FROM perm_node n WHERE n.subject_id = 1 ORDER BY n.id;
SELECT weight, display_name FROM perm_subject WHERE kind = 0 AND key = 'uuid';
SELECT id, weight, display_name FROM perm_subject WHERE kind = 0 AND key = 'uuid';
SELECT key FROM perm_subject WHERE kind = 1 ORDER BY key;
SELECT id, last_name, primary_group FROM perm_subject WHERE kind = 0 AND key = 'uuid';
SELECT name, groups FROM perm_track ORDER BY name;
SAVEPOINT probe; INSERT INTO perm_subject (kind, key, last_name, created_at) VALUES (12, 12, 12, 12) ON CONFLICT(kind, key) DO UPDATE SET last_name = excluded.last_name; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO perm_subject (kind, key, last_name, created_at) VALUES (12, 12, 12, 12) ON CONFLICT(kind, key) DO UPDATE SET last_name = excluded.last_name WHERE perm_subject.last_name IS DISTINCT FROM excluded.last_name; ROLLBACK TO probe; RELEASE probe;
SELECT n.id, s.kind, s.key, n.kind, n.key, n.value, n.priority, n.contexts, n.expires_at, n.source FROM perm_node n JOIN perm_subject s ON s.id = n.subject_id WHERE (NULL IS NULL OR s.kind = 12) AND (NULL IS NULL OR n.kind = 1) AND (NULL IS NULL OR (s.kind = 12 AND s.key = 12)) AND (NULL IS NULL OR n.key LIKE 12 ESCAPE '\') AND (NULL IS NULL OR n.source = 12) ORDER BY n.id;
SELECT n.id, n.kind, n.key, n.value, n.priority, n.contexts, n.expires_at, n.source FROM perm_node n WHERE n.subject_id = 1 AND n.kind = 1 AND n.key = 'default' AND n.contexts = '';
SELECT count(*) FROM perm_node WHERE subject_id = 1 AND (12 = 0 OR kind = 1);
SAVEPOINT probe; INSERT INTO perm_node (subject_id, kind, key, value, priority, contexts, expires_at, source) VALUES (1, 12, 12, 12, 12, 12, 12, 12) ON CONFLICT(subject_id, kind, key, contexts) DO UPDATE SET value = excluded.value, priority = excluded.priority, expires_at = excluded.expires_at, source = excluded.source; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM perm_node WHERE id = 1; ROLLBACK TO probe; RELEASE probe;
SELECT count(*) FROM perm_subject WHERE kind = 1;
SAVEPOINT probe; INSERT INTO perm_subject (kind, key, created_at) VALUES (12, 12, 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM perm_subject WHERE kind = 12 AND key = 'uuid'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE perm_subject SET weight = 12, display_name = 12 WHERE id = 1; ROLLBACK TO probe; RELEASE probe;
SELECT primary_group FROM perm_subject WHERE id = 1;
SAVEPOINT probe; UPDATE perm_subject SET primary_group = 12 WHERE id = 1; ROLLBACK TO probe; RELEASE probe;
SELECT groups FROM perm_track WHERE name = 'staff';
SELECT count(*) FROM perm_track;
SAVEPOINT probe; INSERT INTO perm_track (name, groups) VALUES (12, 12) ON CONFLICT(name) DO UPDATE SET groups = excluded.groups; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM perm_track WHERE name = 'staff'; ROLLBACK TO probe; RELEASE probe;
SELECT n.id, s.kind, s.key, n.kind, n.key, n.value, n.priority, n.contexts, n.expires_at, n.source FROM perm_node n JOIN perm_subject s ON s.id = n.subject_id WHERE n.expires_at IS NOT NULL AND n.expires_at <= 12 ORDER BY n.id;

-- src/cluster/bus/streams.rs
SAVEPOINT probe; DELETE FROM bus_stream_consumers WHERE stream = 'events' AND name = 'reader'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM bus_stream_acks WHERE stream = 'events' AND name = 'reader'; ROLLBACK TO probe; RELEASE probe;
SELECT MIN(sequence) FROM bus_stream_records WHERE stream = 'events';
SELECT next_sequence FROM bus_streams WHERE stream = 'events';
SELECT next_sequence, bytes, count FROM bus_streams WHERE stream = 'events';
SAVEPOINT probe; INSERT INTO bus_stream_records (stream, sequence, time_ms, subject, reply, payload, size) VALUES (12, 12, 12, 12, 12, X'00', 12); ROLLBACK TO probe; RELEASE probe;
SELECT sequence, size FROM bus_stream_records WHERE stream = 'events' ORDER BY sequence LIMIT 1;
SAVEPOINT probe; DELETE FROM bus_stream_records WHERE stream = 'events' AND sequence = 1; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO bus_streams (stream, next_sequence, bytes, count) VALUES (12, 12, 12, 12) ON CONFLICT (stream) DO UPDATE SET next_sequence = excluded.next_sequence, bytes = excluded.bytes, count = excluded.count; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE bus_stream_consumers SET floor = 12 WHERE stream = 'events' AND floor < 12; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM bus_stream_acks WHERE stream = 'events' AND sequence < 12; ROLLBACK TO probe; RELEASE probe;
SELECT filter, ack_wait_ms, max_ack_pending, start_sequence FROM bus_stream_consumers WHERE stream = 'events' AND name = 'reader';
SELECT COUNT(*) FROM bus_stream_consumers WHERE stream = 'events';
SELECT COUNT(*) FROM bus_stream_consumers WHERE stream = 'events' AND substr(name, 1, length('reader')) = 'reader';
SAVEPOINT probe; INSERT INTO bus_stream_consumers (stream, name, filter, ack_wait_ms, max_ack_pending, start_sequence, floor) VALUES (12, 12, 12, 12, 12, 12, 12); ROLLBACK TO probe; RELEASE probe;
SELECT filter, floor FROM bus_stream_consumers WHERE stream = 'events' AND name = 'reader';
SAVEPOINT probe; INSERT OR IGNORE INTO bus_stream_acks (stream, name, sequence) VALUES (12, 12, 12); ROLLBACK TO probe; RELEASE probe;
SELECT COUNT(*) > 0 FROM bus_stream_acks WHERE stream = 'events' AND name = 'reader' AND sequence = 1;
SELECT subject FROM bus_stream_records WHERE stream = 'events' AND sequence = 1;
SAVEPOINT probe; UPDATE bus_stream_consumers SET floor = 12 WHERE stream = 'events' AND name = 'reader'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM bus_stream_acks WHERE stream = 'events' AND name = 'reader' AND sequence < 12; ROLLBACK TO probe; RELEASE probe;
SELECT filter, ack_wait_ms, max_ack_pending, floor FROM bus_stream_consumers WHERE stream = 'events' AND name = 'reader';
SELECT sequence, time_ms, subject, reply, payload FROM bus_stream_records WHERE stream = 'events' AND sequence >= 1 ORDER BY sequence LIMIT 12;
SELECT sequence FROM bus_stream_acks WHERE stream = 'events' AND name = 'reader';

-- src/cluster/bus/tables.rs
SELECT peer FROM bus_node_sessions WHERE node = 12;
SAVEPOINT probe; INSERT INTO bus_node_sessions (node, peer, incarnation, session, since_ms) VALUES (12, 12, 12, 12, 12) ON CONFLICT (node) DO UPDATE SET peer = excluded.peer, incarnation = excluded.incarnation, session = excluded.session, since_ms = excluded.since_ms; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM bus_node_sessions WHERE node = 12 AND peer = 'n1' AND incarnation = 1 AND session = 12; ROLLBACK TO probe; RELEASE probe;
SELECT COUNT(*) > 0 FROM bus_settings WHERE key = 'enabled';
SAVEPOINT probe; INSERT INTO bus_settings (key, value) VALUES (12, 12) ON CONFLICT (key) DO UPDATE SET value = excluded.value; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO bus_addresses (peer, incarnation, address, server_name) VALUES (12, 12, 12, 12) ON CONFLICT (peer) DO UPDATE SET incarnation = excluded.incarnation, address = excluded.address, server_name = excluded.server_name; ROLLBACK TO probe; RELEASE probe;
SELECT COUNT(*) > 0 FROM sqlite_master WHERE type = 'table' AND name = 'lobby';
SELECT peer, incarnation, session FROM bus_node_sessions WHERE node = 12;
SELECT s.node, s.peer FROM bus_node_sessions s JOIN cluster_peers p ON p.name = s.peer AND p.incarnation = s.incarnation WHERE p.expired = 0;
SELECT a.peer, a.address, a.server_name FROM bus_addresses a JOIN cluster_peers p ON p.name = a.peer AND p.incarnation = a.incarnation WHERE p.expired = 0 ORDER BY a.peer;
SELECT value FROM bus_settings WHERE key = 'enabled';

-- src/cluster/files/config.rs
SELECT id FROM config_deployments WHERE digest = 'hash' ORDER BY id DESC LIMIT 1;
SAVEPOINT probe; INSERT INTO config_peers (peer, digest, deployment, shared, error, time_ms) VALUES (12, 12, 12, 12, 12, 12) ON CONFLICT (peer) DO UPDATE SET digest = excluded.digest, deployment = excluded.deployment, shared = excluded.shared, error = excluded.error, time_ms = excluded.time_ms; ROLLBACK TO probe; RELEASE probe;
SELECT COALESCE(MAX(id), 0) + 1 FROM config_deployments;
SAVEPOINT probe; INSERT INTO config_deployments (id, time_ms, actor, action, revision, digest, source, shared) VALUES (12, 12, 12, 12, 12, 12, 12, 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM config_deployments WHERE id <= 12; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO config_audit (id, record) VALUES ((SELECT COALESCE(MAX(id), 0) + 1 FROM config_audit), 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM config_audit WHERE id <= (SELECT MAX(id) FROM config_audit) - 12; ROLLBACK TO probe; RELEASE probe;
SELECT id,time_ms,actor,action,revision,digest,source,shared FROM config_deployments ORDER BY id DESC LIMIT 1;
SELECT id,time_ms,actor,action,revision,digest,source,shared FROM config_deployments ORDER BY id DESC;
SELECT source FROM config_deployments WHERE id = 1;
SELECT record FROM config_audit ORDER BY id;
SELECT peer, digest, deployment, shared, error, time_ms FROM config_peers;
SELECT name FROM cluster_peers ORDER BY name;

-- src/cluster/files/manifest.rs
SELECT version FROM template_folders WHERE folder = 'base';
SAVEPOINT probe; INSERT INTO template_folders (folder, version, directories) VALUES (12, 12, 12) ON CONFLICT (folder) DO UPDATE SET version = excluded.version, directories = excluded.directories; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM template_files WHERE folder = 'base'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO template_files (folder, path, size, sha256) VALUES (12, 12, 12, 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM template_folders WHERE folder = 'base'; ROLLBACK TO probe; RELEASE probe;
SELECT folder, version, directories FROM template_folders;
SELECT folder, path, size, sha256 FROM template_files ORDER BY folder, path;
SELECT DISTINCT sha256 FROM template_files;
SELECT COUNT(*) FROM template_folders;
SELECT COUNT(*), COALESCE(SUM(size), 0) FROM template_files;

-- src/cluster/log_store.rs
SELECT COALESCE(SUM(length(entry)), 0) FROM raft_log;
SELECT COUNT(*) FROM raft_log;
SAVEPOINT probe; INSERT OR REPLACE INTO raft_log (idx, entry) VALUES (12, X'00'); ROLLBACK TO probe; RELEASE probe;
SELECT entry FROM raft_log WHERE idx >= 1 AND idx < 12 ORDER BY idx;
SELECT COALESCE(SUM(length(entry)), 0) FROM raft_log WHERE idx <= 1;
SAVEPOINT probe; DELETE FROM raft_log WHERE idx <= 12; ROLLBACK TO probe; RELEASE probe;
SELECT entry FROM raft_log ORDER BY idx DESC LIMIT 1;
SELECT value FROM raft_meta WHERE key = 'vote';
SAVEPOINT probe; INSERT INTO raft_meta (key, value) VALUES (12, X'00') ON CONFLICT (key) DO UPDATE SET value = excluded.value; ROLLBACK TO probe; RELEASE probe;

-- src/cluster/node.rs
SELECT COALESCE(MAX(idx), 0) FROM cluster_checksums;

-- src/cluster/players/claims.rs
SAVEPOINT probe; INSERT OR REPLACE INTO cluster_claims (key, name, uuid, peer, incarnation, connection, token) VALUES (12, 12, 12, 12, 12, 12, 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM cluster_claims WHERE key = 'alex'; ROLLBACK TO probe; RELEASE probe;
SELECT key, name, uuid, peer, incarnation, connection, token FROM cluster_claims ORDER BY key;
SELECT incarnation, expired FROM cluster_peers WHERE raft_id = 'n1';
SELECT raft_id FROM cluster_peers WHERE name = 'n1';
SELECT raft_id FROM cluster_peers;

-- src/cluster/queues/leases.rs
SELECT fence, peer, incarnation, expires_ms FROM cluster_leases WHERE owner = 'lobby' AND name = 'lobby';
SELECT COUNT(*) > 0 FROM cluster_peers WHERE name = 'n1' AND incarnation = 1 AND expired = 0;
SAVEPOINT probe; UPDATE cluster_leases SET expires_ms = 12 WHERE owner = 'lobby' AND name = 'lobby'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO cluster_leases (owner, name, fence, peer, incarnation, expires_ms) VALUES (12, 12, 12, 12, 12, 12) ON CONFLICT (owner, name) DO UPDATE SET fence = excluded.fence, peer = excluded.peer, incarnation = excluded.incarnation, expires_ms = excluded.expires_ms; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE cluster_leases SET peer = NULL, expires_ms = 0 WHERE owner = 'lobby' AND name = 'lobby'; ROLLBACK TO probe; RELEASE probe;

-- src/cluster/state.rs
SELECT kinds, settings FROM cluster_features WHERE id = 1;
SELECT hash FROM cluster_checksums WHERE idx = 1;
SELECT time_ms FROM cluster_applied WHERE id = 1;
SELECT membership FROM cluster_applied WHERE id = 1;
SAVEPOINT probe; UPDATE cluster_applied SET log_id = 12, membership = 12, time_ms = 12 WHERE id = 1; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO cluster_features (id, kinds, settings) VALUES (1, 12, 12) ON CONFLICT (id) DO UPDATE SET kinds = excluded.kinds, settings = excluded.settings; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT OR REPLACE INTO cluster_checksums (idx, hash) VALUES (12, 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM cluster_checksums WHERE idx NOT IN (SELECT idx FROM cluster_checksums ORDER BY idx DESC LIMIT 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM cluster_peers; DELETE FROM cluster_proposals; DELETE FROM cluster_features; DELETE FROM cluster_checksums; DELETE FROM cluster_meta WHERE key = 'next_raft_id'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE cluster_applied SET log_id = NULL, membership = 12, time_ms = 0 WHERE id = 1; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM cluster_proposals; ROLLBACK TO probe; RELEASE probe;
SELECT COUNT(*) > 0 FROM sqlite_master WHERE type = 'table' AND name = 'cluster_applied';
SAVEPOINT probe; INSERT OR IGNORE INTO cluster_applied (id, log_id, membership, time_ms) VALUES (1, NULL, 12, 0); ROLLBACK TO probe; RELEASE probe;
SELECT value FROM cluster_meta WHERE key = 'schema';
SAVEPOINT probe; INSERT INTO cluster_meta (key, value) VALUES ('schema', 12); ROLLBACK TO probe; RELEASE probe;
SELECT log_id FROM cluster_applied WHERE id = 1;
SELECT reply FROM cluster_proposals WHERE peer = 'n1' AND incarnation = 1 AND serial = 12;
SAVEPOINT probe; INSERT OR REPLACE INTO cluster_proposals (peer, incarnation, serial, reply) VALUES (12, 12, 12, 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM cluster_proposals WHERE peer = 'n1' AND incarnation = 1 AND serial <= 12; ROLLBACK TO probe; RELEASE probe;
SELECT value FROM cluster_meta WHERE key = 'next_raft_id';
SAVEPOINT probe; INSERT INTO cluster_peers (name, raft_id, incarnation, address, public_address, labels, witness, version, kinds, expired, since_ms) VALUES (12, 12, 0, 12, NULL, '{}', 12, '', '[]', 0, 12); ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO cluster_meta (key, value) VALUES ('next_raft_id', 12) ON CONFLICT (key) DO UPDATE SET value = excluded.value; ROLLBACK TO probe; RELEASE probe;
SELECT raft_id, incarnation, expired FROM cluster_peers WHERE name = 'n1';
SAVEPOINT probe; UPDATE cluster_peers SET incarnation = 12, address = 12, public_address = 12, labels = 12, witness = 12, version = 12, kinds = 12, expired = 0, since_ms = 12 WHERE name = 'n1'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM cluster_proposals WHERE peer = 'n1' AND incarnation < 12; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; UPDATE cluster_peers SET expired = 1 WHERE name = 'n1' AND incarnation = 1 AND expired = 0; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM cluster_peers WHERE name = 'n1'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; DELETE FROM cluster_proposals WHERE peer = 'n1'; ROLLBACK TO probe; RELEASE probe;
SELECT name, raft_id, incarnation, address, public_address, labels, witness, version, kinds, expired, since_ms FROM cluster_peers ORDER BY name;

-- src/permissions/audit.rs
SELECT revision, at, actor, ops, reason FROM perm_change WHERE revision > 0 AND (NULL IS NULL OR actor = 12) AND (NULL IS NULL OR instr(ops, 12) > 0) ORDER BY revision DESC;

-- src/permissions/authority.rs
SELECT key FROM perm_subject WHERE kind = 0 AND last_name COLLATE NOCASE = 'alex' COLLATE NOCASE ORDER BY id DESC LIMIT 1;
SELECT s.key, s.last_name, n.key FROM perm_node n JOIN perm_subject s ON s.id = n.subject_id WHERE s.kind = 0 AND n.kind = 1 AND n.value = 'true' AND n.contexts = '' ORDER BY s.key, n.id;
SELECT s.id, s.key, s.last_name FROM perm_subject s WHERE s.kind = 0 AND (1 = '' OR s.last_name LIKE 'Ale%' ESCAPE '\' OR s.key LIKE 12 ESCAPE '\') AND (NULL IS NULL OR EXISTS (SELECT 1 FROM perm_node n WHERE n.subject_id = s.id AND n.kind = 1 AND n.key = 'default' AND n.value = 'true' AND (n.expires_at IS NULL OR n.expires_at > 12))) ORDER BY s.last_name IS NULL, s.last_name COLLATE NOCASE, s.key LIMIT 12;
SELECT key FROM perm_node WHERE subject_id = 1 AND kind = 1 AND value = 'true' AND contexts = '' AND (expires_at IS NULL OR expires_at > 12) ORDER BY id;
SELECT node, description, dflt, owner FROM perm_registered ORDER BY node;
SELECT last_name FROM perm_subject WHERE kind = 0 AND key = 'uuid';
SELECT count(*) FROM perm_node WHERE expires_at IS NOT NULL AND expires_at <= 12;
SELECT DISTINCT s.key, s.last_name FROM perm_node n JOIN perm_subject s ON s.id = n.subject_id WHERE s.kind = 0 AND n.kind = 1 AND n.key = 'default' AND n.value = 'true' ORDER BY s.key LIMIT 12;

-- src/permissions/mod.rs
SELECT 1 FROM perm_registered WHERE node = 12;
SELECT 1 FROM perm_node WHERE kind = 0 AND value = 'true' AND key = 'default' LIMIT 1;

-- src/permissions/ops.rs
SAVEPOINT probe; DELETE FROM perm_registered WHERE owner = 'lobby' OR substr(owner, 1, length(12) + 1) = 12 || '/'; ROLLBACK TO probe; RELEASE probe;
SAVEPOINT probe; INSERT INTO perm_registered (node, description, dflt, owner) VALUES (12, 12, 12, 12) ON CONFLICT(node) DO UPDATE SET description = excluded.description, dflt = excluded.dflt, owner = excluded.owner; ROLLBACK TO probe; RELEASE probe;
