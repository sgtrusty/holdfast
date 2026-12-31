# Database command-line clients layered over the shared Debian GUI userland, so the same
# sandbox can run them next to DBeaver (or through `holdfast run dbeaver -- sh`).
#
# `packages` mode installs them with apt into a throwaway COPY of the userland and keeps
# only the changed files as a read-only layer; the shared debian-13-gui rootfs is never
# modified. Re-run with `holdfast run --refresh dbeaver` after editing this list.
#
# postgresql-client: psql, pg_dump, pg_restore, ...
# mariadb-client:    mariadb/mysql client and mysqldump (the MySQL protocol client)
# redis-tools:       redis-cli (NoSQL key/value)
# sqlite3:           the sqlite3 shell (embedded SQL)
[recipe]
shared = no
description = Database CLI clients (psql, mariadb/mysql, redis-cli, sqlite3) for DBeaver
os = debian-13-gui
packages = postgresql-client mariadb-client redis-tools sqlite3

[network]
mode = pasta
