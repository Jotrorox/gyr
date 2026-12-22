-- SQLite schemas from Jotrorox/rift at be1c3c29. See rift.LICENSE.
-- The instance, replicated state, extension store and Raft log tables
-- share one file here so a single backup exercises all of them.
CREATE TABLE IF NOT EXISTS rift_schema (
    component TEXT PRIMARY KEY NOT NULL,
    version INTEGER NOT NULL
) STRICT;
CREATE TABLE instances (
    name TEXT PRIMARY KEY NOT NULL,
    node TEXT NOT NULL DEFAULT '',
    port INTEGER NOT NULL CHECK(port BETWEEN 1 AND 65535),
    phase TEXT NOT NULL CHECK(phase IN ('creating','ready','removing','deleting')),
    explicitly_stopped INTEGER NOT NULL DEFAULT 0 CHECK(explicitly_stopped IN (0,1)),
    definition TEXT NOT NULL,
    UNIQUE(node, port)
) STRICT;
CREATE TABLE login_generations (
    name TEXT PRIMARY KEY NOT NULL,
    generation INTEGER NOT NULL CHECK(generation > 0)
) STRICT;
CREATE TABLE node_schedules (
    name TEXT PRIMARY KEY NOT NULL,
    schedule TEXT NOT NULL CHECK(schedule IN ('cordoned','draining'))
) STRICT;
CREATE TABLE moved_servers (
    name TEXT PRIMARY KEY NOT NULL,
    configured_node TEXT NOT NULL,
    configured_backend TEXT NOT NULL,
    node TEXT NOT NULL,
    port INTEGER NOT NULL CHECK(port BETWEEN 1 AND 65535)
) STRICT;
CREATE TABLE server_states (
    name TEXT PRIMARY KEY NOT NULL,
    phase TEXT NOT NULL,
    last_error TEXT,
    automatic INTEGER NOT NULL DEFAULT 1 CHECK(automatic IN (0,1)),
    restart_attempts INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE TABLE group_states (
    name TEXT PRIMARY KEY NOT NULL,
    suspended INTEGER NOT NULL DEFAULT 0 CHECK(suspended IN (0,1)),
    mode TEXT NOT NULL DEFAULT 'active' CHECK(mode IN ('active','dev'))
) STRICT;
CREATE TABLE sequences (group_name TEXT PRIMARY KEY NOT NULL, value TEXT NOT NULL) STRICT;
CREATE TABLE players (
    uuid TEXT PRIMARY KEY NOT NULL,
    name TEXT NOT NULL,
    name_key TEXT NOT NULL,
    first_seen INTEGER NOT NULL,
    last_seen INTEGER NOT NULL,
    last_ip TEXT NOT NULL DEFAULT '',
    last_server TEXT NOT NULL DEFAULT '',
    language TEXT
) STRICT;
CREATE INDEX players_name ON players (name_key, last_seen);
CREATE TABLE perm_subject (
  id INTEGER PRIMARY KEY,
  kind INTEGER NOT NULL,
  key TEXT NOT NULL,
  weight INTEGER NOT NULL DEFAULT 0,
  display_name TEXT,
  last_name TEXT,
  primary_group TEXT,
  created_at INTEGER NOT NULL,
  UNIQUE (kind, key)
);
CREATE TABLE perm_node (
  id INTEGER PRIMARY KEY,
  subject_id INTEGER NOT NULL REFERENCES perm_subject(id) ON DELETE CASCADE,
  kind INTEGER NOT NULL,
  key TEXT NOT NULL,
  value TEXT NOT NULL,
  priority INTEGER,
  contexts TEXT NOT NULL DEFAULT '',
  expires_at INTEGER,
  source TEXT NOT NULL DEFAULT 'store',
  UNIQUE (subject_id, kind, key, contexts)
);
CREATE INDEX perm_node_group ON perm_node(kind, key) WHERE kind = 1;
CREATE INDEX perm_node_expiry ON perm_node(expires_at) WHERE expires_at IS NOT NULL;
CREATE INDEX perm_subject_name ON perm_subject(last_name COLLATE NOCASE) WHERE kind = 0;
CREATE TABLE perm_track (name TEXT PRIMARY KEY, groups TEXT NOT NULL);
CREATE TABLE perm_registered (node TEXT PRIMARY KEY, description TEXT, dflt TEXT NOT NULL, owner TEXT NOT NULL);
CREATE TABLE perm_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE perm_change (
  revision INTEGER PRIMARY KEY,
  at INTEGER NOT NULL,
  actor TEXT NOT NULL,
  ops TEXT NOT NULL,
  reason TEXT
);
INSERT INTO perm_meta (key, value) VALUES ('revision', '0');
CREATE TABLE entries (
    namespace TEXT NOT NULL,
    key TEXT NOT NULL,
    value BLOB NOT NULL,
    PRIMARY KEY (namespace, key)
) STRICT, WITHOUT ROWID;
CREATE TABLE extension_entries (
    namespace TEXT NOT NULL,
    key TEXT NOT NULL,
    value BLOB NOT NULL,
    PRIMARY KEY (namespace, key)
) STRICT, WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS cluster_applied (
    id INTEGER PRIMARY KEY NOT NULL CHECK (id = 1),
    log_id TEXT,
    membership TEXT NOT NULL,
    time_ms INTEGER NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS cluster_meta (
    key TEXT PRIMARY KEY NOT NULL,
    value TEXT NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS cluster_proposals (
    peer TEXT NOT NULL,
    incarnation INTEGER NOT NULL,
    serial INTEGER NOT NULL,
    reply TEXT NOT NULL,
    PRIMARY KEY (peer, incarnation, serial)
) STRICT;
CREATE TABLE IF NOT EXISTS cluster_peers (
    name TEXT PRIMARY KEY NOT NULL,
    raft_id INTEGER NOT NULL UNIQUE,
    incarnation INTEGER NOT NULL,
    address TEXT NOT NULL,
    public_address TEXT,
    labels TEXT NOT NULL,
    witness INTEGER NOT NULL,
    version TEXT NOT NULL,
    kinds TEXT NOT NULL,
    expired INTEGER NOT NULL,
    since_ms INTEGER NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS cluster_features (
    id INTEGER PRIMARY KEY NOT NULL CHECK (id = 1),
    kinds TEXT NOT NULL,
    settings TEXT NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS cluster_checksums (
    idx INTEGER PRIMARY KEY NOT NULL,
    hash TEXT NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS config_deployments (
    id INTEGER PRIMARY KEY NOT NULL,
    time_ms INTEGER NOT NULL,
    actor TEXT NOT NULL,
    action TEXT NOT NULL,
    revision TEXT NOT NULL,
    digest TEXT NOT NULL,
    source TEXT NOT NULL,
    shared TEXT NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS config_audit (
    id INTEGER PRIMARY KEY NOT NULL,
    record TEXT NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS config_peers (
    peer TEXT PRIMARY KEY NOT NULL,
    digest TEXT NOT NULL,
    deployment INTEGER,
    shared TEXT NOT NULL,
    error TEXT,
    time_ms INTEGER NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS template_folders (
    folder TEXT PRIMARY KEY NOT NULL,
    version INTEGER NOT NULL,
    directories TEXT NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS template_files (
    folder TEXT NOT NULL,
    path TEXT NOT NULL,
    size INTEGER NOT NULL,
    sha256 TEXT NOT NULL,
    PRIMARY KEY (folder, path)
) STRICT;
CREATE TABLE IF NOT EXISTS cluster_leases (
    owner TEXT NOT NULL,
    name TEXT NOT NULL,
    fence INTEGER NOT NULL,
    peer TEXT,
    incarnation INTEGER NOT NULL,
    expires_ms INTEGER NOT NULL,
    PRIMARY KEY (owner, name)
) STRICT;
CREATE TABLE IF NOT EXISTS cluster_claims (
    key TEXT PRIMARY KEY NOT NULL,
    name TEXT NOT NULL,
    uuid TEXT,
    peer INTEGER NOT NULL,
    incarnation INTEGER NOT NULL,
    connection INTEGER NOT NULL,
    token INTEGER NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS bus_streams (
    stream TEXT PRIMARY KEY NOT NULL,
    next_sequence INTEGER NOT NULL,
    bytes INTEGER NOT NULL,
    count INTEGER NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS bus_stream_records (
    stream TEXT NOT NULL,
    sequence INTEGER NOT NULL,
    time_ms INTEGER NOT NULL,
    subject TEXT NOT NULL,
    reply TEXT,
    payload BLOB NOT NULL,
    size INTEGER NOT NULL,
    PRIMARY KEY (stream, sequence)
) STRICT;
CREATE TABLE IF NOT EXISTS bus_stream_consumers (
    stream TEXT NOT NULL,
    name TEXT NOT NULL,
    filter TEXT NOT NULL,
    ack_wait_ms INTEGER NOT NULL,
    max_ack_pending INTEGER NOT NULL,
    start_sequence INTEGER NOT NULL,
    floor INTEGER NOT NULL,
    PRIMARY KEY (stream, name)
) STRICT;
CREATE TABLE IF NOT EXISTS bus_stream_acks (
    stream TEXT NOT NULL,
    name TEXT NOT NULL,
    sequence INTEGER NOT NULL,
    PRIMARY KEY (stream, name, sequence)
) STRICT;
CREATE TABLE IF NOT EXISTS bus_node_sessions (
    node TEXT PRIMARY KEY NOT NULL,
    peer TEXT NOT NULL,
    incarnation INTEGER NOT NULL,
    session INTEGER NOT NULL,
    since_ms INTEGER NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS bus_settings (
    key TEXT PRIMARY KEY NOT NULL,
    value TEXT NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS bus_addresses (
    peer TEXT PRIMARY KEY NOT NULL,
    incarnation INTEGER NOT NULL,
    address TEXT NOT NULL,
    server_name TEXT NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS raft_log (
    idx INTEGER PRIMARY KEY NOT NULL,
    entry BLOB NOT NULL
) STRICT;
CREATE TABLE IF NOT EXISTS raft_meta (
    key TEXT PRIMARY KEY NOT NULL,
    value BLOB NOT NULL
) STRICT;

-- Run one write through every schema. Use the same definition of
-- unique identities, clocks, stream offsets and partial indexes as Rift.
INSERT INTO rift_schema VALUES ('instances',2);
INSERT INTO instances(name,node,port,phase,definition) VALUES ('lobby','n1',25566,'creating','{}');
UPDATE instances SET phase='ready' WHERE name='lobby' AND phase='creating';
INSERT INTO login_generations VALUES ('lobby',1);
INSERT INTO login_generations(name,generation) VALUES ('lobby',1)
 ON CONFLICT(name) DO UPDATE SET generation=login_generations.generation+1;
INSERT INTO node_schedules VALUES ('n2','draining');
INSERT INTO moved_servers VALUES ('lobby','n2','localhost','n1',25566);
INSERT INTO server_states VALUES ('lobby','ready',NULL,1,0);
INSERT INTO group_states VALUES ('default',0,'dev');
INSERT INTO sequences VALUES ('default','1');
INSERT INTO players VALUES ('uuid','Alex','alex',1,5,'127.0.0.1','lobby','en');
INSERT INTO players(uuid,name,name_key,first_seen,last_seen,last_ip,last_server)
 VALUES ('uuid','Alex','alex',3,3,'127.0.0.1','lobby')
 ON CONFLICT(uuid) DO UPDATE SET name=excluded.name,name_key=excluded.name_key,
 last_seen=max(players.last_seen,excluded.last_seen),
 last_ip=excluded.last_ip,last_server=excluded.last_server;
INSERT INTO perm_subject(kind,key,last_name,created_at) VALUES (0,'uuid','Alex',1);
INSERT INTO perm_node(subject_id,kind,key,value,expires_at) VALUES (1,1,'default','yes',50);
SAVEPOINT purge;
DELETE FROM perm_subject WHERE id=1;
ROLLBACK TO purge;
RELEASE purge;
INSERT INTO perm_track VALUES ('staff','[]');
INSERT INTO perm_registered VALUES ('lobby.enter',NULL,'allow','lobby');
INSERT INTO perm_meta VALUES ('revision','1') ON CONFLICT(key) DO UPDATE SET value=excluded.value;
INSERT INTO perm_change VALUES (1,1,'operator','[]',NULL);
INSERT INTO entries VALUES ('lobby','key',X'00FF');
INSERT INTO extension_entries SELECT namespace,key,value FROM entries;
INSERT INTO extension_entries VALUES ('lobby','key',X'11FF')
 ON CONFLICT(namespace,key) DO UPDATE SET value=excluded.value;
INSERT INTO cluster_applied VALUES (1,'1','{}',1);
INSERT INTO cluster_meta VALUES ('id','n1');
INSERT INTO cluster_proposals VALUES ('n1',1,1,'{}');
INSERT INTO cluster_peers VALUES ('n1',1,1,'127.0.0.1',NULL,'{}',0,'1','[]',0,1);
INSERT INTO cluster_features VALUES (1,'[]','{}');
INSERT INTO cluster_checksums VALUES (1,'hash');
INSERT INTO config_deployments VALUES (1,1,'operator','apply','1','hash','return {}','{}');
INSERT INTO config_audit VALUES (1,'{}');
INSERT INTO config_peers VALUES ('n1','hash',1,'{}',NULL,1);
INSERT INTO template_folders VALUES ('base',1,'[]');
INSERT INTO template_files VALUES ('base','file',1,'hash');
INSERT INTO cluster_leases VALUES ('lobby','lease',1,'n1',1,1000);
INSERT INTO cluster_claims VALUES ('alex','Alex','uuid',1,1,1,1);
INSERT INTO bus_streams VALUES ('events',2,2,1);
INSERT INTO bus_stream_records VALUES ('events',1,1,'chat',NULL,X'00FF',2);
INSERT INTO bus_stream_consumers VALUES ('events','reader','chat',100,2,1,1);
INSERT OR IGNORE INTO bus_stream_acks VALUES ('events','reader',1);
INSERT OR IGNORE INTO bus_stream_acks VALUES ('events','reader',1);
INSERT INTO bus_node_sessions VALUES ('lobby','n1',1,1,1);
INSERT INTO bus_settings VALUES ('enabled','1');
INSERT INTO bus_addresses VALUES ('n1',1,'127.0.0.1','server');
INSERT INTO raft_log VALUES (1,X'00FF');
INSERT INTO raft_meta VALUES ('vote',X'0001');
