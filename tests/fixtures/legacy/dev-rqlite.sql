PRAGMA foreign_keys=OFF;
BEGIN TRANSACTION;
CREATE TABLE users
(
    cid            integer  not null
        constraint users_pk
        primary key autoincrement,
    password       text(60) not null,
    first_name     text(255),
    last_name      text(255),
    network_rating integer  not null
, pilot_rating integer NOT NULL DEFAULT 0);
INSERT INTO users VALUES(1,'$2a$10$acFg4Ve4u3QSWu.SqXUVCu4wPYgCpHynsZB0JvKYJT.OEMgNqAeaW','Rq','Admin',12,0);
INSERT INTO users VALUES(2,'$2a$10$acFg4Ve4u3QSWu.SqXUVCu4wPYgCpHynsZB0JvKYJT.OEMgNqAeaW','Rq','Pilot',1,7);
CREATE TABLE config
(
    key   text not null,
    value text not null
);
INSERT INTO config VALUES('JWT_SECRET_KEY','0123456789abcdef0123456789abcdef');
INSERT INTO config VALUES('REQUIRE_PILOT_PPL','true');
CREATE TABLE cluster_nodes (
  node_id     TEXT PRIMARY KEY,
  fsd_host    TEXT NOT NULL,
  fsd_port    INTEGER NOT NULL DEFAULT 6809,
  service_url TEXT NOT NULL,
  location    TEXT NOT NULL DEFAULT '',
  region      TEXT NOT NULL DEFAULT '',
  is_sweatbox INTEGER NOT NULL DEFAULT 0,
  updated_at  TEXT NOT NULL
);
INSERT INTO cluster_nodes VALUES('n1','h',6809,'http://x','','',0,'now');
DELETE FROM sqlite_sequence;
INSERT INTO sqlite_sequence VALUES('users',2);
CREATE UNIQUE INDEX config_key_uindex
    on config (key);
COMMIT;
