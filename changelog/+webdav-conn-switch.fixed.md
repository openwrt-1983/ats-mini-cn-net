Two WebDAV navigation bugs.

1. Opening the second (or third) account of the same protocol showed the first account's listing. Cause: the on-flash directory cache was keyed only by `(backend, path)`, and every account of a protocol starts at `/`, so the second account hit the first one's cached listing within the 5-minute TTL. The cache hash now also mixes in the current connection identity (Samba host/share/user, WebDAV URL/user), and `netConnOpen()` drops the previous listing before starting the new read so a failed read can no longer leave the old account's entries on screen.

2. Pressing 返回 at the share root jumped straight back to the desktop. The file browser now remembers which protocol group it was opened from (`shareConnKind`), so 返回 at `/` returns to the account list with the current account highlighted; the next 返回 leaves for the desktop as before.
