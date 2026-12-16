FatFs R0.15 by ChaN from https://elm-chan.org/fsw/ff/arc/ff15.zip
(SHA256 e0d76654d877e6c74be5ea3c395808794d495169514e98cbf6046168b8f4f070).

The source files use LF line endings. ffunicode.c omits the four unused DBCS tables.
ffconf.h selects CP437 short names, UTF-8 long names, exFAT, a shared sector buffer,
file locking and FAT timestamps supplied by PebbleOS. The SD backend serializes all calls, including directory
access. Formatting is disabled.
