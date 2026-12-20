#!/bin/busybox sh
# OS01 ospkg v2 E2E boot sentinel (test-only). Printed and persisted before
# optional services (tty1 shell) start, after init's synchronous recover.
LOG=/ospkg-v2-sentinel.log
BOOT_ID=unknown
if [ -r /proc/boot_id ]; then
    BOOT_ID=$(cat /proc/boot_id)
fi
TXN=absent
if [ -e /var/lib/pkg/state/txn.log ]; then
    TXN=present
fi
SQLITE=absent
if [ -e /bin/sqlite3 ]; then
    SQLITE=present
fi
FILES_SQLITE=absent
if [ -e /var/lib/pkg/files/sqlite3.list ]; then
    FILES_SQLITE=present
fi
DB_SQLITE=absent
if [ -r /var/lib/pkg/installed.db ]; then
    while IFS= read -r line; do
        case "$line" in
            sqlite3*)
                DB_SQLITE=present
                ;;
        esac
    done < /var/lib/pkg/installed.db
fi
REBOOT_PENDING=absent
if [ -e /var/lib/pkg/state/reboot_pending ]; then
    REBOOT_PENDING=present
fi
LINE="OSPKG-V2-SENTINEL boot_id=$BOOT_ID txn=$TXN sqlite3=$SQLITE db_sqlite=$DB_SQLITE files_sqlite=$FILES_SQLITE reboot_pending=$REBOOT_PENDING"
echo "$LINE" >> "$LOG"
echo "$LINE"
exit 0
