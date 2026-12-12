PRAGMA foreign_keys=OFF;
BEGIN TRANSACTION;
CREATE TABLE schema_migrations (version uint64,dirty bool);
INSERT INTO schema_migrations VALUES(20250515185720,0);
CREATE TABLE users
(
    cid            integer  not null
        constraint users_pk
        primary key autoincrement,
    password       text(60) not null,
    first_name     text(255),
    last_name      text(255),
    network_rating integer  not null
);
INSERT INTO users VALUES(1,X'243261243130244769612e4c427a656d6c4b363746484c33627a4d44756b5153797878787974577052333330637a765a335533514c6b656767377a61','Default Administrator',NULL,12);
INSERT INTO users VALUES(2,X'243261243130246e71543171483745416441437650666678754473376537474f517a6376433970645258387639524a346361736c72476934696b744f','Ana','Pilot',1);
INSERT INTO users VALUES(3,X'24326124313024562e712f54632e2e3234622f6f71307661384451312e4672634e796f413749437844796168556c4363306569674d53364c59634771','Ben','Контролёр',5);
INSERT INTO users VALUES(4,X'243261243130244a5345504c7738754a5a44593632334d476e6744494f4b39704a4542377a673157793762515974764766494a525778594e71773975','Cy','Super',11);
CREATE TABLE config
(
    key   text not null,
    value text not null
);
INSERT INTO config VALUES('FSD_SERVER_LOCATION','Testville');
INSERT INTO config VALUES('API_SERVER_BASE_URL','http://localhost');
INSERT INTO config VALUES('JWT_SECRET_KEY','37ad18bfcd54a02a44078cee44d3b02f');
INSERT INTO config VALUES('WELCOME_MESSAGE',replace('Welcome to the legacy server\nLine two','\n',char(10)));
INSERT INTO config VALUES('FSD_SERVER_HOSTNAME','localhost');
INSERT INTO config VALUES('FSD_SERVER_IDENT','LEGACY1');
DELETE FROM sqlite_sequence;
INSERT INTO sqlite_sequence VALUES('users',4);
CREATE UNIQUE INDEX version_unique ON schema_migrations (version);
CREATE UNIQUE INDEX config_key_uindex
    on config (key);
COMMIT;
