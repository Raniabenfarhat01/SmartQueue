# SmartQueue (Version 3 — C + raylib)

SmartQueue is a queue management application. Clients take a numbered
ticket for a service (clinic, bank, town hall, ...), follow their position and
estimated wait live, and get alerts when their turn is near. Each service runs
its own queue and calls tickets strictly in FIFO order.

Version 3 is a **desktop application written in C99 with raylib**. It replaces
the web server of version 2 (CivetWeb, SQLite, libsodium and HTML/CSS/JS
pages): the business logic is the same C code, the interface is drawn with
raylib, data is kept in a text file written by the program itself, and
passwords are hashed with PBKDF2-HMAC-SHA256 implemented in C. The only
external library is raylib 5.5, shipped in `lib/` (static, nothing to install).

```
 raylib window (gui.c + ui.c)
   login / register  ·  client screen  ·  service dashboard
        │
        ▼
 service.c (business rules: roles, ownership, workflow)
   │              │                │
 queue.c       auth.c           fileio.c
 ticket.c      sha256.c         (config, journal, CSV)
 avl.c                         
 search.c      db.c ── smartqueue.db (text file, atomic writes, lock file)
```

## Download and run (no compiler needed)

Ready-to-run archives are attached to each
[release](https://github.com/Raniabenfarhat01/SmartQueue/releases):

| System | File | How to start |
|---|---|---|
| Windows 10/11 (64-bit) | `smartqueue-windows-x86_64.zip` | extract the zip, double-click `smartqueue.exe` |
| Linux (64-bit, with a desktop) | `smartqueue-linux-x86_64.tar.gz` | `tar xzf smartqueue-linux-x86_64.tar.gz`, then run `./smartqueue-linux-x86_64/smartqueue` |

Keep the `assets` folder next to the program (it holds the font). The data
file `smartqueue.db`, the journal and CSV exports are created **next to the
program**. If that folder is read-only, they go in the current folder instead.
Windows may show a SmartScreen warning because the program is not signed:
choose *More info* → *Run anyway*.

The Linux build needs glibc 2.35 or newer (Ubuntu 22.04, Debian 12, Fedora 36
and later) and a normal X11 or XWayland desktop with OpenGL 3.3. macOS and ARM
computers are not supported by the bundled raylib libraries.

## Build from source

Linux, with `gcc` and `make` (raylib is already in `lib/linux`):

```bash
make
```

```bash
./smartqueue
```

The first start creates `smartqueue.db` (data) and `smartqueue.log` (journal)
next to the program.

Windows (cross-compiled from Linux with mingw-w64 using POSIX threads, raylib
in `lib/windows`); this also builds the unit tests as `.exe` files:

```bash
make windows
```

The GitHub Actions workflow (`.github/workflows/build.yml`) builds both
versions on every push, runs the unit tests on Linux **and on Windows**, runs
the GUI tests on a virtual display, and publishes the archives as a release
when a tag such as `v3.0.0` is pushed.

| Command | What it does |
|---|---|
| `make` | builds `./smartqueue` (`-Wall -Wextra -Werror -pedantic`, zero warnings) |
| `make run` | builds and starts the application |
| `make unit` | terminal tests: queue/ticket logic, data structures, search algorithms, data file (including 4 concurrent connections), file I/O, SHA-256/HMAC/PBKDF2 test vectors, accounts and login |
| `make guitest` | drives the **real window** with `tests/gui_scenario.txt` and saves screenshots in `build/guitest/` (needs a display) |
| `make synctest` | opens **two windows at once** on the same data file: the counter calls a ticket and the client window must show "C'est votre tour" |
| `make test` | `unit` + `guitest` + `synctest` |
| `make asan` | unit tests with AddressSanitizer + UBSan |
| `make valgrind` | unit tests under Valgrind |
| `make dist-linux` / `make dist-windows` | ready-to-run archives in `dist/` |

### Settings

Environment variables, or the same `KEY = value` lines in `smartqueue.conf`
next to the program
(see `smartqueue.conf.example`; environment variables win):

| Variable | Default | Meaning |
|---|---|---|
| `DB_PATH` | `smartqueue.db` next to the program | data file (created if missing) |
| `LOG_PATH` | `smartqueue.log` next to the program | activity journal; empty = disabled |
| `SERVICE_ACTIVATION_CODE` | *(unset)* | code required to create a **service** account. When unset, no code is asked. |
| `EXPORT_DIR` | the program's folder | folder where "Exporter CSV" writes its files |
| `CONFIG_PATH` | `smartqueue.conf` next to the program | other configuration file |

## Usage guide (demo)

Open **two windows** (start SmartQueue twice): one for the counter, one for
a client. They share `smartqueue.db` and refresh twice per second.

1. **Service account** – in the first window choose *Créer un compte*, select
   *Service*, type an e-mail and a password (8+ characters) and, if one is
   configured, the activation code. Then name your service (e.g. *Clinique —
   Consultations*). You can rename it later.
2. **Client account** – in the second window create a *Client* account.
3. **Take a ticket** – press *Prendre un ticket* next to the service (the
   search field filters the list). The card shows the number, the position,
   the people ahead and the estimated wait (people ahead × average duration).
4. **Service dashboard** – shows the active queue, the ticket at the counter
   and the history (filter: done, cancelled, absent). Buttons are enabled
   according to the current state: *Appeler le suivant* → *Commencer* →
   *Terminer*, or *Absent* if nobody shows up. The dashboard can also **find a
   ticket by number**, **export** every ticket as CSV, and shows the **recent
   activity** read from the journal file.
5. **Alerts** – the client window shows a banner and beeps when 2 people are
   ahead, then 1 (or "you are next"), then when it is their turn (3 beeps).
6. **Cancel** – a client can cancel a waiting ticket (after a confirmation).

Keyboard: `Tab` / `Shift+Tab` move between fields, `Enter` submits,
`Ctrl+V` pastes, `Ctrl+Backspace` deletes a word; the eye icon shows the
password.

## What changed from version 2

* The login panel of version 2 depended on an HTTP session cookie (marked
  `Secure` in the Docker image, so dropped over plain `http://`), on
  `fetch()` calls to the C server and on SQLite/libsodium development
  packages being installed. None of that exists any more: the login screen
  calls `auth_login()` directly.
* Removed: `third_party/` (CivetWeb, cJSON), `routes.c`, `notify.c`, `web/`,
  `schema.sql`, Docker/Caddy files, `tests/e2e.py`.
* Added: `gui.c`, `ui.c` (raylib interface + GUI test driver), `sha256.c`,
  `compat.c`, a new `db.c` (text file instead of SQLite, same `db.h`
  interface), `tests/test_auth.c`, GUI scenarios, `assets/` (DejaVu fonts, for
  accented characters).
* Unchanged: `queue.c`, `ticket.c`, `avl.c`, `search.c`, `service.c`, and the
  existing unit tests (which now run against the new data file).

## Module requirements (programming course)

| Requirement | Where |
|---|---|
| At least 2 data structures | linked-list FIFO queue `WaitQueue` (`src/queue.c`), AVL tree (`src/avl.c`, alert levels in `src/gui.c`), dynamic arrays (`src/db.c`), circular buffer (`src/fileio.c`) |
| Pointers and memory management | `malloc`/`realloc`/`free` with checked results, linked nodes, tree nodes, pointer-to-pointer unlinking, function pointers (`db.c` filters and `qsort` comparators); ASan/UBSan clean on the unit tests and the full GUI scenario |
| File input/output | data file (read + atomic write + lock file), config file (read), activity journal (append + read back), CSV export (write), GUI test scripts (read) |
| Search algorithms | linear, binary (dichotomic) and case-insensitive substring search in `src/search.c`; AVL tree search |

Details, code excerpts and complexities: `docs/rapport.md`.

## Limitations

* Alerts only reach a client **while their window is open**.
* One counter per service and one service per service account.
* The estimated wait is the specified formula N_ahead × D_average.
* Windows share a local data file, so they run on the same computer.
* Login throttling (5 failures → 15 minutes) is kept in memory per window.

## Project layout

```
Makefile  smartqueue.conf.example  .github/workflows/build.yml
src/        main.c gui.c ui.c auth.c sha256.c service.c queue.c ticket.c
            avl.c search.c fileio.c db.c compat.c
include/    one header per module + common.h
lib/        raylib 5.5 (raylib.h, static libraries for Linux and Windows)
assets/     DejaVu Sans fonts (+ licence)
tests/      test_queue.c test_db.c test_fileio.c test_auth.c test_util.h
            gui_scenario.txt sync_service.txt sync_client.txt data/tickets_100.csv
docs/       rapport.md (architecture & assessment)
```
