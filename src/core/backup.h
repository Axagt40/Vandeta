#ifndef __CORE_BACKUP_H__
#define __CORE_BACKUP_H__

// Config > Backup & Update: fetch a firmware image over WiFi, and snapshot the
// firmware settings (LittleFS) plus the card's user files to /backups/<stamp>/,
// and restore either later. /backups and /updates are skipped so a backup never
// contains itself or a downloaded image.
void backupUpdateMenu();

#endif
